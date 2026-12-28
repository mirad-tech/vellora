//! Markdown AST to Qt neutral plan JSON and HTML-export part encoding.

use serde_json::{json, Value};
use vellora_md::{Alignment, Block, Document, Inline, Table};

// Inline marks are written only when set: `bold`, `italic` and `strike` are
// omitted when false and `link` when absent. Plain runs dominate a large
// document and every key is stored again in each run object on the Qt side
// (QJsonObject keeps no shared key table), so writing defaults cost about a
// third of the plan's size and parse memory. The Qt shell reads all four with
// toBool()/toObject(), where a missing key means false/none.
fn insert_marks(run: &mut Value, marks: &vellora_md::Marks) {
  if let Value::Object(map) = run {
    for (key, set) in [("bold", marks.bold), ("italic", marks.italic), ("strike", marks.strike)] {
      if set {
        map.insert(key.to_string(), Value::Bool(true));
      }
    }
    if let Some(link) = &marks.link {
      map.insert("link".to_string(), link_json(link));
    }
  }
}

fn runs_json(inlines: &[Inline], pictures: &[vellora_md::preview::Picture]) -> Value {
  let mut runs = Vec::with_capacity(inlines.len());
  for inline in inlines {
    if let Inline::Image { src, alt, title, marks, alt_source, reference } = inline {
      let mut run = json!({
        "kind": "image",
        "src": src,
        "alt": alt,
        "title": title,
        "link": marks.link.as_ref().map(link_json),
        "altSource": alt_source.as_ref().map(|saved| &saved.source),
        "altOriginal": alt_source.as_ref().map(|saved| &saved.original),
        "reference": reference.as_ref().map(reference_json),
      });
      if let (Value::Object(map), Some(picture)) = (&mut run, pictures.iter().find(|p| p.src == *src)) {
        if let Some(dark) = &picture.dark {
          map.insert("srcDark".to_string(), json!(dark));
        }
        if let Some(light) = &picture.light {
          map.insert("srcLight".to_string(), json!(light));
        }
      }
      runs.push(run);
      continue;
    }
    let mut run = match inline {
      Inline::Text { text, .. } => json!({ "kind": "text", "text": text }),
      Inline::Code { text, .. } => json!({ "kind": "code", "text": text }),
      Inline::Math { tex, display, source, .. } => {
        json!({ "kind": "math", "tex": tex, "display": display, "source": source })
      }
      Inline::HardBreak { .. } => json!({ "kind": "hardBreak" }),
      Inline::SoftBreak { .. } => json!({ "kind": "softBreak" }),
      Inline::FootnoteReference { label, number, .. } => {
        json!({ "kind": "footnoteRef", "label": label, "number": number })
      }
      Inline::Image { .. } => unreachable!(),
    };
    insert_marks(&mut run, inline.marks());
    runs.push(run);
  }
  Value::Array(runs)
}

fn reference_json(reference: &vellora_md::Reference) -> Value {
  json!({ "kind": reference.kind.as_str(), "label": reference.label,
          "textSource": reference.text_source, "sourceId": reference.source_id })
}

fn link_json(link: &vellora_md::Link) -> Value {
  json!({ "href": link.href, "title": link.title, "reference": link.reference.as_ref().map(reference_json) })
}

fn aligns_as_block(map: &serde_json::Map<String, Value>) -> bool {
  matches!(map.get("type").and_then(Value::as_str), Some("paragraph" | "heading" | "raw"))
}

fn wrapper_alignment(wrappers: &[(String, Option<String>)]) -> Option<&'static str> {
  wrappers.iter().rev().find_map(|(_, align)| match align.as_deref() {
    Some("center") | Some("middle") => Some("center"),
    Some("right") => Some("right"),
    Some("left") => Some("left"),
    _ => None,
  })
}

// Raw-HTML previews: each top-level block carries its authored alignment, and
// `<picture>` images carry the sources chosen for a dark or light theme.
fn preview_blocks_json(preview: &vellora_md::preview::Preview) -> Value {
  let mut blocks: Vec<Value> =
    preview.blocks.iter().map(|block| block_json(block, 0, &preview.pictures)).collect();
  for (block, align) in blocks.iter_mut().zip(&preview.aligns) {
    if *align == Alignment::None {
      continue;
    }
    if let Value::Object(map) = block {
      if aligns_as_block(map) {
        map.insert("align".to_string(), json!(align.as_str()));
      }
    }
  }
  Value::Array(blocks)
}

// The parser keeps structured blocks within `MAX_NESTING_DEPTH` containers
// (deeper ones stay `RawSource`), and HTML previews are limited to 64 open
// elements. Every recursive walk below still stops at a fixed depth, so no
// `Block` or plan value can grow the stack of the Qt worker thread unbounded.
const MAX_BLOCK_DEPTH: usize = vellora_md::parse::MAX_NESTING_DEPTH * 2;

fn blocks_json(blocks: &[Block], depth: usize, pictures: &[vellora_md::preview::Picture]) -> Value {
  Value::Array(blocks.iter().map(|block| block_json(block, depth, pictures)).collect())
}

fn block_json(block: &Block, depth: usize, pictures: &[vellora_md::preview::Picture]) -> Value {
  if depth > MAX_BLOCK_DEPTH {
    return json!({ "type": "raw", "text": "" });
  }
  let depth = depth + 1;
  match block {
    Block::Paragraph(inlines) => json!({ "type": "paragraph", "runs": runs_json(inlines, pictures) }),
    Block::Heading { level, content } => {
      json!({ "type": "heading", "level": level, "runs": runs_json(content, pictures) })
    }
    Block::BlockQuote(blocks) => json!({ "type": "quote", "blocks": blocks_json(blocks, depth, pictures) }),
    Block::List(list) => json!({
      "type": "list",
      "ordered": list.ordered,
      "start": list.start,
      "delimiter": list.delimiter.to_string(),
      "items": Value::Array(list.items.iter().map(|item| blocks_json(item, depth, pictures)).collect()),
      "tasks": list.tasks,
      "loose": list.loose,
    }),
    Block::Table(table) => table_json(table, pictures),
    Block::CodeBlock { language, text } => {
      json!({ "type": "code", "language": language, "text": text })
    }
    Block::HorizontalRule => json!({ "type": "hr" }),
    Block::RawSource(text) => json!({ "type": "raw", "text": text }),
    Block::FootnoteDefinition { label, number, blocks } => {
      json!({ "type": "footnote", "label": label, "number": number, "blocks": blocks_json(blocks, depth, pictures) })
    }
  }
}

fn table_json(table: &Table, pictures: &[vellora_md::preview::Picture]) -> Value {
  json!({
    "type": "table",
    "headerIsBody": table.header_is_body,
    "cellHeaders": table.cell_headers.iter().map(|row| row.iter().map(|cell|
      json!({ "header": cell.header, "scope": cell.scope.as_str() })).collect::<Vec<_>>()).collect::<Vec<_>>(),
    "spans": table.spans.iter().map(|row| row.iter().map(|(colspan, rowspan)|
      json!({ "colspan": colspan, "rowspan": rowspan })).collect::<Vec<_>>()).collect::<Vec<_>>(),
    "align": Value::Array(table.align.iter().map(|a| json!(a.as_str())).collect()),
    "header": Value::Array(table.header.iter().map(|cell| runs_json(cell, pictures)).collect()),
    "rows": Value::Array(
      table.rows.iter().map(|row| {
        Value::Array(row.iter().map(|cell| runs_json(cell, pictures)).collect())
      }).collect()
    ),
  })
}

#[cfg(test)]
pub(crate) fn plan_json(document: &Document) -> Value {
  let mut blocks = Vec::new();
  let outline = plan_blocks(document, |block| blocks.push(block));
  json!({ "blocks": blocks, "outline": outline })
}

/// Appends the same JSON as `plan_json(document).to_string()` to `out`, one
/// block at a time. A `Value` object costs a whole B-tree node (~600 bytes)
/// however few keys it has, so building the full tree first took ~100 MB for a
/// 1.2 MB document, on top of the text; now only one block's tree exists at a
/// time.
pub(crate) fn write_plan(document: &Document, out: &mut String) {
  out.push_str("{\"blocks\":[");
  let mut first = true;
  let outline = plan_blocks(document, |block| {
    if !first {
      out.push(',');
    }
    first = false;
    out.push_str(&block.to_string());
  });
  out.push_str("],\"outline\":");
  out.push_str(&Value::Array(outline).to_string());
  out.push('}');
}

/// Hands each top-level block of the plan to `emit`, in order, and returns the
/// outline.
pub(crate) fn plan_blocks(document: &Document, mut emit: impl FnMut(Value)) -> Vec<Value> {
  let source: String = document.segments.iter().map(|s| s.source.as_str()).collect();
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  let previews = document
    .segments
    .iter()
    .any(|s| matches!(s.block, Block::RawSource(_)))
    .then(|| vellora_md::preview::PreviewContext::new(&source));
  let mut outline_items = Vec::new();
  let mut source_base = 0usize;
  // A YAML header is metadata: nothing in it is a heading of the document
  // (the exports leave it out by the same rule).
  let yaml_header = matches!(document.segments.first(), Some(segment) if matches!(segment.block, Block::RawSource(_)))
    && {
      let body = normalized.strip_prefix('\u{feff}').unwrap_or(&normalized);
      vellora_md::parse::yaml_header_end_line(&body.split('\n').collect::<Vec<_>>()) > 0
    };
  // Open wrapper tags (`<div align="center">` on its own) and their alignment.
  let mut wrappers: Vec<(String, Option<String>)> = Vec::new();
  // A flat block list keeps the Qt renderer simple, but every block carries the
  // segment it came from and that segment's retained source: the editor splices
  // edits back by segment so untouched bytes never go through a serializer.
  for (index, segment) in document.segments.iter().enumerate() {
    let segment_source = segment.source.replace("\r\n", "\n").replace('\r', "\n");
    let mut headings = Vec::new();
    let mut value = block_json(&segment.block, 0, &[]);
    if let Value::Object(map) = &mut value {
      map.insert("segment".to_string(), json!(index));
      map.insert("source".to_string(), json!(segment.source));
      if matches!(segment.block, Block::RawSource(_)) {
        let wrapper = vellora_md::parse::wrapper_tags(&segment_source);
        if let Some(tags) = &wrapper {
          for tag in tags {
            if tag.closing {
              if let Some(open) = wrappers.iter().rposition(|(name, _)| *name == tag.name) {
                wrappers.truncate(open);
              }
            } else if wrappers.len() < 64 {
              wrappers.push((tag.name.clone(), tag.align.clone()));
            }
          }
        } else if let Some(align) = wrapper_alignment(&wrappers) {
          map.insert("align".to_string(), json!(align));
        }
        if index == 0
          && vellora_md::parse::is_yaml_frontmatter(&segment_source.split('\n').collect::<Vec<_>>())
        {
          // Leading YAML front matter gets no Markdown preview (that would draw
          // `---` as a rule and the keys as a heading). The editor shows it as
          // a key/value table, or as its own lines, edited in place.
          map.insert("frontMatter".to_string(), json!(true));
        } else {
          if wrapper.is_some() || vellora_md::parse::is_nonvisual_source(&segment_source) {
            map.insert("hidden".to_string(), json!(true));
          }
          let preview = previews.as_ref().expect("raw preview context").render(&segment_source);
          for block in &preview.blocks {
            collect_outline_headings(block, &mut headings);
          }
          map.insert(
            "preview".to_string(),
            json!({ "blocks": preview_blocks_json(&preview), "limited": preview.limited }),
          );
        }
      } else {
        if let Some(align) = wrapper_alignment(&wrappers) {
          // Paragraphs, headings and HTML blocks only: a table's "align" is
          // its column alignment, kept for serialization.
          if aligns_as_block(map) {
            map.insert("align".to_string(), json!(align));
          }
        }
        collect_outline_headings(&segment.block, &mut headings);
      }
    }
    let offsets =
      if headings.is_empty() { Vec::new() } else { vellora_md::outline::heading_offsets(&segment_source) };
    let mut offsets = offsets.into_iter();
    for (level, text) in headings {
      if index == 0 && yaml_header {
        break;
      }
      if let Some((_, offset)) = offsets.find(|(candidate, _)| *candidate == level) {
        outline_items.push((level, text, source_base + offset, index));
      }
    }
    source_base += segment_source.len();
    emit(value);
  }
  let mut previous = 0usize;
  let mut utf16 = 0usize;
  // Every heading's anchor (`#id` links, exported HTML and PDF), one rule.
  let mut anchors = vellora_md::anchor::Anchors::default();
  outline_items
    .into_iter()
    .map(|(level, text, offset, segment)| {
      if offset >= previous {
        utf16 += utf16_len(&normalized[previous..offset]);
      } else {
        utf16 = utf16_len(&normalized[..offset]);
      }
      previous = offset;
      let id = anchors.next(&text);
      json!({ "level": level, "text": text, "sourceOffset": utf16, "segment": segment, "id": id })
    })
    .collect()
}

pub(crate) fn visit_blocks(block: &Block, depth: usize, visit: &mut impl FnMut(&Block)) {
  if depth > MAX_BLOCK_DEPTH {
    return;
  }
  visit(block);
  match block {
    Block::BlockQuote(children) => {
      for child in children {
        visit_blocks(child, depth + 1, visit);
      }
    }
    Block::List(list) => {
      for child in list.items.iter().flatten() {
        visit_blocks(child, depth + 1, visit);
      }
    }
    _ => {}
  }
}

fn collect_outline_headings(block: &Block, result: &mut Vec<(u8, String)>) {
  visit_blocks(block, 0, &mut |block| {
    if let Block::Heading { level, .. } = block {
      result.push((*level, block.plain_text().trim().to_string()));
    }
  });
}

/// Writes the reply one part at a time, like [`write_plan`]: a large document
/// has tens of thousands of parts and a `Value` tree of them costs far more
/// than their text.
pub(crate) fn export_html_json(export: &vellora_md::html::HtmlExport) -> String {
  use vellora_md::html::Part;
  let mut out = String::from("{\"ok\":true,\"title\":");
  out.push_str(&json!(export.title).to_string());
  out.push_str(",\"blockedImages\":");
  out.push_str(&export.blocked_images.to_string());
  out.push_str(",\"parts\":[");
  for (index, part) in export.parts.iter().enumerate() {
    if index > 0 {
      out.push(',');
    }
    let value = match part {
      Part::Html(html) => json!({ "html": html }),
      Part::Math { tex, display } => json!({ "math": tex, "display": display }),
      Part::Code { text, language } => json!({ "code": text, "language": language }),
      Part::Image { src, alt, title } => json!({ "image": src, "alt": alt, "title": title }),
      Part::ImageSource(src) => json!({ "image": src, "attribute": true }),
      Part::ImageSourceSet(candidates) => json!({ "srcset": candidates }),
    };
    out.push_str(&value.to_string());
  }
  out.push_str("]}");
  out
}

/// Characters of `text` in UTF-16 code units, the unit Qt strings count in.
pub(crate) fn utf16_len(text: &str) -> usize {
  text.encode_utf16().count()
}
