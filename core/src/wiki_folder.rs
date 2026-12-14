//! File access for the wiki link index: listing the Markdown files of the open
//! folder and rewriting one when a renamed note's links are updated.
//!
//! The index itself (which note a link means, which files link where) lives in
//! the shell. Everything that touches the disk is here, under the same rules as
//! opening and saving: only `.md`/`.markdown` files, and a write replaces a file
//! only while it still holds the text that was read (see `reliable_save`).

use std::fs;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use serde::Serialize;

use crate::file_access::is_markdown_path;
use crate::i18n::text;
use crate::reliable_save::{atomic_write, content_digest, SaveFailure};
use crate::types::{CommandResult, EmptyPayload};

/// More than this many notes is not a notes folder (a drive root, a home
/// folder); the index stops there instead of walking the whole disk.
pub const MAX_INDEXED_FILES: usize = 20_000;

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct IndexedFile {
  pub path: String,
  pub modified_at: f64,
  pub size: u64,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct FolderListing {
  pub root: String,
  pub files: Vec<IndexedFile>,
  /// The listing stopped at `MAX_INDEXED_FILES`.
  pub truncated: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TextFile {
  pub path: String,
  pub content: String,
  pub modified_at: f64,
  pub size: u64,
}

fn modified_at_ms(metadata: &fs::Metadata) -> f64 {
  metadata
    .modified()
    .ok()
    .and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok())
    .map(|d| d.as_secs_f64() * 1000.0)
    .unwrap_or(0.0)
}

/// Hidden folders (`.git`, `.obsidian`, `.trash`) hold no notes of the folder.
fn is_hidden(name: &std::ffi::OsStr) -> bool {
  name.to_string_lossy().starts_with('.')
}

/// Every Markdown file under `root`, depth first, sorted by path. Linked
/// folders and hidden folders are not entered, so a link cycle cannot loop.
pub fn list_markdown_files(root: &str) -> CommandResult<FolderListing> {
  let trimmed = root.trim();
  if trimmed.is_empty() {
    return CommandResult::failure("INVALID_ARGUMENT", text("文件夹路径无效。", "Invalid folder path."));
  }
  let root = match fs::canonicalize(trimmed) {
    Ok(path) if path.is_dir() => path,
    _ => {
      return CommandResult::failure(
        "NOT_FOUND",
        text("文件夹不存在或已被移动。", "The folder doesn't exist or has been moved."),
      )
    }
  };
  let mut files = Vec::new();
  let mut truncated = false;
  let mut pending: Vec<PathBuf> = vec![root.clone()];
  while let Some(directory) = pending.pop() {
    let Ok(entries) = fs::read_dir(&directory) else { continue };
    let mut children: Vec<_> = entries.flatten().collect();
    children.sort_by_key(|entry| std::cmp::Reverse(entry.file_name()));
    for entry in children {
      let Ok(kind) = entry.file_type() else { continue };
      let path = entry.path();
      if kind.is_dir() {
        if !is_hidden(&entry.file_name()) {
          pending.push(path);
        }
      } else if kind.is_file() && is_markdown_path(&path) {
        if files.len() >= MAX_INDEXED_FILES {
          truncated = true;
          pending.clear();
          break;
        }
        let Ok(metadata) = entry.metadata() else { continue };
        files.push(IndexedFile {
          path: path.to_string_lossy().into_owned(),
          modified_at: modified_at_ms(&metadata),
          size: metadata.len(),
        });
      }
    }
  }
  files.sort_by(|a, b| a.path.cmp(&b.path));
  CommandResult::success(FolderListing { root: root.to_string_lossy().into_owned(), files, truncated })
}

fn read_failed() -> CommandResult<TextFile> {
  CommandResult::failure(
    "READ_FAILED",
    text("无法读取文件，请检查权限或文件状态。", "Can't read the file. Check its permissions and status."),
  )
}

/// A Markdown file's text for the index. Files that are not UTF-8 are refused
/// rather than read lossily, so a rewrite can never damage them.
pub fn read_text_file(path: &str) -> CommandResult<TextFile> {
  // The form the folder listing and opened documents report.
  let given = Path::new(path.trim());
  let canonical = fs::canonicalize(given).unwrap_or_else(|_| given.to_path_buf());
  let path = canonical.as_path();
  if !is_markdown_path(path) {
    return CommandResult::failure(
      "UNSUPPORTED_FILE_TYPE",
      text("只能打开 .md 或 .markdown 文件。", "Only .md or .markdown files can be opened."),
    );
  }
  let metadata = match fs::metadata(path) {
    Ok(metadata) if metadata.is_file() => metadata,
    Ok(_) => return read_failed(),
    Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
      return CommandResult::failure(
        "NOT_FOUND",
        text("文件不存在或已被移动。", "The file doesn't exist or has been moved."),
      )
    }
    Err(_) => return read_failed(),
  };
  let Ok(bytes) = fs::read(path) else { return read_failed() };
  let Ok(content) = String::from_utf8(bytes) else {
    return CommandResult::failure("NOT_UTF8", text("文件不是 UTF-8 文本。", "The file isn't UTF-8 text."));
  };
  CommandResult::success(TextFile {
    path: path.to_string_lossy().into_owned(),
    modified_at: modified_at_ms(&metadata),
    size: metadata.len(),
    content,
  })
}

/// Replaces `path` with `content` while it still holds `original`; otherwise
/// nothing is written.
pub fn replace_text_file(path: &str, original: &str, content: &str) -> CommandResult<EmptyPayload> {
  let path = Path::new(path.trim());
  if !is_markdown_path(path) {
    return CommandResult::failure(
      "UNSUPPORTED_FILE_TYPE",
      text("只能保存 .md 或 .markdown 文件。", "Only .md or .markdown files can be saved."),
    );
  }
  match atomic_write(path, content.as_bytes(), &content_digest(original.as_bytes())) {
    Ok(_) => CommandResult::success(EmptyPayload {}),
    Err(SaveFailure::Changed(_)) => CommandResult::failure(
      "FILE_CHANGED",
      text("文件刚被其他程序修改过。", "Another program just changed the file."),
    ),
    Err(SaveFailure::Io(error)) if error.kind() == std::io::ErrorKind::PermissionDenied => {
      CommandResult::failure(
        "READ_ONLY",
        text("文件是只读的，或没有写入权限。", "The file is read-only, or you can't write to it."),
      )
    }
    Err(SaveFailure::Io(error)) if error.kind() == std::io::ErrorKind::NotFound => CommandResult::failure(
      "NOT_FOUND",
      text("文件不存在或已被移动。", "The file doesn't exist or has been moved."),
    ),
    Err(_) => CommandResult::failure(
      "SAVE_FAILED",
      text(
        "无法写入文件，它可能正被其他程序占用。",
        "Can't write the file. Another program may be using it.",
      ),
    ),
  }
}

#[cfg(test)]
mod tests {
  use super::*;
  use tempfile::tempdir;

  #[test]
  fn lists_markdown_files_and_skips_hidden_folders() {
    let dir = tempdir().unwrap();
    fs::create_dir_all(dir.path().join("sub/deeper")).unwrap();
    fs::create_dir_all(dir.path().join(".obsidian")).unwrap();
    for name in ["a.md", "sub/b.markdown", "sub/deeper/c.MD", ".obsidian/hidden.md", "notes.txt"] {
      fs::write(dir.path().join(name), "x").unwrap();
    }
    let CommandResult::Ok { data, .. } = list_markdown_files(dir.path().to_str().unwrap()) else { panic!() };
    let names: Vec<String> = data
      .files
      .iter()
      .map(|f| Path::new(&f.path).file_name().unwrap().to_string_lossy().into_owned())
      .collect();
    assert_eq!(names.len(), 3, "{names:?}");
    for name in ["a.md", "b.markdown", "c.MD"] {
      assert!(names.contains(&name.to_string()), "{names:?}");
    }
    assert!(!data.truncated);
  }

  #[test]
  fn replace_refuses_changed_and_read_only_files() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("a.md");
    fs::write(&path, "one").unwrap();
    let file = path.to_str().unwrap();
    assert!(matches!(replace_text_file(file, "one", "two"), CommandResult::Ok { .. }));
    assert_eq!(fs::read_to_string(&path).unwrap(), "two");
    match replace_text_file(file, "one", "three") {
      CommandResult::Err { code, .. } => assert_eq!(code, "FILE_CHANGED"),
      _ => panic!("a changed file must not be replaced"),
    }
    let mut permissions = fs::metadata(&path).unwrap().permissions();
    permissions.set_readonly(true);
    fs::set_permissions(&path, permissions.clone()).unwrap();
    match replace_text_file(file, "two", "four") {
      CommandResult::Err { code, .. } => assert_eq!(code, "READ_ONLY"),
      _ => panic!("a read-only file must not be replaced"),
    }
    #[allow(clippy::permissions_set_readonly_false)]
    permissions.set_readonly(false);
    fs::set_permissions(&path, permissions).unwrap();
    assert_eq!(fs::read_to_string(&path).unwrap(), "two");
  }

  #[test]
  fn reading_refuses_text_that_is_not_utf8() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("a.md");
    fs::write(&path, [0xffu8, 0xfe, 0x00]).unwrap();
    match read_text_file(path.to_str().unwrap()) {
      CommandResult::Err { code, .. } => assert_eq!(code, "NOT_UTF8"),
      _ => panic!(),
    }
  }
}
