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
use vellora_md::{document_line_ending, Document};

static SESSION: std::sync::OnceLock<SessionState> = std::sync::OnceLock::new();

pub(crate) fn state() -> &'static SessionState {
  SESSION.get_or_init(SessionState::default)
}

pub(crate) fn str_to_c(text: String) -> *mut c_char {
  CString::new(text).map(CString::into_raw).unwrap_or(std::ptr::null_mut())
}

#[cfg(test)]
fn into_c_string(value: Value) -> *mut c_char {
  str_to_c(value.to_string())
}

/// Reads a NUL-terminated argument as strict UTF-8. Null reads as empty. Text
/// that is not valid UTF-8 is refused with `INVALID_ARGUMENT` rather than
/// replaced with U+FFFD, which would silently change a path or the content.
pub(crate) unsafe fn from_c(value: *const c_char) -> Result<String, Value> {
  if value.is_null() {
    return Ok(String::new());
  }
  CStr::from_ptr(value)
    .to_str()
    .map(str::to_owned)
    .map_err(|_| error_json("INVALID_ARGUMENT", "argument is not valid UTF-8"))
}

pub(crate) fn command_json<T: serde::Serialize>(result: CommandResult<T>) -> Value {
  serde_json::to_value(result).unwrap_or_else(|_| error_json("SERIALIZE_ERROR", "failed to serialize result"))
}

pub(crate) fn ok_or_error<T>(result: CommandResult<T>) -> Result<T, Value> {
  match result {
    CommandResult::Ok { data, .. } => Ok(data),
    CommandResult::Err { code, message, .. } => Err(error_json(&code, &message)),
  }
}

fn document_plan_response(
  result: CommandResult<DocumentPayload>,
) -> Result<(Value, Option<Document>), Value> {
  let data = ok_or_error(result)?;
  let document = vellora_md::parse(&data.document.content);
  let reply = json!({
    "ok": true,
    "document": data.document,
    "lineEnding": document_line_ending(&data.document.content),
  });
  Ok((reply, Some(document)))
}

/// Reads `len` bytes of strict UTF-8 document text. Unlike [`from_c`], an
/// embedded NUL is content, not a terminator: U+0000 is valid UTF-8, the core
/// opens such files and the outbound JSON keeps it, so inbound text must too.
pub(crate) unsafe fn from_c_len(value: *const u8, len: usize) -> Result<String, Value> {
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

pub(crate) fn error_json(code: &str, message: &str) -> Value {
  json!({ "ok": false, "code": code, "message": message })
}

pub(crate) fn guarded(f: impl FnOnce() -> Result<Value, Value>) -> *mut c_char {
  guarded_with_plan(|| f().map(|reply| (reply, None)))
}

/// [`guarded`] for replies that carry a plan: `f` returns the reply without it
/// and the parsed document, and the plan is written straight into the reply
/// text as `"plan"` (see [`write_plan`]), never held as a `Value` tree.
fn guarded_with_plan(f: impl FnOnce() -> Result<(Value, Option<Document>), Value>) -> *mut c_char {
  let text = catch_unwind(AssertUnwindSafe(|| {
    let (reply, document) = f().unwrap_or_else(|error| (error, None));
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

macro_rules! ffi_cmd {
  (
    $(#[$meta:meta])*
    fn $name:ident($($arg:ident),+ $(,)?) => command $body:expr
  ) => {
    $(#[$meta])*
    #[no_mangle]
    pub unsafe extern "C" fn $name($($arg: *const c_char),+) -> *mut c_char {
      guarded(|| {
        $(let $arg = unsafe { from_c($arg) }?;)+
        Ok(command_json($body))
      })
    }
  };
  (
    $(#[$meta:meta])*
    fn $name:ident($($arg:ident),+ $(,)?) => plan $body:expr
  ) => {
    $(#[$meta])*
    #[no_mangle]
    pub unsafe extern "C" fn $name($($arg: *const c_char),+) -> *mut c_char {
      guarded_with_plan(|| {
        $(let $arg = unsafe { from_c($arg) }?;)+
        document_plan_response($body)
      })
    }
  };
  (
    $(#[$meta:meta])*
    fn $name:ident($($arg:ident),+ $(,)?) => $body:expr
  ) => {
    $(#[$meta])*
    #[no_mangle]
    pub unsafe extern "C" fn $name($($arg: *const c_char),+) -> *mut c_char {
      guarded(|| {
        $(let $arg = unsafe { from_c($arg) }?;)+
        $body
      })
    }
  };
}

mod image_transfer;
mod plan;
mod wiki;

pub use image_transfer::{vellora_image_transfer_extract_n, vellora_image_transfer_scan_n};
use plan::{export_html_json, plan_blocks, write_plan};
use wiki::relative_targets;
pub use wiki::{
  vellora_wiki_headings, vellora_wiki_list, vellora_wiki_read, vellora_wiki_rewrite_file,
  vellora_wiki_rewrite_n, vellora_wiki_scan_n,
};

ffi_cmd! {
  /// Sets the language of every user-facing message the core returns, for the
  /// whole process: `"zh"` (any `zh-*`) for Simplified Chinese, the default, or
  /// `"en"` (any `en-*`) for English. Codes never change. Returns
  /// `{ok, language}`; an unknown tag fails with `INVALID_ARGUMENT` and changes
  /// nothing.
  ///
  /// # Safety
  ///
  /// `tag` must either be null or point to a valid NUL-terminated C string.
  fn vellora_set_language(tag) => {
    let language = i18n::Language::from_tag(&tag)
      .ok_or_else(|| error_json("INVALID_ARGUMENT", "unknown language tag"))?;
    i18n::set_language(language);
    Ok(json!({ "ok": true, "language": language.tag() }))
  }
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

ffi_cmd! {
  /// Opens a Markdown file and returns `{ok, document, plan, lineEnding}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_open(path) => plan {
    // Under `document_operation`, like every other session switch, so a wiki
    // link rewrite that found this file closed finishes before it opens.
    session::open_document_session(state(), &path)
  }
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

/// Length-delimited HTML export of a whole document (Export as HTML):
/// `{ok, title, blockedImages, parts}`. `title` is the first heading's text or null; `parts`
/// is the body in order, each one of `{html}`, `{math, display}`,
/// `{code, language}` or `{image, alt, title}` (see `vellora_md::html::Part`).
/// The shell draws formulas, colours code and embeds images itself.
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when `content_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_export_html_n(content: *const u8, content_len: usize) -> *mut c_char {
  let text = catch_unwind(AssertUnwindSafe(|| {
    let content = match unsafe { from_c_len(content, content_len) } {
      Ok(content) => content,
      Err(error) => return error.to_string(),
    };
    // The outline's ids, so "#id" links reach the same heading as in the app.
    let outline: Vec<(String, String)> = plan_blocks(&vellora_md::parse(&content), |_| {})
      .iter()
      .map(|heading| {
        let text = heading["text"].as_str().unwrap_or_default();
        (vellora_md::anchor::base_id(text), heading["id"].as_str().unwrap_or_default().to_string())
      })
      .collect();
    export_html_json(&vellora_md::html::export_with_outline(&content, &outline))
  }))
  .unwrap_or_else(|_| error_json("PANIC", "native bridge failed").to_string());
  str_to_c(text)
}

/// The plan of a document for Export as PDF: `{ok, frontMatter, plan}`. The
/// plan is the reading view's (same outline ids) plus footnotes, which the
/// HTML export has too (`vellora_md::parse::parse_for_export`); `frontMatter`
/// is true when its first segment is a YAML header the export leaves out, by
/// the rule the HTML export uses (`vellora_md::parse::yaml_header_end_line`).
///
/// # Safety
///
/// `content` must point to `content_len` readable bytes, or be null when `content_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_export_plan_n(content: *const u8, content_len: usize) -> *mut c_char {
  guarded_with_plan(|| {
    let content = unsafe { from_c_len(content, content_len) }?;
    let front_matter = {
      let normalized = content.replace("\r\n", "\n").replace('\r', "\n");
      let body = normalized.strip_prefix('\u{feff}').unwrap_or(&normalized);
      let lines: Vec<&str> = body.split('\n').collect();
      vellora_md::parse::yaml_header_end_line(&lines) > 0
    };
    Ok((
      json!({ "ok": true, "frontMatter": front_matter }),
      Some(vellora_md::parse::parse_for_export(&content)),
    ))
  })
}

/// Adopts an external line-ending or BOM-only change as the session's save
/// baseline without parsing a plan or disturbing the baseline when disk text
/// actually differs.
///
/// # Safety
///
/// `path` must either be null or point to a valid NUL-terminated C string.
/// `expected` must point to `expected_len` readable bytes, or be null when
/// `expected_len` is 0.
#[no_mangle]
pub unsafe extern "C" fn vellora_adopt_line_ending_n(
  path: *const c_char,
  expected: *const u8,
  expected_len: usize,
) -> *mut c_char {
  guarded(|| {
    let expected = unsafe { from_c_len(expected, expected_len) }?;
    let path = unsafe { from_c(path) }?;
    let data = ok_or_error(session::adopt_line_ending_session(state(), &path, &expected))?;
    Ok(json!({
      "ok": true,
      "document": data.document,
      "lineEnding": document_line_ending(&data.document.content),
    }))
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
    let content = unsafe { from_c_len(content, content_len) }?;
    let path = unsafe { from_c(path) }?;
    let token = unsafe { from_c(token) }?;
    let token = (!token.is_empty()).then_some(token);
    Ok(command_json(session::save_document_session(state(), &path, &content, token.as_deref())))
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
    let content = unsafe { from_c_len(content, content_len) }?;
    let raw = unsafe { from_c(edits) }?;
    Ok(splice_json_impl(&content, &raw))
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

ffi_cmd! {
  /// Validates and resolves a local image or an inline `data:image/...;base64,...`
  /// URI against the open document.
  ///
  /// # Safety
  ///
  /// `document_path` and `src` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_image(document_path, src) => {
    if image_transfer::is_data_uri(&src) {
      let data = image_transfer::inspect_data_image(&src)?;
      return Ok(json!({
        "ok": true,
        "path": data.path_id,
        "mime": data.mime,
        "bytes": data.size,
        "modifiedAt": data.modified_at,
      }));
    }
    let data = ok_or_error(image_access::authorize_local_image(&document_path, &src, None))?;
    Ok(json!({
      "ok": true,
      "path": data.path.to_string_lossy(),
      "mime": data.mime,
      "bytes": data.size,
      "modifiedAt": data.modified_at,
    }))
  }
}

ffi_cmd! {
  /// Queries validated metadata `{ok, size, modifiedAt}` for a local image or
  /// inline `data:image` URI without reading full payload bytes or returning a
  /// filesystem path.
  ///
  /// # Safety
  ///
  /// `document_path` and `src` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_image_stat(document_path, src) => {
    if image_transfer::is_data_uri(&src) {
      let data = image_transfer::inspect_data_image(&src)?;
      return Ok(json!({
        "ok": true,
        "size": data.size,
        "modifiedAt": data.modified_at,
      }));
    }
    let data = ok_or_error(image_access::authorize_local_image(&document_path, &src, None))?;
    Ok(json!({
      "ok": true,
      "size": data.size,
      "modifiedAt": data.modified_at,
    }))
  }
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
      return Err(error_json("INVALID_ARGUMENT", "output buffer pointers must not be null"));
    }
    let document_path = unsafe { from_c(document_path) }?;
    let src = unsafe { from_c(src) }?;
    if image_transfer::is_data_uri(&src) {
      let decoded = image_transfer::decode_data_image(&src)?;
      let boxed = decoded.bytes.into_boxed_slice();
      let byte_len = boxed.len();
      if !boxed.is_empty() {
        let raw = Box::into_raw(boxed) as *mut u8;
        unsafe {
          *data = raw;
          *len = byte_len;
        }
      }
      return Ok(json!({
        "ok": true,
        "mime": decoded.mime,
        "size": byte_len,
        "modifiedAt": decoded.modified_at,
      }));
    }
    let resolved = ok_or_error(image_access::read_local_image(&document_path, &src, None))?;
    let boxed = resolved.bytes.into_boxed_slice();
    let byte_len = boxed.len();
    if !boxed.is_empty() {
      let raw = Box::into_raw(boxed) as *mut u8;
      unsafe {
        *data = raw;
        *len = byte_len;
      }
    }
    Ok(json!({
      "ok": true,
      "mime": resolved.mime,
      "size": byte_len,
      "modifiedAt": resolved.modified_at,
    }))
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

ffi_cmd! {
  /// Link inspection: relative Markdown or an external http(s) URL.
  ///
  /// # Safety
  ///
  /// `document_path` and `href` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_inspect_link(document_path, href) => command session::inspect_link_session(state(), &document_path, &href)
}

ffi_cmd! {
  /// Opens a local Markdown link, switching the session on success.
  ///
  /// # Safety
  ///
  /// `document_path` and `href` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_open_link(document_path, href) => plan session::open_link_session(state(), &document_path, &href)
}

ffi_cmd! {
  /// Renames a Markdown file or a folder in place, never replacing an existing entry.
  /// Returns `{ok, path, name, isDir, sessionPath}`; `sessionPath` is the open
  /// document's new path when the rename moved it, otherwise null.
  ///
  /// # Safety
  ///
  /// `path` and `new_name` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_rename(path, new_name) => command session::rename_entry_session(state(), &path, &new_name)
}

ffi_cmd! {
  /// Creates an empty Markdown file in `directory` without replacing anything. An
  /// empty `name` picks the first free "未命名.md", "未命名 2.md", ... (in English,
  /// "Untitled.md", "Untitled 2.md", ...). Returns
  /// `{ok, path, name, realPath}`: `path` keeps the folder as given, links included;
  /// `realPath` is the same file as an opened document reports it.
  ///
  /// # Safety
  ///
  /// `directory` and `name` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_create_markdown(directory, name) => command rename::create_markdown_entry(&directory, &name)
}

ffi_cmd! {
  /// Tabs: keeps the current document (`path`) open but not current, with its
  /// save baseline, until `vellora_activate` makes it current again. `{ok}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  /// `dirty` is "1" when the tab keeps unsaved changes: the core then never
  /// rewrites that file for a link update, under any name for it.
  fn vellora_park(path, dirty) => command session::park_document_session(state(), &path, dirty == "1")
}

ffi_cmd! {
  /// Tabs: makes a parked document current again (the current one is parked).
  /// `{ok}`, or `{ok: false, code: "NOT_PARKED"}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_activate(path) => command session::activate_document_session(state(), &path)
}

ffi_cmd! {
  /// Tabs: a closed tab's parked document is forgotten. `{ok}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_close_parked(path) => command session::close_parked_session(state(), &path)
}

ffi_cmd! {
  /// Removes a Markdown file only while it is still an empty regular file. Used for
  /// a new file the user abandoned; anything with content is kept. Returns `{ok}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_remove_empty_markdown(path) => command rename::remove_empty_markdown(&path)
}

ffi_cmd! {
  /// Checks a rename before it happens and changes nothing: `{ok, path, name,
  /// isDir, target, parent, containsSession}` with the entry, its folder and the
  /// new path in canonical form (as [`vellora_inspect_move`] reports them), or
  /// `INVALID_NAME`, `TARGET_EXISTS`, `NOT_FOUND`.
  ///
  /// # Safety
  ///
  /// `path` and `new_name` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_inspect_rename(path, new_name) => command session::inspect_rename_session(state(), &path, &new_name)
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
    let path = unsafe { from_c(path) }?;
    let directory = unsafe { from_c(directory) }?;
    let draft = if has_draft == 0 { None } else { Some(unsafe { from_c_len(draft, draft_len) }?) };
    let data = ok_or_error(session::inspect_move_session(state(), &path, &directory))?;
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
    Ok(reply)
  })
}

ffi_cmd! {
  /// Moves a Markdown file or a folder into `directory` on the same drive, never
  /// replacing anything. Returns `{ok, path, name, isDir, sessionPath}` like
  /// [`vellora_rename`]; `sessionPath` is the open document's new path if it moved.
  ///
  /// # Safety
  ///
  /// `path` and `directory` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_move_entry(path, directory) => command session::move_entry_session(state(), &path, &directory)
}

/// Deletes an entry for [`vellora_delete_entry`]: `permanent` 0 moves it to the
/// recycle bin, 1 destroys it. Returns 0 when done, 1 when the entry cannot be
/// recycled and nothing changed, and otherwise the failure's HRESULT.
pub type DeleteEntryFn = unsafe extern "C" fn(path: *const c_char, permanent: i32) -> i32;

/// HRESULT for an argument the shell cannot take.
const E_INVALIDARG: i32 = 0x8007_0057_u32 as i32;

/// The shell does not parse `\\?\` paths, so it gets the ordinary spelling.
pub(crate) fn shell_path(path: &std::path::Path) -> String {
  let text = path.to_string_lossy();
  if let Some(rest) = text.strip_prefix(r"\\?\UNC\") {
    return format!(r"\\{rest}");
  }
  text.strip_prefix(r"\\?\").unwrap_or(&text).to_string()
}

ffi_cmd! {
  /// Describes an entry for the confirmation before deleting it. Returns
  /// `{ok, path, name, isDir, containsSession}`; never changes the disk or session.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_inspect_delete(path) => command session::inspect_delete_session(state(), &path)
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
    let path = unsafe { from_c(path) }?;
    let delete = delete.ok_or_else(|| error_json("INVALID_ARGUMENT", "missing delete callback"))?;
    Ok(command_json(session::delete_entry_session(state(), &path, permanent != 0, |entry, permanent| {
      let native = match CString::new(shell_path(entry)) {
        Ok(native) => native,
        Err(_) => return DiskDelete::Failed(E_INVALIDARG),
      };
      match unsafe { delete(native.as_ptr(), i32::from(permanent)) } {
        0 => DiskDelete::Deleted,
        1 => DiskDelete::NotRecyclable,
        code => DiskDelete::Failed(code),
      }
    })))
  })
}

ffi_cmd! {
  /// Reports whether the current session still matches `path`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_session_matches(path) => {
    let matches = session::require_session_document(state(), &path).is_ok();
    Ok(json!({ "ok": true, "matches": matches }))
  }
}

#[cfg(test)]
mod tests;
