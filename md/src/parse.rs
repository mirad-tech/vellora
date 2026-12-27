//! Parser: Markdown bytes -> neutral document model.
//!
//! Mirrors the baseline import rules (`src/editor/markdownDocument.ts`):
//! leading frontmatter is retained verbatim, every top-level block that cannot
//! be represented becomes `RawSource` covering its own line range, and source
//! lines between blocks that produced no node are retained too.

use std::collections::HashMap;

use pulldown_cmark::{CodeBlockKind, CowStr, Event, Options, Parser, Tag, TagEnd};

use crate::model::{
  push_text, Alignment, Block, Document, ImageAltSource, Inline, Link, List, Marks, Reference, ReferenceKind,
  Segment, Table,
};

/// Deepest container nesting (block quotes and lists) a structured block may
/// have. Every consumer of `Block` (clone, drop, hashing, export, the bridge's
/// JSON) recurses once per level, so an unbounded tree overflows small worker
/// thread stacks and aborts the process. A top-level block nested deeper than
/// this is retained as `RawSource`: its bytes stay exactly as authored.
pub const MAX_NESTING_DEPTH: usize = 64;

const BOM: char = '\u{feff}';

/// The text pulldown-cmark reads for `source`: line endings normalized, a
/// leading byte order mark dropped and front matter blanked line for line, so
/// every offset maps to the same line of the original (see `parse`).
pub(crate) fn body_text(source: &str) -> String {
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  let content = normalized.strip_prefix(BOM).unwrap_or(&normalized);
  let lines: Vec<&str> = content.split('\n').collect();
  masked_body(content, &lines, frontmatter_end_line(&lines))
}

fn masked_body(content: &str, lines: &[&str], frontmatter_end: usize) -> String {
  if frontmatter_end == 0 {
    return content.to_string();
  }
  // Mask the header so token maps keep their original line offsets. Its source
  // must not become a horizontal rule or a setext heading when the body is edited.
  let mut masked = String::with_capacity(content.len());
  for (index, line) in lines.iter().enumerate() {
    if index < frontmatter_end {
      masked.push('\n');
    } else {
      masked.push_str(line);
      if index + 1 < lines.len() {
        masked.push('\n');
      }
    }
  }
  masked
}

/// Lines inside a `$$ ... $$` block that start like a block (`+ b`, `- b`,
/// `# x`, `> q`, `1. x`) ended the paragraph before pulldown-cmark's math,
/// which is inline, saw the closing `$$`: the formula showed as text and a
/// list, and an edit nearby escaped its dollars. Those marker bytes are
/// swapped for a letter of the same length, so every offset stays put, and
/// [`math_events`] reads the formula back from the real source.
///
/// A swap is only kept when the byte ends up inside a formula. Anything else
/// (an HTML block, a `$$` that was not an opener) gets its real byte back, so
/// this can never turn a heading or a list into text.
pub(crate) fn mask_display_math(body: &str) -> String {
  let marks = math_marks(body);
  let mut out = body.as_bytes().to_vec();
  for &(at, _) in &marks {
    out[at] = b'x';
  }
  let mut left: Vec<(usize, u8)> = marks;
  // Each pass parses the whole document, so give up on the swaps altogether
  // rather than chase a pathological input one stray byte at a time.
  for pass in 0.. {
    if left.is_empty() {
      break;
    }
    if pass == 4 {
      return body.to_string();
    }
    let Ok(masked) = std::str::from_utf8(&out) else { return body.to_string() };
    let formulas: Vec<std::ops::Range<usize>> = Parser::new_ext(masked, options())
      .into_offset_iter()
      .filter(|(event, _)| matches!(event, Event::InlineMath(_) | Event::DisplayMath(_)))
      .map(|(_, range)| range)
      .collect();
    let (kept, stray): (Vec<_>, Vec<_>) =
      left.iter().copied().partition(|(at, _)| formulas.iter().any(|range| range.contains(at)));
    if stray.is_empty() {
      break;
    }
    for (at, byte) in stray {
      out[at] = byte;
    }
    left = kept;
  }
  String::from_utf8(out).unwrap_or_else(|_| body.to_string())
}

/// Unescaped `$$` pairs on a line, outside code spans and HTML comments.
/// `in_math` is whether a `$$` block is open entering the line; `in_comment`
/// tracks whether an HTML comment spans across lines.
fn dollar_fences(line: &str, mut in_math: bool, in_comment: &mut bool) -> usize {
  let bytes = line.as_bytes();
  let (mut at, mut count) = (0, 0);
  while at < bytes.len() {
    if *in_comment {
      if bytes.get(at..at + 3) == Some(b"-->") {
        *in_comment = false;
        at += 3;
      } else {
        at += 1;
      }
      continue;
    }
    match bytes[at] {
      b'\\' => at += 2,
      b'<' if !in_math && bytes.get(at..at + 4) == Some(b"<!--") => {
        at += 4;
        if bytes.get(at) == Some(&b'>') {
          at += 1;
        } else if bytes.get(at..at + 2) == Some(b"->") {
          at += 2;
        } else {
          *in_comment = true;
        }
      }
      b'`' if !in_math => {
        let run = bytes[at..].iter().take_while(|b| **b == b'`').count();
        let mut end = at + run;
        let mut closed = None;
        while end < bytes.len() {
          let other = bytes[end..].iter().take_while(|b| **b == b'`').count();
          if other == run {
            closed = Some(end + run);
            break;
          }
          end += other.max(1);
        }
        at = closed.unwrap_or(at + run);
      }
      b'$' if bytes.get(at + 1) == Some(&b'$') => {
        count += 1;
        in_math = !in_math;
        at += 2;
      }
      _ => at += 1,
    }
  }
  count
}

/// Strips up to `limit` block quote markers; returns how many and the rest.
fn quote_prefix(line: &str, limit: usize) -> (usize, &str) {
  let (mut depth, mut rest) = (0, line);
  while depth < limit {
    let spaces = rest.len() - rest.trim_start_matches(' ').len();
    let Some(after) = (if spaces < 4 { rest[spaces..].strip_prefix('>') } else { None }) else { break };
    rest = after.strip_prefix(' ').unwrap_or(after);
    depth += 1;
  }
  (depth, rest)
}

/// Offsets (and original bytes) of block markers inside multiline display formulas.
fn math_marks(body: &str) -> Vec<(usize, u8)> {
  enum State {
    Outside,
    Block { depth: usize, marks: Vec<(usize, u8)> },
    Comment { depth: usize, block: bool },
  }
  let mut found = Vec::new();
  let mut code_blocks = None;
  let mut fence: Option<(u8, usize)> = None;
  let mut state = State::Outside;
  let mut offset = 0;
  let is_code_line =
    |code_blocks: &mut Option<std::iter::Peekable<std::vec::IntoIter<std::ops::Range<usize>>>>,
     start: usize,
     offset: usize| {
      let blocks = code_blocks.get_or_insert_with(|| {
        Parser::new_ext(body, options())
          .into_offset_iter()
          .filter_map(|(event, range)| matches!(event, Event::Start(Tag::CodeBlock(_))).then_some(range))
          .collect::<Vec<_>>()
          .into_iter()
          .peekable()
      });
      while blocks.peek().is_some_and(|range| range.end <= start) {
        blocks.next();
      }
      blocks.peek().is_some_and(|range| range.start < offset)
    };
  for line in body.split_inclusive('\n') {
    let start = offset;
    offset += line.len();
    let full = line.trim_end_matches('\n').trim_end_matches('\r');
    let limit = match &state {
      State::Outside => usize::MAX,
      State::Block { depth, .. } | State::Comment { depth, .. } => *depth,
    };
    let (mut depth, mut text) = quote_prefix(full, limit);
    if !matches!(state, State::Outside) && depth < limit {
      // The quote that held the formula or HTML comment ended.
      state = State::Outside;
      (depth, text) = quote_prefix(full, usize::MAX);
    }
    let rest = text.trim_start_matches(' ');
    let indent = text.len() - rest.len();
    if let Some((mark, len)) = fence {
      let run = rest.bytes().take_while(|b| *b == mark).count();
      if run >= len && rest[run..].trim().is_empty() {
        fence = None;
      }
      continue;
    }
    if rest.trim().is_empty() {
      if !matches!(state, State::Comment { block: true, .. }) {
        state = State::Outside;
      }
      continue;
    }
    match &mut state {
      State::Comment { block: true, .. } => {
        if rest.contains("-->") {
          state = State::Outside;
        }
      }
      State::Comment { block: false, .. } => {
        let mut in_comment = true;
        let fences = dollar_fences(rest, false, &mut in_comment);
        if !in_comment {
          let is_code =
            (indent >= 4 || rest.starts_with('\t')) && is_code_line(&mut code_blocks, start, offset);
          state = if fences % 2 == 1 && !is_code {
            State::Block { depth, marks: Vec::new() }
          } else {
            State::Outside
          };
        }
      }
      State::Block { marks, .. } => {
        let mut in_comment = false;
        let fences = dollar_fences(rest, true, &mut in_comment);
        let at = start + (full.len() - text.len()) + indent;
        let first = rest.as_bytes()[0];
        if matches!(first, b'+' | b'-' | b'*' | b'>' | b'#' | b'=') {
          marks.push((at, first));
        } else if first.is_ascii_digit() {
          let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
          if let Some(&delimiter @ (b'.' | b')')) = rest.as_bytes().get(digits) {
            marks.push((at + digits, delimiter));
          }
        }
        if fences > 0 {
          // Punctuation, prose, or another opener may follow the closing `$$`.
          found.append(marks);
          if in_comment {
            state = State::Comment { depth, block: false };
          } else if fences % 2 == 1 {
            state = State::Outside;
          }
        }
      }
      State::Outside => {
        if let Some(mark @ (b'`' | b'~')) = rest.bytes().next() {
          let run = rest.bytes().take_while(|b| *b == mark).count();
          if indent < 4 && run >= 3 {
            fence = Some((mark, run));
            continue;
          }
        }
        if rest.starts_with("<!--") {
          if (indent >= 4 || rest.starts_with('\t')) && is_code_line(&mut code_blocks, start, offset) {
            continue;
          }
          if !rest.contains("-->") {
            state = State::Comment { depth, block: true };
          }
          continue;
        }
        let mut in_comment = false;
        let fences = dollar_fences(rest, false, &mut in_comment);
        if fences % 2 == 1 || in_comment {
          // Four spaces can be list indentation or code. Consult the parser
          // only for ambiguous openers, advancing once in source order.
          if (indent >= 4 || rest.starts_with('\t')) && is_code_line(&mut code_blocks, start, offset) {
            continue;
          }
          state = if in_comment {
            State::Comment { depth, block: false }
          } else {
            State::Block { depth, marks: Vec::new() }
          };
        }
      }
    }
  }
  found
}

/// A formula's source or TeX without the block quote markers and list item
/// indentation its continuation lines carry in the file. The serializer adds
/// them again, so keeping them would double them on every save.
fn without_containers(text: &str, quotes: usize, in_list: bool) -> String {
  if (quotes == 0 && !in_list) || !text.contains('\n') {
    return text.to_string();
  }
  let mut lines = text.split('\n');
  let first = lines.next().unwrap_or("");
  let rest: Vec<&str> = lines
    .map(|line| {
      let mut line = line;
      for _ in 0..quotes {
        let Some(after) = line.trim_start_matches([' ', '\t']).strip_prefix('>') else { break };
        line = after.strip_prefix(' ').unwrap_or(after);
      }
      line
    })
    .collect();
  let indent_of = |line: &str| line.len() - line.trim_start_matches(' ').len();
  let dedent = if in_list {
    rest
      .iter()
      .filter(|line| !line.trim().is_empty())
      .map(|line| indent_of(line))
      .filter(|n| *n > 0)
      .min()
      .unwrap_or(0)
  } else {
    0
  };
  let mut out = first.to_string();
  for line in rest {
    out.push('\n');
    out.push_str(&line[indent_of(line).min(dedent)..]);
  }
  out
}

/// How many block quotes and list items are open, kept up to date per event.
#[derive(Default)]
struct Containers {
  quotes: usize,
  items: usize,
}

impl Containers {
  fn see(&mut self, event: &Event) {
    match event {
      Event::Start(Tag::BlockQuote(_)) => self.quotes += 1,
      Event::End(TagEnd::BlockQuote(_)) => self.quotes = self.quotes.saturating_sub(1),
      Event::Start(Tag::Item) => self.items += 1,
      Event::End(TagEnd::Item) => self.items = self.items.saturating_sub(1),
      _ => {}
    }
  }

  fn strip(&self, text: &str) -> String {
    without_containers(text, self.quotes, self.items > 0)
  }
}

/// pulldown-cmark's events for `masked` (see [`mask_display_math`]), with the
/// TeX of every formula that covers a masked byte read back from `body`.
pub(crate) fn math_events<'a>(
  body: &'a str,
  masked: &'a str,
  opts: Options,
) -> Vec<(Event<'a>, std::ops::Range<usize>)> {
  let parser = Parser::new_ext(masked, opts).into_offset_iter();
  if masked == body {
    return parser.collect();
  }
  let mut containers = Containers::default();
  parser
    .map(|(event, range)| {
      containers.see(&event);
      let real = body.get(range.clone()).unwrap_or("");
      if masked.get(range.clone()) == Some(real) {
        return (event, range);
      }
      let inner = |fence: &str| {
        containers.strip(real.strip_prefix(fence).and_then(|s| s.strip_suffix(fence)).unwrap_or(real))
      };
      let event = match event {
        Event::DisplayMath(_) => Event::DisplayMath(CowStr::from(inner("$$"))),
        Event::InlineMath(_) => Event::InlineMath(CowStr::from(inner("$"))),
        other => other,
      };
      (event, range)
    })
    .collect()
}

pub(crate) fn options() -> Options {
  Options::ENABLE_TABLES | Options::ENABLE_STRIKETHROUGH | Options::ENABLE_TASKLISTS | Options::ENABLE_MATH
}

pub fn parse(source: &str) -> Document {
  parse_with(source, false)
}

/// The document as Export as PDF lays it out: [`parse`] plus footnotes
/// (`[^label]` and `[^label]: ...`), numbered as the HTML export numbers them.
/// The editor never uses this: its model keeps footnote definitions as source.
pub fn parse_for_export(source: &str) -> Document {
  parse_with(source, true)
}

fn parse_with(source: &str, footnotes: bool) -> Document {
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  // A UTF-8 byte order mark is an encoding signature, not content. It stays in
  // the first segment's source (so the file round-trips byte for byte) but must
  // not reach pulldown-cmark, where it would hide a leading heading, list,
  // table or code fence. Dropping it keeps every line index unchanged.
  let content = normalized.strip_prefix(BOM).unwrap_or(&normalized);
  let lines: Vec<&str> = content.split('\n').collect();

  let frontmatter_end = frontmatter_end_line(&lines);
  let body = masked_body(content, &lines, frontmatter_end);

  let mut opts = options();
  if footnotes {
    opts.insert(Options::ENABLE_FOOTNOTES);
  }

  let masked = mask_display_math(&body);
  let events: Vec<(Event, std::ops::Range<usize>)> = math_events(&body, &masked, opts);
  // `[[...]]` spans that are wiki links (ordinary text, not code or a link).
  let wiki_spans = crate::wikilink::spans(&body, &events);
  let footnote_numbers = if footnotes { footnote_numbers(&events) } else { HashMap::new() };

  let ranges = top_level_ranges(&events);
  let body_offsets = line_offsets(&body);
  let mut entries: Vec<(usize, Block)> = Vec::new();

  if frontmatter_end > 0 {
    entries.push((0, Block::RawSource(lines[0..frontmatter_end].join("\n"))));
  }

  let mut cursor_line = frontmatter_end;
  for (start_idx, end_idx) in ranges {
    let byte_range = events[start_idx].1.start..events[end_idx].1.end;
    let (start_line, end_line) = byte_lines(&body, byte_range, &body_offsets);
    if start_line < cursor_line {
      continue;
    }
    if !lines[cursor_line..start_line].join("\n").trim().is_empty() {
      entries.push((cursor_line, Block::RawSource(lines[cursor_line..start_line].join("\n"))));
    }
    let block = convert_block(&events[start_idx..=end_idx], &body, &wiki_spans, &footnote_numbers)
      .unwrap_or_else(|| Block::RawSource(lines[start_line..end_line].join("\n")));
    entries.push((start_line, block));
    cursor_line = end_line;
  }

  if cursor_line < lines.len() && !lines[cursor_line..].join("\n").trim().is_empty() {
    entries.push((cursor_line, Block::RawSource(lines[cursor_line..].join("\n"))));
  }

  // Source lines that produced no node (reference definitions, trailing text)
  // and any leading blank lines stay addressable as verbatim segments.
  if entries.is_empty() {
    entries.push((0, Block::RawSource(content.to_string())));
  }

  let mut segments = Vec::with_capacity(entries.len());
  let offsets = line_offsets(source);
  let ends: Vec<usize> = entries.iter().skip(1).map(|(next, _)| *next).chain([lines.len()]).collect();
  for (index, ((start_line, block), end_line)) in entries.into_iter().zip(ends).enumerate() {
    let from = if index == 0 { 0 } else { offsets[start_line.min(lines.len())] };
    let to = offsets[end_line.min(lines.len())];
    let source = source[from..to].to_string();
    let block = if matches!(block, Block::RawSource(_)) && source.trim_start_matches(BOM).trim().is_empty() {
      // Whitespace-only gaps are not content; keep them in source only.
      Block::Paragraph(Vec::new())
    } else {
      block
    };
    segments.push(Segment::new(block, source));
  }

  // A single synthetic empty paragraph must not claim source bytes.
  if segments.len() == 1 && segments[0].source.is_empty() {
    segments[0] = Segment::synthetic(Block::Paragraph(Vec::new()));
  }
  Document { segments }
}

/// Whether the leading `---` block `frontmatter_end_line` finds is YAML front
/// matter and not Markdown that merely starts and ends with a thematic break
/// (`---\n\n# Title\n\nBody\n\n---`). The opening `---` must be followed
/// directly by content, every line up to the closing `---`/`...` must look like
/// YAML (a `key:`/`key: value` entry, an indented continuation or `- item`
/// after a key, a blank line or a `#` comment) and at least one line must be a
/// key. Lines opening with an unquoted Markdown marker (`>`, `*`, `[`, `` ` ``
/// and the other YAML indicators) are not keys.
pub fn is_yaml_frontmatter(lines: &[&str]) -> bool {
  let end = frontmatter_end_line(lines);
  if end < 3 || lines[1].trim().is_empty() {
    return false;
  }
  let mut keys = 0usize;
  for line in &lines[1..end - 1] {
    let line = line.trim_end();
    let content = line.trim_start();
    if content.is_empty() || content.starts_with('#') {
      continue;
    }
    if content.len() != line.len()
      || content == "-"
      || content.starts_with("- ")
      || content.starts_with("-\t")
    {
      // Indented continuations and list items belong to a key above them.
      if keys == 0 {
        return false;
      }
      continue;
    }
    if !is_yaml_key_line(line) {
      return false;
    }
    keys += 1;
  }
  keys > 0
}

/// A `key:` or `key: value` mapping entry with a plain or quoted key.
fn is_yaml_key_line(line: &str) -> bool {
  let Some(first) = line.chars().next() else {
    return false;
  };
  let after_key = if first == '"' || first == '\'' {
    let mut chars = line.char_indices().skip(1).peekable();
    let mut close = None;
    while let Some((index, c)) = chars.next() {
      if first == '"' && c == '\\' {
        chars.next();
      } else if c == first {
        if first == '\'' && chars.peek().is_some_and(|(_, next)| *next == '\'') {
          chars.next();
        } else {
          close = Some(index + c.len_utf8());
          break;
        }
      }
    }
    match close {
      Some(close) => &line[close..],
      None => return false,
    }
  } else {
    if first.is_whitespace() || "#-[]{}?:,&*!|>%@`".contains(first) {
      return false;
    }
    let bytes = line.as_bytes();
    let Some(colon) = (0..bytes.len())
      .find(|&i| bytes[i] == b':' && matches!(bytes.get(i + 1), None | Some(b' ') | Some(b'\t')))
    else {
      return false;
    };
    let key = &line[..colon];
    if key.contains(" #") || key.contains("\t#") {
      return false;
    }
    &line[colon..]
  };
  let mut rest = after_key.chars();
  rest.next() == Some(':') && matches!(rest.next(), None | Some(' ') | Some('\t'))
}

/// Index of the first body line after a leading frontmatter block (0 when none).
pub fn frontmatter_end_line(lines: &[&str]) -> usize {
  let Some(first) = lines.first() else {
    return 0;
  };
  let trimmed = first.trim_start_matches(BOM);
  if trimmed.trim_end() != "---" {
    return 0;
  }
  for (index, line) in lines.iter().enumerate().skip(1) {
    let value = line.trim_end();
    if value == "---" || value == "..." {
      return index + 1;
    }
  }
  0
}

/// Index of the first body line after a leading YAML header that an export
/// leaves out (0 when none): HTML, PDF and the editor's front-matter table all
/// share [`is_yaml_frontmatter`].
pub fn yaml_header_end_line(lines: &[&str]) -> usize {
  if is_yaml_frontmatter(lines) {
    frontmatter_end_line(lines)
  } else {
    0
  }
}

fn byte_lines(body: &str, range: std::ops::Range<usize>, offsets: &[usize]) -> (usize, usize) {
  // Exclude the extra sentinel (a trailing newline already contributes an EOF
  // line start). This is equivalent to counting prefix newlines, without an
  // O(document_size * block_count) scan on large documents.
  let starts = &offsets[..offsets.len().saturating_sub(1)];
  let start_byte = range.start.min(body.len());
  let end_byte = range.end.min(body.len());
  let start = starts.partition_point(|offset| *offset <= start_byte).saturating_sub(1);
  let mut end = starts.partition_point(|offset| *offset <= end_byte).saturating_sub(1);
  if end_byte == 0 || body.as_bytes()[end_byte - 1] != b'\n' {
    end += 1;
  }
  (start, end.max(start + 1))
}

/// Footnote numbers by label, as pulldown-cmark's HTML writer gives them to the
/// HTML export: in order of first use, by a reference or a definition. Text in
/// an image's alt is not rendered there, so a reference in it takes no number.
fn footnote_numbers(events: &[(Event, std::ops::Range<usize>)]) -> HashMap<String, usize> {
  let mut numbers = HashMap::new();
  let mut images = 0usize;
  for (event, _) in events {
    let label = match event {
      Event::Start(Tag::Image { .. }) => {
        images += 1;
        continue;
      }
      Event::End(TagEnd::Image) => {
        images = images.saturating_sub(1);
        continue;
      }
      Event::FootnoteReference(label) | Event::Start(Tag::FootnoteDefinition(label)) if images == 0 => label,
      _ => continue,
    };
    let next = numbers.len() + 1;
    numbers.entry(label.to_string()).or_insert(next);
  }
  numbers
}

/// Depth-0 (start_event_index, end_event_index) pairs.
fn top_level_ranges(events: &[(Event, std::ops::Range<usize>)]) -> Vec<(usize, usize)> {
  let mut ranges = Vec::new();
  let mut depth: i32 = 0;
  let mut start_idx: Option<usize> = None;
  for (index, (event, _)) in events.iter().enumerate() {
    match event {
      Event::Start(_) => {
        if depth == 0 {
          start_idx = Some(index);
        }
        depth += 1;
      }
      Event::End(_) => {
        depth -= 1;
        if depth == 0 {
          if let Some(start) = start_idx.take() {
            ranges.push((start, index));
          }
        }
      }
      Event::Rule | Event::Html(_) if depth == 0 => {
        ranges.push((index, index));
      }
      _ => {}
    }
  }
  ranges
}

#[derive(Clone, Copy)]
enum MarkKind {
  Bold,
  Italic,
  Strike,
}

enum Frame {
  Root(Vec<Block>),
  BlockQuote(Vec<Block>),
  List(List),
  Item(Vec<Block>, Option<bool>),
  Paragraph {
    inlines: Vec<Inline>,
    implicit: bool,
  },
  Heading {
    level: u8,
    content: Vec<Inline>,
  },
  Table {
    align: Vec<Alignment>,
    header: Vec<Vec<Inline>>,
    rows: Vec<Vec<Vec<Inline>>>,
    in_header: bool,
  },
  Cell(Vec<Inline>),
  CodeBlock {
    language: Option<String>,
    text: String,
  },
  Footnote {
    label: String,
    blocks: Vec<Block>,
  },
  Mark(MarkKind),
  LinkMark(Link),
  ImageAlt {
    src: String,
    title: Option<String>,
    text: String,
    marks: Marks,
    source: Option<String>,
    reference: Option<Reference>,
    nested_images: usize,
  },
}

struct Builder<'a> {
  stack: Vec<Frame>,
  /// See [`footnote_numbers`]; empty unless footnotes are parsed.
  footnotes: &'a HashMap<String, usize>,
  /// Open block quotes and lists; bounded by `MAX_NESTING_DEPTH`.
  depth: usize,
  /// Set when an event had no place in the model. The block then falls back to
  /// `RawSource` instead of silently dropping the content (see `convert_block`).
  lost: bool,
}

fn convert_block(
  events: &[(Event, std::ops::Range<usize>)],
  source: &str,
  wiki_spans: &[std::ops::Range<usize>],
  footnotes: &HashMap<String, usize>,
) -> Option<Block> {
  let mut builder = Builder { stack: vec![Frame::Root(Vec::new())], footnotes, depth: 0, lost: false };
  let mut containers = Containers::default();
  for (event, range) in events {
    containers.see(event);
    let authored = &source[range.clone()];
    match event {
      Event::Text(text)
        if !matches!(builder.stack.last(), Some(Frame::CodeBlock { .. } | Frame::ImageAlt { .. }))
          && touches_span(wiki_spans, range) =>
      {
        builder.push_wiki_text(text, range.clone(), source, wiki_spans)?;
        continue;
      }
      Event::InlineMath(tex) | Event::DisplayMath(tex)
        if !matches!(builder.stack.last(), Some(Frame::ImageAlt { .. })) =>
      {
        let display = matches!(event, Event::DisplayMath(_));
        builder.push_inline(|marks| Inline::Math {
          tex: tex.to_string(),
          display,
          source: containers.strip(authored),
          marks,
        })?;
        continue;
      }
      _ => builder.handle(event)?,
    }
    match event {
      Event::Start(Tag::Link { link_type, id, .. }) => {
        if let Some(Frame::LinkMark(link)) = builder.stack.last_mut() {
          link.reference = reference_metadata(*link_type, id, authored, range.start);
        }
      }
      Event::Start(Tag::Image { link_type, id, .. }) => {
        if let Some(Frame::ImageAlt { source: alt, reference, nested_images: 0, .. }) =
          builder.stack.last_mut()
        {
          *alt = bracket_text(authored).map(|(text, _)| text.to_string());
          *reference = reference_metadata(*link_type, id, authored, range.start);
        }
      }
      Event::Start(Tag::List(Some(_))) => {
        if let Some(Frame::List(list)) = builder.stack.last_mut() {
          let marker = authored.trim_start();
          list.delimiter = marker.chars().find(|c| !c.is_ascii_digit()).filter(|c| *c == ')').unwrap_or('.');
        }
      }
      _ => {}
    }
  }
  if builder.lost {
    return None;
  }
  match builder.stack.pop() {
    Some(Frame::Root(mut blocks)) if blocks.len() == 1 => blocks.pop(),
    Some(Frame::Root(blocks)) if blocks.is_empty() => Some(Block::Paragraph(Vec::new())),
    _ => None,
  }
}

impl Builder<'_> {
  /// `Some(())` on success, `None` when the construct cannot be represented.
  fn handle(&mut self, event: &Event) -> Option<()> {
    // An image's children describe alt text, not ordinary document runs. Keep
    // text beneath emphasis/link frames, code spans and nested images as text.
    if let Some(Frame::ImageAlt { text, nested_images, .. }) = self.stack.last_mut() {
      match event {
        Event::Text(value)
        | Event::Code(value)
        | Event::InlineHtml(value)
        | Event::Html(value)
        | Event::InlineMath(value)
        | Event::DisplayMath(value) => text.push_str(value),
        Event::SoftBreak | Event::HardBreak => text.push(' '),
        Event::Start(Tag::Image { .. }) => *nested_images += 1,
        Event::End(TagEnd::Image) if *nested_images > 0 => *nested_images -= 1,
        Event::End(TagEnd::Image) => return self.end(&TagEnd::Image),
        _ => {}
      }
      return Some(());
    }
    match event {
      Event::Start(tag) => self.start(tag),
      Event::End(tag) => self.end(tag),
      Event::Text(text) => {
        self.push_text(text);
        Some(())
      }
      Event::Code(text) => self.push_inline(|marks| Inline::Code { text: text.to_string(), marks }),
      Event::SoftBreak => self.push_inline(|marks| Inline::SoftBreak { marks }),
      Event::HardBreak => self.push_inline(|marks| Inline::HardBreak { marks }),
      Event::Rule => {
        match self.stack.last_mut() {
          Some(Frame::Root(blocks)) => blocks.push(Block::HorizontalRule),
          _ => return None,
        }
        Some(())
      }
      Event::InlineHtml(html) => {
        if !is_line_break_tag(html) {
          return None;
        }
        self.push_inline(|marks| Inline::HardBreak { marks })
      }
      Event::TaskListMarker(checked) => {
        let task = self.stack.iter_mut().rev().find_map(|frame| match frame {
          Frame::Item(_, task) => Some(task),
          _ => None,
        })?;
        *task = Some(*checked);
        Some(())
      }
      Event::FootnoteReference(label) => {
        let number = *self.footnotes.get(label.as_ref())?;
        let label = label.to_string();
        self.push_inline(|marks| Inline::FootnoteReference { label, number, marks })
      }
      _ => None,
    }
  }

  fn start(&mut self, tag: &Tag) -> Option<()> {
    match tag {
      Tag::Paragraph => {
        if matches!(self.stack.last(), Some(Frame::Item(_, _))) {
          if let Some(list) = self.list_mut() {
            list.loose = true;
          }
        }
        self.close_implicit_paragraph();
        self.stack.push(Frame::Paragraph { inlines: Vec::new(), implicit: false })
      }
      Tag::Heading { level, .. } => {
        // A heading may follow text in a tight list item; that text sits in an
        // implicit paragraph that must close first, or End(Heading) finds the
        // paragraph on top of the stack and the heading has nowhere to go.
        self.close_implicit_paragraph();
        self.stack.push(Frame::Heading { level: *level as u8, content: Vec::new() })
      }
      Tag::BlockQuote(_) => {
        self.enter_container()?;
        self.close_implicit_paragraph();
        self.stack.push(Frame::BlockQuote(Vec::new()))
      }
      Tag::CodeBlock(kind) => {
        self.close_implicit_paragraph();
        let language = match kind {
          CodeBlockKind::Fenced(info) => {
            let value = info.trim();
            if value.is_empty() {
              None
            } else {
              Some(value.to_string())
            }
          }
          CodeBlockKind::Indented => None,
        };
        self.stack.push(Frame::CodeBlock { language, text: String::new() });
      }
      Tag::List(start) => {
        self.enter_container()?;
        self.close_implicit_paragraph();
        self.stack.push(Frame::List(List {
          ordered: start.is_some(),
          start: start.unwrap_or(1),
          delimiter: '.',
          items: Vec::new(),
          tasks: Vec::new(),
          loose: false,
        }))
      }
      Tag::Item => {
        self.close_implicit_paragraph();
        self.stack.push(Frame::Item(Vec::new(), None))
      }
      Tag::Table(aligns) => {
        self.close_implicit_paragraph();
        self.stack.push(Frame::Table {
          align: aligns.iter().map(|a| convert_alignment(*a)).collect(),
          header: Vec::new(),
          rows: Vec::new(),
          in_header: false,
        })
      }
      Tag::TableHead => {
        if let Some(Frame::Table { in_header, .. }) = self.table_mut() {
          *in_header = true;
        }
      }
      Tag::TableRow => {
        if let Some(Frame::Table { rows, in_header, .. }) = self.table_mut() {
          if !*in_header {
            rows.push(Vec::new());
          }
        }
      }
      Tag::TableCell => self.stack.push(Frame::Cell(Vec::new())),
      Tag::FootnoteDefinition(label) => {
        self.enter_container()?;
        self.close_implicit_paragraph();
        self.stack.push(Frame::Footnote { label: label.to_string(), blocks: Vec::new() })
      }
      Tag::Emphasis => self.stack.push(Frame::Mark(MarkKind::Italic)),
      Tag::Strong => self.stack.push(Frame::Mark(MarkKind::Bold)),
      Tag::Strikethrough => self.stack.push(Frame::Mark(MarkKind::Strike)),
      Tag::Link { dest_url, title, .. } => {
        self.stack.push(Frame::LinkMark(Link {
          href: dest_url.to_string(),
          title: if title.is_empty() { None } else { Some(title.to_string()) },
          reference: None,
        }));
      }
      Tag::Image { dest_url, title, .. } => {
        let marks = self.current_marks();
        self.stack.push(Frame::ImageAlt {
          src: dest_url.to_string(),
          title: if title.is_empty() { None } else { Some(title.to_string()) },
          text: String::new(),
          marks,
          source: None,
          reference: None,
          nested_images: 0,
        });
      }
      _ => return None,
    }
    Some(())
  }

  fn end(&mut self, tag: &TagEnd) -> Option<()> {
    match tag {
      TagEnd::Paragraph => {
        if let Some(Frame::Paragraph { inlines, .. }) = self.stack.pop() {
          self.push_block(Block::Paragraph(inlines));
        }
      }
      TagEnd::Heading(_) => {
        if let Some(Frame::Heading { level, content }) = self.stack.pop() {
          self.push_block(Block::Heading { level, content });
        }
      }
      TagEnd::BlockQuote(_) => {
        self.depth = self.depth.saturating_sub(1);
        self.close_implicit_paragraph();
        if let Some(Frame::BlockQuote(blocks)) = self.stack.pop() {
          self.push_block(Block::BlockQuote(blocks));
        }
      }
      TagEnd::FootnoteDefinition => {
        self.depth = self.depth.saturating_sub(1);
        self.close_implicit_paragraph();
        if let Some(Frame::Footnote { label, blocks }) = self.stack.pop() {
          let number = *self.footnotes.get(&label)?;
          self.push_block(Block::FootnoteDefinition { label, number, blocks });
        }
      }
      TagEnd::CodeBlock => {
        if let Some(Frame::CodeBlock { language, text }) = self.stack.pop() {
          self.push_block(Block::CodeBlock { language, text });
        }
      }
      TagEnd::List(_) => {
        self.depth = self.depth.saturating_sub(1);
        self.close_implicit_paragraph();
        if let Some(Frame::List(list)) = self.stack.pop() {
          self.push_block(Block::List(list));
        }
      }
      TagEnd::Item => {
        self.close_implicit_paragraph();
        if let Some(Frame::Item(blocks, task)) = self.stack.pop() {
          let list = self.list_mut()?;
          list.items.push(blocks);
          list.tasks.push(task);
        }
      }
      TagEnd::Table => {
        self.close_implicit_paragraph();
        if let Some(Frame::Table { align, header, rows, .. }) = self.stack.pop() {
          self.push_block(Block::Table(Table {
            align,
            header,
            rows,
            spans: Vec::new(),
            cell_headers: Vec::new(),
            header_is_body: false,
          }));
        }
      }
      TagEnd::TableHead => {
        if let Some(Frame::Table { in_header, .. }) = self.table_mut() {
          *in_header = false;
        }
      }
      TagEnd::TableRow => {}
      TagEnd::TableCell => {
        if let Some(Frame::Cell(inlines)) = self.stack.pop() {
          let table = self.table_mut()?;
          let Frame::Table { header, rows, in_header, .. } = table else {
            return None;
          };
          if *in_header {
            header.push(inlines);
          } else if let Some(row) = rows.last_mut() {
            row.push(inlines);
          } else {
            header.push(inlines);
          }
        }
      }
      TagEnd::Emphasis | TagEnd::Strong | TagEnd::Strikethrough | TagEnd::Link => {
        self.stack.pop();
      }
      TagEnd::Image => {
        if let Some(Frame::ImageAlt { src, title, text, marks, source, reference, .. }) = self.stack.pop() {
          let inlines = self.current_inlines()?;
          let alt_source = source.map(|source| ImageAltSource { source, original: text.clone() });
          inlines.push(Inline::Image { src, alt: text, title, marks, alt_source, reference });
        }
      }
      _ => return None,
    }
    Some(())
  }

  /// Refuses a container beyond `MAX_NESTING_DEPTH`; the whole top-level
  /// block then falls back to `RawSource` (see `convert_block`).
  fn enter_container(&mut self) -> Option<()> {
    if self.depth >= MAX_NESTING_DEPTH {
      return None;
    }
    self.depth += 1;
    Some(())
  }

  fn list_mut(&mut self) -> Option<&mut List> {
    self.stack.iter_mut().rev().find_map(|frame| match frame {
      Frame::List(list) => Some(list),
      _ => None,
    })
  }

  fn table_mut(&mut self) -> Option<&mut Frame> {
    self.stack.iter_mut().rev().find(|frame| matches!(frame, Frame::Table { .. }))
  }

  fn push_block(&mut self, block: Block) {
    match self.stack.last_mut() {
      Some(Frame::Root(blocks))
      | Some(Frame::BlockQuote(blocks))
      | Some(Frame::Item(blocks, _))
      | Some(Frame::Footnote { blocks, .. }) => blocks.push(block),
      _ => self.lost = true,
    }
  }

  /// Nearest enclosing inline container. Mark/Link frames sit on top of it while
  /// their `Start` is active, so the search must skip them instead of giving up.
  fn current_inlines(&mut self) -> Option<&mut Vec<Inline>> {
    for frame in self.stack.iter_mut().rev() {
      match frame {
        Frame::Paragraph { inlines, .. } | Frame::Heading { content: inlines, .. } | Frame::Cell(inlines) => {
          return Some(inlines)
        }
        Frame::Mark(_) | Frame::LinkMark(_) => continue,
        _ => return None,
      }
    }
    None
  }

  /// Tight list items and lazy continuation lines emit text without a
  /// `Paragraph` token. ProseMirror (and the baseline model) always store a
  /// paragraph, so open one implicitly when text arrives in a block container.
  fn ensure_inlines(&mut self) {
    if self.current_inlines().is_some() {
      return;
    }
    // Leading strong/emphasis/link tokens may already be above a tight item.
    // Insert the implicit paragraph beneath those marks, never above them:
    // End(Strong/Link) must still pop its own frame and retain the text runs.
    let mut at = self.stack.len();
    while at > 0 && matches!(&self.stack[at - 1], Frame::Mark(_) | Frame::LinkMark(_)) {
      at -= 1;
    }
    if at > 0
      && matches!(
        &self.stack[at - 1],
        Frame::Item(_, _) | Frame::BlockQuote(_) | Frame::Root(_) | Frame::Footnote { .. }
      )
    {
      self.stack.insert(at, Frame::Paragraph { inlines: Vec::new(), implicit: true });
    }
  }

  fn close_implicit_paragraph(&mut self) {
    if matches!(self.stack.last(), Some(Frame::Paragraph { implicit: true, .. })) {
      if let Some(Frame::Paragraph { inlines, .. }) = self.stack.pop() {
        self.push_block(Block::Paragraph(inlines));
      }
    }
  }

  fn current_marks(&self) -> Marks {
    let mut marks = Marks::default();
    for frame in &self.stack {
      match frame {
        Frame::Mark(MarkKind::Bold) => marks.bold = true,
        Frame::Mark(MarkKind::Italic) => marks.italic = true,
        Frame::Mark(MarkKind::Strike) => marks.strike = true,
        Frame::LinkMark(link) => marks.link = Some(link.clone()),
        _ => {}
      }
    }
    marks
  }

  fn push_inline(&mut self, build: impl FnOnce(Marks) -> Inline) -> Option<()> {
    let marks = self.current_marks();
    self.ensure_inlines();
    self.current_inlines()?.push(build(marks));
    Some(())
  }

  fn push_text(&mut self, text: &str) {
    match self.stack.last_mut() {
      Some(Frame::CodeBlock { text: body, .. }) => body.push_str(text),
      _ => {
        self.ensure_inlines();
        let marks = self.current_marks();
        if let Some(inlines) = self.current_inlines() {
          push_text(inlines, text, &marks);
        } else {
          self.lost = true;
        }
      }
    }
  }
}

fn touches_span(spans: &[std::ops::Range<usize>], range: &std::ops::Range<usize>) -> bool {
  let index = spans.partition_point(|span| span.end <= range.start);
  spans.get(index).is_some_and(|span| span.start < range.end)
}

impl Builder<'_> {
  /// A text event that covers part of one or more wiki link spans: the text
  /// outside them stays text, and each span that starts here becomes one link
  /// run. Its reference keeps the authored inner text, so an unedited link is
  /// written back as it was (see `document_view.cpp`).
  fn push_wiki_text(
    &mut self,
    text: &str,
    range: std::ops::Range<usize>,
    source: &str,
    spans: &[std::ops::Range<usize>],
  ) -> Option<()> {
    crate::wikilink::split_text(text, range, source, spans, |piece| match piece {
      crate::wikilink::TextPiece::Text(value) => {
        self.push_text(value);
        Some(())
      }
      crate::wikilink::TextPiece::Link { start, inner, target } => {
        let label = target.label(inner);
        let display = target.display(inner);
        let link = Link {
          href: format!("{}{}", crate::wikilink::WIKILINK_SCHEME, label),
          title: None,
          reference: Some(Reference {
            kind: ReferenceKind::Wiki,
            label,
            text_source: inner.to_string(),
            source_id: start,
          }),
        };
        self.push_inline(|mut marks| {
          marks.link = Some(link);
          Inline::Text { text: display, marks }
        })
      }
    })
  }
}

fn reference_metadata(
  link_type: pulldown_cmark::LinkType,
  id: &str,
  authored: &str,
  source_id: usize,
) -> Option<Reference> {
  use pulldown_cmark::LinkType::*;
  let kind = match link_type {
    Reference | ReferenceUnknown => ReferenceKind::Full,
    Collapsed | CollapsedUnknown => ReferenceKind::Collapsed,
    Shortcut | ShortcutUnknown => ReferenceKind::Shortcut,
    _ => return None,
  };
  let (text_source, after) = bracket_text(authored)?;
  let label = if kind == ReferenceKind::Full {
    bracket_text(authored[after..].trim_start()).map(|(label, _)| label).unwrap_or(id)
  } else {
    text_source
  };
  Some(crate::model::Reference { kind, label: label.into(), text_source: text_source.into(), source_id })
}

/// Return the authored first label, respecting escaped brackets and code spans.
fn bracket_text(source: &str) -> Option<(&str, usize)> {
  let bytes = source.as_bytes();
  let open = usize::from(bytes.first() == Some(&b'!'));
  if bytes.get(open) != Some(&b'[') {
    return None;
  }
  let mut depth = 1usize;
  let mut i = open + 1;
  while i < bytes.len() {
    match bytes[i] {
      b'\\' => {
        i += 2;
        continue;
      }
      b'`' => {
        let start = i;
        while bytes.get(i) == Some(&b'`') {
          i += 1;
        }
        let count = i - start;
        let mut j = i;
        while j < bytes.len() {
          if bytes[j] != b'`' {
            j += 1;
            continue;
          }
          let end_start = j;
          while bytes.get(j) == Some(&b'`') {
            j += 1;
          }
          if j - end_start == count {
            i = j;
            break;
          }
        }
        continue;
      }
      b'[' => depth += 1,
      b']' => {
        depth -= 1;
        if depth == 0 {
          return Some((&source[open + 1..i], i + 1));
        }
      }
      _ => {}
    }
    i += 1;
  }
  None
}

fn collect_html_only(source: &str) -> Option<String> {
  let source = source.strip_prefix(BOM).unwrap_or(source);
  let mut html = String::new();
  for event in Parser::new(source) {
    match event {
      Event::Start(Tag::HtmlBlock) | Event::End(TagEnd::HtmlBlock) => {}
      Event::Html(value) | Event::InlineHtml(value) => html.push_str(&value),
      _ => return None,
    }
  }
  Some(html)
}

/// Only confirmed reference definitions and closed HTML comments are invisible.
/// Unsupported HTML/unknown syntax must retain its accessible raw fallback.
pub fn is_nonvisual_source(source: &str) -> bool {
  let Some(html) = collect_html_only(source) else {
    return false;
  };
  let mut rest = html.trim();
  while let Some(comment) = rest.strip_prefix("<!--") {
    let Some(end) = comment.find("-->") else {
      return false;
    };
    rest = comment[end + 3..].trim_start();
  }
  rest.is_empty()
}

/// One tag of an HTML block that holds nothing but layout wrappers.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WrapperTag {
  pub name: String,
  pub closing: bool,
  /// The tag's `align` value, lower-cased ("center" for `<center>`).
  pub align: Option<String>,
}

const WRAPPER_TAGS: &[&str] = &[
  "div", "section", "center", "details", "span", "p", "article", "header", "footer", "main", "aside", "nav",
];

/// Parses the leading `<tag` or `</tag` of an HTML tag, returning
/// `(closing, lowercase_name, rest_after_name)`.
pub(crate) fn parse_html_tag_head(input: &str) -> Option<(bool, String, &str)> {
  let body = input.strip_prefix('<')?;
  let (closing, body) = match body.strip_prefix('/') {
    Some(after) => (true, after),
    None => (false, body),
  };
  let name_len = body.find(|c: char| !(c.is_ascii_alphanumeric() || c == '-')).unwrap_or(body.len());
  if name_len == 0 || !body.as_bytes()[0].is_ascii_alphabetic() {
    return None;
  }
  Some((closing, body[..name_len].to_ascii_lowercase(), &body[name_len..]))
}

/// The tags of an HTML block made only of wrapper start/end tags (and
/// comments), such as a lone `<div align="center">` or `</div>`. Such a block
/// shows nothing by itself; the reader hides it and applies its alignment to
/// the blocks it wraps. `None` for anything with text, images or other tags.
pub fn wrapper_tags(source: &str) -> Option<Vec<WrapperTag>> {
  let html = collect_html_only(source)?;
  let mut rest = html.trim_start();
  let mut tags = Vec::new();
  while !rest.is_empty() {
    if let Some(comment) = rest.strip_prefix("<!--") {
      let end = comment.find("-->")?;
      rest = comment[end + 3..].trim_start();
      continue;
    }
    let (closing, name, after_name) = parse_html_tag_head(rest)?;
    if !WRAPPER_TAGS.contains(&name.as_str()) {
      return None;
    }
    // Find the tag's end, skipping quoted attribute values.
    let mut quote = None;
    let mut end = None;
    for (index, ch) in after_name.char_indices() {
      match (quote, ch) {
        (Some(q), c) if c == q => quote = None,
        (Some(_), _) => {}
        (None, '"' | '\'') => quote = Some(ch),
        (None, '<') => return None,
        (None, '>') => {
          end = Some(index);
          break;
        }
        _ => {}
      }
    }
    let end = end?;
    let attributes = &after_name[..end];
    if attributes.trim_end().ends_with('/') || (closing && !attributes.trim().is_empty()) {
      return None;
    }
    let align = if name == "center" { Some("center".to_string()) } else { attribute(attributes, "align") };
    tags.push(WrapperTag { name, closing, align });
    rest = after_name[end + 1..].trim_start();
  }
  (!tags.is_empty()).then_some(tags)
}

fn attribute(attributes: &str, wanted: &str) -> Option<String> {
  let mut rest = attributes.trim_start();
  while !rest.is_empty() {
    let name_len = rest.find(|c: char| c.is_whitespace() || c == '=').unwrap_or(rest.len());
    let name = &rest[..name_len];
    rest = rest[name_len..].trim_start();
    let mut value = "";
    if let Some(after) = rest.strip_prefix('=') {
      let after = after.trim_start();
      if let Some(q) = after.chars().next().filter(|c| *c == '"' || *c == '\'') {
        let close = after[1..].find(q).map(|i| i + 1).unwrap_or(after.len());
        value = &after[1..close.min(after.len())];
        rest = after.get(close + 1..).unwrap_or("").trim_start();
      } else {
        let len = after.find(char::is_whitespace).unwrap_or(after.len());
        value = &after[..len];
        rest = after[len..].trim_start();
      }
    }
    if name.eq_ignore_ascii_case(wanted) {
      return Some(value.trim().to_ascii_lowercase());
    }
    if name_len == 0 {
      break;
    }
  }
  None
}

fn convert_alignment(align: pulldown_cmark::Alignment) -> Alignment {
  match align {
    pulldown_cmark::Alignment::None => Alignment::None,
    pulldown_cmark::Alignment::Left => Alignment::Left,
    pulldown_cmark::Alignment::Center => Alignment::Center,
    pulldown_cmark::Alignment::Right => Alignment::Right,
  }
}

fn is_line_break_tag(html: &str) -> bool {
  let trimmed = html.trim();
  let lower = trimmed.to_ascii_lowercase();
  if !lower.starts_with("<br") {
    return false;
  }
  let rest = &lower[3..];
  rest.starts_with('>') || rest.starts_with("/>") || rest.starts_with(' ') || rest.starts_with('\t')
}

/// Byte offset of the start of each line, plus a sentinel equal to the input
/// length. Slicing `normalized[offsets[a]..offsets[b]]` yields the exact bytes
/// of lines `a..b`, including every trailing newline.
fn line_offsets(text: &str) -> Vec<usize> {
  let mut offsets = crate::wikilink::line_starts(text);
  // Always push the sentinel so `offsets` has exactly `lines.len() + 1` entries.
  offsets.push(text.len());
  offsets
}

#[cfg(test)]
mod offset_tests {
  use super::*;
  #[test]
  fn binary_line_offsets_match_prefix_scans_at_every_utf8_boundary() {
    for body in ["", "a", "a\n", "\n\n", "a\n\nb", "😀你好\nnext\n", "\n# title\n\nbody"] {
      let offsets = line_offsets(body);
      let boundaries: Vec<_> = (0..=body.len()).filter(|index| body.is_char_boundary(*index)).collect();
      for start in &boundaries {
        for end in boundaries.iter().filter(|end| *end >= start) {
          let old_start = body[..*start].matches('\n').count();
          let prefix = &body[..*end];
          let old_end = prefix.matches('\n').count() + usize::from(!prefix.ends_with('\n'));
          assert_eq!(
            byte_lines(body, *start..*end, &offsets),
            (old_start, old_end.max(old_start + 1)),
            "{body:?} {start}..{end}"
          );
        }
      }
    }
  }
}
