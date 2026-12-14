//! Wiki links: `[[note]]`, `[[note|alias]]`, `[[note#heading]]` and
//! `[[note#heading|alias]]`.
//!
//! A wiki link is found in the Markdown source, never in rendered text: only
//! `[[...]]` spans that pulldown-cmark reports as ordinary text qualify, so a
//! span inside a code block, a code span, inline HTML, math, a link or an image
//! stays as written. The parser (`parse`) turns each qualifying span into a link
//! run whose reference keeps the authored inner text, so an unedited link saves
//! byte for byte; `scan` lists the same spans with their source positions for
//! the folder index, and `rewrite` changes only the note part of chosen spans.

use std::ops::Range;

use pulldown_cmark::{Event, Parser, Tag, TagEnd};

/// The `href` a wiki link run carries. The note is resolved by the shell, which
/// knows the open folder; the core never opens it as a path.
pub const WIKILINK_SCHEME: &str = "vellora-wikilink:";

/// The parts of a wiki link's inner text, trimmed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WikiTarget {
  /// File name without the `.md` extension, possibly with folders (`a/b`).
  /// Empty for `[[#heading]]`, a heading of the same document.
  pub note: String,
  pub heading: Option<String>,
  pub alias: Option<String>,
}

impl WikiTarget {
  /// What the link shows: the alias, otherwise the target as written.
  pub fn display(&self, inner: &str) -> String {
    match &self.alias {
      Some(alias) => alias.clone(),
      None => target_part(inner).trim().to_string(),
    }
  }

  /// `note#heading` as written, without the alias.
  pub fn label(&self, inner: &str) -> String {
    target_part(inner).trim().to_string()
  }
}

/// Where the alias starts: the first `|`, or a `\|` (the table-cell spelling).
fn alias_split(inner: &str) -> Option<(usize, usize)> {
  let bytes = inner.as_bytes();
  for (index, byte) in bytes.iter().enumerate() {
    if *byte == b'|' {
      if index > 0 && bytes[index - 1] == b'\\' {
        return Some((index - 1, index + 1));
      }
      return Some((index, index + 1));
    }
  }
  None
}

fn target_part(inner: &str) -> &str {
  match alias_split(inner) {
    Some((at, _)) => &inner[..at],
    None => inner,
  }
}

/// Splits a link's inner text. `None` when there is no note and no heading.
pub fn parse_inner(inner: &str) -> Option<WikiTarget> {
  let (target, alias) = match alias_split(inner) {
    Some((at, after)) => (&inner[..at], Some(inner[after..].trim())),
    None => (inner, None),
  };
  let (note, heading) = match target.find('#') {
    Some(at) => (target[..at].trim(), Some(target[at + 1..].trim())),
    None => (target.trim(), None),
  };
  let heading = heading.filter(|h| !h.is_empty()).map(str::to_string);
  if note.is_empty() && heading.is_none() {
    return None;
  }
  Some(WikiTarget {
    note: note.to_string(),
    heading,
    alias: alias.filter(|a| !a.is_empty()).map(str::to_string),
  })
}

/// Text that cannot be a note name inside `[[...]]`.
pub fn is_valid_note_name(name: &str) -> bool {
  !name.trim().is_empty() && !name.contains(['[', ']', '|', '#', '\n', '\r'])
}

/// `[[...]]` on one line with no brackets inside and something to link to.
/// `![[...]]` (an embed) is not a link.
fn candidates(body: &str) -> Vec<Range<usize>> {
  let bytes = body.as_bytes();
  let mut found = Vec::new();
  let mut i = 0;
  while i + 1 < bytes.len() {
    if bytes[i] != b'[' || bytes[i + 1] != b'[' {
      i += 1;
      continue;
    }
    if i > 0 && (bytes[i - 1] == b'!' || bytes[i - 1] == b'[' || bytes[i - 1] == b'\\') {
      i += 1;
      continue;
    }
    let mut j = i + 2;
    let mut end = None;
    while j < bytes.len() {
      match bytes[j] {
        b'\n' | b'[' => break,
        b']' => {
          if bytes.get(j + 1) == Some(&b']') && bytes.get(j + 2) != Some(&b']') {
            end = Some(j + 2);
          }
          break;
        }
        _ => j += 1,
      }
    }
    match end {
      Some(end) if parse_inner(&body[i + 2..end - 2]).is_some() => {
        found.push(i..end);
        i = end;
      }
      _ => i += 2,
    }
  }
  found
}

/// The `[[...]]` spans of `body` that are wiki links, given the parser's events
/// for that same text. A span qualifies only when it is ordinary text: every
/// event touching it is a text event (outside code blocks, links and images)
/// or a container that holds the whole span. Text events that end or start
/// inside a span must be the literal source there, so escapes such as `\[`
/// next to the span disqualify it.
pub(crate) fn spans(body: &str, events: &[(Event, Range<usize>)]) -> Vec<Range<usize>> {
  let candidates = candidates(body);
  if candidates.is_empty() {
    return candidates;
  }
  let mut valid = vec![true; candidates.len()];
  let mut touched = vec![false; candidates.len()];
  // First candidate whose end is after `offset`.
  let first_after = |offset: usize| candidates.partition_point(|c| c.end <= offset);
  let mut opaque = 0usize;
  for (event, range) in events {
    let range = range.clone();
    match event {
      Event::Start(tag) => {
        // A container must hold a span whole; it may not start inside one.
        if let Some(at) = candidates.get(first_after(range.start)) {
          if at.start < range.start {
            valid[first_after(range.start)] = false;
          }
        }
        if matches!(tag, Tag::CodeBlock(_) | Tag::Link { .. } | Tag::Image { .. } | Tag::HtmlBlock) {
          opaque += 1;
        }
      }
      Event::End(tag) => {
        if range.end > 0 {
          let index = first_after(range.end - 1);
          if let Some(at) = candidates.get(index) {
            if at.start < range.end && at.end > range.end {
              valid[index] = false;
            }
          }
        }
        if matches!(tag, TagEnd::CodeBlock | TagEnd::Link | TagEnd::Image | TagEnd::HtmlBlock) {
          opaque = opaque.saturating_sub(1);
        }
      }
      Event::Text(text) => {
        let literal = body.get(range.clone()) == Some(text.as_ref());
        let mut index = first_after(range.start);
        while let Some(at) = candidates.get(index) {
          if at.start >= range.end {
            break;
          }
          if opaque > 0 {
            valid[index] = false;
          } else {
            touched[index] = true;
            let inside = range.start >= at.start && range.end <= at.end;
            if !inside && !literal {
              valid[index] = false;
            }
          }
          index += 1;
        }
      }
      _ => {
        // Code spans, HTML, math, breaks and the rest are never part of a link.
        let mut index = first_after(range.start);
        while let Some(at) = candidates.get(index) {
          if at.start >= range.end.max(range.start + 1) {
            break;
          }
          valid[index] = false;
          index += 1;
        }
      }
    }
  }
  candidates
    .into_iter()
    .zip(valid.into_iter().zip(touched))
    .filter_map(|(span, (valid, touched))| (valid && touched).then_some(span))
    .collect()
}

/// One wiki link as the folder index sees it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Occurrence {
  /// Stable id within this text: the span's offset in the parser's body, the
  /// same number the document plan carries as the link's `sourceId`.
  pub id: usize,
  /// Byte range of `[[...]]` in the original source.
  pub range: Range<usize>,
  /// 0-based line in the original source.
  pub line: usize,
  pub inner: String,
  pub target: WikiTarget,
}

/// The text a document is parsed from: line endings normalized, a byte order
/// mark dropped and front matter blanked line for line (see `parse`).
pub(crate) struct Body {
  pub text: String,
  bom: usize,
  body_lines: Vec<usize>,
  source_lines: Vec<usize>,
}

impl Body {
  pub fn new(source: &str) -> Self {
    let text = crate::parse::body_text(source);
    let bom = if source.starts_with('\u{feff}') { '\u{feff}'.len_utf8() } else { 0 };
    Body { body_lines: line_starts(&text), source_lines: line_starts(source), text, bom }
  }

  fn line_of(&self, offset: usize) -> usize {
    self.body_lines.partition_point(|start| *start <= offset).saturating_sub(1)
  }

  fn source_offset(&self, offset: usize) -> usize {
    let line = self.line_of(offset);
    let column = offset - self.body_lines[line];
    self.source_lines.get(line).copied().unwrap_or(0) + column + if line == 0 { self.bom } else { 0 }
  }
}

/// Start of every line; `\r\n`, `\r` and `\n` each end one, as in `parse`.
fn line_starts(text: &str) -> Vec<usize> {
  let bytes = text.as_bytes();
  let mut starts = vec![0];
  for (index, byte) in bytes.iter().enumerate() {
    if *byte == b'\n' || (*byte == b'\r' && bytes.get(index + 1) != Some(&b'\n')) {
      starts.push(index + 1);
    }
  }
  starts
}

/// Every wiki link of a Markdown document, in source order, plus its headings'
/// text (for `[[note#` completion and heading jumps).
pub fn scan(source: &str) -> (Vec<Occurrence>, Vec<String>) {
  let body = Body::new(source);
  let events: Vec<(Event, Range<usize>)> =
    Parser::new_ext(&body.text, crate::parse::options()).into_offset_iter().collect();
  let mut headings = Vec::new();
  let mut heading: Option<String> = None;
  for (event, _) in &events {
    match event {
      Event::Start(Tag::Heading { .. }) => heading = Some(String::new()),
      Event::End(TagEnd::Heading(_)) => {
        if let Some(text) = heading.take() {
          let text = text.split_whitespace().collect::<Vec<_>>().join(" ");
          if !text.is_empty() {
            headings.push(text);
          }
        }
      }
      Event::Text(text) | Event::Code(text) | Event::InlineMath(text) => {
        if let Some(current) = heading.as_mut() {
          current.push_str(text);
        }
      }
      Event::SoftBreak | Event::HardBreak => {
        if let Some(current) = heading.as_mut() {
          current.push(' ');
        }
      }
      _ => {}
    }
  }
  let occurrences = spans(&body.text, &events)
    .into_iter()
    .filter_map(|span| {
      let inner = body.text[span.start + 2..span.end - 2].to_string();
      let target = parse_inner(&inner)?;
      let start = body.source_offset(span.start);
      Some(Occurrence {
        id: span.start,
        range: start..start + (span.end - span.start),
        line: body.line_of(span.start),
        inner,
        target,
      })
    })
    .collect();
  (occurrences, headings)
}

/// The inner text with its note part replaced and everything else kept: the
/// spaces around the note, `#heading` and `|alias` exactly as written.
pub fn retarget_inner(inner: &str, note: &str) -> String {
  let target_end = alias_split(inner).map(|(at, _)| at).unwrap_or(inner.len());
  let note_end = inner[..target_end].find('#').unwrap_or(target_end);
  let part = &inner[..note_end];
  let leading = part.len() - part.trim_start().len();
  let trailing = part.len() - part.trim_end().len();
  let (lead, rest) = part.split_at(leading);
  let tail = &rest[rest.len() - trailing.min(rest.len())..];
  format!("{lead}{note}{tail}{}", &inner[note_end..])
}

/// Points the chosen links (by `Occurrence::id`) at another note. Returns the
/// new text and how many links changed; ids that are not wiki links any more,
/// and note names a link cannot hold, are left alone.
pub fn rewrite(source: &str, edits: &[(usize, String)]) -> (String, usize) {
  let (occurrences, _) = scan(source);
  let mut out = String::with_capacity(source.len());
  let mut copied = 0;
  let mut changed = 0;
  for occurrence in &occurrences {
    let Some((_, note)) = edits.iter().find(|(id, _)| *id == occurrence.id) else {
      continue;
    };
    if !is_valid_note_name(note) {
      continue;
    }
    let inner = retarget_inner(&occurrence.inner, note.trim());
    out.push_str(&source[copied..occurrence.range.start]);
    out.push_str("[[");
    out.push_str(&inner);
    out.push_str("]]");
    copied = occurrence.range.end;
    if inner != occurrence.inner {
      changed += 1;
    }
  }
  out.push_str(&source[copied..]);
  (out, changed)
}

#[cfg(test)]
mod tests {
  use super::*;

  fn notes(source: &str) -> Vec<String> {
    scan(source).0.into_iter().map(|o| o.inner).collect()
  }

  #[test]
  fn inner_syntax_splits_note_heading_and_alias() {
    let t = parse_inner("笔记").unwrap();
    assert_eq!((t.note.as_str(), t.heading.as_deref(), t.alias.as_deref()), ("笔记", None, None));
    let t = parse_inner(" 笔记 | 别名 ").unwrap();
    assert_eq!((t.note.as_str(), t.alias.as_deref()), ("笔记", Some("别名")));
    let t = parse_inner("笔记#标题").unwrap();
    assert_eq!((t.note.as_str(), t.heading.as_deref()), ("笔记", Some("标题")));
    let t = parse_inner("笔记#标题|别名").unwrap();
    assert_eq!(
      (t.note.as_str(), t.heading.as_deref(), t.alias.as_deref()),
      ("笔记", Some("标题"), Some("别名"))
    );
    let t = parse_inner("a\\|b").unwrap();
    assert_eq!((t.note.as_str(), t.alias.as_deref()), ("a", Some("b")));
    let t = parse_inner("#只有标题").unwrap();
    assert_eq!((t.note.as_str(), t.heading.as_deref()), ("", Some("只有标题")));
    assert!(parse_inner("  ").is_none());
    assert!(parse_inner("#").is_none());
    assert_eq!(t.display("#只有标题"), "#只有标题");
    assert_eq!(parse_inner("a|b").unwrap().display("a|b"), "b");
    assert_eq!(parse_inner("a|").unwrap().display("a|"), "a");
  }

  #[test]
  fn finds_links_in_text_but_not_in_code_html_math_or_links() {
    let source = "# Title [[h]]\n\nSee [[a]], [[b|B]] and **[[c#x]]**.\n\n`[[code]]` and ``x [[code2]] x``\n\n```\n[[fenced]]\n```\n\n    [[indented]]\n\n<div>[[html]]</div>\n\n$[[math]]$ [label [[inlink]]](u) ![[embed]] \\[[escaped]] [[a]]\n\n- item [[d]]\n> quote [[e]]\n\n| x | y |\n|---|---|\n| [[t\\|T]] | [[u]] |\n";
    assert_eq!(notes(source), ["h", "a", "b|B", "c#x", "a", "d", "e", "t\\|T", "u"]);
  }

  #[test]
  fn rejects_malformed_spans() {
    assert!(notes("[[]] [[ ]] [[a\nb]] [[a]b]] [[[a]]] [[a]").is_empty());
    assert_eq!(notes("x[[a]]y [[b]]"), ["a", "b"]);
  }

  #[test]
  fn front_matter_is_not_scanned_and_positions_follow_the_source() {
    let source = "\u{feff}---\ntitle: \"[[no]]\"\n---\r\nline [[yes|Y]]\r\n";
    let (found, _) = scan(source);
    assert_eq!(found.len(), 1);
    let link = &found[0];
    assert_eq!(&source[link.range.clone()], "[[yes|Y]]");
    assert_eq!(link.line, 3);
    let source = "\u{feff}[[first]]";
    let (found, _) = scan(source);
    assert_eq!(&source[found[0].range.clone()], "[[first]]");
  }

  #[test]
  fn headings_are_listed_for_completion() {
    let (_, headings) = scan("# One\n\ntext\n\n## Two `x`\n\nSetext\n---\n");
    assert_eq!(headings, ["One", "Two x", "Setext"]);
  }

  #[test]
  fn rewrite_changes_only_the_note_part_of_chosen_links() {
    let source = "a [[old]] b [[ old #H | alias ]] c `[[old]]` [[other]]\r\n\n```\n[[old]]\n```\n[[old\\|x]]";
    let (found, _) = scan(source);
    let edits: Vec<(usize, String)> =
      found.iter().filter(|o| o.target.note == "old").map(|o| (o.id, "新名".to_string())).collect();
    let (out, count) = rewrite(source, &edits);
    assert_eq!(count, 3);
    assert_eq!(
      out,
      "a [[新名]] b [[ 新名 #H | alias ]] c `[[old]]` [[other]]\r\n\n```\n[[old]]\n```\n[[新名\\|x]]"
    );
    // A name a link cannot hold is skipped.
    assert_eq!(rewrite(source, &[(found[0].id, "a#b".into())]).1, 0);
  }

  #[test]
  fn retarget_keeps_spacing() {
    assert_eq!(retarget_inner("a", "b"), "b");
    assert_eq!(retarget_inner(" a #h|x", "b"), " b #h|x");
    assert_eq!(retarget_inner("#h", "b"), "b#h");
  }
}
