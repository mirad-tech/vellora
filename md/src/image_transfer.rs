//! AST-guided Markdown image discovery and byte-preserving target rewriting.
//!
//! Used by the native image embed/extract workflow. Only real Markdown images
//! (`Inline`, `Reference`, `Collapsed`, `Shortcut`) and active HTML `<img>`
//! tags outside code blocks, code spans, math, YAML frontmatter, HTML comments
//! and suppressed raw-HTML tags (`<script>`, `<style>`, `<textarea>`, ...) are
//! reported. Untouched regions of the document stay byte-identical.

use std::collections::{HashMap, HashSet};
use std::ops::Range;

use pulldown_cmark::{Event, LinkType, Parser, Tag, TagEnd};

/// Maximum number of image references returned from a single scan to keep
/// pathological inputs bounded.
pub const MAX_SCAN_OCCURRENCES: usize = 4096;

/// Syntax form of a discovered image reference.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ImageSyntax {
  /// `![alt](dest "title")`
  Inline,
  /// `![alt][id]`, `![alt][]` or `![alt]` resolved via `[id]: dest "title"`
  Reference,
  /// `<img ... src="dest" ...>`
  HtmlImg,
}

impl ImageSyntax {
  pub fn as_str(&self) -> &'static str {
    match self {
      Self::Inline => "inline",
      Self::Reference => "reference",
      Self::HtmlImg => "html",
    }
  }
}

/// One discovered link reference definition `[label]: dest "title"`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ReferenceDefinition {
  pub key: String,
  pub label: String,
  pub dest: String,
  pub title: Option<String>,
  /// Byte range of the destination (including `<...>` if angle-wrapped) in the
  /// original Markdown source.
  pub dest_range: Range<usize>,
  /// True when at least one ordinary Markdown link `[text][id]` also uses this
  /// reference definition.
  pub shared_with_link: bool,
}

/// One discovered image occurrence in source order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImageOccurrence {
  pub id: usize,
  pub syntax: ImageSyntax,
  /// 0-based line number in the original source.
  pub line: usize,
  /// Decoded image source string (URL / relative path / data URI).
  pub src: String,
  /// Plain alt text for UI display and filename suggestion.
  pub alt: String,
  /// Optional title.
  pub title: Option<String>,
  /// Exact byte range in the original source that holds the image target
  /// (`Inline` destination, `HtmlImg` `src` attribute value, or `Reference`
  /// definition destination if available).
  pub target_range: Range<usize>,
  /// Whole usage range in the original source (for `Reference` fallback to
  /// inline image syntax when partially selected or shared with a link).
  pub usage_range: Range<usize>,
  /// Original authored alt slice inside `![...]` (for lossless `Reference` ->
  /// `Inline` fallback).
  pub alt_source: Option<String>,
  /// Normalized reference key when `syntax == ImageSyntax::Reference`.
  pub ref_key: Option<String>,
  /// Original quote character around HTML `src` attribute value (`"` or `'`),
  /// or `None` when unquoted or not HTML.
  pub html_quote: Option<char>,
}

/// Result of scanning a Markdown document for image references.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ScanResult {
  pub occurrences: Vec<ImageOccurrence>,
  pub definitions: HashMap<String, ReferenceDefinition>,
  pub truncated: bool,
}

/// Returns true when `src` starts with the `data:` scheme (ignoring leading
/// ASCII whitespace and case).
pub fn is_data_uri(src: &str) -> bool {
  let trimmed = src.trim_start();
  trimmed.get(..5).is_some_and(|prefix| prefix.eq_ignore_ascii_case("data:"))
}

/// CommonMark link label normalization: trim, collapse whitespace runs to a
/// single space, and Unicode case-fold (lowercased).
pub fn normalize_ref_label(label: &str) -> String {
  let mut out = String::with_capacity(label.len());
  let mut in_space = false;
  for ch in label.trim().chars() {
    if ch.is_whitespace() {
      if !in_space {
        out.push(' ');
        in_space = true;
      }
    } else {
      in_space = false;
      for lower in ch.to_lowercase() {
        out.push(lower);
      }
    }
  }
  out
}

/// Encodes a POSIX-style relative path so it is safe inside Markdown inline
/// image destinations, tables, and HTML `src` attributes, while remaining
/// readable (preserving Unicode filenames) and round-tripping through
/// `vellora_core::path_policy::resolve_document_relative_path`.
pub fn encode_relative_path(path: &str) -> String {
  encode_relative_path_utf8(path)
}

fn encode_relative_path_utf8(path: &str) -> String {
  const HEX: &[u8; 16] = b"0123456789ABCDEF";
  let mut out = String::with_capacity(path.len());
  for ch in path.chars() {
    let ch = if ch == '\\' { '/' } else { ch };
    if ch.is_ascii() {
      let b = ch as u8;
      let needs_escape = b <= 0x20
        || b == 0x7F
        || matches!(b, b'(' | b')' | b'[' | b']' | b'<' | b'>' | b'"' | b'\'' | b'#' | b'?' | b'%' | b'|');
      if needs_escape {
        out.push('%');
        out.push(HEX[(b >> 4) as usize] as char);
        out.push(HEX[(b & 0x0F) as usize] as char);
      } else {
        out.push(ch);
      }
    } else if ch.is_control() || ch.is_whitespace() {
      let mut buf = [0u8; 4];
      for &b in ch.encode_utf8(&mut buf).as_bytes() {
        out.push('%');
        out.push(HEX[(b >> 4) as usize] as char);
        out.push(HEX[(b & 0x0F) as usize] as char);
      }
    } else {
      out.push(ch);
    }
  }
  out
}

/// Formats a destination for an HTML `src` attribute replacement.
pub fn format_html_attr_value(value: &str, quote: Option<char>) -> String {
  let mut escaped = String::with_capacity(value.len());
  for ch in value.chars() {
    match ch {
      '&' => escaped.push_str("&amp;"),
      '<' => escaped.push_str("&lt;"),
      '>' => escaped.push_str("&gt;"),
      '"' if quote != Some('\'') => escaped.push_str("&quot;"),
      '\'' if quote == Some('\'') => escaped.push_str("&#39;"),
      other => escaped.push(other),
    }
  }
  if quote.is_none()
    && (escaped.is_empty()
      || escaped.chars().any(|c| c.is_whitespace() || matches!(c, '"' | '\'' | '=' | '<' | '>' | '`')))
  {
    let mut quoted = String::with_capacity(escaped.len() + 2);
    quoted.push('"');
    quoted.push_str(&escaped);
    quoted.push('"');
    quoted
  } else {
    escaped
  }
}

/// Formats a Markdown inline image `![alt](dest "title")` for fallback expansion
/// of a reference-style image.
pub fn format_inline_image(alt_source: &str, dest: &str, title: Option<&str>) -> String {
  let mut out = String::with_capacity(alt_source.len() + dest.len() + 16);
  out.push_str("![");
  out.push_str(alt_source);
  out.push_str("](");
  out.push_str(dest);
  if let Some(title) = title.filter(|t| !t.is_empty()) {
    out.push_str(" \"");
    for ch in title.chars() {
      match ch {
        '\\' | '"' => {
          out.push('\\');
          out.push(ch);
        }
        '\n' | '\r' => out.push(' '),
        other => out.push(other),
      }
    }
    out.push('"');
  }
  out.push(')');
  out
}

/// Computes the fixed framing overhead (excluding destination bytes) when a
/// reference-style image is expanded into inline image syntax:
/// `new_len = usage_expand_overhead(occ) + new_dest.len() - occ.usage_range.len()`.
pub fn inline_expansion_frame_bytes(occ: &ImageOccurrence) -> usize {
  let alt = occ.alt_source.as_deref().unwrap_or(&occ.alt);
  format_inline_image(alt, "", occ.title.as_deref()).len()
}

struct SourceMap {
  body: String,
  bom: usize,
  body_lines: Vec<usize>,
  source_lines: Vec<usize>,
  source_len: usize,
}

impl SourceMap {
  fn new(source: &str) -> Self {
    let body = crate::parse::body_text(source);
    let bom = if source.starts_with('\u{feff}') { '\u{feff}'.len_utf8() } else { 0 };
    let body_lines = crate::wikilink::line_starts(&body);
    let source_lines = crate::wikilink::line_starts(source);
    Self { body, bom, body_lines, source_lines, source_len: source.len() }
  }

  fn line_of(&self, body_offset: usize) -> usize {
    let clamped = body_offset.min(self.body.len());
    self.body_lines.partition_point(|start| *start <= clamped).saturating_sub(1)
  }

  fn source_offset(&self, body_offset: usize) -> usize {
    let clamped = body_offset.min(self.body.len());
    let line = self.line_of(clamped);
    let column = clamped - self.body_lines[line];
    let base = self.source_lines.get(line).copied().unwrap_or(self.source_len);
    let bom = if line == 0 { self.bom } else { 0 };
    (base + bom + column).min(self.source_len)
  }

  fn source_range(&self, range: Range<usize>) -> Range<usize> {
    let start = self.source_offset(range.start);
    let end = self.source_offset(range.end).max(start);
    start..end
  }
}

struct ActiveImage {
  link_type: LinkType,
  src: String,
  title: Option<String>,
  id: String,
  range: Range<usize>,
  alt: String,
}

struct RawRefDef {
  dest: String,
  title: Option<String>,
  span: Range<usize>,
}

/// Scans `source` and returns all real Markdown and HTML `<img>` occurrences
/// along with their exact source byte ranges.
pub fn scan(source: &str) -> ScanResult {
  let map = SourceMap::new(source);
  let masked = crate::parse::mask_display_math(&map.body);
  let parser = Parser::new_ext(&masked, crate::parse::options());

  let mut known_defs: HashMap<String, RawRefDef> = HashMap::new();
  for (label, def) in parser.reference_definitions().iter() {
    let key = normalize_ref_label(label);
    known_defs.entry(key).or_insert_with(|| RawRefDef {
      dest: def.dest.to_string(),
      title: def.title.as_ref().map(|t| t.to_string()),
      span: def.span.clone(),
    });
  }

  let mut occurrences: Vec<ImageOccurrence> = Vec::new();
  let mut truncated = false;
  let mut link_ref_keys: HashSet<String> = HashSet::new();

  let mut active_image: Option<ActiveImage> = None;
  // A single Base64 definition can be referenced thousands of times. Bound
  // expansion before making owned copies of the resolved URL and title.
  let mut reference_budget = source.len().saturating_add(8 * 1024 * 1024);
  let mut nested_image_depth = 0usize;
  let mut in_code_block = 0usize;
  let mut suppressed_html: Vec<String> = Vec::new();

  for (event, range) in parser.into_offset_iter() {
    if let Some(img) = active_image.as_mut() {
      match event {
        Event::Start(Tag::Image { .. }) => nested_image_depth += 1,
        Event::End(TagEnd::Image) if nested_image_depth > 0 => nested_image_depth -= 1,
        Event::End(TagEnd::Image) => {
          let finished = active_image.take().unwrap();
          if occurrences.len() >= MAX_SCAN_OCCURRENCES {
            truncated = true;
            continue;
          }
          if let Some(occ) = build_markdown_image(&map, finished, occurrences.len()) {
            occurrences.push(occ);
          }
        }
        Event::Text(t) | Event::Code(t) | Event::InlineMath(t) | Event::DisplayMath(t) => {
          img.alt.push_str(&t);
        }
        Event::SoftBreak | Event::HardBreak => img.alt.push(' '),
        _ => {}
      }
      continue;
    }

    match event {
      Event::Start(Tag::CodeBlock(_)) => {
        in_code_block += 1;
      }
      Event::End(TagEnd::CodeBlock) => {
        in_code_block = in_code_block.saturating_sub(1);
      }
      Event::Start(Tag::HtmlBlock) => {
        suppressed_html.clear();
      }
      Event::End(TagEnd::HtmlBlock) => {
        suppressed_html.clear();
      }
      Event::Start(
        Tag::Paragraph
        | Tag::Heading { .. }
        | Tag::Table(_)
        | Tag::TableHead
        | Tag::TableRow
        | Tag::TableCell
        | Tag::Item
        | Tag::BlockQuote(_)
        | Tag::List(_),
      ) => {
        suppressed_html.clear();
      }
      Event::End(
        TagEnd::Paragraph
        | TagEnd::Heading(_)
        | TagEnd::Table
        | TagEnd::TableCell
        | TagEnd::Item
        | TagEnd::BlockQuote(_)
        | TagEnd::List(_),
      ) => {
        suppressed_html.clear();
      }
      Event::Start(Tag::Link { link_type, id, .. }) if in_code_block == 0 => {
        if is_reference_link_type(link_type) {
          link_ref_keys.insert(normalize_ref_label(&id));
        }
      }
      Event::Start(Tag::Image { link_type, dest_url, title, id }) if in_code_block == 0 => {
        if occurrences.len() >= MAX_SCAN_OCCURRENCES {
          truncated = true;
          break;
        }
        if is_reference_link_type(link_type) {
          let bytes = dest_url.len().saturating_add(title.len());
          if bytes > reference_budget {
            truncated = true;
            break;
          }
          reference_budget -= bytes;
        }
        active_image = Some(ActiveImage {
          link_type,
          src: dest_url.into_string(),
          title: (!title.is_empty()).then(|| title.into_string()),
          id: id.into_string(),
          range,
          alt: String::new(),
        });
      }
      Event::Html(_) | Event::InlineHtml(_) if in_code_block == 0 => {
        let Some(slice) = map.body.get(range.clone()) else {
          continue;
        };
        scan_html_imgs(slice, range.start, &map, &mut suppressed_html, &mut occurrences, &mut truncated);
      }
      _ => {}
    }
  }

  let wanted_refs: HashSet<String> = occurrences.iter().filter_map(|occ| occ.ref_key.clone()).collect();

  let mut definitions: HashMap<String, ReferenceDefinition> = HashMap::new();
  for key in &wanted_refs {
    let Some(raw_def) = known_defs.get(key) else {
      continue;
    };
    let Some((raw_label, dest_body_range)) =
      parse_reference_def_dest(&map.body, &raw_def.span, &raw_def.dest)
    else {
      continue;
    };
    definitions.insert(
      key.clone(),
      ReferenceDefinition {
        key: key.clone(),
        label: raw_label.to_string(),
        dest: raw_def.dest.clone(),
        title: raw_def.title.clone(),
        dest_range: map.source_range(dest_body_range),
        shared_with_link: link_ref_keys.contains(key),
      },
    );
  }

  for occ in &mut occurrences {
    if occ.syntax == ImageSyntax::Reference {
      if let Some(key) = &occ.ref_key {
        if let Some(def) = definitions.get(key) {
          occ.target_range = def.dest_range.clone();
          if occ.title.is_none() {
            occ.title = def.title.clone();
          }
        }
      }
    }
  }

  if truncated {
    // Unseen uses must keep their original target. Only rewrite selected uses.
    for def in definitions.values_mut() {
      def.shared_with_link = true;
    }
  }

  ScanResult { occurrences, definitions, truncated }
}

fn is_reference_link_type(link_type: LinkType) -> bool {
  matches!(
    link_type,
    LinkType::Reference
      | LinkType::ReferenceUnknown
      | LinkType::Collapsed
      | LinkType::CollapsedUnknown
      | LinkType::Shortcut
      | LinkType::ShortcutUnknown
  )
}

fn build_markdown_image(map: &SourceMap, img: ActiveImage, id: usize) -> Option<ImageOccurrence> {
  if img.src.trim().is_empty() {
    return None;
  }
  let line = map.line_of(img.range.start);
  let usage_range = map.source_range(img.range.clone());
  let body_slice = map.body.get(img.range.clone())?;

  if img.link_type == LinkType::Inline {
    let dest_body_range = find_inline_dest_range(body_slice, img.range.start)?;
    let target_range = map.source_range(dest_body_range);
    return Some(ImageOccurrence {
      id,
      syntax: ImageSyntax::Inline,
      line,
      src: img.src,
      alt: img.alt,
      title: img.title,
      target_range,
      usage_range,
      alt_source: None,
      ref_key: None,
      html_quote: None,
    });
  }

  if is_reference_link_type(img.link_type) {
    let key = normalize_ref_label(&img.id);
    if key.is_empty() {
      return None;
    }
    let alt_source = bracket_inner_slice(body_slice).map(|(inner, _)| inner.to_string());
    return Some(ImageOccurrence {
      id,
      syntax: ImageSyntax::Reference,
      line,
      src: img.src,
      alt: img.alt,
      title: img.title,
      target_range: usage_range.clone(),
      usage_range,
      alt_source,
      ref_key: Some(key),
      html_quote: None,
    });
  }

  None
}

/// Parses `![...]` or `[...]` from the start of `source`, returning the inner
/// slice and the byte index immediately following the closing `]`.
fn bracket_inner_slice(source: &str) -> Option<(&str, usize)> {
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
        let ticks = i - start;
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
          if j - end_start == ticks {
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

/// Finds the exact destination byte range (in `body` coordinates) inside an
/// inline Markdown image `![alt](dest "title")`.
fn find_inline_dest_range(slice: &str, base_offset: usize) -> Option<Range<usize>> {
  let (_, after_bracket) = bracket_inner_slice(slice)?;
  let bytes = slice.as_bytes();
  if bytes.get(after_bracket) != Some(&b'(') {
    return None;
  }
  let mut i = after_bracket + 1;
  while i < bytes.len() && matches!(bytes[i], b' ' | b'\t' | b'\n' | b'\r') {
    i += 1;
  }
  if i >= bytes.len() {
    return None;
  }
  if bytes[i] == b'<' {
    let start = i;
    i += 1;
    while i < bytes.len() {
      match bytes[i] {
        b'\\' => i += 2,
        b'\n' | b'\r' | b'<' => return None,
        b'>' => {
          return Some((base_offset + start)..(base_offset + i + 1));
        }
        _ => i += 1,
      }
    }
    return None;
  }

  let start = i;
  let mut parens = 0usize;
  while i < bytes.len() {
    match bytes[i] {
      b'\\' => {
        if i + 1 < bytes.len() {
          i += 2;
        } else {
          i += 1;
        }
      }
      b'(' => {
        parens += 1;
        i += 1;
      }
      b')' => {
        if parens == 0 {
          break;
        }
        parens -= 1;
        i += 1;
      }
      b if b <= 0x20 || b == 0x7F => break,
      _ => i += 1,
    }
  }
  (i > start).then_some((base_offset + start)..(base_offset + i))
}

fn scan_html_imgs(
  slice: &str,
  base_offset: usize,
  map: &SourceMap,
  suppressed: &mut Vec<String>,
  occurrences: &mut Vec<ImageOccurrence>,
  truncated: &mut bool,
) {
  let bytes = slice.as_bytes();
  let mut i = 0;
  while i < bytes.len() {
    if bytes[i] != b'<' {
      i += 1;
      continue;
    }
    // Skip HTML comments `<!-- ... -->`
    if slice[i..].starts_with("<!--") {
      if let Some(end) = slice[i + 4..].find("-->") {
        i = i + 4 + end + 3;
      } else {
        break;
      }
      continue;
    }
    // Skip processing instructions and declarations (`<!...>`, `<?...>`)
    if bytes.get(i + 1).is_some_and(|&b| b == b'!' || b == b'?') {
      if let Some(end) = slice[i + 2..].find('>') {
        i = i + 2 + end + 1;
      } else {
        break;
      }
      continue;
    }

    let tag_start = i;
    let closing = bytes.get(i + 1) == Some(&b'/');
    let name_start = i + 1 + usize::from(closing);
    if !bytes.get(name_start).is_some_and(u8::is_ascii_alphabetic) {
      i += 1;
      continue;
    }
    let mut name_end = name_start;
    while name_end < bytes.len() && (bytes[name_end].is_ascii_alphanumeric() || bytes[name_end] == b'-') {
      name_end += 1;
    }
    let name = slice[name_start..name_end].to_ascii_lowercase();

    // Find end of tag `>`, skipping quoted attribute values.
    let mut j = name_end;
    let mut quote: Option<u8> = None;
    let mut tag_end = None;
    while j < bytes.len() {
      match (quote, bytes[j]) {
        (Some(q), b) if b == q => quote = None,
        (Some(_), _) => {}
        (None, b'"' | b'\'') => quote = Some(bytes[j]),
        (None, b'>') => {
          tag_end = Some(j);
          break;
        }
        _ => {}
      }
      j += 1;
    }
    let Some(tag_end) = tag_end else {
      break;
    };
    let attr_slice = &slice[name_end..tag_end];
    let self_closing = !closing && attr_slice.trim_end().ends_with('/');

    let is_suppressed = crate::preview::update_suppressed_html(suppressed, &name, closing, self_closing);
    if !is_suppressed && !closing && name == "img" {
      if let Some(parsed) = parse_img_attributes(slice, name_end, tag_end, base_offset) {
        if occurrences.len() >= MAX_SCAN_OCCURRENCES {
          *truncated = true;
        } else {
          let line = map.line_of(base_offset + tag_start);
          let target_range = map.source_range(parsed.src_range);
          let usage_range = map.source_range((base_offset + tag_start)..(base_offset + tag_end + 1));
          occurrences.push(ImageOccurrence {
            id: occurrences.len(),
            syntax: ImageSyntax::HtmlImg,
            line,
            src: parsed.src,
            alt: parsed.alt,
            title: parsed.title,
            target_range,
            usage_range,
            alt_source: None,
            ref_key: None,
            html_quote: parsed.quote,
          });
        }
      }
    }
    i = tag_end + 1;
  }
}

struct ParsedImgAttrs {
  src: String,
  src_range: Range<usize>,
  quote: Option<char>,
  alt: String,
  title: Option<String>,
}

fn parse_img_attributes(
  slice: &str,
  attr_start: usize,
  tag_end: usize,
  base_offset: usize,
) -> Option<ParsedImgAttrs> {
  let bytes = slice.as_bytes();
  let mut i = attr_start;
  let mut src: Option<(String, Range<usize>, Option<char>)> = None;
  let mut alt = String::new();
  let mut title: Option<String> = None;

  while i < tag_end {
    while i < tag_end && (bytes[i].is_ascii_whitespace() || bytes[i] == b'/') {
      i += 1;
    }
    if i >= tag_end {
      break;
    }
    let key_start = i;
    while i < tag_end
      && !bytes[i].is_ascii_whitespace()
      && bytes[i] != b'='
      && bytes[i] != b'/'
      && bytes[i] != b'>'
    {
      i += 1;
    }
    let key = &slice[key_start..i];
    if key.is_empty() {
      i += 1;
      continue;
    }
    while i < tag_end && bytes[i].is_ascii_whitespace() {
      i += 1;
    }
    if i >= tag_end || bytes[i] != b'=' {
      continue;
    }
    i += 1;
    while i < tag_end && bytes[i].is_ascii_whitespace() {
      i += 1;
    }
    if i >= tag_end {
      break;
    }
    let (val_start, val_end, quote) = if bytes[i] == b'"' || bytes[i] == b'\'' {
      let q = bytes[i];
      let start = i + 1;
      let mut end = start;
      while end < tag_end && bytes[end] != q {
        end += 1;
      }
      i = if end < tag_end { end + 1 } else { tag_end };
      (start, end, Some(q as char))
    } else {
      let start = i;
      while i < tag_end && !bytes[i].is_ascii_whitespace() {
        i += 1;
      }
      let mut end = i;
      if end > start && end == tag_end && bytes[end - 1] == b'/' {
        end -= 1;
      }
      (start, end, None)
    };

    let raw_val = &slice[val_start..val_end];
    if key.eq_ignore_ascii_case("src") && src.is_none() {
      let decoded = decode_html_entities(raw_val);
      if !decoded.trim().is_empty() {
        src = Some((decoded, (base_offset + val_start)..(base_offset + val_end), quote));
      }
    } else if key.eq_ignore_ascii_case("alt") && alt.is_empty() {
      alt = decode_html_entities(raw_val);
    } else if key.eq_ignore_ascii_case("title") && title.is_none() {
      let decoded = decode_html_entities(raw_val);
      if !decoded.is_empty() {
        title = Some(decoded);
      }
    }
  }

  let (src_val, src_range, quote) = src?;
  Some(ParsedImgAttrs { src: src_val, src_range, quote, alt, title })
}

fn decode_html_entities(input: &str) -> String {
  if !input.contains('&') {
    return input.to_string();
  }
  let mut out = String::with_capacity(input.len());
  let bytes = input.as_bytes();
  let mut i = 0;
  while i < bytes.len() {
    if bytes[i] == b'&' {
      if let Some(semi_rel) = input[i + 1..].find(';') {
        if semi_rel <= 12 {
          let entity = &input[i + 1..i + 1 + semi_rel];
          if let Some(decoded) = decode_single_entity(entity) {
            out.push(decoded);
            i = i + 2 + semi_rel;
            continue;
          }
        }
      }
    }
    let ch = input[i..].chars().next().unwrap();
    out.push(ch);
    i += ch.len_utf8();
  }
  out
}

fn decode_single_entity(entity: &str) -> Option<char> {
  match entity {
    "amp" | "AMP" => Some('&'),
    "lt" | "LT" => Some('<'),
    "gt" | "GT" => Some('>'),
    "quot" | "QUOT" => Some('"'),
    "apos" => Some('\''),
    "nbsp" => Some('\u{00A0}'),
    _ if entity.starts_with("#x") || entity.starts_with("#X") => {
      u32::from_str_radix(&entity[2..], 16).ok().and_then(char::from_u32)
    }
    _ if entity.starts_with('#') => entity[1..].parse::<u32>().ok().and_then(char::from_u32),
    _ => None,
  }
}

fn unescape_markdown_dest(raw: &str) -> String {
  let mut out = String::with_capacity(raw.len());
  let bytes = raw.as_bytes();
  let mut i = 0usize;
  while i < bytes.len() {
    if bytes[i] == b'\\' && i + 1 < bytes.len() && bytes[i + 1].is_ascii_punctuation() {
      out.push(bytes[i + 1] as char);
      i += 2;
      continue;
    }
    if bytes[i] == b'&' {
      if let Some(semi_rel) = raw[i + 1..].find(';') {
        if semi_rel <= 12 {
          let entity = &raw[i + 1..i + 1 + semi_rel];
          if let Some(decoded) = decode_single_entity(entity) {
            out.push(decoded);
            i = i + 2 + semi_rel;
            continue;
          }
        }
      }
    }
    let ch = raw[i..].chars().next().unwrap();
    out.push(ch);
    i += ch.len_utf8();
  }
  out
}

/// Locates the exact destination byte range (in `body` coordinates) inside the
/// `pulldown-cmark` reference definition `span`, returning `None` if parsing
/// fails or the parsed destination disagrees with `expected_dest`.
fn parse_reference_def_dest<'a>(
  body: &'a str,
  span: &Range<usize>,
  expected_dest: &str,
) -> Option<(&'a str, Range<usize>)> {
  let slice = body.get(span.clone())?;
  let bytes = slice.as_bytes();
  if bytes.first() != Some(&b'[') {
    return None;
  }

  // Parse CommonMark link label `[...]` (may span lines; no unescaped `[`).
  let label_start = 1usize;
  let mut i = label_start;
  let mut label_end = None;
  while i < bytes.len() {
    match bytes[i] {
      b'\\' => {
        if i + 1 < bytes.len() {
          i += 2;
        } else {
          return None;
        }
      }
      b'[' => return None,
      b']' => {
        label_end = Some(i);
        break;
      }
      _ => i += 1,
    }
  }
  let label_end = label_end?;
  if bytes.get(label_end + 1) != Some(&b':') {
    return None;
  }
  let raw_label = &slice[label_start..label_end];

  // Skip spaces/tabs and at most one newline (+ optional blockquote prefixes).
  let mut k = label_end + 2;
  while k < bytes.len() && matches!(bytes[k], b' ' | b'\t') {
    k += 1;
  }
  if k < bytes.len() && bytes[k] == b'\n' {
    k += 1;
    loop {
      let mut spaces = 0usize;
      while k < bytes.len() && bytes[k] == b' ' && spaces < 3 {
        k += 1;
        spaces += 1;
      }
      if k < bytes.len() && bytes[k] == b'>' {
        k += 1;
        if k < bytes.len() && matches!(bytes[k], b' ' | b'\t') {
          k += 1;
        }
        continue;
      }
      break;
    }
    while k < bytes.len() && matches!(bytes[k], b' ' | b'\t') {
      k += 1;
    }
  }
  if k >= bytes.len() {
    return None;
  }

  let (dest_rel_range, raw_dest) = if bytes[k] == b'<' {
    let start = k;
    k += 1;
    let mut end = None;
    while k < bytes.len() {
      match bytes[k] {
        b'\\' => {
          if k + 1 < bytes.len() {
            k += 2;
          } else {
            return None;
          }
        }
        b'\n' | b'\r' | b'<' => return None,
        b'>' => {
          end = Some(k);
          break;
        }
        _ => k += 1,
      }
    }
    let end = end?;
    (start..(end + 1), &slice[(start + 1)..end])
  } else {
    let start = k;
    let mut parens = 0usize;
    while k < bytes.len() {
      match bytes[k] {
        b'\\' if k + 1 < bytes.len() => k += 2,
        b'(' => {
          parens += 1;
          k += 1;
        }
        b')' => {
          if parens == 0 {
            break;
          }
          parens -= 1;
          k += 1;
        }
        b if b <= 0x20 || b == 0x7F => break,
        _ => k += 1,
      }
    }
    if k == start || parens != 0 {
      return None;
    }
    (start..k, &slice[start..k])
  };

  if raw_dest != expected_dest && unescape_markdown_dest(raw_dest) != expected_dest {
    return None;
  }

  Some((raw_label, (span.start + dest_rel_range.start)..(span.start + dest_rel_range.end)))
}

/// Applies targeted replacements `(occurrence_id, new_dest)` to `source`,
/// keeping every untouched byte identical.
///
/// For reference-style images:
/// - If a reference definition is not shared with any ordinary link, every
///   image occurrence referencing it is selected with the same `new_dest`, and
///   its definition byte range was located, the definition's destination is
///   rewritten once in place (keeping reference syntax and avoiding duplicate
///   data URIs).
/// - Otherwise, each selected occurrence is rewritten in place as an inline
///   image `![alt](new_dest "title")`.
pub fn apply_replacements(
  source: &str,
  scan: &ScanResult,
  edits: &[(usize, String)],
) -> Result<String, &'static str> {
  if edits.is_empty() {
    return Ok(source.to_string());
  }

  let mut edit_map: HashMap<usize, &str> = HashMap::with_capacity(edits.len());
  for (id, dest) in edits {
    if *id >= scan.occurrences.len() {
      return Err("image occurrence id out of range");
    }
    if edit_map.insert(*id, dest.as_str()).is_some() {
      return Err("duplicate image occurrence id");
    }
  }

  // Group reference-style image occurrences by ref_key.
  let mut ref_total_counts: HashMap<&str, usize> = HashMap::new();
  let mut ref_selected: HashMap<&str, Vec<&ImageOccurrence>> = HashMap::new();
  for occ in &scan.occurrences {
    if occ.syntax == ImageSyntax::Reference {
      if let Some(key) = occ.ref_key.as_deref() {
        *ref_total_counts.entry(key).or_insert(0) += 1;
        if edit_map.contains_key(&occ.id) {
          ref_selected.entry(key).or_default().push(occ);
        }
      }
    }
  }

  // Determine which reference definitions can be rewritten in place.
  let mut rewrite_def_in_place: HashSet<&str> = HashSet::new();
  for (key, selected_occs) in &ref_selected {
    let total = ref_total_counts.get(key).copied().unwrap_or(0);
    if selected_occs.len() != total {
      continue;
    }
    let Some(def) = scan.definitions.get(*key) else {
      continue;
    };
    if def.shared_with_link || def.dest_range.is_empty() {
      continue;
    }
    let first_dest = edit_map[&selected_occs[0].id];
    if selected_occs.iter().all(|o| edit_map[&o.id] == first_dest) {
      rewrite_def_in_place.insert(*key);
    }
  }

  let mut patches: Vec<(Range<usize>, String)> = Vec::with_capacity(edits.len());
  let mut patched_defs: HashSet<&str> = HashSet::new();

  for occ in &scan.occurrences {
    let Some(&new_dest) = edit_map.get(&occ.id) else {
      continue;
    };
    match occ.syntax {
      ImageSyntax::Inline => {
        patches.push((occ.target_range.clone(), new_dest.to_string()));
      }
      ImageSyntax::HtmlImg => {
        patches.push((occ.target_range.clone(), format_html_attr_value(new_dest, occ.html_quote)));
      }
      ImageSyntax::Reference => {
        if let Some(key) = occ.ref_key.as_deref() {
          if rewrite_def_in_place.contains(key) {
            if patched_defs.insert(key) {
              let def = &scan.definitions[key];
              patches.push((def.dest_range.clone(), new_dest.to_string()));
            }
            continue;
          }
        }
        let alt = occ.alt_source.as_deref().unwrap_or(&occ.alt);
        patches.push((occ.usage_range.clone(), format_inline_image(alt, new_dest, occ.title.as_deref())));
      }
    }
  }

  patches.sort_by_key(|(r, _)| (r.start, r.end));

  // Verify non-overlapping, in-bounds UTF-8 boundaries and precompute exact output length.
  let mut cursor = 0usize;
  let mut final_len = source.len();
  for (range, replacement) in &patches {
    if range.start < cursor || range.end > source.len() || range.start > range.end {
      return Err("overlapping or out-of-bounds replacement range");
    }
    if !source.is_char_boundary(range.start) || !source.is_char_boundary(range.end) {
      return Err("replacement range is not on a UTF-8 boundary");
    }
    final_len = final_len - (range.end - range.start) + replacement.len();
    cursor = range.end;
  }

  let mut out = String::with_capacity(final_len);
  let mut at = 0usize;
  for (range, replacement) in patches {
    out.push_str(&source[at..range.start]);
    out.push_str(&replacement);
    at = range.end;
  }
  out.push_str(&source[at..]);
  Ok(out)
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn bounded_scan_preserves_unseen_references() {
    let source = format!("{}\n\n[img]: asset.png\n", "![x][img] ".repeat(MAX_SCAN_OCCURRENCES + 1));
    let scanned = scan(&source);
    assert!(scanned.truncated);
    let edits = (0..scanned.occurrences.len()).map(|id| (id, "copy.png".into())).collect::<Vec<_>>();
    let updated = apply_replacements(&source, &scanned, &edits).unwrap();
    assert!(updated.ends_with("![x][img] \n\n[img]: asset.png\n"));
  }

  #[test]
  fn ignores_code_blocks_inline_code_math_frontmatter_and_comments() {
    let md = concat!(
      "---\n",
      "cover: ![fm](fm.png)\n",
      "---\n\n",
      "Inline code `![code](a.png)` and `<img src=\"b.png\">`.\n\n",
      "```markdown\n",
      "![fenced](c.png)\n",
      "<img src=\"d.png\">\n",
      "[ref]: e.png\n",
      "```\n\n",
      "    ![indented](f.png)\n\n",
      "<!-- <img src=\"commented.png\"> -->\n\n",
      "<script>var html = '<img src=\"script.png\">';</script>\n",
      "<textarea><img src=\"textarea.png\"></textarea>\n\n",
      "$![math](m.png)$\n\n",
      "$$\n![display](dm.png)\n$$\n\n",
      "Real: ![real](ok.png \"Title\") and <img width=\"10\" src=\"real.jpg\" alt=\"jpg\" />\n",
    );

    let scanned = scan(md);
    assert_eq!(scanned.occurrences.len(), 2, "{:?}", scanned.occurrences);
    assert_eq!(scanned.occurrences[0].syntax, ImageSyntax::Inline);
    assert_eq!(scanned.occurrences[0].src, "ok.png");
    assert_eq!(scanned.occurrences[0].alt, "real");
    assert_eq!(scanned.occurrences[0].title.as_deref(), Some("Title"));
    assert_eq!(scanned.occurrences[1].syntax, ImageSyntax::HtmlImg);
    assert_eq!(scanned.occurrences[1].src, "real.jpg");
    assert_eq!(scanned.occurrences[1].alt, "jpg");

    let updated = apply_replacements(
      md,
      &scanned,
      &[(0, "data:image/png;base64,AA==".into()), (1, "data:image/jpeg;base64,BB==".into())],
    )
    .unwrap();
    assert!(updated.contains("![fenced](c.png)"));
    assert!(updated.contains("<img src=\"d.png\">"));
    assert!(updated.contains("`![code](a.png)`"));
    assert!(updated.contains("<!-- <img src=\"commented.png\"> -->"));
    assert!(updated.contains("<script>var html = '<img src=\"script.png\">';</script>"));
    assert!(updated.contains("![real](data:image/png;base64,AA== \"Title\")"));
    assert!(updated.contains("<img width=\"10\" src=\"data:image/jpeg;base64,BB==\" alt=\"jpg\" />"));
  }

  #[test]
  fn handles_reference_images_full_partial_and_shared_with_link() {
    let md = concat!(
      "![one][logo] and ![two][logo]\n\n",
      "![pic][shared] and [link][shared]\n\n",
      "[logo]: assets/logo.png \"Brand\"\n",
      "[shared]: assets/shared.png\n",
    );
    let scanned = scan(md);
    assert_eq!(scanned.occurrences.len(), 3);
    assert!(!scanned.definitions["logo"].shared_with_link);
    assert!(scanned.definitions["shared"].shared_with_link);

    // Selecting all uses of unshared [logo] rewrites the definition once.
    let all_logo = apply_replacements(
      md,
      &scanned,
      &[(0, "data:image/png;base64,LOGO".into()), (1, "data:image/png;base64,LOGO".into())],
    )
    .unwrap();
    assert!(all_logo.contains("![one][logo] and ![two][logo]"));
    assert!(all_logo.contains("[logo]: data:image/png;base64,LOGO \"Brand\""));

    // Selecting only one of two uses of [logo] expands that occurrence inline.
    let one_logo = apply_replacements(md, &scanned, &[(0, "data:image/png;base64,LOGO".into())]).unwrap();
    assert!(one_logo.contains("![one](data:image/png;base64,LOGO \"Brand\") and ![two][logo]"));
    assert!(one_logo.contains("[logo]: assets/logo.png \"Brand\""));

    // Selecting [shared] (also used by a normal link) expands inline, keeping [shared] untouched.
    let shared_only = apply_replacements(md, &scanned, &[(2, "data:image/png;base64,SH".into())]).unwrap();
    assert!(shared_only.contains("![pic](data:image/png;base64,SH) and [link][shared]"));
    assert!(shared_only.contains("[shared]: assets/shared.png"));
  }

  #[test]
  fn preserves_bom_crlf_and_angle_destinations() {
    let md = "\u{feff}# Title\r\n\r\n![a](<assets/my pic.png> \"t\")\r\n";
    let scanned = scan(md);
    assert_eq!(scanned.occurrences.len(), 1);
    assert_eq!(scanned.occurrences[0].line, 2);
    assert_eq!(scanned.occurrences[0].src, "assets/my pic.png");
    let updated = apply_replacements(md, &scanned, &[(0, "data:image/png;base64,QQ==".into())]).unwrap();
    assert_eq!(updated, "\u{feff}# Title\r\n\r\n![a](data:image/png;base64,QQ== \"t\")\r\n");
  }

  #[test]
  fn encodes_relative_paths_safely_and_keeps_unicode() {
    assert_eq!(encode_relative_path("assets/架构图 1 (final).png"), "assets/架构图%201%20%28final%29.png");
    assert_eq!(encode_relative_path("sub\\pic#1?v=2.jpg"), "sub/pic%231%3Fv=2.jpg");
  }

  #[test]
  fn multiline_title_with_fake_refdef_does_not_corrupt_other_definition() {
    let md = concat!(
      "[other]: https://example.com \"line 1\n",
      "[img]: fake.png\n",
      "line 3\"\n\n",
      "![pic][img]\n\n",
      "[img]: data:image/png;base64,AAAA \"real\"\n",
    );
    let scanned = scan(md);
    assert_eq!(scanned.occurrences.len(), 1);
    assert_eq!(scanned.occurrences[0].syntax, ImageSyntax::Reference);
    assert_eq!(scanned.occurrences[0].src, "data:image/png;base64,AAAA");
    let def = &scanned.definitions["img"];
    assert_eq!(&md[def.dest_range.clone()], "data:image/png;base64,AAAA");

    let updated = apply_replacements(md, &scanned, &[(0, "images/pic.png".into())]).unwrap();
    let expected = concat!(
      "[other]: https://example.com \"line 1\n",
      "[img]: fake.png\n",
      "line 3\"\n\n",
      "![pic][img]\n\n",
      "[img]: images/pic.png \"real\"\n",
    );
    assert_eq!(updated, expected);
  }

  #[test]
  fn refdef_supports_multiline_label_angle_dest_and_blockquote() {
    let md = concat!(
      "![one][multi line] and ![two][quoted]\n\n",
      "[multi\n",
      "line]:\n",
      "  <data:image/png;base64,BBBB> \"t1\"\n\n",
      "> [quoted]:\n",
      "> data:image/png;base64,CCCC \"t2\"\n",
    );
    let scanned = scan(md);
    assert_eq!(scanned.occurrences.len(), 2);
    assert_eq!(&md[scanned.definitions["multi line"].dest_range.clone()], "<data:image/png;base64,BBBB>");
    assert_eq!(&md[scanned.definitions["quoted"].dest_range.clone()], "data:image/png;base64,CCCC");

    let updated =
      apply_replacements(md, &scanned, &[(0, "img/one.png".into()), (1, "img/two.png".into())]).unwrap();
    let expected = concat!(
      "![one][multi line] and ![two][quoted]\n\n",
      "[multi\n",
      "line]:\n",
      "  img/one.png \"t1\"\n\n",
      "> [quoted]:\n",
      "> img/two.png \"t2\"\n",
    );
    assert_eq!(updated, expected);
  }
}
