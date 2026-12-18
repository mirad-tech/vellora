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

use std::collections::HashMap;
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
      None => shown_target(inner),
    }
  }

  /// `note#heading` as written, without the alias.
  pub fn label(&self, inner: &str) -> String {
    shown_target(inner)
  }
}

/// The target part, trimmed; an empty `#` (`[[note#]]`, `[[note# ]]`) names no
/// heading, so it is not shown.
fn shown_target(inner: &str) -> String {
  let target = target_part(inner).trim();
  match target.find('#') {
    Some(at) if target[at + 1..].trim().is_empty() && !target[..at].trim().is_empty() => {
      target[..at].trim_end().to_string()
    }
    _ => target.to_string(),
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

/// Text that cannot be a note name inside `[[...]]`: brackets, `|`, `#`, line
/// breaks and other control characters, and a trailing `\` (it would escape
/// the closing `]`).
pub fn is_valid_note_name(name: &str) -> bool {
  let trimmed = name.trim();
  !trimmed.is_empty()
    && !trimmed.ends_with('\\')
    && !name.contains(['[', ']', '|', '#'])
    && !name.chars().any(char::is_control)
}

/// The byte at `at` is escaped: an odd number of backslashes right before it.
fn is_escaped(bytes: &[u8], at: usize) -> bool {
  bytes[..at].iter().rev().take_while(|b| **b == b'\\').count() % 2 == 1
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
    if i > 0 && (bytes[i - 1] == b'!' || bytes[i - 1] == b'[' || is_escaped(bytes, i)) {
      i += 1;
      continue;
    }
    let mut j = i + 2;
    let mut end = None;
    while j < bytes.len() {
      match bytes[j] {
        b'\n' | b'[' => break,
        b']' => {
          // `[[note\]]`: the first `]` is escaped, so this is no link.
          if !is_escaped(bytes, j) && bytes.get(j + 1) == Some(&b']') && bytes.get(j + 2) != Some(&b']') {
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
pub(crate) fn spans<'a, E>(body: &str, events: impl IntoIterator<Item = E>) -> Vec<Range<usize>>
where
  E: std::borrow::Borrow<(Event<'a>, Range<usize>)>,
{
  let candidates = candidates(body);
  if candidates.is_empty() {
    return candidates;
  }
  let mut valid = vec![true; candidates.len()];
  let mut touched = vec![false; candidates.len()];
  // How far text events have covered each span. A gap is a backslash the
  // parser consumed as an escape; only `\|` (the table-cell alias) may be one.
  let mut covered: Vec<usize> = candidates.iter().map(|c| c.start).collect();
  // First candidate whose end is after `offset`.
  let first_after = |offset: usize| candidates.partition_point(|c| c.end <= offset);
  let mut opaque = 0usize;
  // Names of the inline HTML elements (`<code>`, `<a>`, `<span>`, ...) open in
  // the current block: their content is raw HTML, as `parse` keeps it, so no
  // link there. A block container starts a new block with none open.
  let mut html_open: Vec<String> = Vec::new();
  for item in events {
    let (event, range): &(Event, Range<usize>) = item.borrow();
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
        // A tight list item has no paragraph, so an element left open in it
        // must not reach a nested list: every block container starts afresh.
        if matches!(
          tag,
          Tag::Paragraph
            | Tag::Heading { .. }
            | Tag::TableCell
            | Tag::Item
            | Tag::BlockQuote(_)
            | Tag::List(_)
        ) {
          html_open.clear();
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
        if matches!(
          tag,
          TagEnd::Paragraph
            | TagEnd::Heading(_)
            | TagEnd::TableCell
            | TagEnd::Item
            | TagEnd::BlockQuote(_)
            | TagEnd::List(_)
        ) {
          html_open.clear();
        }
      }
      Event::Text(text) => {
        let literal = body.get(range.clone()) == Some(text.as_ref());
        let mut index = first_after(range.start);
        while let Some(at) = candidates.get(index) {
          if at.start >= range.end {
            break;
          }
          if opaque > 0 || !html_open.is_empty() {
            valid[index] = false;
          } else {
            touched[index] = true;
            // Text that differs from the source (an entity) or skips a
            // backslash escape other than `\|` would not survive a rewrite of
            // the authored text.
            let from = range.start.max(at.start);
            if from > covered[index] {
              let gap = &body[covered[index]..from];
              if gap != "\\" || !body[from..].starts_with('|') {
                valid[index] = false;
              }
            }
            covered[index] = covered[index].max(range.end.min(at.end));
            if !literal {
              valid[index] = false;
            }
          }
          index += 1;
        }
      }
      _ => {
        if let Event::InlineHtml(html) = event {
          match html_tag_effect(html) {
            HtmlTag::Open(name) => html_open.push(name),
            // Closes the innermost open element of that name and any left
            // open inside it; a stray closing tag closes nothing.
            HtmlTag::Close(name) => {
              if let Some(at) = html_open.iter().rposition(|open| *open == name) {
                html_open.truncate(at);
              }
            }
            HtmlTag::Neutral => {}
          }
        }
        // Code spans, HTML, math, breaks and the rest are never part of a link.
        // An empty event covers no span.
        let mut index = first_after(range.start);
        while let Some(at) = candidates.get(index) {
          if at.start >= range.end {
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
    .zip(valid.into_iter().zip(touched).zip(covered))
    .filter_map(|(span, ((valid, touched), covered))| {
      (valid && touched && covered == span.end).then_some(span)
    })
    .collect()
}

enum HtmlTag {
  Open(String),
  Close(String),
  Neutral,
}

/// Whether an inline HTML event opens an element whose content is raw HTML,
/// closes one (by lower-case tag name), or neither: a void element opening or
/// closing (`<br>`, `</br>`, `<img>`), a self-closing tag, a comment.
fn html_tag_effect(html: &str) -> HtmlTag {
  const VOID: &[&str] = &[
    "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track",
    "wbr",
  ];
  let tag = html.trim();
  // `<!-- -->`, `<?...?>`, `<!DOCTYPE>` have no alphabetic tag name.
  let Some((closing, name, _)) = crate::parse::parse_html_tag_head(tag) else {
    return HtmlTag::Neutral;
  };
  if VOID.contains(&name.as_str()) {
    return HtmlTag::Neutral;
  }
  if closing {
    return HtmlTag::Close(name);
  }
  if tag.ends_with("/>") || !tag.ends_with('>') {
    return HtmlTag::Neutral;
  }
  HtmlTag::Open(name)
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
pub fn line_starts(text: &str) -> Vec<usize> {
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
  scan_parts(source, true, true)
}

/// The wiki links of a Markdown document, as [`scan`] lists them, for the
/// folder index. A text without `[[` has none, so it is not parsed at all.
pub fn scan_links(source: &str) -> Vec<Occurrence> {
  if !source.contains("[[") {
    return Vec::new();
  }
  scan_parts(source, true, false).0
}

/// Every heading's text in a Markdown document, with any wiki links inside
/// headings expanded to their display text (as in [`scan`]).
pub fn scan_headings(source: &str) -> Vec<String> {
  scan_parts(source, false, true).1
}

fn scan_parts(source: &str, want_links: bool, want_headings: bool) -> (Vec<Occurrence>, Vec<String>) {
  let body = Body::new(source);
  // The parser's events stream through `spans` and are never collected: for a
  // long note they take many times its size, and the folder index scans every
  // note in the folder. Only the events of headings are kept when headings are
  // requested, to be read once the link spans are known.
  let mut heading_events: Vec<(Event, Range<usize>)> = Vec::new();
  let mut in_heading = false;
  let mut events =
    Parser::new_ext(&body.text, crate::parse::options()).into_offset_iter().inspect(|(event, range)| {
      if !want_headings {
        return;
      }
      if let Event::Start(Tag::Heading { .. }) = event {
        in_heading = true;
      }
      if in_heading {
        heading_events.push((event.clone(), range.clone()));
      }
      if let Event::End(TagEnd::Heading(_)) = event {
        in_heading = false;
      }
    });
  let spans = spans(&body.text, events.by_ref());
  // `spans` stops early in a text without `[[`; headings are still wanted when asked.
  if want_headings {
    events.for_each(drop);
  }
  let mut headings = Vec::new();
  if want_headings {
    let mut heading: Option<String> = None;
    for (event, range) in &heading_events {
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
        Event::Text(text) => {
          if let Some(current) = heading.as_mut() {
            // A link in a heading reads as its display text, as in the outline.
            push_heading_text(current, text, range.clone(), &body.text, &spans);
          }
        }
        Event::Code(text) | Event::InlineMath(text) => {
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
  }
  let occurrences = if want_links {
    spans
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
      .collect()
  } else {
    Vec::new()
  };
  (occurrences, headings)
}

pub(crate) enum TextPiece<'a> {
  Text(&'a str),
  Link { start: usize, inner: &'a str, target: WikiTarget },
}

/// Splits one text event around any wiki link spans it touches, yielding plain
/// pieces and each link span that starts inside `range`.
pub(crate) fn split_text<'a>(
  text: &'a str,
  range: Range<usize>,
  body: &'a str,
  spans: &[Range<usize>],
  mut emit: impl FnMut(TextPiece<'a>) -> Option<()>,
) -> Option<()> {
  let mut index = spans.partition_point(|span| span.end <= range.start);
  if spans.get(index).is_none_or(|span| span.start >= range.end) {
    return emit(TextPiece::Text(text));
  }
  let literal = body.get(range.clone()) == Some(text);
  let mut at = range.start;
  while let Some(span) = spans.get(index) {
    if span.start >= range.end {
      break;
    }
    if span.start > at && literal {
      emit(TextPiece::Text(&body[at..span.start]))?;
    }
    if span.start >= range.start {
      let inner = &body[span.start + 2..span.end - 2];
      if let Some(target) = parse_inner(inner) {
        emit(TextPiece::Link { start: span.start, inner, target })?;
      }
    }
    at = span.end.min(range.end).max(at);
    index += 1;
  }
  if at < range.end && literal {
    emit(TextPiece::Text(&body[at..range.end]))?;
  }
  Some(())
}

/// Heading text from one text event: wiki link spans become their display text,
/// the rest stays as the parser read it.
fn push_heading_text(out: &mut String, text: &str, range: Range<usize>, body: &str, spans: &[Range<usize>]) {
  split_text(text, range, body, spans, |piece| {
    match piece {
      TextPiece::Text(value) => out.push_str(value),
      TextPiece::Link { inner, target, .. } => out.push_str(&target.display(inner)),
    }
    Some(())
  });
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
  let report = rewrite_scanned(source, &occurrences, edits);
  (report.content, report.changed)
}

/// What [`rewrite_scanned`] did.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rewrite {
  pub content: String,
  /// Links whose text changed.
  pub changed: usize,
  /// Edits whose id is not one of the occurrences.
  pub missing: usize,
  /// Edits that asked for a change but were not applied: the note name cannot
  /// be held by a link, or the new link would not read back as that note.
  pub rejected: usize,
}

/// `[[inner]]` on its own reads back as one link to `note`.
fn round_trips(inner: &str, note: &str) -> bool {
  let link = format!("[[{inner}]]");
  let (found, _) = scan(&link);
  matches!(found.as_slice(), [only] if only.range == (0..link.len()) && only.inner == inner && only.target.note == note)
}

/// [`rewrite`] over occurrences already scanned from `source` (by [`scan`]), so
/// a caller that matched the edits against them does not scan again. Each new
/// link is checked to read back as the intended note, alone and in the new text;
/// an edit that fails is dropped rather than written as broken syntax.
pub fn rewrite_scanned(source: &str, occurrences: &[Occurrence], edits: &[(usize, String)]) -> Rewrite {
  let by_id: HashMap<usize, usize> = occurrences.iter().enumerate().map(|(index, o)| (o.id, index)).collect();
  let mut missing = 0;
  let mut rejected = 0;
  // (occurrence index, new inner text), in source order.
  let mut planned: Vec<(usize, String)> = Vec::new();
  for (id, note) in edits {
    let Some(&index) = by_id.get(id) else {
      missing += 1;
      continue;
    };
    let occurrence = &occurrences[index];
    let note = note.trim();
    let inner = retarget_inner(&occurrence.inner, note);
    if inner == occurrence.inner {
      continue;
    }
    if !is_valid_note_name(note) || !round_trips(&inner, note) {
      rejected += 1;
      continue;
    }
    planned.push((index, inner));
  }
  planned.sort_by_key(|(index, _)| *index);
  planned.dedup_by_key(|(index, _)| *index);

  loop {
    let mut out = String::with_capacity(source.len());
    let mut copied = 0;
    // Where each link should be in `out`, with its inner text.
    let mut expected: Vec<(usize, &str)> = Vec::with_capacity(occurrences.len());
    let mut next = planned.iter().peekable();
    for (index, occurrence) in occurrences.iter().enumerate() {
      out.push_str(&source[copied..occurrence.range.start]);
      let start = out.len();
      match next.peek() {
        Some((at, inner)) if *at == index => {
          out.push_str("[[");
          out.push_str(inner);
          out.push_str("]]");
          expected.push((start, inner.as_str()));
          next.next();
        }
        _ => {
          out.push_str(&source[occurrence.range.clone()]);
          expected.push((start, occurrence.inner.as_str()));
        }
      }
      copied = occurrence.range.end;
    }
    out.push_str(&source[copied..]);
    if planned.is_empty() {
      return Rewrite { content: out, changed: 0, missing, rejected };
    }
    let (found, _) = scan(&out);
    let matches = found.len() == expected.len()
      && found.iter().zip(&expected).all(|(o, (start, inner))| o.range.start == *start && o.inner == *inner);
    if matches {
      let changed = planned.len();
      return Rewrite { content: out, changed, missing, rejected };
    }
    // Drop the edits whose new link did not read back; if none can be named,
    // a change broke a neighbour, so apply nothing.
    let readable: std::collections::HashSet<(usize, &str)> =
      found.iter().map(|o| (o.range.start, o.inner.as_str())).collect();
    let failed: Vec<usize> = planned
      .iter()
      .filter(|(index, _)| !readable.contains(&expected[*index]))
      .map(|(index, _)| *index)
      .collect();
    drop(expected);
    let before = planned.len();
    if failed.is_empty() {
      planned.clear();
    } else {
      planned.retain(|(index, _)| !failed.contains(index));
    }
    rejected += before - planned.len();
  }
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

  #[test]
  fn inline_html_content_is_neither_scanned_nor_rewritten() {
    let source = "a <code>[[c]]</code> b <a href=\"u\">[[l]]</a> c <span class=\"x\">[[s]]</span> [[ok]]\n\nline<br>[[after_br]] <img src=\"i.png\"> [[after_img]]\n\n<b>x</b> [[after_close]]\n";
    assert_eq!(notes(source), ["ok", "after_br", "after_img", "after_close"]);
    let (found, _) = scan("<code>[[c]]</code> [[c]]\n");
    assert_eq!(found.len(), 1);
    let html = "x <code>[[c]]</code> <span>[[c]]</span>\n";
    assert_eq!(rewrite(html, &[(2, "n".into()), (9, "n".into())]), (html.to_string(), 0));
  }

  #[test]
  fn inline_html_elements_are_matched_by_name_within_their_block() {
    // A void element's closing tag closes nothing.
    assert!(notes("<span><br></br>[[a]]</span>\n").is_empty());
    assert!(notes("<span><img src=\"i\"></img>[[a]]</span>\n").is_empty());
    // A closing tag only closes an open element of its own name.
    assert!(notes("<code>a</span>[[b]]</code>\n").is_empty());
    assert_eq!(notes("<code>a</span>[[b]]</code> [[after]]\n"), ["after"]);
    // Closing an outer element closes what was left open inside it.
    assert_eq!(notes("<b><i>x</b> [[after]]\n"), ["after"]);
    assert_eq!(notes("<B>x</b> [[after]]\n"), ["after"]);
    // A tight list item has no paragraph: an element left open there does not
    // reach the nested list, a following item, or the next block.
    assert_eq!(notes("- <span>open\n  - [[child]]\n"), ["child"]);
    assert_eq!(notes("- <span>open\n- [[next]]\n"), ["next"]);
    assert_eq!(notes("- <span>open\n\n> [[quoted]]\n"), ["quoted"]);
    assert_eq!(notes("| <span>a | [[cell]] |\n| - | - |\n"), ["cell"]);
    // Inside the same item it still hides the link.
    assert!(notes("- <span>open [[hidden]]\n  - x\n").is_empty());
  }

  #[test]
  fn backslash_escapes_are_counted() {
    // `\\` is an escaped backslash, so the link after it is real.
    assert_eq!(notes("\\\\[[note]]"), ["note"]);
    assert!(notes("\\[[note]]").is_empty());
    assert_eq!(notes("\\\\\\[[x]] [[y]]"), ["y"]);
    // `[[note\]]`: the closing bracket is escaped.
    assert!(notes("[[note\\]]").is_empty());
    assert!(notes("[[note\\\\]]").is_empty(), "a note may not end with a backslash escape");
    assert_eq!(notes("[[a\\b]]"), ["a\\b"]);
    // Only `\|` may differ from the source inside a link.
    assert!(notes("[[a\\*b]]").is_empty());
    assert!(notes("[[a&amp;b]]").is_empty());
    assert_eq!(notes("[[a\\|b]]"), ["a\\|b"]);
  }

  #[test]
  fn headings_expand_their_links_to_display_text() {
    let (_, headings) = scan("# See [[note|alias]] and [[other]]\n\n## [[n#h]] end\n\n## `[[code]]`\n");
    assert_eq!(headings, ["See alias and other", "n#h end", "[[code]]"]);
  }

  #[test]
  fn an_empty_heading_part_is_not_shown() {
    let t = parse_inner("note#").unwrap();
    assert_eq!(t.heading, None);
    assert_eq!(t.display("note#"), "note");
    assert_eq!(t.label("note# "), "note");
    assert_eq!(parse_inner("note#h").unwrap().display("note#h"), "note#h");
    assert_eq!(parse_inner("#h").unwrap().display("#h"), "#h");
  }

  #[test]
  fn note_names_that_break_link_syntax_are_refused() {
    for bad in ["", " ", "a]", "a[", "a|b", "a#b", "a\nb", "a\tb", "a\u{7}b", "a\\", "a\\ "] {
      assert!(!is_valid_note_name(bad), "{bad:?}");
    }
    for good in ["a", "a b", "a`b", "a$b", "a~b", "a*b", "目录/笔记", "a\\b"] {
      assert!(is_valid_note_name(good), "{good:?}");
    }
  }

  #[test]
  fn rewrite_round_trip_guards_special_characters() {
    let source = "x [[old|A]] y\n";
    let (found, _) = scan(source);
    let edit = |note: &str| vec![(found[0].id, note.to_string())];
    // Plain special characters survive and read back as the same note.
    for note in ["a`b", "a~b", "a*b", "a$b", "a\\b"] {
      let (out, changed) = rewrite(source, &edit(note));
      assert_eq!(changed, 1, "{note}: {out}");
      let back: Vec<String> = scan(&out).0.into_iter().map(|o| o.target.note).collect();
      assert_eq!(back, [note], "{note}");
    }
    // Names that would turn into math, strikethrough or an escape are refused.
    for note in ["$x$", "~~x~~", "a\\", "`x`", "c`d`e", "a\\]"] {
      let report = rewrite_scanned(source, &found, &edit(note));
      assert_eq!((report.content.as_str(), report.changed, report.rejected), (source, 0, 1), "{note}");
    }
    // Two new backticks would pair into a code span across both links.
    let source = "x [[old]] y [[old|A]] [[keep]]\n";
    let (found, _) = scan(source);
    let edits: Vec<(usize, String)> = found[..2].iter().map(|o| (o.id, "a`b".to_string())).collect();
    let report = rewrite_scanned(source, &found, &edits);
    assert_eq!((report.content.as_str(), report.changed, report.rejected), (source, 0, 2));
    // An unmatched backtick earlier in the paragraph would pair with a new one.
    let source = "a ` b [[old]]\n";
    let (found, _) = scan(source);
    let report = rewrite_scanned(source, &found, &[(found[0].id, "x`y".into())]);
    assert_eq!((report.content.as_str(), report.changed, report.rejected), (source, 0, 1));
    // Ids that are no longer links are counted.
    let report = rewrite_scanned(source, &found, &[(999, "x".into())]);
    assert_eq!((report.changed, report.missing), (0, 1));
  }
}
