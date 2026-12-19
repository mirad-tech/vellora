//! Wiki-link scanning, note-rename rewriting, and relative-reference inspection.

use std::ffi::c_char;

use serde_json::{json, Value};
use vellora_core::i18n;
use vellora_core::session::{self, SessionState};
use vellora_md::{Block, Inline};

use crate::plan::{utf16_len, visit_blocks};
use crate::{command_json, error_json, from_c, from_c_len, guarded, ok_or_error, state};

/// The line around a link for the backlinks list: up to 30 characters before
/// it and 60 after, trimmed, with `…` where the line was cut. Returns the text
/// and where the link sits in it (UTF-16 start and length).
fn link_context(line: &str, start: usize, end: usize) -> (String, usize, usize) {
  // Only the characters shown are walked, never the whole line.
  let mut before: Vec<char> = line[..start].chars().rev().take(31).collect();
  let lead_cut = before.len() > 30;
  before.truncate(30);
  let mut lead: String = before.into_iter().rev().collect();
  let mut after = line[end..].chars().take(61);
  let mut tail: String = after.by_ref().take(60).collect();
  let tail_cut = after.next().is_some();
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

pub(crate) fn wiki_scan_json(content: &str) -> Value {
  let (occurrences, headings) = vellora_md::wikilink::scan(content);
  json!({ "ok": true, "links": wiki_links_json(content, &occurrences), "headings": headings })
}

/// The links of `content` as `vellora_wiki_scan_n` lists them.
fn wiki_links_json(content: &str, occurrences: &[vellora_md::wikilink::Occurrence]) -> Vec<Value> {
  if occurrences.is_empty() {
    return Vec::new();
  }
  // Lines end at `\r\n`, `\r` or `\n`, as the scanner counts them.
  let line_starts = vellora_md::wikilink::line_starts(content);
  occurrences
    .iter()
    .map(|link| {
      let line_start = line_starts.partition_point(|s| *s <= link.range.start).saturating_sub(1);
      let mut from = line_starts[line_start];
      let to = line_starts.get(line_start + 1).copied().unwrap_or(content.len());
      // A byte order mark is not text of the first line.
      if from == 0 && content.starts_with('\u{feff}') {
        from = '\u{feff}'.len_utf8();
      }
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
    .collect()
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
    let content = unsafe { from_c_len(content, content_len) }?;
    Ok(wiki_scan_json(&content))
  })
}

ffi_cmd! {
  /// Every Markdown file under a folder for the wiki link index:
  /// `{ok, root, files: [{path, modifiedAt, size}], truncated}`.
  ///
  /// # Safety
  ///
  /// `root` must either be null or point to a valid NUL-terminated C string.
  fn vellora_wiki_list(root) => command vellora_core::wiki_folder::list_markdown_files(&root)
}

ffi_cmd! {
  /// Reads one file for the index: `{ok, path, modifiedAt, size, links}` (the
  /// links as `vellora_wiki_scan_n` lists them; the text itself is not returned).
  /// Headings are not listed: the index scans every note in the folder, and a
  /// note without `[[` is then not parsed at all. `vellora_wiki_headings` reads
  /// one note's headings when they are wanted.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_wiki_read(path) => {
    let data = ok_or_error(vellora_core::wiki_folder::read_text_file(&path))?;
    let occurrences = vellora_md::wikilink::scan_links(&data.content);
    Ok(json!({
      "ok": true,
      "path": data.path,
      "modifiedAt": data.modified_at,
      "size": data.size,
      "links": wiki_links_json(&data.content, &occurrences),
    }))
  }
}

ffi_cmd! {
  /// One file's heading texts, for `[[note#` completion: `{ok, path, headings}`.
  ///
  /// # Safety
  ///
  /// `path` must either be null or point to a valid NUL-terminated C string.
  fn vellora_wiki_headings(path) => {
    let data = ok_or_error(vellora_core::wiki_folder::read_text_file(&path))?;
    let headings = vellora_md::wikilink::scan_headings(&data.content);
    Ok(json!({ "ok": true, "path": data.path, "headings": headings }))
  }
}

/// A note name as links are matched: trimmed, `\` read as `/`, and lower-cased
/// character by character with final sigma folded to `σ`, which agrees with
/// `QString::toCaseFolded` for the names a folder holds.
pub(crate) fn note_key(note: &str) -> String {
  note
    .trim()
    .chars()
    .flat_map(char::to_lowercase)
    .map(|c| match c {
      '\\' => '/',
      'ς' => 'σ',
      other => other,
    })
    .collect()
}

/// Edits checked against the links of a text.
struct WikiEdits {
  occurrences: Vec<vellora_md::wikilink::Occurrence>,
  /// (id, target) for links that still name the edit's `note`.
  edits: Vec<(usize, String)>,
  /// Edits whose id is no link any more, or a link to another note.
  skipped: usize,
}

/// `[{id, note, target}]`: point the link with this id, while it still names
/// `note` (see [`note_key`]), at `target`. A duplicate id or an empty note is
/// refused; edits that no longer match are counted in `skipped`.
fn wiki_edits(content: &str, raw: &str) -> Result<WikiEdits, Value> {
  if raw.is_empty() {
    return Err(error_json("INVALID_ARGUMENT", "edits are required"));
  }
  let Ok(Value::Array(items)) = serde_json::from_str::<Value>(raw) else {
    return Err(error_json("BAD_EDITS", "edits must be a JSON array"));
  };
  let mut wanted = Vec::with_capacity(items.len());
  let mut ids = std::collections::HashSet::with_capacity(items.len());
  for item in &items {
    let (Some(id), Some(note), Some(target)) = (
      item.get("id").and_then(Value::as_u64).and_then(|v| usize::try_from(v).ok()),
      item.get("note").and_then(Value::as_str),
      item.get("target").and_then(Value::as_str),
    ) else {
      return Err(error_json("BAD_EDITS", "each edit requires id, note and target"));
    };
    if note.trim().is_empty() {
      return Err(error_json("INVALID_ARGUMENT", "an edit has an empty note"));
    }
    if !ids.insert(id) {
      return Err(error_json("INVALID_ARGUMENT", "an edit id appears twice"));
    }
    wanted.push((id, note_key(note), target));
  }
  let (occurrences, _) = vellora_md::wikilink::scan(content);
  let notes: std::collections::HashMap<usize, String> =
    occurrences.iter().map(|o| (o.id, note_key(&o.target.note))).collect();
  let mut edits = Vec::with_capacity(wanted.len());
  let mut skipped = 0;
  for (id, note, target) in wanted {
    if notes.get(&id) == Some(&note) {
      edits.push((id, target.to_string()));
    } else {
      skipped += 1;
    }
  }
  Ok(WikiEdits { occurrences, edits, skipped })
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
    let content = unsafe { from_c_len(content, content_len) }?;
    let raw = unsafe { from_c(edits) }?;
    let checked = wiki_edits(&content, &raw)?;
    let done = vellora_md::wikilink::rewrite_scanned(&content, &checked.occurrences, &checked.edits);
    Ok(json!({
      "ok": true,
      "content": done.content,
      "changed": done.changed,
      "skipped": checked.skipped,
      "rejected": done.rejected,
    }))
  })
}

/// [`vellora_wiki_rewrite_file`] against a given session.
pub(crate) fn wiki_rewrite_file_in(state: &SessionState, path: &str, raw: &str) -> Value {
  (|| -> Result<Value, Value> {
    if path.trim().is_empty() {
      return Err(error_json("INVALID_ARGUMENT", "a file path is required"));
    }
    if raw.is_empty() {
      return Err(error_json("INVALID_ARGUMENT", "edits are required"));
    }
    // Held from the read to the write, so the open document cannot become this
    // file, or be saved, in between.
    let _operation = session::lock_mutex(&state.document_operation);
    let file = ok_or_error(vellora_core::wiki_folder::read_text_file(path))?;
    // The open document's text is the editor's draft; writing the file would
    // lose unsaved edits, whatever path spelling reached it.
    let file_path = std::path::Path::new(&file.path);
    if session::is_open_document(state, file_path) {
      if session::is_current_document(state, file_path) {
        return Err(error_json(
          "DOCUMENT_OPEN",
          i18n::text(
            "这是当前打开的文档，请在编辑器中更新它的链接。",
            "This is the open document; update its links in the editor.",
          ),
        ));
      }
      // Open in a background tab with unsaved changes: its draft never meets
      // a file rewritten under it.
      return Err(error_json(
        "DOCUMENT_UNSAVED",
        i18n::text("在另一个标签中有未保存更改", "Has unsaved changes in another tab"),
      ));
    }
    let checked = wiki_edits(&file.content, raw)?;
    if checked.skipped > 0 {
      let mut reply = error_json(
        "FILE_CHANGED",
        i18n::text(
          "文件中的链接已变化，未写入。",
          "The links in this file changed since it was scanned; nothing was written.",
        ),
      );
      reply["skipped"] = json!(checked.skipped);
      return Err(reply);
    }
    let done = vellora_md::wikilink::rewrite_scanned(&file.content, &checked.occurrences, &checked.edits);
    if done.rejected > 0 {
      let mut reply = error_json(
        "INVALID_NAME",
        i18n::text(
          "新名称无法写成有效的双链，未写入。",
          "The new name can't be written as a valid wiki link; nothing was written.",
        ),
      );
      reply["rejected"] = json!(done.rejected);
      reply["skipped"] = json!(0);
      return Err(reply);
    }
    if done.changed > 0 {
      // Written through the canonical path the read reported, so a link to the
      // file stays a link and its target is replaced.
      ok_or_error(vellora_core::wiki_folder::replace_text_file(&file.path, &file.content, &done.content))?;
    }
    Ok(json!({ "ok": true, "changed": done.changed, "skipped": 0, "path": file.path }))
  })()
  .unwrap_or_else(|error| error)
}

ffi_cmd! {
  /// Rewrites wiki links in a file on disk, replacing it only while it still
  /// holds the text just read: `{ok, changed, skipped, path}`. Refused, writing
  /// nothing, with `FILE_CHANGED` (and `skipped`) when an edit no longer matches,
  /// `INVALID_NAME` (and `rejected`) when a target cannot be written as a link,
  /// `DOCUMENT_OPEN` for the open document, `INVALID_ARGUMENT` for a null path or
  /// edits, a duplicate id or an empty note, and the read/write failures.
  ///
  /// # Safety
  ///
  /// `path` and `edits` must each either be null or point to a valid NUL-terminated C string.
  fn vellora_wiki_rewrite_file(path, edits) => Ok(wiki_rewrite_file_in(state(), &path, &edits))
}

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

fn note_block(block: &Block, found: &mut Vec<String>) {
  visit_blocks(block, 0, &mut |block| match block {
    Block::Paragraph(inlines) | Block::Heading { content: inlines, .. } => note_inlines(inlines, found),
    // visit_blocks walks quotes and lists; a footnote's blocks are its own.
    Block::FootnoteDefinition { blocks, .. } => blocks.iter().for_each(|block| note_block(block, found)),
    Block::Table(table) => {
      table.header.iter().chain(table.rows.iter().flatten()).for_each(|cell| note_inlines(cell, found));
    }
    Block::RawSource(source) => note_html(source, found),
    _ => {}
  });
}

/// Every distinct relative link and image target, in document order.
pub(crate) fn relative_targets(markdown: &str) -> Vec<String> {
  let mut found = Vec::new();
  for segment in &vellora_md::parse(markdown).segments {
    note_block(&segment.block, &mut found);
  }
  found
}
