//! Atomic, conflict-aware saving. Ported verbatim from the frozen baseline
//! (`src-tauri/src/reliable_save.rs`): the token lifecycle and Windows
//! ReplaceFileW recovery path are security-relevant, so they are not reshaped.

use std::fs::{self, Metadata};
use std::io::{self, Read, Seek, Write};
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};

use sha2::{Digest, Sha256};

use crate::i18n::is_english;
use crate::i18n::text;
use crate::types::{CommandResult, DocumentPayload};

pub type ContentDigest = [u8; 32];

pub fn content_digest(bytes: &[u8]) -> ContentDigest {
  Sha256::digest(bytes).into()
}

#[derive(Debug)]
pub enum SaveFailure {
  Changed(ContentDigest),
  Io(io::Error),
  /// The original could not be put back; `backup_path` holds a copy of it.
  Recovery {
    backup_path: std::path::PathBuf,
    replace_error: io::Error,
    restore_error: io::Error,
  },
}

impl From<io::Error> for SaveFailure {
  fn from(error: io::Error) -> Self {
    Self::Io(error)
  }
}

#[derive(Debug)]
pub struct SaveBaseline {
  digest: ContentDigest,
  pending: Option<(String, ContentDigest)>,
}

impl SaveBaseline {
  pub fn new(content: &str) -> Self {
    Self { digest: content_digest(content.as_bytes()), pending: None }
  }

  pub(crate) fn digest(&self) -> ContentDigest {
    self.digest
  }

  fn conflict(&mut self, digest: ContentDigest) -> CommandResult<DocumentPayload> {
    // Tokens are process-unique and only accepted from this exact open session.
    // They grant no path access: session validation always runs before saving.
    static NEXT_TOKEN: AtomicU64 = AtomicU64::new(1);
    let token = NEXT_TOKEN.fetch_add(1, Ordering::Relaxed).to_string();
    self.pending = Some((token.clone(), digest));
    CommandResult::file_changed(token)
  }

  pub fn save(&mut self, path: &str, content: &str, token: Option<&str>) -> CommandResult<DocumentPayload> {
    let expected = match token {
      None => self.digest,
      Some(token) => match &self.pending {
        Some((pending, digest)) if pending == token => *digest,
        _ => {
          return match fs::read(path) {
            Ok(bytes) => self.conflict(content_digest(&bytes)),
            Err(error) => save_io_error(error),
          }
        }
      },
    };
    match crate::file_access::save_markdown_file(path, content, &expected) {
      Ok(document) => {
        self.digest = content_digest(content.as_bytes());
        self.pending = None;
        CommandResult::success(DocumentPayload { document })
      }
      Err(SaveFailure::Changed(digest)) => self.conflict(digest),
      Err(SaveFailure::Io(error)) => save_io_error(error),
      Err(SaveFailure::Recovery { backup_path, replace_error, restore_error }) => CommandResult::failure(
        "SAVE_FAILED",
        if is_english() {
          format!(
            "Save failed and the original file couldn't be restored automatically. Your draft is kept. \
             Backup: {}. Replace error: {}. Restore error: {}.",
            backup_path.display(),
            replace_error,
            restore_error,
          )
        } else {
          format!(
            "保存失败，无法自动恢复原文件。草稿已保留。备份路径：{}。替换错误：{}。恢复错误：{}。",
            backup_path.display(),
            replace_error,
            restore_error,
          )
        },
      ),
    }
  }
}

fn save_io_error(error: io::Error) -> CommandResult<DocumentPayload> {
  match error.kind() {
    io::ErrorKind::NotFound => CommandResult::file_not_found(),
    _ => CommandResult::failure(
      "SAVE_FAILED",
      text(
        "保存失败，请检查权限或文件状态。草稿已保留。",
        "Save failed. Check the file's permissions and status. Your draft is kept.",
      ),
    ),
  }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SaveStage {
  Write,
  Sync,
  Replace,
}

pub fn atomic_write(path: &Path, content: &[u8], expected: &ContentDigest) -> Result<Metadata, SaveFailure> {
  atomic_write_with(path, content, expected, |_| Ok(()))
}

fn check_disk(path: &Path, expected: &ContentDigest) -> Result<(), SaveFailure> {
  let actual = content_digest(&fs::read(path)?);
  if actual != *expected {
    return Err(SaveFailure::Changed(actual));
  }
  Ok(())
}

fn atomic_write_with(
  path: &Path,
  content: &[u8],
  expected: &ContentDigest,
  mut before: impl FnMut(SaveStage) -> io::Result<()>,
) -> Result<Metadata, SaveFailure> {
  let metadata = fs::metadata(path)?;
  if !metadata.is_file() || metadata.permissions().readonly() {
    return Err(io::Error::new(io::ErrorKind::PermissionDenied, "target is not writable").into());
  }
  check_disk(path, expected)?;
  let parent =
    path.parent().ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "missing directory"))?;
  let mut temporary = match tempfile::Builder::new().prefix(SAVE_TEMP_PREFIX).tempfile_in(parent) {
    Ok(temporary) => temporary,
    // The folder takes no new files while the file itself may be written (a
    // shared folder, a file-only grant): write the file in place instead.
    Err(error) if error.kind() == io::ErrorKind::PermissionDenied => {
      return write_in_place(path, content, expected, before);
    }
    Err(error) => return Err(error.into()),
  };
  before(SaveStage::Write)?;
  temporary.write_all(content)?;
  // Windows ReplaceFileW merges the original file's ACL and attributes. On Unix,
  // rename replaces the inode, so copy its owner, extended attributes (POSIX
  // ACLs, Finder tags) and mode before making the new file durable. Owner and
  // attributes are kept where the system allows it; the mode always.
  #[cfg(unix)]
  keep_unix_identity(path, &metadata, temporary.as_file());
  #[cfg(not(windows))]
  temporary.as_file().set_permissions(metadata.permissions())?;
  before(SaveStage::Sync)?;
  temporary.as_file().sync_all()?;
  let saved_metadata = temporary.as_file().metadata()?;
  // Close the staging handle before ReplaceFileW. TempPath keeps RAII cleanup
  // active without holding a handle that denies the OS replacement operation.
  let temporary = temporary.into_temp_path();
  before(SaveStage::Replace)?;
  #[cfg(windows)]
  let backup = tempfile::Builder::new()
    .prefix(".vellora-save-backup-")
    .suffix(".md")
    .tempfile_in(parent)?
    .into_temp_path();
  check_disk(path, expected)?;
  #[cfg(windows)]
  replace_file(&temporary, path, backup)?;
  #[cfg(not(windows))]
  replace_file(&temporary, path)?;
  // Do not read the destination back: a later read failure or external write must
  // not turn an already committed save into a reported failure or a stale baseline.
  Ok(saved_metadata)
}

/// Names of the staging files a save creates beside the document. One left by
/// a crash is removed when a document in that folder is opened again.
pub(crate) const SAVE_TEMP_PREFIX: &str = ".vellora-save-";

/// Staging files older than this are left over from a save that never
/// finished (the process was killed or crashed between writing and replacing).
const STALE_SAVE_FILE_AGE: std::time::Duration = std::time::Duration::from_secs(24 * 60 * 60);

/// Removes the staging files a crashed save left beside `document`: a
/// `.vellora-save-XXXXXX` temporary older than a day, and an empty
/// `.vellora-save-backup-XXXXXX.md`. A backup with content is the copy a failed
/// Windows recovery reported to the user, so it is never removed here.
pub fn remove_stale_save_files(document: &Path) {
  let Some(parent) = document.parent() else { return };
  let Ok(entries) = fs::read_dir(parent) else { return };
  let now = std::time::SystemTime::now();
  for entry in entries.flatten() {
    let name = entry.file_name();
    let Some(rest) = name.to_str().and_then(|name| name.strip_prefix(SAVE_TEMP_PREFIX)) else { continue };
    let (backup, random) = match rest.strip_prefix("backup-") {
      Some(backup) => (true, backup.strip_suffix(".md").unwrap_or("")),
      None => (false, rest),
    };
    if random.len() != 6 || !random.bytes().all(|byte| byte.is_ascii_alphanumeric()) {
      continue;
    }
    // Not followed: a link is never a staging file of ours.
    let Ok(metadata) = entry.metadata() else { continue };
    let old = metadata
      .modified()
      .ok()
      .and_then(|at| now.duration_since(at).ok())
      .is_some_and(|age| age >= STALE_SAVE_FILE_AGE);
    if metadata.is_file() && old && (!backup || metadata.len() == 0) {
      let _ = fs::remove_file(entry.path());
    }
  }
}

/// Saving in place, for a file whose folder cannot take the staging file. The
/// original bytes are checked against the baseline, kept in memory and in a
/// copy outside the folder, and written back if the new content cannot be
/// written completely. Only a copy that could not be put back is retained.
fn write_in_place(
  path: &Path,
  content: &[u8],
  expected: &ContentDigest,
  mut before: impl FnMut(SaveStage) -> io::Result<()>,
) -> Result<Metadata, SaveFailure> {
  let mut file = fs::OpenOptions::new().read(true).write(true).open(path)?;
  let mut original = Vec::new();
  file.read_to_end(&mut original)?;
  let actual = content_digest(&original);
  if actual != *expected {
    return Err(SaveFailure::Changed(actual));
  }
  let mut backup = tempfile::Builder::new().prefix("vellora-save-backup-").tempfile()?;
  backup.write_all(&original)?;
  backup.as_file().sync_all()?;
  let backup = backup.into_temp_path();
  before(SaveStage::Write)?;
  let mut overwrite = |bytes: &[u8], before: &mut dyn FnMut(SaveStage) -> io::Result<()>| -> io::Result<()> {
    file.rewind()?;
    file.set_len(0)?;
    file.write_all(bytes)?;
    before(SaveStage::Sync)?;
    file.sync_all()
  };
  if let Err(error) = overwrite(content, &mut before) {
    if let Err(restore_error) = overwrite(&original, &mut |_| Ok(())) {
      let backup_path = backup.to_path_buf();
      let _ = backup.keep();
      return Err(SaveFailure::Recovery { backup_path, replace_error: error, restore_error });
    }
    return Err(error.into());
  }
  Ok(file.metadata()?)
}

#[cfg(unix)]
fn keep_unix_identity(path: &Path, metadata: &Metadata, replacement: &fs::File) {
  use std::os::unix::fs::MetadataExt;
  // Root may restore any owner; a user only a group they belong to.
  if std::os::unix::fs::fchown(replacement, Some(metadata.uid()), Some(metadata.gid())).is_err() {
    let _ = std::os::unix::fs::fchown(replacement, None, Some(metadata.gid()));
  }
  if let Ok(original) = fs::File::open(path) {
    copy_extended_attributes(&original, replacement);
  }
}

#[cfg(any(target_os = "linux", target_os = "android", target_os = "macos"))]
fn copy_extended_attributes(from: &fs::File, to: &fs::File) {
  use std::os::unix::io::AsRawFd;
  #[cfg(target_os = "macos")]
  unsafe fn list(fd: i32, buffer: *mut libc::c_char, size: usize) -> isize {
    libc::flistxattr(fd, buffer, size, 0)
  }
  #[cfg(not(target_os = "macos"))]
  unsafe fn list(fd: i32, buffer: *mut libc::c_char, size: usize) -> isize {
    libc::flistxattr(fd, buffer, size)
  }
  #[cfg(target_os = "macos")]
  unsafe fn get(fd: i32, name: *const libc::c_char, value: *mut libc::c_void, size: usize) -> isize {
    libc::fgetxattr(fd, name, value, size, 0, 0)
  }
  #[cfg(not(target_os = "macos"))]
  unsafe fn get(fd: i32, name: *const libc::c_char, value: *mut libc::c_void, size: usize) -> isize {
    libc::fgetxattr(fd, name, value, size)
  }
  #[cfg(target_os = "macos")]
  unsafe fn set(fd: i32, name: *const libc::c_char, value: *const libc::c_void, size: usize) -> i32 {
    libc::fsetxattr(fd, name, value, size, 0, 0)
  }
  #[cfg(not(target_os = "macos"))]
  unsafe fn set(fd: i32, name: *const libc::c_char, value: *const libc::c_void, size: usize) -> i32 {
    libc::fsetxattr(fd, name, value, size, 0)
  }
  let (source, target) = (from.as_raw_fd(), to.as_raw_fd());
  // SAFETY: every buffer passed is valid for the length given with it, and
  // the names come NUL-terminated from flistxattr.
  unsafe {
    let size = list(source, std::ptr::null_mut(), 0);
    if size <= 0 {
      return;
    }
    let mut names = vec![0u8; size as usize];
    let size = list(source, names.as_mut_ptr().cast(), names.len());
    if size <= 0 {
      return;
    }
    names.truncate(size as usize);
    for name in names.split(|byte| *byte == 0).filter(|name| !name.is_empty()) {
      let Ok(name) = std::ffi::CString::new(name) else { continue };
      let length = get(source, name.as_ptr(), std::ptr::null_mut(), 0);
      if length < 0 {
        continue;
      }
      let mut value = vec![0u8; length as usize];
      let length = get(source, name.as_ptr(), value.as_mut_ptr().cast(), value.len());
      if length < 0 {
        continue;
      }
      // An attribute this user may not set (security.*, a system one) is left out.
      let _ = set(target, name.as_ptr(), value.as_ptr().cast(), length as usize);
    }
  }
}

#[cfg(all(unix, not(any(target_os = "linux", target_os = "android", target_os = "macos"))))]
fn copy_extended_attributes(_from: &fs::File, _to: &fs::File) {}

#[cfg(windows)]
pub(crate) fn wide_path(path: &Path) -> Vec<u16> {
  use std::os::windows::ffi::OsStrExt;
  path.as_os_str().encode_wide().chain(Some(0)).collect()
}

#[cfg(windows)]
fn replace_file(temporary: &Path, path: &Path, backup: tempfile::TempPath) -> Result<(), SaveFailure> {
  use windows_sys::Win32::Storage::FileSystem::ReplaceFileW;
  let target = wide_path(path);
  let replacement = wide_path(temporary);
  let backup_name = wide_path(&backup);
  // Supplying a backup preserves the target on a 1176 failure. Flags 0 keep
  // ACL merging mandatory.
  let succeeded = unsafe {
    ReplaceFileW(
      target.as_ptr(),
      replacement.as_ptr(),
      backup_name.as_ptr(),
      0,
      std::ptr::null(),
      std::ptr::null(),
    )
  };
  if succeeded == 0 {
    Err(recover_failed_replacement(path, backup, io::Error::last_os_error()))
  } else {
    Ok(())
  }
}

#[cfg(windows)]
fn recover_failed_replacement(
  path: &Path,
  mut backup: tempfile::TempPath,
  replace_error: io::Error,
) -> SaveFailure {
  use windows_sys::Win32::Foundation::ERROR_UNABLE_TO_MOVE_REPLACEMENT_2;
  use windows_sys::Win32::Storage::FileSystem::MoveFileExW;

  if replace_error.raw_os_error() != Some(ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 as i32) {
    return replace_error.into();
  }

  // On 1177 the backup now holds the original. Keep it if another writer has
  // reclaimed the target name or Windows otherwise refuses to move it back.
  backup.disable_cleanup(true);
  let backup_name = wide_path(&backup);
  let target = wide_path(path);
  if unsafe { MoveFileExW(backup_name.as_ptr(), target.as_ptr(), 0) } == 0 {
    let restore_error = io::Error::last_os_error();
    return SaveFailure::Recovery { backup_path: backup.to_path_buf(), replace_error, restore_error };
  }
  replace_error.into()
}

#[cfg(not(windows))]
fn replace_file(temporary: &Path, path: &Path) -> io::Result<()> {
  fs::rename(temporary, path)
}

#[cfg(test)]
mod tests {
  use super::*;
  use tempfile::tempdir;

  fn temp_file(name: &str, content: &str) -> (tempfile::TempDir, std::path::PathBuf) {
    let dir = tempdir().unwrap();
    let path = dir.path().join(name);
    fs::write(&path, content).unwrap();
    (dir, path)
  }

  fn conflict_token(result: CommandResult<DocumentPayload>) -> String {
    let err = result.into_result().unwrap_err();
    assert_eq!(err.code, "FILE_CHANGED");
    err.conflict_token.expect("expected conflict token")
  }

  #[test]
  fn same_size_external_changes_require_confirmation_of_the_current_version() {
    let (_dir, path) = temp_file("note.md", "first");
    let mut baseline = SaveBaseline::new("first");
    fs::write(&path, "other").unwrap();
    let first = conflict_token(baseline.save(path.to_str().unwrap(), "draft", None));
    assert_eq!(fs::read_to_string(&path).unwrap(), "other");
    fs::write(&path, "again").unwrap();
    let second = conflict_token(baseline.save(path.to_str().unwrap(), "draft", Some(&first)));
    assert_ne!(first, second);
    assert_eq!(fs::read_to_string(&path).unwrap(), "again");
    baseline.save(path.to_str().unwrap(), "draft", Some(&second)).into_result().unwrap();
    assert_eq!(fs::read_to_string(&path).unwrap(), "draft");
    assert_eq!(baseline.digest, content_digest(b"draft"));
    assert!(baseline.pending.is_none());
    conflict_token(baseline.save(path.to_str().unwrap(), "stale", Some(&second)));
    assert_eq!(fs::read_to_string(&path).unwrap(), "draft");
  }

  #[test]
  fn tokens_are_not_reusable_after_reopening_or_between_sessions() {
    let (_dir, path) = temp_file("note.md", "external");
    let mut first = SaveBaseline::new("original");
    let token = conflict_token(first.save(path.to_str().unwrap(), "draft", None));
    let mut reopened = SaveBaseline::new("external");
    let replacement = conflict_token(reopened.save(path.to_str().unwrap(), "stale draft", Some(&token)));
    assert_ne!(token, replacement);
    assert_eq!(fs::read_to_string(&path).unwrap(), "external");
  }

  #[test]
  fn detects_external_write_between_temporary_write_and_replacement() {
    let (dir, path) = temp_file("note.md", "original");
    let result = atomic_write_with(&path, b"draft", &content_digest(b"original"), |stage| {
      if stage == SaveStage::Replace {
        fs::write(&path, "external")?;
      }
      Ok(())
    });
    assert!(matches!(result, Err(SaveFailure::Changed(_))));
    assert_eq!(fs::read_to_string(&path).unwrap(), "external");
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
  }

  #[test]
  fn write_sync_and_replace_failures_keep_original_and_remove_temporary_files() {
    for failing_stage in [SaveStage::Write, SaveStage::Sync, SaveStage::Replace] {
      let (dir, path) = temp_file("note.md", "original");
      let result = atomic_write_with(&path, b"draft", &content_digest(b"original"), |stage| {
        if stage == failing_stage {
          Err(io::Error::other("injected disk failure"))
        } else {
          Ok(())
        }
      });
      assert!(matches!(result, Err(SaveFailure::Io(_))), "{failing_stage:?}");
      assert_eq!(fs::read_to_string(&path).unwrap(), "original");
      assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
    }
  }

  #[test]
  fn deleted_target_is_not_recreated_and_failed_save_keeps_baseline() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("deleted.md");
    let mut baseline = SaveBaseline::new("original");
    assert_eq!(
      baseline.save(path.to_str().unwrap(), "draft", None).into_result().unwrap_err().code,
      "NOT_FOUND"
    );
    assert!(!path.exists());
    assert_eq!(baseline.digest, content_digest(b"original"));
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 0);
  }

  #[test]
  fn readonly_target_is_not_replaced() {
    let (dir, path) = temp_file("readonly.md", "original");
    let original_permissions = fs::metadata(&path).unwrap().permissions();
    let mut readonly = original_permissions.clone();
    readonly.set_readonly(true);
    fs::set_permissions(&path, readonly).unwrap();
    let result = atomic_write(&path, b"draft", &content_digest(b"original"));
    let bytes = fs::read(&path).unwrap();
    fs::set_permissions(&path, original_permissions).unwrap();
    assert!(matches!(result, Err(SaveFailure::Io(_))));
    assert_eq!(bytes, b"original");
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
  }

  #[cfg(windows)]
  #[test]
  fn windows_file_open_without_delete_sharing_cannot_be_replaced() {
    use std::os::windows::fs::OpenOptionsExt;
    let (dir, path) = temp_file("occupied.md", "original");
    let handle = fs::OpenOptions::new().read(true).share_mode(1).open(&path).unwrap();
    let result = atomic_write(&path, b"draft", &content_digest(b"original"));
    assert!(matches!(result, Err(SaveFailure::Io(_))));
    assert_eq!(fs::read(&path).unwrap(), b"original");
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
    drop(handle);
    atomic_write(&path, b"draft", &content_digest(b"original")).unwrap();
    assert_eq!(fs::read(&path).unwrap(), b"draft");
  }

  #[cfg(windows)]
  #[test]
  fn windows_failed_replacement_restores_or_preserves_original() {
    use windows_sys::Win32::Foundation::{
      ERROR_UNABLE_TO_MOVE_REPLACEMENT, ERROR_UNABLE_TO_MOVE_REPLACEMENT_2,
    };

    for (code, recreated) in [
      (ERROR_UNABLE_TO_MOVE_REPLACEMENT, false),
      (ERROR_UNABLE_TO_MOVE_REPLACEMENT_2, false),
      (ERROR_UNABLE_TO_MOVE_REPLACEMENT_2, true),
    ] {
      let (dir, target) = temp_file("note.md", "original");
      let backup = tempfile::NamedTempFile::new_in(dir.path()).unwrap().into_temp_path();
      let backup_path = backup.to_path_buf();
      // Reproduce the documented on-disk state at each native error boundary.
      if code == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 {
        fs::rename(&target, &backup_path).unwrap();
      }
      if recreated {
        fs::write(&target, b"new external revision").unwrap();
      }

      let failure = recover_failed_replacement(&target, backup, io::Error::from_raw_os_error(code as i32));
      if recreated {
        let SaveFailure::Recovery { backup_path: retained, replace_error, restore_error } = failure else {
          panic!("expected recovery failure, got {failure:?}");
        };
        assert_eq!(retained, backup_path);
        assert_eq!(replace_error.raw_os_error(), Some(code as i32));
        assert!(restore_error.raw_os_error().is_some());
        assert_eq!(fs::read(&retained).unwrap(), b"original");
        assert_eq!(fs::read(&target).unwrap(), b"new external revision");
      } else {
        assert!(matches!(failure, SaveFailure::Io(error) if error.raw_os_error() == Some(code as i32)));
        assert_eq!(fs::read(&target).unwrap(), b"original");
        assert!(!backup_path.exists());
        atomic_write(&target, b"draft", &content_digest(b"original")).unwrap();
        assert_eq!(fs::read(&target).unwrap(), b"draft");
        assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
      }
    }
  }

  #[cfg(unix)]
  #[test]
  fn a_writable_file_in_a_read_only_folder_is_saved_in_place() {
    use std::os::unix::fs::{MetadataExt, PermissionsExt};
    let (dir, path) = temp_file("note.md", "orig\n");
    let inode = fs::metadata(&path).unwrap().ino();
    fs::set_permissions(dir.path(), fs::Permissions::from_mode(0o555)).unwrap();
    let saved = atomic_write(&path, b"draft\n", &content_digest(b"orig\n"));
    // A changed file is still a conflict, never overwritten.
    fs::set_permissions(dir.path(), fs::Permissions::from_mode(0o755)).unwrap();
    fs::write(&path, "external\n").unwrap();
    fs::set_permissions(dir.path(), fs::Permissions::from_mode(0o555)).unwrap();
    let conflict = atomic_write(&path, b"stale\n", &content_digest(b"draft\n"));
    let after = fs::read(&path).unwrap();
    let entries = fs::read_dir(dir.path()).unwrap().count();
    fs::set_permissions(dir.path(), fs::Permissions::from_mode(0o755)).unwrap();
    assert!(saved.is_ok(), "{saved:?}");
    assert!(matches!(conflict, Err(SaveFailure::Changed(_))), "{conflict:?}");
    assert_eq!(after, b"external\n");
    assert_eq!(fs::metadata(&path).unwrap().ino(), inode);
    assert_eq!(entries, 1);
  }

  #[test]
  fn an_in_place_save_that_fails_part_way_puts_the_original_back() {
    let (dir, path) = temp_file("note.md", "original");
    let result = write_in_place(&path, b"draft that fails", &content_digest(b"original"), |stage| {
      if stage == SaveStage::Sync {
        Err(io::Error::other("injected disk failure"))
      } else {
        Ok(())
      }
    });
    assert!(matches!(result, Err(SaveFailure::Io(_))), "{result:?}");
    assert_eq!(fs::read(&path).unwrap(), b"original");
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 1);
    write_in_place(&path, b"draft", &content_digest(b"original"), |_| Ok(())).unwrap();
    assert_eq!(fs::read(&path).unwrap(), b"draft");
  }

  #[cfg(target_os = "linux")]
  #[test]
  fn replacement_keeps_extended_attributes() {
    use std::os::unix::ffi::OsStrExt;
    let (_dir, path) = temp_file("tagged.md", "original");
    let name = std::ffi::CString::new("user.vellora.tag").unwrap();
    let location = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
    let value = b"blue";
    // Some file systems take no user attributes: nothing to keep there.
    if unsafe { libc::setxattr(location.as_ptr(), name.as_ptr(), value.as_ptr().cast(), value.len(), 0) } != 0
    {
      return;
    }
    atomic_write(&path, b"draft", &content_digest(b"original")).unwrap();
    let mut read = [0u8; 16];
    let length =
      unsafe { libc::getxattr(location.as_ptr(), name.as_ptr(), read.as_mut_ptr().cast(), read.len()) };
    assert_eq!(fs::read(&path).unwrap(), b"draft");
    assert_eq!(length, value.len() as isize);
    assert_eq!(&read[..value.len()], value);
  }

  #[test]
  fn stale_save_files_are_removed_when_a_document_beside_them_opens() {
    let (dir, path) = temp_file("note.md", "text");
    let day_ago = std::time::SystemTime::now() - std::time::Duration::from_secs(25 * 60 * 60);
    let make = |name: &str, content: &str, old: bool| {
      let file = dir.path().join(name);
      fs::write(&file, content).unwrap();
      if old {
        fs::File::options().write(true).open(&file).unwrap().set_modified(day_ago).unwrap();
      }
      file
    };
    let stale = make(".vellora-save-Ab12Cd", "partial", true);
    let fresh = make(".vellora-save-Zz9911", "in progress", false);
    let empty_backup = make(".vellora-save-backup-Qw34Er.md", "", true);
    let kept_backup = make(".vellora-save-backup-Ty56Ui.md", "original the user was told about", true);
    let other = make(".vellora-save-notes.md", "not ours", true);
    remove_stale_save_files(&path);
    assert!(!stale.exists());
    assert!(!empty_backup.exists());
    assert!(fresh.exists() && kept_backup.exists() && other.exists() && path.exists());
  }

  #[cfg(unix)]
  #[test]
  fn replacement_preserves_unix_mode() {
    use std::os::unix::fs::PermissionsExt;
    let (_dir, path) = temp_file("private.md", "original");
    fs::set_permissions(&path, fs::Permissions::from_mode(0o640)).unwrap();
    atomic_write(&path, b"draft", &content_digest(b"original")).unwrap();
    assert_eq!(fs::metadata(path).unwrap().permissions().mode() & 0o777, 0o640);
  }

  #[cfg(windows)]
  #[test]
  fn windows_replacement_preserves_the_targets_protected_acl() {
    use windows_sys::Win32::Security::Authorization::{SetNamedSecurityInfoW, SE_FILE_OBJECT};
    use windows_sys::Win32::Security::{
      GetFileSecurityW, GetSecurityDescriptorDacl, DACL_SECURITY_INFORMATION,
      PROTECTED_DACL_SECURITY_INFORMATION, SE_DACL_PROTECTED,
    };
    fn dacl(path: &[u16]) -> Vec<u8> {
      let mut needed = 0;
      unsafe {
        GetFileSecurityW(path.as_ptr(), DACL_SECURITY_INFORMATION, std::ptr::null_mut(), 0, &mut needed);
      }
      assert!(needed > 0);
      let mut descriptor = vec![0u8; needed as usize];
      let ok = unsafe {
        GetFileSecurityW(
          path.as_ptr(),
          DACL_SECURITY_INFORMATION,
          descriptor.as_mut_ptr().cast(),
          needed,
          &mut needed,
        )
      };
      assert_ne!(ok, 0, "{}", io::Error::last_os_error());
      descriptor
    }
    let (_dir, path) = temp_file("private.md", "original");
    let wide = wide_path(&path);
    let mut descriptor = dacl(&wide);
    let mut present = 0;
    let mut defaulted = 0;
    let mut acl = std::ptr::null_mut();
    let ok = unsafe {
      GetSecurityDescriptorDacl(descriptor.as_mut_ptr().cast(), &mut present, &mut acl, &mut defaulted)
    };
    assert_ne!(ok, 0, "{}", io::Error::last_os_error());
    assert_ne!(present, 0);
    let error = unsafe {
      SetNamedSecurityInfoW(
        wide.as_ptr(),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        std::ptr::null_mut(),
        std::ptr::null_mut(),
        acl,
        std::ptr::null(),
      )
    };
    assert_eq!(error, 0);
    let before = dacl(&wide);
    assert_ne!(u16::from_le_bytes([before[2], before[3]]) & SE_DACL_PROTECTED, 0);
    atomic_write(&path, b"draft", &content_digest(b"original")).unwrap();
    let after = dacl(&wide);
    assert_ne!(u16::from_le_bytes([after[2], after[3]]) & SE_DACL_PROTECTED, 0);
    // The auto-inherited bookkeeping bit may change; the ACL itself and its
    // protection against parent inheritance must be preserved exactly.
    let acl_offset = |data: &[u8]| u32::from_le_bytes(data[16..20].try_into().unwrap()) as usize;
    assert!(after[acl_offset(&after)..] == before[acl_offset(&before)..], "target ACL changed");
  }
}
