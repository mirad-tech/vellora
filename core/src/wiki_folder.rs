//! File access for the wiki link index: listing the Markdown files of the open
//! folder and rewriting one when a renamed note's links are updated.
//!
//! The index itself (which note a link means, which files link where) lives in
//! the shell. Everything that touches the disk is here, under the same rules as
//! opening and saving: only `.md`/`.markdown` files, and a write replaces a file
//! only while it still holds the text that was read (see `reliable_save`).

use std::fs;
use std::io::Read;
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

/// Folder entries (files and folders of any kind) the listing looks at before
/// it stops, so a huge tree of non-notes cannot stall the index either.
pub const MAX_SCANNED_ENTRIES: usize = 200_000;

/// Folders deeper than this below the root are not entered.
pub const MAX_FOLDER_DEPTH: usize = 64;

/// A note larger than this is not read for the index (or rewritten).
pub const MAX_TEXT_FILE_BYTES: u64 = 16 * 1024 * 1024;

/// Dependency and cache folders that hold packages, not notes.
const SKIPPED_FOLDERS: &[&str] =
  &["node_modules", "bower_components", "jspm_packages", "__pycache__", "site-packages"];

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

/// Hidden entries (`.git`, `.obsidian`, `.vellora-save-backup-*.md`) hold no
/// notes of the folder. On Windows an entry with the hidden attribute is
/// skipped too. A link (on Windows a link or junction reparse point) is always
/// skipped, so the walk never follows one. Other reparse points, such as
/// OneDrive placeholders or deduplicated files, are ordinary notes and stay
/// listed.
fn is_hidden(name: &str, kind: &fs::FileType, metadata: Option<&fs::Metadata>) -> bool {
  if name.starts_with('.') {
    return true;
  }
  #[cfg(windows)]
  {
    use std::os::windows::fs::MetadataExt;
    const FILE_ATTRIBUTE_HIDDEN: u32 = 0x2;
    if metadata.is_some_and(|metadata| metadata.file_attributes() & FILE_ATTRIBUTE_HIDDEN != 0) {
      return true;
    }
  }
  #[cfg(not(windows))]
  let _ = metadata;
  kind.is_symlink()
}

/// The identity of a folder, so a bind mount that shows a folder inside itself
/// is entered once.
#[cfg(unix)]
fn folder_id(metadata: &fs::Metadata) -> (u64, u64) {
  use std::os::unix::fs::MetadataExt;
  (metadata.dev(), metadata.ino())
}

/// Every Markdown file under `root`, depth first, sorted by path. Linked,
/// hidden and dependency folders are not entered and paths that are not UTF-8
/// are skipped, so a link cycle cannot loop and no path is reported lossily.
/// The walk stops at `MAX_FOLDER_DEPTH` levels and reports `truncated` when it
/// reaches `MAX_INDEXED_FILES` notes or `MAX_SCANNED_ENTRIES` entries.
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
  let Some(root_text) = root.to_str().map(str::to_owned) else {
    return CommandResult::failure("INVALID_ARGUMENT", text("文件夹路径无效。", "Invalid folder path."));
  };
  let mut files = Vec::new();
  let mut truncated = false;
  let mut scanned = 0usize;
  #[cfg(unix)]
  let mut visited: std::collections::HashSet<(u64, u64)> =
    fs::metadata(&root).ok().as_ref().map(folder_id).into_iter().collect();
  let mut pending: Vec<(PathBuf, usize)> = vec![(root.clone(), 0)];
  'walk: while let Some((directory, depth)) = pending.pop() {
    let Ok(entries) = fs::read_dir(&directory) else { continue };
    let mut children: Vec<_> = entries.flatten().collect();
    children.sort_by_key(|entry| std::cmp::Reverse(entry.file_name()));
    for entry in children {
      scanned += 1;
      if scanned > MAX_SCANNED_ENTRIES {
        truncated = true;
        break 'walk;
      }
      let Ok(kind) = entry.file_type() else { continue };
      let file_name = entry.file_name();
      let Some(name) = file_name.to_str() else { continue };
      let path = entry.path();
      if path.to_str().is_none() {
        continue;
      }
      if kind.is_dir() {
        if depth + 1 > MAX_FOLDER_DEPTH || SKIPPED_FOLDERS.iter().any(|skip| name.eq_ignore_ascii_case(skip))
        {
          continue;
        }
        // A folder that is not a link: its own metadata is the folder's.
        let metadata = entry.metadata().ok();
        if is_hidden(name, &kind, metadata.as_ref()) {
          continue;
        }
        #[cfg(unix)]
        if let Some(metadata) = &metadata {
          if !visited.insert(folder_id(metadata)) {
            continue;
          }
        }
        pending.push((path, depth + 1));
      } else if kind.is_file() && is_markdown_path(&path) {
        let Ok(metadata) = entry.metadata() else { continue };
        if is_hidden(name, &kind, Some(&metadata)) {
          continue;
        }
        if files.len() >= MAX_INDEXED_FILES {
          truncated = true;
          break 'walk;
        }
        let Some(text) = path.to_str() else { continue };
        files.push(IndexedFile {
          path: text.to_owned(),
          modified_at: modified_at_ms(&metadata),
          size: metadata.len(),
        });
      }
    }
  }
  files.sort_by(|a, b| a.path.cmp(&b.path));
  CommandResult::success(FolderListing { root: root_text, files, truncated })
}

fn read_failed() -> CommandResult<TextFile> {
  CommandResult::failure(
    "READ_FAILED",
    text("无法读取文件，请检查权限或文件状态。", "Can't read the file. Check its permissions and status."),
  )
}

fn too_large() -> CommandResult<TextFile> {
  CommandResult::failure(
    "FILE_TOO_LARGE",
    text("文件过大（超过 16 MiB），已跳过。", "The file is too large (over 16 MiB) and was skipped."),
  )
}

/// A Markdown file's text for the index. Files that are not UTF-8 are refused
/// rather than read lossily, so a rewrite can never damage them, and so are
/// files over `MAX_TEXT_FILE_BYTES`; at most that much is ever read.
pub fn read_text_file(path: &str) -> CommandResult<TextFile> {
  let trimmed = path.trim();
  if trimmed.is_empty() {
    return CommandResult::failure("INVALID_ARGUMENT", text("文件路径无效。", "Invalid file path."));
  }
  // The form the folder listing and opened documents report.
  let given = Path::new(trimmed);
  let canonical = fs::canonicalize(given).unwrap_or_else(|_| given.to_path_buf());
  let path = canonical.as_path();
  if !is_markdown_path(path) {
    return CommandResult::failure(
      "UNSUPPORTED_FILE_TYPE",
      text("只能打开 .md 或 .markdown 文件。", "Only .md or .markdown files can be opened."),
    );
  }
  let file = match fs::File::open(path) {
    Ok(file) => file,
    Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
      return CommandResult::failure(
        "NOT_FOUND",
        text("文件不存在或已被移动。", "The file doesn't exist or has been moved."),
      )
    }
    Err(_) => return read_failed(),
  };
  let metadata = match file.metadata() {
    Ok(metadata) if metadata.is_file() => metadata,
    _ => return read_failed(),
  };
  if metadata.len() > MAX_TEXT_FILE_BYTES {
    return too_large();
  }
  let mut bytes = Vec::with_capacity(metadata.len() as usize);
  if file.take(MAX_TEXT_FILE_BYTES + 1).read_to_end(&mut bytes).is_err() {
    return read_failed();
  }
  // The file grew after the size check.
  if bytes.len() as u64 > MAX_TEXT_FILE_BYTES {
    return too_large();
  }
  let Ok(content) = String::from_utf8(bytes) else {
    return CommandResult::failure("NOT_UTF8", text("文件不是 UTF-8 文本。", "The file isn't UTF-8 text."));
  };
  let Some(path_text) = path.to_str() else {
    return CommandResult::failure("INVALID_ARGUMENT", text("文件路径无效。", "Invalid file path."));
  };
  CommandResult::success(TextFile {
    path: path_text.to_owned(),
    modified_at: modified_at_ms(&metadata),
    size: content.len() as u64,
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

  fn listed_names(root: &Path) -> Vec<String> {
    let CommandResult::Ok { data, .. } = list_markdown_files(root.to_str().unwrap()) else { panic!() };
    data
      .files
      .iter()
      .map(|f| Path::new(&f.path).file_name().unwrap().to_string_lossy().into_owned())
      .collect()
  }

  #[test]
  fn hidden_files_and_dependency_folders_are_not_listed() {
    let dir = tempdir().unwrap();
    fs::create_dir_all(dir.path().join("node_modules/pkg")).unwrap();
    fs::create_dir_all(dir.path().join("Node_Modules")).unwrap();
    for name in [
      "a.md",
      ".vellora-save-backup-1.md",
      ".hidden.markdown",
      "node_modules/pkg/README.md",
      "Node_Modules/x.md",
    ] {
      fs::write(dir.path().join(name), "x").unwrap();
    }
    #[cfg(windows)]
    {
      // The hidden attribute hides a file whose name looks ordinary.
      let flagged = dir.path().join("flagged.md");
      fs::write(&flagged, "x").unwrap();
      let wide: Vec<u16> = flagged.as_os_str().encode_wide().chain([0]).collect();
      assert_ne!(
        unsafe { windows_sys::Win32::Storage::FileSystem::SetFileAttributesW(wide.as_ptr(), 0x2) },
        0
      );
    }
    assert_eq!(listed_names(dir.path()), ["a.md"]);
  }

  #[cfg(windows)]
  use std::os::windows::ffi::OsStrExt;

  #[test]
  fn deep_folders_stop_at_the_depth_limit() {
    let dir = tempdir().unwrap();
    // Short names keep the deepest path within Windows' path limits.
    let mut deep = dir.path().to_path_buf();
    for _ in 0..MAX_FOLDER_DEPTH {
      deep.push("d");
    }
    if fs::create_dir_all(&deep).is_err() {
      return; // The platform cannot hold the path; nothing to test.
    }
    fs::write(deep.join("in.md"), "x").unwrap();
    deep.push("d");
    fs::create_dir_all(&deep).unwrap();
    fs::write(deep.join("out.md"), "x").unwrap();
    assert_eq!(listed_names(dir.path()), ["in.md"]);
  }

  #[cfg(unix)]
  #[test]
  fn non_utf8_names_are_skipped() {
    use std::os::unix::ffi::OsStrExt;
    let dir = tempdir().unwrap();
    fs::write(dir.path().join("ok.md"), "x").unwrap();
    let bad = std::ffi::OsStr::from_bytes(b"bad\xff.md");
    if fs::write(dir.path().join(bad), "x").is_err() {
      return; // The filesystem itself refuses such names.
    }
    assert_eq!(listed_names(dir.path()), ["ok.md"]);
  }

  #[test]
  fn reading_refuses_oversized_files_and_empty_paths() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("big.md");
    let file = fs::File::create(&path).unwrap();
    file.set_len(MAX_TEXT_FILE_BYTES + 1).unwrap();
    drop(file);
    match read_text_file(path.to_str().unwrap()) {
      CommandResult::Err { code, .. } => assert_eq!(code, "FILE_TOO_LARGE"),
      _ => panic!("an oversized file must not be read"),
    }
    let exact = dir.path().join("exact.md");
    let file = fs::File::create(&exact).unwrap();
    file.set_len(MAX_TEXT_FILE_BYTES).unwrap();
    drop(file);
    assert!(matches!(read_text_file(exact.to_str().unwrap()), CommandResult::Ok { .. }));
    for empty in ["", "   "] {
      match read_text_file(empty) {
        CommandResult::Err { code, .. } => assert_eq!(code, "INVALID_ARGUMENT"),
        _ => panic!("an empty path is invalid"),
      }
    }
  }
}
