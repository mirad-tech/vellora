//! C ABI bridge for the Qt shell.
//!
//! Every function returns a heap-allocated UTF-8 JSON string that the caller
//! must release with [`vellora_free`]. The Qt layer renders from this neutral
//! plan; it never parses Markdown or touches the filesystem itself, so the same
//! path, size and protocol rules apply as in the tested core.

use std::ffi::{c_char, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};

use serde_json::{json, Value};
use vellora_core::session::{self, DiskDelete, SessionState};
use vellora_core::types::{CommandResult, DocumentPayload};
use vellora_core::{file_access, i18n, image_access, rename};
use vellora_md::{document_line_ending, Alignment, Block, Document, Inline, Table};

static SESSION: std::sync::OnceLock<SessionState> = std::sync::OnceLock::new();

fn state() -> &'static SessionState {
  SESSION.get_or_init(SessionState::default)
}

fn str_to_c(text: String) -> *mut c_char {
  CString::new(text).map(CString::into_raw).unwrap_or(std::ptr::null_mut())
}

fn into_c_string(value: Value) -> *mut c_char {
  str_to_c(value.to_string())
}

/// Reads a NUL-terminated argument as strict UTF-8. Null reads as empty. Text
/// that is not valid UTF-8 is refused with `INVALID_ARGUMENT` rather than
/// replaced with U+FFFD, which would silently change a path or the content.
unsafe fn from_c(value: *const c_char) -> Result<String, Value> {
  if value.is_null() {
    return Ok(String::new());
  }
  CStr::from_ptr(value)
    .to_str()
    .map(str::to_owned)
    .map_err(|_| error_json("INVALID_ARGUMENT", "argument is not valid UTF-8"))
}

/// `from_c` inside a bridge closure: returns its error response on failure.
macro_rules! c_arg {
  ($value:expr) => {
    match unsafe { from_c($value) } {
      Ok(text) => text,
      Err(error) => return error,
    }
  };
}

/// `from_c_len` inside a bridge closure: returns its error response on failure.
macro_rules! c_arg_len {
  ($value:expr, $len:expr) => {
    match unsafe { from_c_len($value, $len) } {
      Ok(text) => text,
      Err(error) => return error,
    }
  };
}

fn command_json<T: serde::Serialize>(result: CommandResult<T>) -> Value {
  serde_json::to_value(result).unwrap_or_else(|_| error_json("SERIALIZE_ERROR", "failed to serialize result"))
}

fn document_plan_response(result: CommandResult<DocumentPayload>) -> (Value, Option<Document>) {
  match result {
    CommandResult::Ok { data, .. } => {
      let document = vellora_md::parse(&data.document.content);
      let reply = json!({
        "ok": true,
        "document": data.document,
        "lineEnding": document_line_ending(&data.document.content),
      });
      (reply, Some(document))
    }
    CommandResult::Err { code, message, .. } => (error_json(&code, &message), None),
  }
}

/// Reads `len` bytes of strict UTF-8 document text. Unlike [`from_c`], an
/// embedded NUL is content, not a terminator: U+0000 is valid UTF-8, the core
/// opens such files and the outbound JSON keeps it, so inbound text must too.
unsafe fn from_c_len(value: *const u8, len: usize) -> Result<String, Value> {
  if len == 0 {
    return Ok(String::new());
  }
  if value.is_null() {
    return Err(error_json("INVALID_ARGUMENT", "null buffer with a nonzero length"));
  }
  let bytes = unsafe { std::slice::from_raw_parts(value, len) };
  std::str::from_utf8(bytes)
    .map(str::to_owned)
    .map_err(|_| error_json("INVALID_ARGUMENT", "document text is not valid UTF-8"))
}

fn error_json(code: &str, message: &str) -> Value {
  json!({ "ok": false, "code": code, "message": message })
}

fn guarded(f: impl FnOnce() -> Value) -> *mut c_char {
  let result =
    catch_unwind(AssertUnwindSafe(f)).unwrap_or_else(|_| error_json("PANIC", "native bridge failed"));
  into_c_string(result)
}

/// [`guarded`] for replies that carry a plan: `f` returns the reply without it
/// and the parsed document, and the plan is written straight into the reply
/// text as `"plan"` (see [`write_plan`]), never held as a `Value` tree.
fn guarded_with_plan(f: impl FnOnce() -> Result<(Value, Option<Document>), Value>) -> *mut c_char {
  let text = catch_unwind(AssertUnwindSafe(|| {
    let (reply, document) = match f() {
      Ok(pair) => pair,
      Err(error) => (error, None),
    };
    let mut text = reply.to_string();
    if let (Some(document), Some(b'}')) = (document, text.as_bytes().last()) {
      text.pop();
      if !text.ends_with('{') {
        text.push(',');
      }
      text.push_str("\"plan\":");
      write_plan(&document, &mut text);
      text.push('}');
    }
    text
  }))
  .unwrap_or_else(|_| error_json("PANIC", "native bridge failed").to_string());
  str_to_c(text)
}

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

fn runs_json(inlines: &[Inline]) -> Value {
  let mut runs = Vec::new();
  for inline in inlines {
    match inline {
      Inline::Text { text, marks } | Inline::Code { text, marks } => {
        let mut run = json!({
          "kind": if matches!(inline, Inline::Code { .. }) { "code" } else { "text" },
          "text": text,
        });
        insert_marks(&mut run, marks);
        runs.push(run);
      }
      Inline::Math { tex, display, source, marks } => {
        let mut run = json!({ "kind": "math", "tex": tex, "display": display, "source": source });
        insert_marks(&mut run, marks);
        runs.push(run);
      }
      Inline::HardBreak { marks } | Inline::SoftBreak { marks } => {
        let mut run = json!({
          "kind": if matches!(inline, Inline::HardBreak { .. }) { "hardBreak" } else { "softBreak" },
        });
        insert_marks(&mut run, marks);
        runs.push(run);
      }
      Inline::Image { src, alt, title, marks, alt_source, reference } => runs.push(json!({
        "kind": "image",
        "src": src,
        "alt": alt,
        "title": title,
        "link": marks.link.as_ref().map(link_json),
        "altSource": alt_source.as_ref().map(|saved| &saved.source),
        "altOriginal": alt_source.as_ref().map(|saved| &saved.original),
        "reference": reference.as_ref().map(reference_json),
      })),
    }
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
  let mut blocks: Vec<Value> = preview.blocks.iter().map(|block| block_json(block, 0)).collect();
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
  if !preview.pictures.is_empty() {
    for block in &mut blocks {
      annotate_pictures(block, &preview.pictures, 0);
    }
  }
  Value::Array(blocks)
}

fn annotate_pictures(value: &mut Value, pictures: &[vellora_md::preview::Picture], depth: usize) {
  if depth > MAX_JSON_DEPTH {
    return;
  }
  match value {
    Value::Object(map) => {
      if map.get("kind").and_then(Value::as_str) == Some("image") {
        let src = map.get("src").and_then(Value::as_str).unwrap_or("").to_string();
        if let Some(picture) = pictures.iter().find(|p| p.src == src) {
          if let Some(dark) = &picture.dark {
            map.insert("srcDark".to_string(), json!(dark));
          }
          if let Some(light) = &picture.light {
            map.insert("srcLight".to_string(), json!(light));
          }
        }
        return;
      }
      for child in map.values_mut() {
        annotate_pictures(child, pictures, depth + 1);
      }
    }
    Value::Array(items) => {
      for item in items {
        annotate_pictures(item, pictures, depth + 1);
      }
    }
    _ => {}
  }
}

// The parser keeps structured blocks within `MAX_NESTING_DEPTH` containers
// (deeper ones stay `RawSource`), and HTML previews are limited to 64 open
// elements. Every recursive walk below still stops at a fixed depth, so no
// `Block` or plan value can grow the stack of the Qt worker thread unbounded.
const MAX_BLOCK_DEPTH: usize = vellora_md::parse::MAX_NESTING_DEPTH * 2;
// A block level adds at most three JSON levels (object, items, item).
const MAX_JSON_DEPTH: usize = MAX_BLOCK_DEPTH * 3 + 8;

fn blocks_json(blocks: &[Block], depth: usize) -> Value {
  Value::Array(blocks.iter().map(|block| block_json(block, depth)).collect())
}

fn block_json(block: &Block, depth: usize) -> Value {
  if depth > MAX_BLOCK_DEPTH {
    return json!({ "type": "raw", "text": "" });
  }
  let depth = depth + 1;
  match block {
    Block::Paragraph(inlines) => json!({ "type": "paragraph", "runs": runs_json(inlines) }),
    Block::Heading { level, content } => {
      json!({ "type": "heading", "level": level, "runs": runs_json(content) })
    }
    Block::BlockQuote(blocks) => json!({ "type": "quote", "blocks": blocks_json(blocks, depth) }),
    Block::List(list) => json!({
      "type": "list",
      "ordered": list.ordered,
      "start": list.start,
      "delimiter": list.delimiter.to_string(),
      "items": Value::Array(list.items.iter().map(|item| blocks_json(item, depth)).collect()),
      "tasks": list.tasks,
      "loose": list.loose,
    }),
    Block::Table(table) => table_json(table),
    Block::CodeBlock { language, text } => {
      json!({ "type": "code", "language": language, "text": text })
    }
    Block::HorizontalRule => json!({ "type": "hr" }),
    Block::RawSource(text) => json!({ "type": "raw", "text": text }),
  }
}

fn table_json(table: &Table) -> Value {
  json!({
    "type": "table",
    "headerIsBody": table.header_is_body,
    "cellHeaders": table.cell_headers.iter().map(|row| row.iter().map(|cell|
      json!({ "header": cell.header, "scope": cell.scope.as_str() })).collect::<Vec<_>>()).collect::<Vec<_>>(),
    "spans": table.spans.iter().map(|row| row.iter().map(|(colspan, rowspan)|
      json!({ "colspan": colspan, "rowspan": rowspan })).collect::<Vec<_>>()).collect::<Vec<_>>(),
    "align": Value::Array(table.align.iter().map(|a| json!(a.as_str())).collect()),
    "header": Value::Array(table.header.iter().map(|cell| runs_json(cell)).collect()),
    "rows": Value::Array(
      table.rows.iter().map(|row| {
        Value::Array(row.iter().map(|cell| runs_json(cell)).collect())
      }).collect()
    ),
  })
}

#[cfg(test)]
fn plan_json(document: &Document) -> Value {
  let mut blocks = Vec::new();
  let outline = plan_blocks(document, |block| blocks.push(block));
  json!({ "blocks": blocks, "outline": outline })
}

/// Appends the same JSON as `plan_json(document).to_string()` to `out`, one
/// block at a time. A `Value` object costs a whole B-tree node (~600 bytes)
/// however few keys it has, so building the full tree first took ~100 MB for a
/// 1.2 MB document, on top of the text; now only one block's tree exists at a
/// time.
fn write_plan(document: &Document, out: &mut String) {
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
fn plan_blocks(document: &Document, mut emit: impl FnMut(Value)) -> Vec<Value> {
  let source: String = document.segments.iter().map(|s| s.source.as_str()).collect();
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  let previews = document
    .segments
    .iter()
    .any(|s| matches!(s.block, Block::RawSource(_)))
    .then(|| vellora_md::preview::PreviewContext::new(&source));
  let mut outline_items = Vec::new();
  let mut source_base = 0usize;
  // Open wrapper tags (`<div align="center">` on its own) and their alignment.
  let mut wrappers: Vec<(String, Option<String>)> = Vec::new();
  // A flat block list keeps the Qt renderer simple, but every block carries the
  // segment it came from and that segment's retained source: the editor splices
  // edits back by segment so untouched bytes never go through a serializer.
  for (index, segment) in document.segments.iter().enumerate() {
    let segment_source = segment.source.replace("\r\n", "\n").replace('\r', "\n");
    let mut headings = Vec::new();
    let mut value = block_json(&segment.block, 0);
    if let Value::Object(map) = &mut value {
      map.insert("segment".to_string(), json!(index));
      map.insert("source".to_string(), json!(segment.source));
      let wrapper = match &segment.block {
        Block::RawSource(_) => vellora_md::parse::wrapper_tags(&segment_source),
        _ => None,
      };
      if let Some(align) = wrapper_alignment(&wrappers) {
        // Paragraphs, headings and HTML blocks only: a table's "align" is
        // its column alignment, kept for serialization.
        if wrapper.is_none() && aligns_as_block(map) {
          map.insert("align".to_string(), json!(align));
        }
      }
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
      }
      if let Block::RawSource(_) = &segment.block {
        if index == 0 && is_front_matter(&segment_source) {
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
            collect_outline_headings(block, &mut headings, 0);
          }
          map.insert(
            "preview".to_string(),
            json!({ "blocks": preview_blocks_json(&preview), "limited": preview.limited }),
          );
        }
      }
    }
    if !matches!(segment.block, Block::RawSource(_)) {
      collect_outline_headings(&segment.block, &mut headings, 0);
    }
    let offsets =
      if headings.is_empty() { Vec::new() } else { vellora_md::outline::heading_offsets(&segment_source) };
    let mut offsets = offsets.into_iter();
    for (level, text) in headings {
      if let Some((_, offset)) = offsets.find(|(candidate, _)| *candidate == level) {
        outline_items.push((level, text, source_base + offset));
      }
    }
    source_base += segment_source.len();
    emit(value);
  }
  let mut previous = 0usize;
  let mut utf16 = 0usize;
  outline_items
    .into_iter()
    .map(|(level, text, offset)| {
      if offset >= previous {
        utf16 += normalized[previous..offset].encode_utf16().count();
      } else {
        utf16 = normalized[..offset].encode_utf16().count();
      }
      previous = offset;
      json!({ "level": level, "text": text, "sourceOffset": utf16 })
    })
    .collect()
}

fn is_front_matter(segment_source: &str) -> bool {
  let lines: Vec<&str> = segment_source.split('\n').collect();
  vellora_md::parse::is_yaml_frontmatter(&lines)
}

fn collect_outline_headings(block: &Block, result: &mut Vec<(u8, String)>, depth: usize) {
  if depth > MAX_BLOCK_DEPTH {
    return;
  }
  match block {
    Block::Heading { level, .. } => result.push((*level, block.plain_text().trim().to_string())),
    Block::BlockQuote(children) => {
      for child in children {
        collect_outline_headings(child, result, depth + 1);
      }
    }
    Block::List(list) => {
      for item in &list.items {
        for child in item {
          collect_outline_headings(child, result, depth + 1);
        }
      }
    }
    _ => {}
  }
}

#[no_mangle]
pub extern "C" fn vellora_version() -> *mut c_char {
  into_c_string(json!({ "ok": true, "version": env!("CARGO_PKG_VERSION") }))
}

/// Sets the language of every user-facing message the core returns, for the
/// whole process: `"zh"` (any `zh-*`) for Simplified Chinese, the default, or
/// `"en"` (any `en-*`) for English. Codes never change. Returns
/// `{ok, language}`; an unknown tag fails with `INVALID_ARGUMENT` and changes
/// nothing.
///
/// # Safety
///
/// `tag` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_set_language(tag: *const c_char) -> *mut c_char {
  guarded(|| {
    let tag = c_arg!(tag);
    match i18n::Language::from_tag(&tag) {
      Some(language) => {
        i18n::set_language(language);
        json!({ "ok": true, "language": language.tag() })
      }
      None => error_json("INVALID_ARGUMENT", "unknown language tag"),
    }
  })
}

/// Releases a heap-allocated C string previously returned by a `vellora_*` bridge function.
///
/// # Safety
///
/// `pointer` must either be null or be a non-freed pointer originally returned by
/// this crate's C string bridge functions.
#[no_mangle]
pub unsafe extern "C" fn vellora_free(pointer: *mut c_char) {
  if pointer.is_null() {
    return;
  }
  drop(unsafe { CString::from_raw(pointer) });
}

/// Opens a Markdown file and returns `{ok, document, plan, lineEnding}`.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_open(path: *const c_char) -> *mut c_char {
  guarded_with_plan(|| {
    let path = unsafe { from_c(path) }?;
    let result = file_access::read_markdown_file(&path);
    session::remember_opened(state(), &result);
    Ok(document_plan_response(result))
  })
}

/// Length-delimited Markdown plan builder: every byte of `content` is document text.
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when `content_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_plan_n(content: *const u8, content_len: usize) -> *mut c_char {
  guarded_with_plan(|| {
    let content = unsafe { from_c_len(content, content_len) }?;
    Ok((json!({ "ok": true }), Some(vellora_md::parse(&content))))
  })
}

/// Saves through the session; `token` may be empty for a first attempt.
/// Every byte of `content` is written, including U+0000; invalid UTF-8 is rejected
/// with `INVALID_ARGUMENT` instead of being replaced.
///
/// # Safety
///
/// `path` and `token` must each either be null or point to a valid NUL-terminated C
/// string. `content` must point to `content_len` readable bytes, or be null when
/// `content_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_save_n(
  path: *const c_char,
  content: *const u8,
  content_len: usize,
  token: *const c_char,
) -> *mut c_char {
  guarded(|| {
    let content = c_arg_len!(content, content_len);
    let path = c_arg!(path);
    let token = c_arg!(token);
    let token = (!token.is_empty()).then_some(token);
    command_json(session::save_document_session(state(), &path, &content, token.as_deref()))
  })
}

/// Length-delimited pure text splice for editor draft collection. `edits` stays a
/// C string: it is JSON, whose encoder escapes U+0000, so only the draft itself
/// needs an explicit length.
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when `content_len`
/// is 0. `edits` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_splice_text_n(
  content: *const u8,
  content_len: usize,
  edits: *const c_char,
) -> *mut c_char {
  guarded(|| {
    let content = c_arg_len!(content, content_len);
    let raw = c_arg!(edits);
    splice_json_impl(&content, &raw)
  })
}

fn splice_json_impl(content: &str, raw: &str) -> Value {
  let Ok(Value::Array(items)) = serde_json::from_str::<Value>(raw) else {
    return error_json("BAD_EDITS", "edits must be a JSON array");
  };
  let mut list = Vec::with_capacity(items.len());
  for item in &items {
    let Some(index) = item.get("index").and_then(Value::as_u64).and_then(|v| usize::try_from(v).ok()) else {
      return error_json("BAD_EDITS", "each edit requires a nonnegative integer index");
    };
    let Some(markdown) = item.get("markdown").and_then(Value::as_str) else {
      return error_json("BAD_EDITS", "each edit requires a markdown string");
    };
    list.push((index, markdown.to_string()));
  }
  match vellora_md::splice_markdown(content, &list) {
    Ok(result) => json!({ "ok": true, "content": result, "applied": list.len() }),
    Err(message) => error_json("BAD_EDITS", message),
  }
}

/// Validates and resolves a local image against the open document.
///
/// # Safety
///
/// `document_path` and `src` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_image(document_path: *const c_char, src: *const c_char) -> *mut c_char {
  guarded(|| {
    let document_path = c_arg!(document_path);
    let src = c_arg!(src);
    match image_access::authorize_local_image(&document_path, &src, None) {
      CommandResult::Ok { data, .. } => json!({
        "ok": true,
        "path": data.path.to_string_lossy(),
        "mime": data.mime,
        "bytes": data.size,
        "modifiedAt": data.modified_at,
      }),
      CommandResult::Err { code, message, .. } => error_json(&code, &message),
    }
  })
}

/// Queries validated metadata `{ok, size, modifiedAt}` for a local image without
/// reading payload bytes or returning a filesystem path.
///
/// # Safety
///
/// `document_path` and `src` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_image_stat(document_path: *const c_char, src: *const c_char) -> *mut c_char {
  guarded(|| {
    let document_path = c_arg!(document_path);
    let src = c_arg!(src);
    match image_access::authorize_local_image(&document_path, &src, None) {
      CommandResult::Ok { data, .. } => json!({
        "ok": true,
        "size": data.size,
        "modifiedAt": data.modified_at,
      }),
      CommandResult::Err { code, message, .. } => error_json(&code, &message),
    }
  })
}

/// Reads validated owned image bytes directly without base64 or JSON string encoding.
/// Decoders must consume the returned buffer rather than reopening a pathname returned
/// by the metadata endpoint. The returned JSON status `{ok, code?, message?, mime, size, modifiedAt}`
/// never includes a filesystem path.
///
/// # Safety
///
/// `document_path` and `src` must each either be null or point to a valid NUL-terminated C string.
/// When non-null, `data` and `len` must point to writable locations; any non-null `*data`
/// written on success must be released once with [`vellora_free_bytes`].
#[no_mangle]
pub unsafe extern "C" fn vellora_image_read(
  document_path: *const c_char,
  src: *const c_char,
  data: *mut *mut u8,
  len: *mut usize,
) -> *mut c_char {
  if !data.is_null() {
    unsafe { *data = std::ptr::null_mut() };
  }
  if !len.is_null() {
    unsafe { *len = 0 };
  }
  guarded(|| {
    if data.is_null() || len.is_null() {
      return error_json("INVALID_ARGUMENT", "output buffer pointers must not be null");
    }
    let document_path = c_arg!(document_path);
    let src = c_arg!(src);
    match image_access::read_local_image(&document_path, &src, None) {
      CommandResult::Ok { data: resolved, .. } => {
        let boxed = resolved.bytes.into_boxed_slice();
        let byte_len = boxed.len();
        if !boxed.is_empty() {
          let raw = Box::into_raw(boxed) as *mut u8;
          unsafe {
            *data = raw;
            *len = byte_len;
          }
        }
        json!({
          "ok": true,
          "mime": resolved.mime,
          "size": byte_len,
          "modifiedAt": resolved.modified_at,
        })
      }
      CommandResult::Err { code, message, .. } => error_json(&code, &message),
    }
  })
}

/// Releases a raw byte buffer previously allocated by [`vellora_image_read`].
///
/// # Safety
///
/// Either `data` is null / `len` is zero, or `(data, len)` must exactly match a
/// non-freed allocation produced by [`vellora_image_read`].
#[no_mangle]
pub unsafe extern "C" fn vellora_free_bytes(data: *mut u8, len: usize) {
  if data.is_null() || len == 0 {
    return;
  }
  let slice = unsafe { std::slice::from_raw_parts_mut(data, len) };
  drop(unsafe { Box::from_raw(slice) });
}

/// Link inspection: relative Markdown or an external http(s) URL.
///
/// # Safety
///
/// `document_path` and `href` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_inspect_link(
  document_path: *const c_char,
  href: *const c_char,
) -> *mut c_char {
  guarded(|| {
    let document_path = c_arg!(document_path);
    let href = c_arg!(href);
    command_json(session::inspect_link_session(state(), &document_path, &href))
  })
}

/// Opens a local Markdown link, switching the session on success.
///
/// # Safety
///
/// `document_path` and `href` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_open_link(document_path: *const c_char, href: *const c_char) -> *mut c_char {
  guarded_with_plan(|| {
    let (document_path, href) = (unsafe { from_c(document_path) }?, unsafe { from_c(href) }?);
    Ok(document_plan_response(session::open_link_session(state(), &document_path, &href)))
  })
}

/// Renames a Markdown file or a folder in place, never replacing an existing entry.
/// Returns `{ok, path, name, isDir, sessionPath}`; `sessionPath` is the open
/// document's new path when the rename moved it, otherwise null.
///
/// # Safety
///
/// `path` and `new_name` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_rename(path: *const c_char, new_name: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let new_name = c_arg!(new_name);
    command_json(session::rename_entry_session(state(), &path, &new_name))
  })
}

/// Creates an empty Markdown file in `directory` without replacing anything. An
/// empty `name` picks the first free "未命名.md", "未命名 2.md", ... (in English,
/// "Untitled.md", "Untitled 2.md", ...). Returns
/// `{ok, path, name, realPath}`: `path` keeps the folder as given, links included;
/// `realPath` is the same file as an opened document reports it.
///
/// # Safety
///
/// `directory` and `name` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_create_markdown(
  directory: *const c_char,
  name: *const c_char,
) -> *mut c_char {
  guarded(|| {
    let directory = c_arg!(directory);
    let name = c_arg!(name);
    command_json(rename::create_markdown_entry(&directory, &name))
  })
}

/// Removes a Markdown file only while it is still an empty regular file. Used for
/// a new file the user abandoned; anything with content is kept. Returns `{ok}`.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_remove_empty_markdown(path: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    command_json(rename::remove_empty_markdown(&path))
  })
}

// ------------------------------------------------------------- wiki links

/// Characters of `text` in UTF-16 code units, the unit Qt strings count in.
fn utf16_len(text: &str) -> usize {
  text.encode_utf16().count()
}

/// The line around a link for the backlinks list: up to 30 characters before
/// it and 60 after, trimmed, with `…` where the line was cut. Returns the text
/// and where the link sits in it (UTF-16 start and length).
fn link_context(line: &str, start: usize, end: usize) -> (String, usize, usize) {
  let before: Vec<char> = line[..start].chars().collect();
  let after: Vec<char> = line[end..].chars().collect();
  let lead_cut = before.len() > 30;
  let tail_cut = after.len() > 60;
  let mut lead: String = before[before.len().saturating_sub(30)..].iter().collect();
  let mut tail: String = after[..after.len().min(60)].iter().collect();
  if lead_cut {
    lead.insert(0, '…');
  } else {
    lead = lead.trim_start().to_string();
  }
  if tail_cut {
    tail.push('…');
  } else {
    tail = tail.trim_end().to_string();
  }
  let link = &line[start..end];
  (format!("{lead}{link}{tail}"), utf16_len(&lead), utf16_len(link))
}

fn wiki_scan_json(content: &str) -> Value {
  let (occurrences, headings) = vellora_md::wikilink::scan(content);
  let line_starts: Vec<usize> =
    std::iter::once(0).chain(content.match_indices('\n').map(|(at, _)| at + 1)).collect();
  let links: Vec<Value> = occurrences
    .iter()
    .map(|link| {
      let line_start = line_starts.partition_point(|s| *s <= link.range.start).saturating_sub(1);
      let from = line_starts[line_start];
      let to = line_starts.get(line_start + 1).copied().unwrap_or(content.len());
      let line = content[from..to].trim_end_matches(['\n', '\r']);
      let start = link.range.start - from;
      let end = (link.range.end - from).min(line.len());
      let (context, context_start, context_length) = link_context(line, start, end);
      json!({
        "id": link.id,
        "line": link.line,
        "column": utf16_len(&line[..start]),
        "note": link.target.note,
        "heading": link.target.heading,
        "alias": link.target.alias,
        "display": link.target.display(&link.inner),
        "context": context,
        "contextStart": context_start,
        "contextLength": context_length,
      })
    })
    .collect();
  json!({ "ok": true, "links": links, "headings": headings })
}

/// The wiki links and headings of a Markdown text (an open document's draft):
/// `{ok, links: [{id, line, column, note, heading, alias, display, context,
/// contextStart, contextLength}], headings}`.
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when `content_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_wiki_scan_n(content: *const u8, content_len: usize) -> *mut c_char {
  guarded(|| {
    let content = c_arg_len!(content, content_len);
    wiki_scan_json(&content)
  })
}

/// Every Markdown file under a folder for the wiki link index:
/// `{ok, root, files: [{path, modifiedAt, size}], truncated}`.
///
/// # Safety
///
/// `root` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_wiki_list(root: *const c_char) -> *mut c_char {
  guarded(|| {
    let root = c_arg!(root);
    command_json(vellora_core::wiki_folder::list_markdown_files(&root))
  })
}

/// Reads one file for the index: `{ok, path, modifiedAt, size, links, headings}`
/// (the links as `vellora_wiki_scan_n` lists them; the text itself is not returned).
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_wiki_read(path: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    match vellora_core::wiki_folder::read_text_file(&path) {
      CommandResult::Ok { data, .. } => {
        let mut reply = wiki_scan_json(&data.content);
        reply["path"] = json!(data.path);
        reply["modifiedAt"] = json!(data.modified_at);
        reply["size"] = json!(data.size);
        reply
      }
      CommandResult::Err { code, message, .. } => error_json(&code, &message),
    }
  })
}

/// `[{id, note, target}]`: point the link with this id, while it still names
/// `note` (compared without case), at `target`.
fn wiki_edits(content: &str, raw: &str) -> Result<Vec<(usize, String)>, Value> {
  let Ok(Value::Array(items)) = serde_json::from_str::<Value>(raw) else {
    return Err(error_json("BAD_EDITS", "edits must be a JSON array"));
  };
  let (occurrences, _) = vellora_md::wikilink::scan(content);
  let mut edits = Vec::with_capacity(items.len());
  for item in &items {
    let (Some(id), Some(note), Some(target)) = (
      item.get("id").and_then(Value::as_u64).and_then(|v| usize::try_from(v).ok()),
      item.get("note").and_then(Value::as_str),
      item.get("target").and_then(Value::as_str),
    ) else {
      return Err(error_json("BAD_EDITS", "each edit requires id, note and target"));
    };
    let current = occurrences.iter().find(|o| o.id == id);
    if current.is_some_and(|o| o.target.note.to_lowercase() == note.to_lowercase()) {
      edits.push((id, target.to_string()));
    }
  }
  Ok(edits)
}

/// Rewrites wiki links in a text (the open document's draft):
/// `{ok, content, changed}`.
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when
/// `content_len` is 0. `edits` must either be null or point to a valid
/// NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_wiki_rewrite_n(
  content: *const u8,
  content_len: usize,
  edits: *const c_char,
) -> *mut c_char {
  guarded(|| {
    let content = c_arg_len!(content, content_len);
    let raw = c_arg!(edits);
    let edits = match wiki_edits(&content, &raw) {
      Ok(edits) => edits,
      Err(error) => return error,
    };
    let (content, changed) = vellora_md::wikilink::rewrite(&content, &edits);
    json!({ "ok": true, "content": content, "changed": changed })
  })
}

/// Rewrites wiki links in a file on disk, replacing it only while it still
/// holds the text just read: `{ok, changed}` or a failure naming why (read-only,
/// in use, changed meanwhile).
///
/// # Safety
///
/// `path` and `edits` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_wiki_rewrite_file(path: *const c_char, edits: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let raw = c_arg!(edits);
    let original = match vellora_core::wiki_folder::read_text_file(&path) {
      CommandResult::Ok { data, .. } => data.content,
      CommandResult::Err { code, message, .. } => return error_json(&code, &message),
    };
    let edits = match wiki_edits(&original, &raw) {
      Ok(edits) => edits,
      Err(error) => return error,
    };
    let (content, changed) = vellora_md::wikilink::rewrite(&original, &edits);
    if changed == 0 {
      return json!({ "ok": true, "changed": 0 });
    }
    match vellora_core::wiki_folder::replace_text_file(&path, &original, &content) {
      CommandResult::Ok { .. } => json!({ "ok": true, "changed": changed }),
      CommandResult::Err { code, message, .. } => error_json(&code, &message),
    }
  })
}

/// A link or image target that resolves against the document's folder, so a
/// moved document may no longer find it. Anchors, URLs with a scheme, drive and
/// root paths stay valid wherever the document is.
fn is_scheme_char(c: char) -> bool {
  c.is_ascii_alphanumeric() || matches!(c, '+' | '-' | '.')
}

fn is_relative_target(target: &str) -> bool {
  if target.is_empty() || target.starts_with(['#', '/', '\\']) {
    return false;
  }
  let end = target.find(['/', '\\', '?', '#']).unwrap_or(target.len());
  if let Some(colon) = target[..end].find(':') {
    let scheme = &target[..colon];
    // "https:", "mailto:", and a drive letter such as "C:".
    if !scheme.is_empty() && scheme.chars().all(is_scheme_char) {
      return false;
    }
  }
  true
}

fn note_target(target: &str, found: &mut Vec<String>) {
  let target = target.trim();
  let target = target.strip_prefix('<').and_then(|inner| inner.strip_suffix('>')).unwrap_or(target);
  if is_relative_target(target) && !found.iter().any(|seen| seen == target) {
    found.push(target.to_string());
  }
}

fn note_inlines(inlines: &[Inline], found: &mut Vec<String>) {
  for inline in inlines {
    if let Some(link) = &inline.marks().link {
      note_target(&link.href, found);
    }
    if let Inline::Image { src, .. } = inline {
      note_target(src, found);
    }
  }
}

/// `src` and `href` attributes in retained HTML.
fn note_html(source: &str, found: &mut Vec<String>) {
  // ASCII lowering keeps every byte offset, so positions index `source` too.
  let lower = source.to_ascii_lowercase();
  for attribute in [" src=", " href=", "\tsrc=", "\thref=", "\nsrc=", "\nhref="] {
    let mut from = 0;
    while let Some(at) = lower[from..].find(attribute) {
      let start = from + at + attribute.len();
      from = start;
      let rest = &source[start..];
      let value = match rest.chars().next() {
        Some(quote @ ('"' | '\'')) => rest[1..].split(quote).next().unwrap_or(""),
        _ => rest.split(|c: char| c.is_whitespace() || c == '>').next().unwrap_or(""),
      };
      note_target(value, found);
    }
  }
}

fn note_block(block: &Block, found: &mut Vec<String>, depth: usize) {
  if depth > MAX_BLOCK_DEPTH {
    return;
  }
  match block {
    Block::Paragraph(inlines) | Block::Heading { content: inlines, .. } => note_inlines(inlines, found),
    Block::BlockQuote(blocks) => blocks.iter().for_each(|block| note_block(block, found, depth + 1)),
    Block::List(list) => list.items.iter().flatten().for_each(|block| note_block(block, found, depth + 1)),
    Block::Table(table) => {
      table.header.iter().for_each(|cell| note_inlines(cell, found));
      table.rows.iter().flatten().for_each(|cell| note_inlines(cell, found));
    }
    Block::RawSource(source) => note_html(source, found),
    Block::CodeBlock { .. } | Block::HorizontalRule => {}
  }
}

/// Every distinct relative link and image target, in document order.
fn relative_targets(markdown: &str) -> Vec<String> {
  let mut found = Vec::new();
  for segment in &vellora_md::parse(markdown).segments {
    note_block(&segment.block, &mut found, 0);
  }
  found
}

/// Describes moving `path` into `directory` for the warning before it. Returns
/// `{ok, path, name, isDir, target, sameFolder, containsSession,
/// relativeReferences, examples}`; changes nothing. For a file, the relative
/// links and images are counted in `draft` (the open document's unsaved text,
/// used only when the file is that document) or else in the file on disk.
///
/// # Safety
///
/// `path` and `directory` must each either be null or point to a valid
/// NUL-terminated C string; `draft` must be valid for `draft_len` bytes.
#[no_mangle]
pub unsafe extern "C" fn vellora_inspect_move(
  path: *const c_char,
  directory: *const c_char,
  draft: *const u8,
  draft_len: usize,
  has_draft: i32,
) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let directory = c_arg!(directory);
    let draft = if has_draft == 0 { None } else { Some(c_arg_len!(draft, draft_len)) };
    let data = match session::inspect_move_session(state(), &path, &directory) {
      CommandResult::Ok { data, .. } => data,
      CommandResult::Err { code, message, .. } => return error_json(&code, &message),
    };
    // A folder moves with everything it links to inside it.
    let targets = if data.is_dir || data.same_folder {
      Vec::new()
    } else {
      match draft.filter(|_| data.contains_session) {
        Some(text) => relative_targets(&text),
        None => match file_access::read_markdown_file(&data.path) {
          CommandResult::Ok { data: file, .. } => relative_targets(&file.document.content),
          CommandResult::Err { .. } => Vec::new(),
        },
      }
    };
    let mut reply = command_json(CommandResult::success(data));
    reply["relativeReferences"] = json!(targets.len());
    reply["examples"] = json!(targets.iter().take(3).collect::<Vec<_>>());
    reply
  })
}

/// Moves a Markdown file or a folder into `directory` on the same drive, never
/// replacing anything. Returns `{ok, path, name, isDir, sessionPath}` like
/// [`vellora_rename`]; `sessionPath` is the open document's new path if it moved.
///
/// # Safety
///
/// `path` and `directory` must each either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_move_entry(path: *const c_char, directory: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let directory = c_arg!(directory);
    command_json(session::move_entry_session(state(), &path, &directory))
  })
}

/// Deletes an entry for [`vellora_delete_entry`]: `permanent` 0 moves it to the
/// recycle bin, 1 destroys it. Returns 0 when done, 1 when the entry cannot be
/// recycled and nothing changed, and otherwise the failure's HRESULT.
pub type DeleteEntryFn = unsafe extern "C" fn(path: *const c_char, permanent: i32) -> i32;

/// HRESULT for an argument the shell cannot take.
const E_INVALIDARG: i32 = 0x8007_0057_u32 as i32;

/// The shell does not parse `\\?\` paths, so it gets the ordinary spelling.
fn shell_path(path: &std::path::Path) -> String {
  let text = path.to_string_lossy();
  if let Some(rest) = text.strip_prefix(r"\\?\UNC\") {
    return format!(r"\\{rest}");
  }
  text.strip_prefix(r"\\?\").unwrap_or(&text).to_string()
}

/// Describes an entry for the confirmation before deleting it. Returns
/// `{ok, path, name, isDir, containsSession}`; never changes the disk or session.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_inspect_delete(path: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    command_json(session::inspect_delete_session(state(), &path))
  })
}

/// Deletes a Markdown file or a folder through `delete` and closes the session
/// when the open document went with it. Returns `{ok, path, isDir, permanent,
/// closedSession}`, or the code `RECYCLE_UNAVAILABLE` when it cannot be recycled.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string, and
/// `delete` must be safe to call with a NUL-terminated UTF-8 path.
#[no_mangle]
pub unsafe extern "C" fn vellora_delete_entry(
  path: *const c_char,
  permanent: i32,
  delete: Option<DeleteEntryFn>,
) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let delete = match delete {
      Some(delete) => delete,
      None => return error_json("INVALID_ARGUMENT", "missing delete callback"),
    };
    command_json(session::delete_entry_session(state(), &path, permanent != 0, |entry, permanent| {
      let native = match CString::new(shell_path(entry)) {
        Ok(native) => native,
        Err(_) => return DiskDelete::Failed(E_INVALIDARG),
      };
      match unsafe { delete(native.as_ptr(), i32::from(permanent)) } {
        0 => DiskDelete::Deleted,
        1 => DiskDelete::NotRecyclable,
        code => DiskDelete::Failed(code),
      }
    }))
  })
}

/// Reports whether the current session still matches `path`.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn vellora_session_matches(path: *const c_char) -> *mut c_char {
  guarded(|| {
    let path = c_arg!(path);
    let matches = session::require_session_document(state(), &path).is_ok();
    json!({ "ok": true, "matches": matches })
  })
}

#[cfg(test)]
fn read_result(raw: *mut c_char) -> Value {
  assert!(!raw.is_null());
  let result = serde_json::from_str(unsafe { CStr::from_ptr(raw) }.to_str().unwrap()).unwrap();
  unsafe { vellora_free(raw) };
  result
}

#[cfg(test)]
fn unique_temp_path(prefix: &str) -> std::path::PathBuf {
  std::env::temp_dir().join(format!(
    "{prefix}-{}-{}",
    std::process::id(),
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
  ))
}

#[cfg(test)]
mod tests {
  #[test]
  fn task_leading_marks_survive_plan() {
    let source = "- [ ] **bold** `code` end\n  - [x] **nested *marks***\n";
    let document = vellora_md::parse(source);
    let plan = plan_json(&document);
    let runs = &plan["blocks"][0]["items"][0][0]["runs"];
    assert_eq!(runs[0]["text"], "bold");
    assert_eq!(runs[0]["bold"], true);
    assert!(runs.as_array().unwrap().iter().any(|r| r["text"] == "code" && r["kind"] == "code"));
    let nested = &plan["blocks"][0]["items"][0][1]["items"][0][0]["runs"];
    assert_eq!(nested[0]["text"], "nested ");
    assert_eq!(nested[0]["bold"], true);
    assert_eq!(nested[1]["text"], "marks");
    assert_eq!(nested[1]["bold"], true);
    assert_eq!(nested[1]["italic"], true);
  }

  #[test]
  fn structured_task_plan_aligns_states_and_keeps_source() {
    let source = "- [ ] todo `code`\n- normal\n- [X] done\n  1. [x] child [link](https://example.com)\n";
    let plan = plan_json(&vellora_md::parse(source));
    let list = &plan["blocks"][0];
    assert_eq!(list["type"], "list");
    assert_eq!(list["tasks"], json!([false, null, true]));
    assert_eq!(list["source"], source);
    assert_eq!(list["items"][2][1]["tasks"], json!([true]));
    assert_eq!(list["items"][2][1]["ordered"], true);
  }

  use super::*;

  #[test]
  fn wrapper_only_html_is_hidden_and_aligns_the_blocks_it_wraps() {
    let source =
      "<div align=\"center\">\n\n# Title\n\ntext\n\n<p>\n  <img src=\"a.png\" />\n</p>\n\n</div>\n\nafter\n";
    let plan = plan_json(&vellora_md::parse(source));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["hidden"], true, "{plan}");
    assert_eq!(blocks[1]["align"], "center");
    assert_eq!(blocks[2]["align"], "center");
    assert_eq!(blocks[3]["type"], "raw");
    assert!(blocks[3]["hidden"] != true);
    assert_eq!(blocks[3]["align"], "center");
    assert_eq!(blocks[4]["hidden"], true);
    assert!(blocks[5].get("align").is_none(), "{plan}");
    let table =
      plan_json(&vellora_md::parse("<div align=\"center\">\n\n| a | b |\n|:-:|--:|\n| 1 | 2 |\n\n</div>\n"));
    assert_eq!(table["blocks"][1]["align"], json!(["center", "right"]), "{table}");
    for text in ["<div>text</div>\n", "<div><img src=a.png></div>\n", "<br>\n"] {
      let plan = plan_json(&vellora_md::parse(text));
      assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b["hidden"] != true), "{text}: {plan}");
    }
  }

  #[test]
  fn raw_previews_carry_alignment_and_picture_theme_sources() {
    let source = "<p align=\"center\">\n<picture>\n<source media=\"(prefers-color-scheme: dark)\" srcset=\"d.webp\" />\n<source media=\"(prefers-color-scheme: light)\" srcset=\"l.webp 1x, l2.webp 2x\" />\n<img src=\"d.webp\" alt=\"hero\" />\n</picture>\n</p>\n";
    let plan = plan_json(&vellora_md::parse(source));
    let preview = &plan["blocks"][0]["preview"]["blocks"][0];
    assert_eq!(preview["align"], "center", "{plan}");
    assert_eq!(preview["runs"].as_array().unwrap().len(), 1, "{plan}");
    let run = &preview["runs"][0];
    assert_eq!(run["kind"], "image", "{plan}");
    assert_eq!(run["srcDark"], "d.webp");
    assert_eq!(run["srcLight"], "l.webp");
  }

  #[test]
  fn nonvisual_definitions_and_comments_are_explicit_but_unknown_raw_is_not_hidden() {
    for source in
      ["[id]: https://example.com/ \"title\"\n", "<!-- note -->\n", "<!-- first\nsecond -->\n\n[id]: /path\n"]
    {
      let plan = plan_json(&vellora_md::parse(source));
      for block in plan["blocks"].as_array().unwrap() {
        assert_eq!(block["hidden"], true, "{source}: {plan}");
        assert!(block["source"].as_str().is_some());
      }
    }
    for source in [
      "<script>hidden by sanitization</script>\n",
      "<!-- unclosed",
      "---\ntitle: metadata\n---\n",
      "<unknown>content</unknown>\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b["hidden"] != true), "{source}: {plan}");
    }
  }

  #[test]
  fn leading_front_matter_is_marked_and_gets_no_markdown_preview() {
    for source in
      ["---\nname: demo\ndescription: text\n---\n\n# Title\n", "\u{feff}---\r\nname: demo\r\n---\r\nbody\r\n"]
    {
      let plan = plan_json(&vellora_md::parse(source));
      let first = &plan["blocks"][0];
      assert_eq!(first["type"], "raw", "{plan}");
      assert_eq!(first["frontMatter"], true, "{plan}");
      assert!(first.get("preview").is_none(), "{plan}");
      assert!(first["hidden"] != true, "{plan}");
      assert!(first["text"].as_str().unwrap().starts_with("---\nname: demo"), "{plan}");
      assert!(
        plan["blocks"].as_array().unwrap().iter().skip(1).all(|b| b.get("frontMatter").is_none()),
        "{plan}"
      );
      // Keys must not reach the outline as setext headings.
      assert!(plan["outline"].as_array().unwrap().iter().all(|o| o["text"] != "name: demo"), "{plan}");
    }
    // Other raw blocks keep their Markdown preview.
    let plan = plan_json(&vellora_md::parse("body\n\n<div>raw</div>\n"));
    assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b.get("frontMatter").is_none()), "{plan}");
    assert!(plan["blocks"][1].get("preview").is_some(), "{plan}");
  }

  #[test]
  fn yaml_shaped_front_matter_is_marked() {
    for source in [
      "---\ntitle: Demo\n---\nbody\n",
      "---\n# a comment\ntitle: Demo\ntags:\n  - one\n- two\n\nempty:\nurl: https://example.com/a:b\n---\n",
      "---\n\"quoted: key\": v\n'it''s': w\n\"\": empty\n...\nbody\n",
      "\u{feff}---\r\ntitle: x\r\n---\r\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      assert_eq!(plan["blocks"][0]["frontMatter"], true, "{source:?} {plan}");
    }
  }

  #[test]
  fn thematic_breaks_around_markdown_are_not_front_matter() {
    for source in [
      "---\n\n# Title\n\nBody\n\n---\n",
      "---\n\ntitle: blank line first\n---\n",
      "---\n# Title\n\nBody\n---\n",
      "---\n> quote: text\n---\n",
      "---\n* item: text\n---\n",
      "---\n[link]: https://example.com\n---\n",
      "---\n`code`: x\n---\n",
      "---\n  indented: first\n---\n",
      "---\n- item\n---\n",
      "---\ntitle: ok\nplain sentence\n---\n",
      "---\nhttps://example.com\n---\n",
      "---\n'open: quote\n---\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      let first = &plan["blocks"][0];
      assert!(first.get("frontMatter").is_none(), "{source:?} {plan}");
      assert!(first.get("preview").is_some(), "{source:?} {plan}");
    }
    // The heading between the breaks stays in the outline and the preview.
    let plan = plan_json(&vellora_md::parse("---\n\n# Title\n\nBody\n\n---\n"));
    assert!(plan["outline"].as_array().unwrap().iter().any(|o| o["text"] == "Title"), "{plan}");
    let preview = plan["blocks"][0]["preview"]["blocks"].to_string();
    assert!(preview.contains("Title") && preview.contains("Body"), "{plan}");
  }

  #[test]
  fn reference_and_image_fidelity_metadata_crosses_bridge() {
    let source = "[**bold** text][Ref] [second][Ref] ![**picture**][image]\n\n[Ref]: https://example.com/ \"title\"\n[image]: sample.png\n";
    let plan = plan_json(&vellora_md::parse(source));
    let runs = plan["blocks"][0]["runs"].as_array().unwrap();
    assert_eq!(plan["blocks"][0]["type"], "paragraph");
    assert_eq!(runs[0]["link"]["reference"]["textSource"], "**bold** text");
    assert_eq!(runs[0]["link"]["reference"]["kind"], "full");
    assert_eq!(runs[0]["link"]["reference"]["label"], "Ref");
    assert_eq!(runs[0]["link"]["reference"]["sourceId"], runs[1]["link"]["reference"]["sourceId"]);
    let next = runs.iter().find(|run| run["text"] == "second").unwrap();
    assert_ne!(runs[0]["link"]["reference"]["sourceId"], next["link"]["reference"]["sourceId"]);
    let image = runs.iter().find(|run| run["kind"] == "image").unwrap();
    assert_eq!(image["alt"], "picture");
    assert_eq!(image["altSource"], "**picture**");
    assert_eq!(image["altOriginal"], "picture");
    assert_eq!(image["reference"]["label"], "image");
  }

  #[test]
  fn plan_marks_bold_and_table_structure() {
    let plan = plan_json(&vellora_md::parse("**bold** and | a |\n\n| c | d |\n| --- | --- |\n| 1 | 2 |\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert!(blocks.iter().any(|b| b["type"] == "table"));
    let paragraph = blocks.iter().find(|b| b["type"] == "paragraph").unwrap();
    assert_eq!(paragraph["runs"][0]["bold"], true);
  }

  #[test]
  fn plan_carries_segment_indices_and_sources() {
    let plan = plan_json(&vellora_md::parse("alpha\n\nbeta\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["segment"], 0);
    assert_eq!(blocks[1]["segment"], 1);
    assert!(blocks[0]["source"].as_str().unwrap().contains("alpha"));
  }

  #[test]
  fn plan_carries_link_targets() {
    let plan = plan_json(&vellora_md::parse("[docs](./a.md)\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["runs"][0]["link"]["href"], "./a.md");
  }

  #[test]
  fn outline_offsets_follow_render_order_and_normalized_utf16_positions() {
    let source = "😀 repeated\r\n\r\n# **repeated**\r\n\r\n> ## [nested][ref]\r\n\r\n[ref]: https://example.com\r\n\r\n<div><h3>HTML😀</h3><script></div><h3>hidden</h3></script><h4>last</h4></div>\r\n";
    let normalized = source.replace("\r\n", "\n");
    let plan = plan_json(&vellora_md::parse(source));
    let outline = plan["outline"].as_array().unwrap();
    assert_eq!(outline.len(), 4, "{outline:?}");
    for (index, (marker, level, title)) in
      [("# **", 1, "repeated"), ("## [", 2, "nested"), ("<h3>", 3, "HTML😀"), ("<h4>", 4, "last")]
        .iter()
        .enumerate()
    {
      let offset = normalized[..normalized.find(marker).unwrap()].encode_utf16().count();
      assert_eq!(outline[index]["level"], *level);
      assert_eq!(outline[index]["text"], *title);
      assert_eq!(outline[index]["sourceOffset"], offset);
    }
  }

  #[test]
  fn raw_plan_previews_keep_source_and_resolve_context_headings() {
    let source = "# [Heading][ref]\n\n[ref]: https://example.com\n\n<div><h2>HTML title</h2><pre><code>copy me</code></pre></div>\n";
    let plan = plan_json(&vellora_md::parse(source));
    let blocks = plan["blocks"].as_array().unwrap();
    let heading = &blocks[0];
    assert_eq!(heading["type"], "heading");
    assert_eq!(heading["source"], "# [Heading][ref]\n");
    assert_eq!(heading["runs"][0]["link"]["href"], "https://example.com");
    assert_eq!(heading["runs"][0]["link"]["reference"]["label"], "ref");
    let html =
      blocks.iter().find(|b| b["text"].as_str().is_some_and(|text| text.starts_with("<div>"))).unwrap();
    assert_eq!(html["preview"]["blocks"][0]["level"], 2);
    assert_eq!(html["preview"]["blocks"][1]["text"], "copy me");
    assert!(html["preview"]["blocks"][0].get("source").is_none());
  }

  #[test]
  fn image_resolution_rejects_traversal() {
    let path = std::ffi::CString::new("C:/notes/a.md").unwrap();
    let src = std::ffi::CString::new("../secret.png").unwrap();
    let raw = unsafe { vellora_image(path.as_ptr(), src.as_ptr()) };
    let text = unsafe { CStr::from_ptr(raw).to_string_lossy().into_owned() };
    unsafe { vellora_free(raw) };
    assert!(text.contains("UNSUPPORTED_IMAGE_SOURCE"), "{text}");
  }

  #[test]
  fn document_with_nul_bytes_round_trips_through_into_c_string() {
    let original = "before\0middle\0after\n";
    let document = vellora_md::parse(original);
    let payload = read_result(into_c_string(json!({
      "ok": true,
      "content": original,
      "plan": plan_json(&document),
    })));
    assert_eq!(payload["ok"], true, "{payload}");
    assert_eq!(payload["content"].as_str(), Some(original));
    assert_eq!(payload["plan"]["blocks"][0]["source"].as_str(), Some(original));
  }

  #[test]
  fn streamed_plan_matches_plan_json() {
    let sources = [
      "",
      "# Title\n\nplain **bold** *it* ~~del~~ `code` [link](./a.md)  \nnext\n",
      "- [x] done\n- [ ] todo\n  - nested\n\n> quote\n\n| a | b |\n|:-|-:|\n| 1 | 2 |\n",
      "<div align=\"center\">\n\n## Centered\n\n</div>\n\n<p>raw <b>html</b></p>\n\n```rust\nfn main() {}\n```\n",
      "before\0middle\0after\n",
    ];
    for source in sources {
      let document = vellora_md::parse(source);
      let mut text = String::new();
      write_plan(&document, &mut text);
      let streamed: Value = serde_json::from_str(&text).unwrap();
      assert_eq!(streamed, plan_json(&document), "{source:?}");
    }
    let reply = read_result(unsafe { vellora_plan_n(sources[1].as_ptr(), sources[1].len()) });
    assert_eq!(reply["ok"], true);
    assert_eq!(reply["plan"], plan_json(&vellora_md::parse(sources[1])));
  }

  #[test]
  fn plain_runs_omit_default_marks() {
    let plan = plan_json(&vellora_md::parse("plain **bold**\n"));
    let runs = plan["blocks"][0]["runs"].as_array().unwrap();
    assert_eq!(runs[0], json!({ "kind": "text", "text": "plain " }));
    assert_eq!(runs[1], json!({ "kind": "text", "text": "bold", "bold": true }));
  }

  #[test]
  fn guarded_catches_panic_and_returns_panic_error_json() {
    let parsed = read_result(guarded(|| panic!("simulated bridge panic")));
    assert_eq!(parsed["ok"], false);
    assert_eq!(parsed["code"], "PANIC");
    assert_eq!(parsed["message"], "native bridge failed");
  }
}

#[cfg(test)]
mod language_tests {
  use super::*;

  fn set(tag: Option<&str>) -> Value {
    let tag = tag.map(|tag| CString::new(tag).unwrap());
    read_result(unsafe { vellora_set_language(tag.as_ref().map_or(std::ptr::null(), |tag| tag.as_ptr())) })
  }

  fn create_in(directory: &str) -> Value {
    let directory = CString::new(directory).unwrap();
    let name = CString::new("").unwrap();
    read_result(unsafe { vellora_create_markdown(directory.as_ptr(), name.as_ptr()) })
  }

  // One test changes the process-wide language, so nothing in this binary sees
  // English unexpectedly; no other test here asserts on message text.
  #[test]
  fn set_language_switches_core_messages_and_refuses_unknown_tags() {
    let chinese = create_in("relative");
    assert_eq!(
      (chinese["code"].as_str(), chinese["message"].as_str()),
      (Some("INVALID_ARGUMENT"), Some("路径无效。"))
    );
    assert_eq!(set(Some("en-US")), json!({ "ok": true, "language": "en" }));
    let english = create_in("relative");
    assert_eq!(
      (english["code"].as_str(), english["message"].as_str()),
      (Some("INVALID_ARGUMENT"), Some("Invalid path."))
    );
    for tag in [None, Some(""), Some("ja"), Some("de-DE")] {
      let refused = set(tag);
      assert_eq!(refused["ok"], false, "{tag:?}");
      assert_eq!(refused["code"], "INVALID_ARGUMENT", "{tag:?}");
      assert_eq!(i18n::language(), i18n::Language::English, "{tag:?} must change nothing");
    }
    for tag in ["zh-TW", "zh-Hant", "zh-CN", "zh"] {
      assert_eq!(set(Some(tag)), json!({ "ok": true, "language": "zh" }), "{tag}");
    }
    assert_eq!(i18n::language(), i18n::Language::Chinese);
  }
}

#[cfg(test)]
mod splice_tests {
  use super::*;

  fn splice(source: &str, edits: Value) -> Value {
    let edits = CString::new(edits.to_string()).unwrap();
    read_result(unsafe { vellora_splice_text_n(source.as_ptr(), source.len(), edits.as_ptr()) })
  }

  #[test]
  fn splice_is_pure_repeatable_and_uses_the_explicit_draft() {
    let edits = json!([{"index": 0, "markdown": "new\n\nextra"}]);
    let first = splice("old\n\ntail\n", edits.clone());
    assert_eq!(first["ok"], true);
    assert_eq!(first["content"], "new\n\nextra\n\ntail\n");
    assert_eq!(first, splice("old\n\ntail\n", edits));
    assert_eq!(
      plan_json(&vellora_md::parse(first["content"].as_str().unwrap()))["blocks"].as_array().unwrap().len(),
      3
    );
    let second = splice(first["content"].as_str().unwrap(), json!([{"index":2,"markdown":"TAIL"}]));
    assert_eq!(second["content"], "new\n\nextra\n\nTAIL\n");
  }

  #[test]
  fn malformed_partial_duplicate_and_stale_batches_fail() {
    for edits in [
      json!({}),
      json!([{}]),
      json!([{"index":0}]),
      json!([{"index":-1,"markdown":"x"}]),
      json!([{"index":0.5,"markdown":"x"}]),
      json!([{"index":0,"markdown":null}]),
      json!([{"index":0,"markdown":"x"},{"index":9,"markdown":"y"}]),
      json!([{"index":0,"markdown":"x"},{"index":0,"markdown":"y"}]),
    ] {
      let result = splice("original\n", edits);
      assert_eq!(result["ok"], false, "{result}");
      assert_eq!(result["code"], "BAD_EDITS");
    }
    assert_eq!(splice("original\n", json!([]))["content"], "original\n");
  }

  #[test]
  fn empty_edits_and_source_spelling_are_byte_exact() {
    for source in
      ["", "\n\n", "\r\na\r\n\r\nb\n", "[ref]: https://example.com\r\n", "<script>alert(1)</script>\n"]
    {
      assert_eq!(splice(source, json!([]))["content"], source);
    }
    assert_eq!(splice("only\n", json!([{"index":0,"markdown":""}]))["content"], "");
    assert_eq!(splice("a\n", json!([{"index":0,"markdown":"a\n"}]))["content"], "a\n");
  }
}

#[cfg(test)]
mod session_splice_tests {
  use super::*;

  /// Tests in this module open documents, which switches the one global
  /// session; run them one at a time so a save never sees another's file.
  static SESSION: std::sync::Mutex<()> = std::sync::Mutex::new(());

  #[test]
  fn source_draft_splice_save_reopen_uses_current_bytes() {
    let _session = SESSION.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    let path = unique_temp_path("vellora-splice-test").with_extension("md");
    std::fs::write(&path, "original\n\ntail\n").unwrap();
    let cpath = CString::new(path.to_str().unwrap()).unwrap();
    let opened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
    assert_eq!(opened["ok"], true);
    let cpath = CString::new(opened["document"]["path"].as_str().unwrap()).unwrap();
    let draft = "source first\r\n\r\ninserted\r\n\r\nsource tail\n";
    let result = splice_json_impl(draft, r#"[{"index":1,"markdown":"edited"}]"#);
    let expected = "source first\r\n\r\nedited\r\n\r\nsource tail\n";
    assert_eq!(result["content"], expected);
    let empty = CString::new("").unwrap();
    let saved = read_result(unsafe {
      vellora_save_n(cpath.as_ptr(), expected.as_ptr(), expected.len(), empty.as_ptr())
    });
    assert_eq!(saved["ok"], true, "{saved}");
    assert_eq!(std::fs::read_to_string(&path).unwrap(), expected);
    let reopened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
    assert_eq!(reopened["document"]["content"], expected);
    assert_eq!(reopened["plan"], plan_json(&vellora_md::parse(expected)));
    // U+0000 is document content: the length-delimited save must keep every byte after it.
    let with_nul = "before\0after\n\ntail\n";
    let saved = read_result(unsafe {
      vellora_save_n(cpath.as_ptr(), with_nul.as_ptr(), with_nul.len(), empty.as_ptr())
    });
    assert_eq!(saved["ok"], true, "{saved}");
    assert_eq!(std::fs::read(&path).unwrap(), with_nul.as_bytes());
    let linked = path.with_extension("linked.md");
    std::fs::write(&linked, "linked\r\n\r\nbody\r\n").unwrap();
    let href = CString::new(linked.file_name().unwrap().to_str().unwrap()).unwrap();
    let followed = read_result(unsafe { vellora_open_link(cpath.as_ptr(), href.as_ptr()) });
    assert_eq!(followed["ok"], true, "{followed}");
    assert_eq!(followed["lineEnding"], "\r\n");
    assert_eq!(followed["document"]["content"], "linked\r\n\r\nbody\r\n");
    std::fs::remove_file(&linked).unwrap();
    std::fs::remove_file(&path).unwrap();
  }

  #[test]
  fn deeply_nested_document_opens_plans_and_saves_on_a_one_megabyte_stack() {
    let _session = SESSION.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    let path = unique_temp_path("vellora-deep-test").with_extension("md");
    let source = format!("{} x\n\n{}- a\n\ntail\n", ">".repeat(2000), "> - ".repeat(1000));
    std::fs::write(&path, &source).unwrap();
    let worker_path = path.clone();
    let worker_source = source.clone();
    // The Qt shell opens and plans documents on pool threads whose stack is
    // 1 MiB on Windows; a stack overflow there aborts the whole application.
    std::thread::Builder::new()
      .stack_size(1024 * 1024)
      .spawn(move || {
        let path = worker_path;
        let source = worker_source;
        let cpath = CString::new(path.to_str().unwrap()).unwrap();
        let opened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
        assert_eq!(opened["ok"], true, "{opened}");
        assert_eq!(opened["document"]["content"], source.as_str());
        let blocks = opened["plan"]["blocks"].as_array().unwrap();
        assert_eq!(blocks[0]["type"], "raw");
        assert_eq!(blocks[1]["type"], "raw");
        let shown: String = blocks.iter().map(|block| block["source"].as_str().unwrap()).collect();
        assert_eq!(shown, source);

        let planned = read_result(unsafe { vellora_plan_n(source.as_ptr(), source.len()) });
        assert_eq!(planned["plan"], opened["plan"]);
        let edits = CString::new(r#"[{"index":2,"markdown":"TAIL"}]"#).unwrap();
        let spliced =
          read_result(unsafe { vellora_splice_text_n(source.as_ptr(), source.len(), edits.as_ptr()) });
        let edited = spliced["content"].as_str().unwrap();
        assert_eq!(edited, source.replace("tail", "TAIL"));
        let _ = relative_targets(&source);

        let cpath = CString::new(opened["document"]["path"].as_str().unwrap()).unwrap();
        let empty = CString::new("").unwrap();
        let saved = read_result(unsafe {
          vellora_save_n(cpath.as_ptr(), source.as_ptr(), source.len(), empty.as_ptr())
        });
        assert_eq!(saved["ok"], true, "{saved}");
        assert_eq!(std::fs::read(&path).unwrap(), source.as_bytes());
      })
      .unwrap()
      .join()
      .expect("deeply nested document must not overflow a 1 MiB stack");
    std::fs::remove_file(&path).unwrap();
  }
}

#[cfg(test)]
mod image_read_tests {
  use super::*;

  fn read_raw(path: Option<&str>, src: Option<&str>) -> (Value, Vec<u8>) {
    let path_c = path.map(|p| CString::new(p).unwrap());
    let src_c = src.map(|s| CString::new(s).unwrap());
    let mut data: *mut u8 = std::ptr::null_mut();
    let mut len: usize = 0;
    let status = read_result(unsafe {
      vellora_image_read(
        path_c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        src_c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        &mut data,
        &mut len,
      )
    });
    let bytes = if data.is_null() || len == 0 {
      assert!(data.is_null() && len == 0);
      Vec::new()
    } else {
      unsafe { std::slice::from_raw_parts(data, len) }.to_vec()
    };
    unsafe { vellora_free_bytes(data, len) };
    (status, bytes)
  }

  #[test]
  fn image_read_returns_raw_bytes_without_path_and_revalidates_each_request() {
    let root = unique_temp_path("vellora-image-read");
    std::fs::create_dir(&root).unwrap();
    let doc = root.join("doc.md");
    let image = root.join("pic.gif");
    std::fs::write(&doc, "# doc").unwrap();
    std::fs::write(&image, b"GIF89a").unwrap();

    let (first, bytes) = read_raw(Some(doc.to_str().unwrap()), Some("pic.gif"));
    assert_eq!(first["ok"], true, "{first}");
    assert_eq!(first["mime"], "image/gif");
    assert!(first.get("path").is_none());
    assert!(first.get("dataUrl").is_none());
    assert_eq!(bytes, b"GIF89a");

    std::fs::File::create(&image)
      .unwrap()
      .set_len(image_access::DEFAULT_MAX_MARKDOWN_IMAGE_BYTES + 1)
      .unwrap();
    let (oversized, empty) = read_raw(Some(doc.to_str().unwrap()), Some("pic.gif"));
    assert_eq!(oversized["code"], "IMAGE_TOO_LARGE");
    assert!(empty.is_empty());

    assert_eq!(
      read_raw(Some(doc.to_str().unwrap()), Some("../pic.gif")).0["code"],
      "UNSUPPORTED_IMAGE_SOURCE"
    );
    assert_eq!(
      read_raw(Some(doc.to_str().unwrap()), Some("https://example.com/pic.gif")).0["code"],
      "UNSUPPORTED_IMAGE_SOURCE"
    );

    std::fs::remove_file(&image).unwrap();
    assert_eq!(read_raw(Some(doc.to_str().unwrap()), Some("pic.gif")).0["code"], "IMAGE_NOT_FOUND");

    // Null pointer guards
    assert_eq!(read_raw(None, Some("pic.gif")).0["code"], "INVALID_ARGUMENT");
    assert_eq!(read_raw(Some(doc.to_str().unwrap()), None).0["code"], "INVALID_ARGUMENT");
    let cdoc = CString::new(doc.to_str().unwrap()).unwrap();
    let csrc = CString::new("pic.gif").unwrap();
    let mut len = 99usize;
    let err_null_data = read_result(unsafe {
      vellora_image_read(cdoc.as_ptr(), csrc.as_ptr(), std::ptr::null_mut(), &mut len)
    });
    assert_eq!(len, 0);
    assert_eq!(err_null_data["code"], "INVALID_ARGUMENT");

    std::fs::remove_file(&doc).unwrap();
    std::fs::remove_dir(&root).unwrap();
  }

  #[test]
  fn image_stat_reports_size_and_mtime_without_path() {
    let root = unique_temp_path("vellora-image-stat");
    std::fs::create_dir(&root).unwrap();
    let doc = root.join("doc.md");
    let image = root.join("pic.png");
    std::fs::write(&doc, "# doc").unwrap();
    std::fs::write(&image, b"123456").unwrap();

    let stat_call = |src: &str| -> Value {
      let cdoc = CString::new(doc.to_str().unwrap()).unwrap();
      let csrc = CString::new(src).unwrap();
      read_result(unsafe { vellora_image_stat(cdoc.as_ptr(), csrc.as_ptr()) })
    };

    let first = stat_call("pic.png");
    assert_eq!(first["ok"], true, "{first}");
    assert_eq!(first["size"], 6);
    assert!(!first["modifiedAt"].as_str().unwrap().is_empty());
    assert!(first.get("path").is_none());

    std::fs::write(&image, b"123456789").unwrap();
    let second = stat_call("pic.png");
    assert_eq!(second["ok"], true);
    assert_eq!(second["size"], 9);

    assert_eq!(stat_call("../pic.png")["code"], "UNSUPPORTED_IMAGE_SOURCE");
    std::fs::remove_file(&image).unwrap();
    assert_eq!(stat_call("pic.png")["code"], "IMAGE_NOT_FOUND");
    std::fs::remove_file(&doc).unwrap();
    std::fs::remove_dir(&root).unwrap();
  }
}

#[cfg(test)]
mod length_delimited_tests {
  use super::*;

  #[test]
  fn length_delimited_text_keeps_nul_and_rejects_invalid_utf8() {
    let text = "a\0b\n";
    assert_eq!(unsafe { from_c_len(text.as_ptr(), text.len()) }.unwrap(), text);
    assert_eq!(unsafe { from_c_len(std::ptr::null(), 0) }.unwrap(), "");
    assert!(unsafe { from_c_len(std::ptr::null(), 3) }.is_err());
    let invalid = [b'a', 0xff];
    let error = unsafe { from_c_len(invalid.as_ptr(), invalid.len()) }.unwrap_err();
    assert_eq!(error["code"], "INVALID_ARGUMENT");
  }

  #[test]
  fn nul_terminated_arguments_refuse_invalid_utf8_instead_of_replacing_it() {
    let text = CString::new("caf\u{e9}").unwrap();
    assert_eq!(unsafe { from_c(text.as_ptr()) }.unwrap(), "caf\u{e9}");
    assert_eq!(unsafe { from_c(std::ptr::null()) }.unwrap(), "");
    // Latin-1 "café": lossy conversion used to turn it into "caf\u{fffd}".
    let invalid = CString::new(vec![b'c', b'a', b'f', 0xe9]).unwrap();
    assert_eq!(unsafe { from_c(invalid.as_ptr()) }.unwrap_err()["code"], "INVALID_ARGUMENT");
    // Every bridge call answers with that error and does nothing.
    let opened = read_result(unsafe { vellora_open(invalid.as_ptr()) });
    assert_eq!(opened["code"], "INVALID_ARGUMENT", "{opened}");
  }

  #[test]
  fn plan_and_splice_see_text_after_nul() {
    let text = "first\0tail\n\nsecond\n";
    let plan = read_result(unsafe { vellora_plan_n(text.as_ptr(), text.len()) });
    assert_eq!(plan["ok"], true, "{plan}");
    let sources: String = plan["plan"]["blocks"]
      .as_array()
      .unwrap()
      .iter()
      .map(|block| block["source"].as_str().unwrap_or_default())
      .collect();
    assert_eq!(sources, text);

    let edits = CString::new(r#"[{"index":1,"markdown":"changed"}]"#).unwrap();
    let spliced = read_result(unsafe { vellora_splice_text_n(text.as_ptr(), text.len(), edits.as_ptr()) });
    assert_eq!(spliced["ok"], true, "{spliced}");
    assert_eq!(spliced["content"], "first\0tail\n\nchanged\n");
  }

  #[test]
  fn wiki_scan_lists_links_with_context_and_headings() {
    let source = "# Top\n\nA long line before the link text here [[笔记#标题|别名]] and after.\n\n`[[no]]`\n";
    let reply = wiki_scan_json(source);
    let links = reply["links"].as_array().unwrap();
    assert_eq!(links.len(), 1);
    let link = &links[0];
    assert_eq!(link["note"], "笔记");
    assert_eq!(link["heading"], "标题");
    assert_eq!(link["alias"], "别名");
    assert_eq!(link["display"], "别名");
    assert_eq!(link["line"], 2);
    let context: Vec<u16> = link["context"].as_str().unwrap().encode_utf16().collect();
    let start = link["contextStart"].as_u64().unwrap() as usize;
    let length = link["contextLength"].as_u64().unwrap() as usize;
    assert_eq!(String::from_utf16(&context[start..start + length]).unwrap(), "[[笔记#标题|别名]]");
    assert!(link["context"].as_str().unwrap().starts_with('…'));
    assert_eq!(reply["headings"], json!(["Top"]));
  }

  #[test]
  fn wiki_rewrite_changes_only_links_that_still_name_the_note() {
    let source = "[[Old]] [[old|x]] [[other]]\n";
    let ids: Vec<u64> =
      wiki_scan_json(source)["links"].as_array().unwrap().iter().map(|l| l["id"].as_u64().unwrap()).collect();
    let edits = json!([
      {"id": ids[0], "note": "old", "target": "New"},
      {"id": ids[1], "note": "old", "target": "New"},
      {"id": ids[2], "note": "old", "target": "New"},
    ])
    .to_string();
    let reply = read_result(unsafe {
      vellora_wiki_rewrite_n(source.as_ptr(), source.len(), CString::new(edits).unwrap().as_ptr())
    });
    assert_eq!(reply["content"], "[[New]] [[New|x]] [[other]]\n");
    assert_eq!(reply["changed"], 2);
  }

  #[test]
  fn wiki_rewrite_file_reports_read_only_files_and_leaves_them() {
    let dir = unique_temp_path("vellora-wiki");
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("a.md");
    std::fs::write(&path, "[[old]]\n").unwrap();
    let cpath = CString::new(path.to_str().unwrap()).unwrap();
    let scanned = read_result(unsafe { vellora_wiki_read(cpath.as_ptr()) });
    let id = scanned["links"][0]["id"].as_u64().unwrap();
    let edits = CString::new(json!([{"id": id, "note": "old", "target": "new"}]).to_string()).unwrap();
    let mut permissions = std::fs::metadata(&path).unwrap().permissions();
    permissions.set_readonly(true);
    std::fs::set_permissions(&path, permissions.clone()).unwrap();
    let refused = read_result(unsafe { vellora_wiki_rewrite_file(cpath.as_ptr(), edits.as_ptr()) });
    assert_eq!(refused["ok"], false);
    assert_eq!(refused["code"], "READ_ONLY");
    #[allow(clippy::permissions_set_readonly_false)]
    permissions.set_readonly(false);
    std::fs::set_permissions(&path, permissions).unwrap();
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]]\n");
    let done = read_result(unsafe { vellora_wiki_rewrite_file(cpath.as_ptr(), edits.as_ptr()) });
    assert_eq!(done["changed"], 1);
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[new]]\n");
    let listed =
      read_result(unsafe { vellora_wiki_list(CString::new(dir.to_str().unwrap()).unwrap().as_ptr()) });
    assert_eq!(listed["files"].as_array().unwrap().len(), 1);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn relative_targets_list_each_local_link_and_image_once() {
    let source = [
      "![a](img/a.png) [doc](../other.md) [again](../other.md)",
      "[web](https://example.com) [top](#top) ![drive](C:/p.png) ![root](/r.png)",
      "[mail](mailto:a@b.c)",
      "> - [deep](notes/deep.md \"title\")",
      "| x |\n|---|\n| ![t](t.png) |",
      "<img src=\"html.png\" alt=\"x\">",
      "[ref]",
      "[ref]: refs/r.md\n",
    ]
    .join("\n\n");
    let mut found = super::relative_targets(&source);
    found.sort();
    assert_eq!(found, ["../other.md", "html.png", "img/a.png", "notes/deep.md", "refs/r.md", "t.png"]);
    assert!(super::relative_targets("# Title\n\n[web](https://example.com)\n").is_empty());
  }
}
