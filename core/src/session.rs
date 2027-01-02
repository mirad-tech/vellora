//! Single-document session state machine.
//!
//! Ported from the frozen baseline (`src-tauri/src/lib.rs`) minus the Tauri
//! window/IPC glue. The invariants that matter for data safety are preserved:
//!
//! * only the currently opened document may be saved or used as a link base;
//! * a queued save re-validates the session after a document switch;
//! * inspection never mutates session, dirty flag, or close intent;
//! * a failed open never clears session, dirty flag, or a pending close prompt.

use std::ffi::{OsStr, OsString};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, MutexGuard};

use crate::file_access;
use crate::i18n::{is_english, text, trash_name};
use crate::path_policy;
use crate::reliable_save::{content_digest, SaveBaseline};
use crate::rename;
use crate::types::{
  CommandResult, DeletePayload, DeleteTargetPayload, DocumentPayload, EmptyPayload, LinkInspectData,
  MoveTargetPayload, RelocatedPath, RenamePayload, RenameTargetPayload,
};

#[derive(Debug, Default)]
pub struct SessionState {
  /// Serializes disk reads/session replacement with saves, including the final
  /// fingerprint check and atomic replacement.
  pub document_operation: Mutex<()>,
  save_baseline: Mutex<Option<SaveBaseline>>,
  /// Only the currently opened document may be saved / used as a link base.
  pub current_document: Mutex<Option<PathBuf>>,
  /// Documents open in other tabs, with the baseline each was opened or last
  /// saved with. None of them can be saved until `activate_document_session`
  /// makes it the current document again, with its own baseline, so a change
  /// made on disk meanwhile is still caught when it is saved. The flag says
  /// whether the tab holds unsaved changes, which `is_open_document` protects.
  parked: Mutex<Vec<(PathBuf, SaveBaseline, bool)>>,
}

pub fn lock_mutex<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
  mutex.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
}

pub fn remember_opened(state: &SessionState, result: &CommandResult<DocumentPayload>) {
  if let CommandResult::Ok { data, .. } = result {
    let path = PathBuf::from(&data.document.path);
    // Opened afresh: a parked copy of the same file is stale.
    lock_mutex(&state.parked).retain(|(parked, _, _)| !path_policy::paths_equal(parked, &path));
    *lock_mutex(&state.current_document) = Some(path);
    *lock_mutex(&state.save_baseline) = Some(SaveBaseline::new(&data.document.content));
  }
}

/// Keeps the current document open in a tab that is being left: its path and
/// baseline are parked, and no document is current until another is opened or
/// activated. `claimed_path` must be the current document.
pub fn park_document_session(
  state: &SessionState,
  claimed_path: &str,
  dirty: bool,
) -> CommandResult<EmptyPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let session = match require_session(state, claimed_path) {
    Ok(session) => session,
    Err(failure) => return failure,
  };
  let mut current = lock_mutex(&state.current_document);
  let baseline = lock_mutex(&state.save_baseline).take();
  *current = None;
  if let Some(baseline) = baseline {
    let mut parked = lock_mutex(&state.parked);
    parked.retain(|(path, _, _)| !path_policy::paths_equal(path, &session));
    parked.push((session, baseline, dirty));
  }
  CommandResult::success(EmptyPayload {})
}

/// Makes a parked document current again with the baseline it was parked
/// with. The current document, if any, is parked in its place.
pub fn activate_document_session(state: &SessionState, path: &str) -> CommandResult<EmptyPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let wanted = PathBuf::from(path.trim());
  let mut current = lock_mutex(&state.current_document);
  let mut baseline = lock_mutex(&state.save_baseline);
  let mut parked = lock_mutex(&state.parked);
  if current.as_deref().is_some_and(|doc| path_policy::paths_equal(doc, &wanted)) {
    return CommandResult::success(EmptyPayload {});
  }
  let Some(index) = parked.iter().position(|(parked, _, _)| path_policy::paths_equal(parked, &wanted)) else {
    return CommandResult::failure(
      "NOT_PARKED",
      text("文档会话不匹配，请重新打开文件。", "Document session mismatch. Reopen the file."),
    );
  };
  let (next_path, next_baseline, _) = parked.remove(index);
  if let (Some(previous), Some(previous_baseline)) = (current.take(), baseline.take()) {
    parked.push((previous, previous_baseline, false));
  }
  *current = Some(next_path);
  *baseline = Some(next_baseline);
  CommandResult::success(EmptyPayload {})
}

/// A tab closed: its parked document is forgotten.
pub fn close_parked_session(state: &SessionState, path: &str) -> CommandResult<EmptyPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let wanted = PathBuf::from(path.trim());
  lock_mutex(&state.parked).retain(|(parked, _, _)| !path_policy::paths_equal(parked, &wanted));
  CommandResult::success(EmptyPayload {})
}

/// Parked documents at or inside `entry` follow it to `target`. Returns each
/// parked path before and after, exactly as the core now holds it, so the tabs
/// holding them can name the same path when they are activated again.
fn relocate_parked(state: &SessionState, entry: &Path, target: &Path, is_dir: bool) -> Vec<RelocatedPath> {
  let mut moved = Vec::new();
  for (path, _, _) in lock_mutex(&state.parked).iter_mut() {
    let inside = if is_dir {
      path_policy::is_path_inside_directory(path, entry)
    } else {
      path_policy::paths_equal(path, entry)
    };
    if inside {
      let from = path.to_string_lossy().into_owned();
      *path = relocate(path, entry, target);
      moved.push(RelocatedPath { from, to: path.to_string_lossy().into_owned() });
    }
  }
  moved
}

/// Opens a Markdown file and makes it the session document. The read and the
/// session switch hold `document_operation` (then `current_document`, the same
/// order as every other session operation), so an operation that checked the
/// open document under that lock, such as a wiki link rewrite of another file,
/// finishes its write before this file can become the open document.
pub fn open_document_session(state: &SessionState, path: &str) -> CommandResult<DocumentPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let result = file_access::read_markdown_file(path);
  remember_opened(state, &result);
  if let CommandResult::Ok { data, .. } = &result {
    crate::reliable_save::remove_stale_save_files(Path::new(&data.document.path));
  }
  result
}

fn require_session<T>(state: &SessionState, claimed_path: &str) -> Result<PathBuf, CommandResult<T>> {
  let current = lock_mutex(&state.current_document);
  let Some(ref session) = *current else {
    return Err(CommandResult::no_document());
  };

  let claimed = PathBuf::from(claimed_path.trim());
  if claimed_path.trim().is_empty() || !path_policy::paths_equal(session, &claimed) {
    return Err(CommandResult::failure(
      "SESSION_MISMATCH",
      text("文档会话不匹配，请重新打开文件。", "Document session mismatch. Reopen the file."),
    ));
  }

  Ok(session.clone())
}

pub fn require_session_document(
  state: &SessionState,
  claimed_path: &str,
) -> Result<PathBuf, CommandResult<EmptyPayload>> {
  require_session(state, claimed_path)
}

/// Pure inspect: does not mutate session, unsaved flag, or close flags.
pub fn inspect_link_session(
  state: &SessionState,
  document_path: &str,
  href: &str,
) -> CommandResult<LinkInspectData> {
  let session = match require_session(state, document_path) {
    Ok(p) => p,
    Err(e) => return e,
  };
  crate::link_access::inspect_markdown_link(session.to_string_lossy().as_ref(), href)
}

/// Open a local Markdown link only after the caller has confirmed discard.
/// Re-validates session and href; switches current_document only on success.
/// The link may also be followed from a document just parked in its tab (the
/// link opens in a new tab): it is still checked from that document, now.
pub fn open_link_session(
  state: &SessionState,
  document_path: &str,
  href: &str,
) -> CommandResult<DocumentPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let session = match require_session(state, document_path) {
    Ok(p) => p,
    Err(e) => {
      let wanted = PathBuf::from(document_path.trim());
      let parked = lock_mutex(&state.parked)
        .iter()
        .find(|(parked, _, _)| !document_path.trim().is_empty() && path_policy::paths_equal(parked, &wanted))
        .map(|(parked, _, _)| parked.clone());
      match parked {
        Some(parked) => parked,
        None => return e,
      }
    }
  };

  match crate::link_access::inspect_markdown_link(session.to_string_lossy().as_ref(), href) {
    CommandResult::Ok { data: LinkInspectData::Markdown { document, .. }, .. } => {
      let result = CommandResult::success(DocumentPayload { document });
      remember_opened(state, &result);
      result
    }
    CommandResult::Ok { data: LinkInspectData::External { .. }, .. } => CommandResult::failure(
      "UNSUPPORTED_LINK",
      text("请使用外链确认流程打开 HTTP(S) 链接。", "Open HTTP(S) links through the external link prompt."),
    ),
    CommandResult::Err { code, message, .. } => CommandResult::failure(code, message),
  }
}

fn comparable_text(text: &str) -> String {
  let body = text.strip_prefix('\u{feff}').unwrap_or(text);
  body.replace("\r\n", "\n").replace('\r', "\n")
}

/// Adopts an external disk change that altered only line endings or a leading
/// UTF-8 BOM, atomically under `document_operation`. Never updates
/// `save_baseline` when the session baseline does not match `expected_saved`
/// or when the file on disk has real content changes, so an external edit
/// racing with adoption can never silently overwrite the baseline.
pub fn adopt_line_ending_session(
  state: &SessionState,
  claimed_path: &str,
  expected_saved: &str,
) -> CommandResult<DocumentPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let session = match require_session(state, claimed_path) {
    Ok(p) => p,
    Err(e) => return e,
  };
  let expected_digest = content_digest(expected_saved.as_bytes());
  {
    let baseline = lock_mutex(&state.save_baseline);
    let Some(current) = baseline.as_ref() else {
      return CommandResult::no_document();
    };
    if current.digest() != expected_digest {
      return CommandResult::failure("BASELINE_CHANGED", "baseline changed");
    }
  }
  let result = file_access::read_markdown_file(session.to_string_lossy().as_ref());
  let CommandResult::Ok { data, .. } = result else {
    return result;
  };
  if data.document.content == expected_saved {
    return CommandResult::failure("UNCHANGED", "unchanged");
  }
  if comparable_text(&data.document.content) != comparable_text(expected_saved) {
    return CommandResult::failure("CONTENT_CHANGED", "content changed");
  }
  *lock_mutex(&state.save_baseline) = Some(SaveBaseline::new(&data.document.content));
  CommandResult::success(data)
}

pub fn save_document_session(
  state: &SessionState,
  path: &str,
  content: &str,
  conflict_token: Option<&str>,
) -> CommandResult<DocumentPayload> {
  let _operation = lock_mutex(&state.document_operation);
  let session = match require_session(state, path) {
    Ok(p) => p,
    Err(e) => return e,
  };

  let mut baseline = lock_mutex(&state.save_baseline);
  let Some(baseline) = baseline.as_mut() else {
    return CommandResult::no_document();
  };
  // The editor owns dirty state: input received while saving must not lose
  // close protection when an older revision finishes writing.
  baseline.save(session.to_string_lossy().as_ref(), content, conflict_token)
}

fn session_contains(current: &Option<PathBuf>, entry: &Path, is_dir: bool) -> bool {
  current.as_deref().is_some_and(|doc| {
    if is_dir {
      path_policy::is_path_inside_directory(doc, entry)
    } else {
      path_policy::paths_equal(doc, entry)
    }
  })
}

fn rename_or_move_failure<T>(
  error: &io::Error,
  code: &str,
  busy: &str,
  on_exists: fn() -> CommandResult<T>,
  prefix: &str,
  check_other_drive: bool,
) -> CommandResult<T> {
  // ERROR_NOT_SAME_DEVICE on Windows, EXDEV elsewhere: the move would be a copy.
  if check_other_drive && error.raw_os_error() == Some(if cfg!(windows) { 17 } else { 18 }) {
    return CommandResult::failure("OTHER_DRIVE", other_drive());
  }
  match error.kind() {
    io::ErrorKind::NotFound => CommandResult::entry_not_found(),
    io::ErrorKind::AlreadyExists => on_exists(),
    io::ErrorKind::PermissionDenied => CommandResult::failure(code, busy),
    // ERROR_SHARING_VIOLATION / ERROR_LOCK_VIOLATION have no stable ErrorKind.
    _ if cfg!(windows) && matches!(error.raw_os_error(), Some(32 | 33)) => CommandResult::failure(code, busy),
    _ => CommandResult::failure(code, format!("{prefix}{error}")),
  }
}

fn rename_failure<T>(error: &io::Error) -> CommandResult<T> {
  rename_or_move_failure(
    error,
    "RENAME_FAILED",
    text(
      "无法重命名：文件或文件夹可能正被其他程序使用，或没有写入权限。",
      "Can't rename: the file or folder may be in use by another program, or you don't have write permission.",
    ),
    CommandResult::target_exists,
    text("无法重命名：", "Can't rename: "),
    false,
  )
}

/// `document` is inside `from` (checked case-insensitively on Windows), so its
/// leading components name `from`; keep only the remainder under the new name.
fn relocate(document: &Path, from: &Path, to: &Path) -> PathBuf {
  let mut moved = to.to_path_buf();
  for component in document.components().skip(from.components().count()) {
    moved.push(component.as_os_str());
  }
  moved
}

/// Moves `source` to `target` without replacement while holding the session
/// lock, relocating the active session path when it sits at or inside `source`.
fn relocate_entry_session(
  state: &SessionState,
  source: &Path,
  target: &Path,
  is_dir: bool,
  is_link: bool,
  fallback_name: String,
  on_error: fn(&io::Error) -> CommandResult<RenamePayload>,
) -> CommandResult<RenamePayload> {
  let mut current = lock_mutex(&state.current_document);
  let moves_session = !is_link && session_contains(&current, source, is_dir);
  if let Err(error) = rename::rename_no_replace(source, target) {
    return on_error(&error);
  }
  let session_path =
    if moves_session { current.as_deref().map(|doc| relocate(doc, source, target)) } else { None };
  if let Some(moved) = &session_path {
    *current = Some(moved.clone());
  }
  let parked = if is_link { Vec::new() } else { relocate_parked(state, source, target, is_dir) };
  let name = target.file_name().map(|name| name.to_string_lossy().into_owned()).unwrap_or(fallback_name);
  CommandResult::success(RenamePayload {
    path: target.to_string_lossy().into_owned(),
    name,
    is_dir,
    session_path: session_path.map(|moved| moved.to_string_lossy().into_owned()),
    parked,
  })
}

struct ResolvedEntry {
  source: PathBuf,
  parent: PathBuf,
  file_name: OsString,
  is_dir: bool,
  is_link: bool,
}

fn resolve_tree_entry<T>(
  path: &str,
  require_absolute: bool,
  allow_link: bool,
  root_message: &str,
  unsupported_message: &str,
  on_io_error: fn(&io::Error) -> CommandResult<T>,
) -> Result<ResolvedEntry, CommandResult<T>> {
  // Blank input is refused, but the path is used as given: trim() also strips
  // U+3000, so `drafts　` resolved to its sibling `drafts` and deleted that.
  let trimmed = path;
  if trimmed.trim().is_empty() || (require_absolute && !Path::new(trimmed).is_absolute()) {
    return Err(CommandResult::invalid_path());
  }
  if Path::new(trimmed).file_name().is_none() {
    return Err(CommandResult::failure("INVALID_ARGUMENT", root_message));
  }
  let (source, own) = rename::resolve_entry(Path::new(trimmed)).map_err(|error| on_io_error(&error))?;
  let is_link = own.file_type().is_symlink();
  if is_link && !allow_link {
    return Err(CommandResult::failure(
      "UNSUPPORTED_LINK",
      text("暂不支持删除符号链接或目录联接。", "Deleting symbolic links or junctions isn't supported yet."),
    ));
  }
  let metadata = if is_link { fs::metadata(&source).map_err(|error| on_io_error(&error))? } else { own };
  let is_dir = metadata.is_dir();
  if !is_dir && !(metadata.is_file() && file_access::is_markdown_path(&source)) {
    return Err(CommandResult::failure("UNSUPPORTED_FILE_TYPE", unsupported_message));
  }
  let (Some(parent), Some(file_name)) = (source.parent(), source.file_name()) else {
    return Err(CommandResult::failure("INVALID_ARGUMENT", root_message));
  };
  Ok(ResolvedEntry { parent: parent.to_path_buf(), file_name: file_name.to_owned(), source, is_dir, is_link })
}

struct RenamePlan {
  source: PathBuf,
  parent: PathBuf,
  target: PathBuf,
  is_dir: bool,
  is_link: bool,
  unchanged: bool,
}

fn rename_plan<T>(path: &str, new_name: &str) -> Result<RenamePlan, CommandResult<T>> {
  let ResolvedEntry { source, parent, file_name, is_dir, is_link } = resolve_tree_entry(
    path,
    false,
    true,
    text("不能重命名磁盘根目录。", "Can't rename the root of a drive."),
    text(
      "只能重命名 .md、.markdown 文件或文件夹。",
      "Only .md and .markdown files or folders can be renamed.",
    ),
    rename_failure,
  )?;
  if let Err(message) = rename::validate_new_name(new_name, !is_dir) {
    return Err(CommandResult::failure("INVALID_NAME", message));
  }
  let unchanged = file_name == OsStr::new(new_name);
  let target = parent.join(new_name);
  Ok(RenamePlan { source, parent, target, is_dir, is_link, unchanged })
}

/// Renames a Markdown file or a folder in place. When the entry is, or contains,
/// the open document, the session moves to the new path inside the same critical
/// section as saves, so a queued save can never target the old name. The save
/// baseline and any pending conflict token are content digests, not paths: they
/// stay valid, and the editor keeps its draft, undo history and dirty state.
pub fn rename_entry_session(
  state: &SessionState,
  path: &str,
  new_name: &str,
) -> CommandResult<RenamePayload> {
  let _operation = lock_mutex(&state.document_operation);
  let plan = match rename_plan(path, new_name) {
    Ok(plan) => plan,
    Err(failure) => return failure,
  };
  if plan.unchanged {
    return CommandResult::success(RenamePayload {
      path: plan.source.to_string_lossy().into_owned(),
      name: new_name.to_string(),
      is_dir: plan.is_dir,
      session_path: None,
      parked: Vec::new(),
    });
  }
  relocate_entry_session(
    state,
    &plan.source,
    &plan.target,
    plan.is_dir,
    plan.is_link,
    new_name.to_string(),
    rename_failure,
  )
}

/// `a` and `b` name the same entry on disk (a case-only rename on a
/// case-insensitive volume), without following links.
fn same_entry(a: &Path, b: &Path) -> bool {
  #[cfg(unix)]
  {
    use std::os::unix::fs::MetadataExt;
    match (fs::symlink_metadata(a), fs::symlink_metadata(b)) {
      (Ok(a), Ok(b)) => a.dev() == b.dev() && a.ino() == b.ino(),
      _ => false,
    }
  }
  #[cfg(windows)]
  {
    // The volume serial and file index identify the entry itself, so a
    // non-ASCII case change on NTFS (`Ü.md` -> `ü.md`) is the same entry, and
    // two names in a case-sensitive folder are not.
    match (windows_file_id(a), windows_file_id(b)) {
      (Some(a), Some(b)) => a == b,
      _ => path_policy::paths_equal(a, b),
    }
  }
  #[cfg(not(any(unix, windows)))]
  {
    path_policy::paths_equal(a, b)
  }
}

/// `(volume serial, file index high, file index low)` of the entry at `path`,
/// opened without access rights and without following a link or junction.
#[cfg(windows)]
fn windows_file_id(path: &Path) -> Option<(u32, u32, u32)> {
  use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
  use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, GetFileInformationByHandle, BY_HANDLE_FILE_INFORMATION, FILE_FLAG_BACKUP_SEMANTICS,
    FILE_FLAG_OPEN_REPARSE_POINT, FILE_SHARE_DELETE, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
  };
  let wide = crate::reliable_save::wide_path(path);
  // SAFETY: `wide` is NUL-terminated and outlives the call; no template handle.
  let handle = unsafe {
    CreateFileW(
      wide.as_ptr(),
      0,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      std::ptr::null(),
      OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
      std::ptr::null_mut(),
    )
  };
  if handle == INVALID_HANDLE_VALUE {
    return None;
  }
  // SAFETY: plain-data struct; zero is a valid bit pattern.
  let mut info: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
  // SAFETY: `handle` is a valid open handle and `info` is writable.
  let read = unsafe { GetFileInformationByHandle(handle, &mut info) } != 0;
  // SAFETY: `handle` was opened above and is closed exactly once.
  unsafe { CloseHandle(handle) };
  read.then_some((info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow))
}

/// Checks a rename without changing the disk or the session: the same entry,
/// name and conflict rules as [`rename_entry_session`]. The entry, its folder
/// and the target are reported in canonical form (the folder resolved, a link
/// kept as the link), the same form [`inspect_move_session`] reports.
pub fn inspect_rename_session(
  state: &SessionState,
  path: &str,
  new_name: &str,
) -> CommandResult<RenameTargetPayload> {
  let plan = match rename_plan(path, new_name) {
    Ok(plan) => plan,
    Err(failure) => return failure,
  };
  if !plan.unchanged && fs::symlink_metadata(&plan.target).is_ok() && !same_entry(&plan.source, &plan.target)
  {
    return CommandResult::target_exists();
  }
  let current = lock_mutex(&state.current_document);
  let contains_session = !plan.is_link && session_contains(&current, &plan.source, plan.is_dir);
  CommandResult::success(RenameTargetPayload {
    path: plan.source.to_string_lossy().into_owned(),
    name: new_name.to_string(),
    is_dir: plan.is_dir,
    target: plan.target.to_string_lossy().into_owned(),
    parent: plan.parent.to_string_lossy().into_owned(),
    contains_session,
  })
}

/// `path` (canonical) is the open document, under any spelling: compared as
/// written and, when both exist, by their canonical forms, so a link, junction
/// or other alias of the open file still counts. Callers that act on the
/// answer hold `document_operation`.
fn same_document(document: &Path, path: &Path) -> bool {
  path_policy::paths_equal(document, path)
    || match (fs::canonicalize(document), fs::canonicalize(path)) {
      (Ok(document), Ok(path)) => path_policy::paths_equal(&document, &path),
      _ => false,
    }
}

/// The current document, under any name for it.
pub fn is_current_document(state: &SessionState, path: &Path) -> bool {
  lock_mutex(&state.current_document).as_deref().is_some_and(|document| same_document(document, path))
}

/// The current document, or a document parked in a background tab with
/// unsaved changes, under any name for either: a file nothing else may write.
pub fn is_open_document(state: &SessionState, path: &Path) -> bool {
  is_current_document(state, path)
    || lock_mutex(&state.parked).iter().any(|(document, _, dirty)| *dirty && same_document(document, path))
}

fn other_drive() -> &'static str {
  text("暂不支持移动到其他磁盘。", "Moving to another drive isn't supported yet.")
}

fn target_taken<T>() -> CommandResult<T> {
  CommandResult::failure(
    "TARGET_EXISTS",
    text(
      "目标文件夹里已有同名的文件或文件夹。",
      "The destination folder already has a file or folder with that name.",
    ),
  )
}

fn move_failure<T>(error: &io::Error) -> CommandResult<T> {
  rename_or_move_failure(
    error,
    "MOVE_FAILED",
    text(
      "无法移动：文件或文件夹可能正被其他程序使用，或没有写入权限。",
      "Can't move: the file or folder may be in use by another program, or you don't have write permission.",
    ),
    target_taken,
    text("无法移动：", "Can't move: "),
    true,
  )
}

/// Both canonical paths start on the same drive or share. A different volume
/// mounted in a folder is still refused by the move itself.
#[cfg(windows)]
fn same_volume(a: &Path, b: &Path) -> bool {
  use std::path::Component;
  match (a.components().next(), b.components().next()) {
    (Some(Component::Prefix(a)), Some(Component::Prefix(b))) => {
      a.as_os_str().to_string_lossy().eq_ignore_ascii_case(&b.as_os_str().to_string_lossy())
    }
    _ => true,
  }
}

#[cfg(not(windows))]
fn same_volume(_: &Path, _: &Path) -> bool {
  true
}

struct MovePlan {
  source: PathBuf,
  name: String,
  is_dir: bool,
  is_link: bool,
  target: PathBuf,
  same_folder: bool,
}

/// Checks a move of `path` into `directory` without touching the disk.
fn move_plan<T>(path: &str, directory: &str) -> Result<MovePlan, CommandResult<T>> {
  let ResolvedEntry { source, parent, file_name, is_dir, is_link } = resolve_tree_entry(
    path,
    true,
    true,
    text("不能移动磁盘根目录。", "Can't move the root of a drive."),
    text("只能移动 .md、.markdown 文件或文件夹。", "Only .md and .markdown files or folders can be moved."),
    move_failure,
  )?;
  // Used as given (see resolve_tree_entry): a trimmed `drafts　` is `drafts`.
  let folder = directory;
  if folder.trim().is_empty() || !Path::new(folder).is_absolute() {
    return Err(CommandResult::failure(
      "INVALID_ARGUMENT",
      text("目标文件夹无效。", "Invalid destination folder."),
    ));
  }
  let destination = match fs::canonicalize(folder) {
    Ok(destination) => destination,
    Err(error) if error.kind() == io::ErrorKind::NotFound => {
      return Err(CommandResult::failure(
        "NOT_FOUND",
        text("目标文件夹不存在或已被移动。", "The destination folder doesn't exist or has been moved."),
      ));
    }
    Err(error) => return Err(move_failure(&error)),
  };
  if !destination.is_dir() {
    return Err(CommandResult::failure(
      "NOT_A_DIRECTORY",
      text("目标不是文件夹。", "The destination isn't a folder."),
    ));
  }
  // A linked folder moves as the link, so only a real folder can contain the target.
  if is_dir && !is_link && path_policy::is_path_inside_directory(&destination, &source) {
    return Err(CommandResult::failure(
      "INVALID_TARGET",
      text(
        "不能把文件夹移到它自己或它的子文件夹里。",
        "Can't move a folder into itself or one of its subfolders.",
      ),
    ));
  }
  if !same_volume(&source, &destination) {
    return Err(CommandResult::failure("OTHER_DRIVE", other_drive()));
  }
  let target = destination.join(&file_name);
  let same_folder = path_policy::paths_equal(&parent, &destination);
  if !same_folder && fs::symlink_metadata(&target).is_ok() {
    return Err(target_taken());
  }
  Ok(MovePlan {
    source,
    name: file_name.to_string_lossy().into_owned(),
    is_dir,
    is_link,
    target,
    same_folder,
  })
}

/// Describes a move for the warning before it. Never changes the disk or the session.
pub fn inspect_move_session(
  state: &SessionState,
  path: &str,
  directory: &str,
) -> CommandResult<MoveTargetPayload> {
  let plan = match move_plan(path, directory) {
    Ok(plan) => plan,
    Err(failure) => return failure,
  };
  let current = lock_mutex(&state.current_document);
  let contains_session = !plan.is_link && session_contains(&current, &plan.source, plan.is_dir);
  CommandResult::success(MoveTargetPayload {
    path: plan.source.to_string_lossy().into_owned(),
    name: plan.name,
    is_dir: plan.is_dir,
    target: plan.target.to_string_lossy().into_owned(),
    same_folder: plan.same_folder,
    contains_session,
  })
}

/// Moves a Markdown file or a folder into `directory`, keeping its name and never
/// replacing an existing entry. Like a rename, the session follows the open
/// document inside the same critical section as saves, so the editor keeps its
/// draft, undo history and dirty state, and a queued save never targets the old
/// path. Only a move on the same drive: nothing is ever copied.
pub fn move_entry_session(state: &SessionState, path: &str, directory: &str) -> CommandResult<RenamePayload> {
  let _operation = lock_mutex(&state.document_operation);
  let plan = match move_plan(path, directory) {
    Ok(plan) => plan,
    Err(failure) => return failure,
  };
  if plan.same_folder {
    return CommandResult::success(RenamePayload {
      path: plan.source.to_string_lossy().into_owned(),
      name: plan.name,
      is_dir: plan.is_dir,
      session_path: None,
      parked: Vec::new(),
    });
  }
  relocate_entry_session(
    state,
    &plan.source,
    &plan.target,
    plan.is_dir,
    plan.is_link,
    plan.name,
    move_failure,
  )
}

/// What the platform did with an entry handed to it for deletion.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DiskDelete {
  /// Moved to the recycle bin, or destroyed when that was asked for.
  Deleted,
  /// Only for a recycle request: the location has no recycle bin, or the entry
  /// does not fit in it. Nothing was touched.
  NotRecyclable,
  /// Failed with this HRESULT or OS error code.
  Failed(i32),
}

fn delete_busy(code: Option<u32>) -> String {
  let base = text(
    "无法删除：文件或文件夹可能正被其他程序使用，或没有权限",
    "Can't delete: the file or folder may be in use by another program, or you don't have permission",
  );
  match code {
    None => format!("{base}{}", text("。", ".")),
    Some(code) => format!("{base}{}0x{code:08X}{}", text("（错误 ", " (error "), text("）。", ").")),
  }
}

fn not_recyclable() -> String {
  if is_english() {
    format!("This location doesn't support the {0}, or the item is too large to fit in it.", trash_name())
  } else {
    "这个位置不支持回收站，或者内容太大，回收站放不下。".to_string()
  }
}

fn delete_io_failure<T>(error: &io::Error) -> CommandResult<T> {
  match error.kind() {
    io::ErrorKind::NotFound => CommandResult::entry_not_found(),
    io::ErrorKind::PermissionDenied => CommandResult::failure("DELETE_FAILED", delete_busy(None)),
    _ => CommandResult::failure("DELETE_FAILED", format!("{}{error}", text("无法删除：", "Can't delete: "))),
  }
}

fn delete_code_failure<T>(code: i32) -> CommandResult<T> {
  let code = code as u32;
  // HRESULT_FROM_WIN32 of ERROR_FILE_NOT_FOUND and ERROR_PATH_NOT_FOUND.
  if matches!(code, 0x8007_0002 | 0x8007_0003) {
    return CommandResult::entry_not_found();
  }
  CommandResult::failure("DELETE_FAILED", delete_busy(Some(code)))
}

/// Checks an entry the file tree asks to delete, without following it. Returns
/// the entry as the disk spells it and whether it is a folder.
fn delete_target<T>(path: &str) -> Result<ResolvedEntry, CommandResult<T>> {
  resolve_tree_entry(
    path,
    true,
    false,
    text("不能删除磁盘根目录。", "Can't delete the root of a drive."),
    text("只能删除 .md、.markdown 文件或文件夹。", "Only .md and .markdown files or folders can be deleted."),
    delete_io_failure,
  )
}

/// Describes an entry for the confirmation before it is deleted. Never changes
/// the disk or the session.
pub fn inspect_delete_session(state: &SessionState, path: &str) -> CommandResult<DeleteTargetPayload> {
  let entry = match delete_target(path) {
    Ok(target) => target,
    Err(failure) => return failure,
  };
  let current = lock_mutex(&state.current_document);
  let contains_session = session_contains(&current, &entry.source, entry.is_dir);
  CommandResult::success(DeleteTargetPayload {
    path: entry.source.to_string_lossy().into_owned(),
    name: entry.file_name.to_string_lossy().into_owned(),
    is_dir: entry.is_dir,
    contains_session,
  })
}

/// Deletes a Markdown file or a folder through `delete`, which moves it to the
/// recycle bin unless `permanent`. When the entry is, or contains, the open
/// document, the session closes inside the same critical section as saves, so a
/// queued save can never write the deleted file back. A failed deletion keeps the
/// session: the editor still holds the draft and can save it again.
pub fn delete_entry_session(
  state: &SessionState,
  path: &str,
  permanent: bool,
  delete: impl FnOnce(&Path, bool) -> DiskDelete,
) -> CommandResult<DeletePayload> {
  let _operation = lock_mutex(&state.document_operation);
  let ResolvedEntry { source, is_dir, .. } = match delete_target(path) {
    Ok(target) => target,
    Err(failure) => return failure,
  };
  // Held across the deletion so an open that bypasses `document_operation`
  // cannot interleave between the disk change and the session update.
  let mut current = lock_mutex(&state.current_document);
  let closes = session_contains(&current, &source, is_dir);
  match delete(&source, permanent) {
    DiskDelete::Deleted => {}
    DiskDelete::NotRecyclable => return CommandResult::failure("RECYCLE_UNAVAILABLE", not_recyclable()),
    // A shell operation can report an error after the entry is already gone.
    DiskDelete::Failed(code) if fs::symlink_metadata(&source).is_ok() => return delete_code_failure(code),
    DiskDelete::Failed(_) => {}
  }
  if closes {
    *current = None;
  }
  drop(current);
  if closes {
    *lock_mutex(&state.save_baseline) = None;
  }
  lock_mutex(&state.parked).retain(|(path, _, _)| {
    !(if is_dir {
      path_policy::is_path_inside_directory(path, &source)
    } else {
      path_policy::paths_equal(path, &source)
    })
  });
  CommandResult::success(DeletePayload {
    path: source.to_string_lossy().into_owned(),
    is_dir,
    permanent,
    closed_session: closes,
  })
}

#[cfg(test)]
mod tests {
  use super::*;
  use crate::file_access;
  use std::fs;
  use tempfile::tempdir;

  /// Open and return the session path as stored by the backend (canonical).
  fn open_session(state: &SessionState, path: &Path, content: &str) -> String {
    fs::write(path, content).unwrap();
    let result = file_access::read_markdown_file(path.to_str().unwrap());
    remember_opened(state, &result);
    result.into_result().unwrap().document.path
  }

  fn err_code<T: std::fmt::Debug>(result: CommandResult<T>) -> String {
    result.into_result().unwrap_err().code
  }

  #[test]
  fn parked_documents_keep_their_baseline_until_activated() {
    let dir = tempdir().unwrap();
    let a = dir.path().join("a.md");
    let b = dir.path().join("b.md");
    let state = SessionState::default();
    let a_path = open_session(&state, &a, "A\n");
    assert!(park_document_session(&state, &a_path, false).into_result().is_ok());
    assert!(lock_mutex(&state.current_document).is_none());
    // Nothing can be saved while the tab is parked.
    assert_eq!(err_code(save_document_session(&state, &a_path, "x", None)), "NO_DOCUMENT");
    let b_path = open_session(&state, &b, "B\n");
    // Changed elsewhere while parked: caught once it is current again.
    fs::write(&a, "changed\n").unwrap();
    assert!(activate_document_session(&state, &a_path).into_result().is_ok());
    assert!(path_policy::paths_equal(
      lock_mutex(&state.current_document).as_deref().unwrap(),
      Path::new(&a_path)
    ));
    assert_eq!(err_code(save_document_session(&state, &a_path, "mine\n", None)), "FILE_CHANGED");
    // b was parked in its place and comes back with its own baseline.
    assert!(activate_document_session(&state, &b_path).into_result().is_ok());
    assert!(save_document_session(&state, &b_path, "B2\n", None).into_result().is_ok());
    assert_eq!(fs::read_to_string(&b).unwrap(), "B2\n");
    // Unknown or closed: refused.
    assert!(close_parked_session(&state, &a_path).into_result().is_ok());
    assert_eq!(err_code(activate_document_session(&state, &a_path)), "NOT_PARKED");
  }

  #[test]
  fn parked_documents_follow_renames_and_go_with_deletes() {
    let dir = tempdir().unwrap();
    fs::create_dir(dir.path().join("sub")).unwrap();
    let a = dir.path().join("sub").join("a.md");
    let b = dir.path().join("b.md");
    let state = SessionState::default();
    let a_path = open_session(&state, &a, "A\n");
    assert!(park_document_session(&state, &a_path, false).into_result().is_ok());
    let b_path = open_session(&state, &b, "B\n");
    let sub = Path::new(&a_path).parent().unwrap().to_string_lossy().into_owned();
    assert!(rename_entry_session(&state, &sub, "moved").into_result().is_ok());
    let moved = Path::new(&a_path).parent().unwrap().parent().unwrap().join("moved").join("a.md");
    assert!(activate_document_session(&state, moved.to_str().unwrap()).into_result().is_ok());
    assert!(activate_document_session(&state, &b_path).into_result().is_ok());
    let gone = delete_entry_session(&state, moved.to_str().unwrap(), true, |path, _| {
      fs::remove_file(path).unwrap();
      DiskDelete::Deleted
    });
    assert!(gone.into_result().is_ok());
    assert_eq!(err_code(activate_document_session(&state, moved.to_str().unwrap())), "NOT_PARKED");
  }

  #[test]
  fn renames_report_the_parked_paths_as_the_core_now_holds_them() {
    let dir = tempdir().unwrap();
    fs::create_dir(dir.path().join("sub")).unwrap();
    let a = dir.path().join("sub").join("a.md");
    let c = dir.path().join("sub").join("c.md");
    let b = dir.path().join("b.md");
    let state = SessionState::default();
    let a_path = open_session(&state, &a, "A\n");
    assert!(park_document_session(&state, &a_path, false).into_result().is_ok());
    let c_path = open_session(&state, &c, "C\n");
    assert!(park_document_session(&state, &c_path, true).into_result().is_ok());
    let b_path = open_session(&state, &b, "B\n");
    // A file of its own, renamed.
    let renamed = rename_entry_session(&state, &a_path, "a2.md").into_result().unwrap();
    assert_eq!(renamed.parked.len(), 1);
    assert_eq!(renamed.parked[0].from, a_path);
    let a2 = renamed.parked[0].to.clone();
    assert!(a2.ends_with("a2.md"));
    // Its folder, renamed: both parked documents follow, each reported once.
    let sub = Path::new(&a2).parent().unwrap().to_string_lossy().into_owned();
    let moved = rename_entry_session(&state, &sub, "moved").into_result().unwrap();
    assert_eq!(moved.parked.len(), 2);
    for relocated in &moved.parked {
      assert!(Path::new(&relocated.to).parent().unwrap().ends_with("moved"), "{relocated:?}");
      // The path the tab is given is the one the core activates.
      assert!(activate_document_session(&state, &relocated.to).into_result().is_ok());
    }
    assert!(activate_document_session(&state, &b_path).into_result().is_ok());
    assert!(moved.parked.iter().any(|relocated| relocated.from == a2));
  }

  #[test]
  fn background_tabs_with_unsaved_changes_count_as_open_documents() {
    let dir = tempdir().unwrap();
    let a = dir.path().join("a.md");
    let b = dir.path().join("b.md");
    let state = SessionState::default();
    let a_path = open_session(&state, &a, "A\n");
    assert!(park_document_session(&state, &a_path, true).into_result().is_ok());
    assert!(is_open_document(&state, &a));
    // Another spelling of the same file is the same file.
    fs::create_dir(dir.path().join("sub")).unwrap();
    assert!(is_open_document(&state, &dir.path().join("sub").join("..").join("a.md")));
    let b_path = open_session(&state, &b, "B\n");
    assert!(park_document_session(&state, &b_path, false).into_result().is_ok());
    // A clean background tab is not protected: its file follows link updates.
    assert!(!is_open_document(&state, &b));
    assert!(close_parked_session(&state, &a_path).into_result().is_ok());
    assert!(!is_open_document(&state, &a));
  }

  #[test]
  fn links_are_followed_from_a_parked_document_and_checked_then() {
    let dir = tempdir().unwrap();
    fs::create_dir(dir.path().join("sub")).unwrap();
    let origin = dir.path().join("origin.md");
    fs::write(dir.path().join("sub").join("target.md"), "# T\n").unwrap();
    let state = SessionState::default();
    let origin_path = open_session(&state, &origin, "[go](sub/target.md)\n");
    assert!(park_document_session(&state, &origin_path, true).into_result().is_ok());
    // Gone meanwhile: the link is refused, and nothing becomes current.
    fs::remove_file(dir.path().join("sub").join("target.md")).unwrap();
    assert!(open_link_session(&state, &origin_path, "sub/target.md").into_result().is_err());
    assert!(lock_mutex(&state.current_document).is_none());
    fs::write(dir.path().join("sub").join("target.md"), "# T\n").unwrap();
    let opened = open_link_session(&state, &origin_path, "sub/target.md").into_result().unwrap();
    assert!(opened.document.path.ends_with("target.md"));
    // The origin stays parked, with its unsaved changes protected.
    assert!(is_open_document(&state, &origin));
    // Neither current nor parked: refused.
    assert!(close_parked_session(&state, &origin_path).into_result().is_ok());
    assert!(open_link_session(&state, &origin_path, "sub/target.md").into_result().is_err());
  }

  #[test]
  fn inspect_does_not_change_session() {
    let dir = tempdir().unwrap();
    let source = dir.path().join("source.md");
    let target = dir.path().join("target.md");
    fs::write(&target, "# target").unwrap();

    let state = SessionState::default();
    let session_path = open_session(&state, &source, "# source\n\n[t](target.md)\n");

    let before = lock_mutex(&state.current_document).clone();
    let result = inspect_link_session(&state, &session_path, "target.md").into_result().unwrap();
    assert!(matches!(result, LinkInspectData::Markdown { .. }));
    assert_eq!(*lock_mutex(&state.current_document), before);
  }

  #[test]
  fn open_link_switches_session_only_on_success() {
    let dir = tempdir().unwrap();
    let source = dir.path().join("source.md");
    let target = dir.path().join("target.md");
    fs::write(&target, "# target body").unwrap();

    let state = SessionState::default();
    let session_path = open_session(&state, &source, "# source");

    let data = open_link_session(&state, &session_path, "target.md").into_result().unwrap();
    assert_eq!(data.document.content, "# target body");
    let current = lock_mutex(&state.current_document).clone().unwrap();
    assert!(path_policy::paths_equal(&current, Path::new(&data.document.path)));
  }

  #[test]
  fn open_fails_after_inspect_when_target_deleted_keeps_session() {
    let dir = tempdir().unwrap();
    let source = dir.path().join("source.md");
    let target = dir.path().join("target.md");
    fs::write(&target, "# target").unwrap();

    let state = SessionState::default();
    let session_path = open_session(&state, &source, "# source\n\n[t](target.md)\n");

    assert!(matches!(
      inspect_link_session(&state, &session_path, "target.md").into_result().unwrap(),
      LinkInspectData::Markdown { .. }
    ));

    fs::remove_file(&target).unwrap();

    assert_eq!(err_code(open_link_session(&state, &session_path, "target.md")), "NOT_FOUND");
    let current = lock_mutex(&state.current_document).clone().unwrap();
    assert!(path_policy::paths_equal(&current, Path::new(&session_path)));
  }

  #[test]
  fn external_and_failures_keep_session() {
    let dir = tempdir().unwrap();
    let source = dir.path().join("source.md");
    let state = SessionState::default();
    let session_path = open_session(&state, &source, "# source");
    let before = lock_mutex(&state.current_document).clone();

    for href in ["https://example.com/", "javascript:alert(1)", "../secret.md"] {
      assert!(open_link_session(&state, &session_path, href).into_result().is_err(), "{href}");
      assert_eq!(*lock_mutex(&state.current_document), before);
    }

    assert_eq!(
      err_code(open_link_session(&state, r"C:\other\not-session.md", "target.md")),
      "SESSION_MISMATCH"
    );
    assert_eq!(*lock_mutex(&state.current_document), before);
  }

  #[test]
  fn consecutive_saves_update_baseline_and_disk() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    save_document_session(&state, &session, "saved revision", None).into_result().unwrap();
    save_document_session(&state, &session, "next revision", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(&path).unwrap(), "next revision");
  }

  #[test]
  fn save_conflict_preserves_session() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    fs::write(&path, "external").unwrap();
    assert_eq!(err_code(save_document_session(&state, &session, "draft", None)), "FILE_CHANGED");
    assert_eq!(fs::read_to_string(&path).unwrap(), "external");
    assert_eq!(require_session_document(&state, &session).unwrap(), PathBuf::from(session));
  }

  #[test]
  fn link_switch_invalidates_old_conflict_token() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("source.md");
    let target = dir.path().join("target.md");
    let state = SessionState::default();
    let source = open_session(&state, &path, "original");
    fs::write(&path, "external").unwrap();
    fs::write(&target, "target").unwrap();
    let token = save_document_session(&state, &source, "draft", None)
      .into_result()
      .unwrap_err()
      .conflict_token
      .unwrap();
    let destination = open_link_session(&state, &source, "target.md").into_result().unwrap().document.path;
    assert_eq!(err_code(save_document_session(&state, &source, "stale", Some(&token))), "SESSION_MISMATCH");
    assert_eq!(err_code(save_document_session(&state, &destination, "stale", Some(&token))), "FILE_CHANGED");
    assert_eq!(fs::read_to_string(&target).unwrap(), "target");
    assert_eq!(fs::read_to_string(&path).unwrap(), "external");
  }

  #[test]
  fn queued_save_revalidates_session_after_a_document_switch() {
    use std::sync::{mpsc, Arc};
    let dir = tempdir().unwrap();
    let path = dir.path().join("source.md");
    let target = dir.path().join("target.md");
    let state = Arc::new(SessionState::default());
    let source = open_session(&state, &path, "original");
    let operation = lock_mutex(&state.document_operation);
    let (started_tx, started_rx) = mpsc::channel();
    let (done_tx, done_rx) = mpsc::channel();
    let worker_state = Arc::clone(&state);
    let worker = std::thread::spawn(move || {
      started_tx.send(()).unwrap();
      let result = save_document_session(&worker_state, &source, "stale", None);
      done_tx.send(result).unwrap();
    });
    started_rx.recv().unwrap();
    assert!(done_rx.try_recv().is_err());
    open_session(&state, &target, "target");
    drop(operation);
    let result = done_rx.recv().unwrap();
    worker.join().unwrap();
    assert_eq!(err_code(result), "SESSION_MISMATCH");
    assert_eq!(fs::read_to_string(&path).unwrap(), "original");
    assert_eq!(fs::read_to_string(&target).unwrap(), "target");
  }

  #[test]
  fn renaming_the_open_file_moves_the_session_and_keeps_dirty_state() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    let renamed = rename_entry_session(&state, &session, "renamed.md").into_result().unwrap();
    let moved = renamed.session_path.clone().expect("session moved");
    assert_eq!(moved, renamed.path);
    assert_eq!(renamed.name, "renamed.md");
    assert!(!renamed.is_dir);
    assert!(!path.exists());
    assert_eq!(err_code(save_document_session(&state, &session, "draft", None)), "SESSION_MISMATCH");
    save_document_session(&state, &moved, "draft", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(dir.path().join("renamed.md")).unwrap(), "draft");
    assert!(!path.exists());
  }

  #[test]
  fn rename_keeps_a_pending_conflict_token_usable_at_the_new_path() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    fs::write(&path, "external").unwrap();
    let token = save_document_session(&state, &session, "draft", None)
      .into_result()
      .unwrap_err()
      .conflict_token
      .unwrap();
    let moved =
      rename_entry_session(&state, &session, "moved.md").into_result().unwrap().session_path.unwrap();
    save_document_session(&state, &moved, "draft", Some(&token)).into_result().unwrap();
    assert_eq!(fs::read_to_string(dir.path().join("moved.md")).unwrap(), "draft");
  }

  #[test]
  fn renaming_a_parent_folder_moves_the_session_with_it() {
    let dir = tempdir().unwrap();
    let folder = dir.path().join("drafts");
    fs::create_dir_all(folder.join("deep")).unwrap();
    let path = folder.join("deep").join("note.md");
    let state = SessionState::default();
    open_session(&state, &path, "original");
    let renamed = rename_entry_session(&state, folder.to_str().unwrap(), "published").into_result().unwrap();
    assert!(renamed.is_dir);
    let moved = PathBuf::from(renamed.session_path.unwrap());
    assert!(moved.ends_with(Path::new("published").join("deep").join("note.md")), "{moved:?}");
    save_document_session(&state, moved.to_str().unwrap(), "next", None).into_result().unwrap();
    let published = dir.path().join("published").join("deep").join("note.md");
    assert_eq!(fs::read_to_string(published).unwrap(), "next");
    assert!(!folder.exists());
  }

  #[test]
  fn rename_never_replaces_an_existing_entry_or_moves_the_session() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("a.md");
    fs::write(dir.path().join("b.md"), "keep").unwrap();
    let state = SessionState::default();
    let session = open_session(&state, &path, "mine");
    let before = lock_mutex(&state.current_document).clone();
    assert_eq!(err_code(rename_entry_session(&state, &session, "b.md")), "TARGET_EXISTS");
    assert_eq!(fs::read_to_string(dir.path().join("b.md")).unwrap(), "keep");
    assert_eq!(fs::read_to_string(&path).unwrap(), "mine");
    assert_eq!(*lock_mutex(&state.current_document), before);
  }

  #[test]
  fn renaming_another_file_leaves_the_session_alone() {
    let dir = tempdir().unwrap();
    let other = dir.path().join("other.md");
    fs::write(&other, "other").unwrap();
    let state = SessionState::default();
    let session = open_session(&state, &dir.path().join("open.md"), "open");
    let data = rename_entry_session(&state, other.to_str().unwrap(), "elsewhere.md").into_result().unwrap();
    assert!(data.session_path.is_none());
    assert_eq!(require_session_document(&state, &session).unwrap(), PathBuf::from(&session));
    assert!(dir.path().join("elsewhere.md").exists());
  }

  #[test]
  fn case_only_rename_of_the_open_file_is_allowed() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    let moved =
      rename_entry_session(&state, &session, "Note.md").into_result().unwrap().session_path.unwrap();
    assert_eq!(Path::new(&moved).file_name().unwrap(), "Note.md");
    let names: Vec<_> = fs::read_dir(dir.path()).unwrap().map(|entry| entry.unwrap().file_name()).collect();
    assert_eq!(names, vec![std::ffi::OsString::from("Note.md")]);
    save_document_session(&state, &moved, "next", None).into_result().unwrap();
  }

  #[test]
  fn invalid_names_and_non_markdown_files_are_rejected_without_changes() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    for name in ["note.txt", "a/b.md", "con.md", "bad?.md", "trailing.md "] {
      assert_eq!(err_code(rename_entry_session(&state, &session, name)), "INVALID_NAME", "{name}");
    }
    let text = dir.path().join("notes.txt");
    fs::write(&text, "x").unwrap();
    assert_eq!(
      err_code(rename_entry_session(&state, text.to_str().unwrap(), "notes.md")),
      "UNSUPPORTED_FILE_TYPE"
    );
    assert!(path.exists() && text.exists());
    assert_eq!(require_session_document(&state, &session).unwrap(), PathBuf::from(&session));
  }

  #[cfg(windows)]
  #[test]
  fn windows_rename_fails_when_file_is_open_without_delete_sharing() {
    use std::os::windows::fs::OpenOptionsExt;
    let dir = tempdir().unwrap();
    let path = dir.path().join("occupied.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    let before = lock_mutex(&state.current_document).clone();
    // FILE_SHARE_READ only (no FILE_SHARE_DELETE): MoveFileExW must fail with sharing violation.
    let handle = fs::OpenOptions::new().read(true).share_mode(1).open(&path).unwrap();
    assert_eq!(err_code(rename_entry_session(&state, &session, "moved.md")), "RENAME_FAILED");
    assert!(path.exists());
    assert!(!dir.path().join("moved.md").exists());
    assert_eq!(fs::read_to_string(&path).unwrap(), "original");
    assert_eq!(*lock_mutex(&state.current_document), before);
    drop(handle);
  }

  #[test]
  fn renaming_an_unrelated_folder_leaves_the_session_alone() {
    let dir = tempdir().unwrap();
    let other_dir = dir.path().join("other");
    fs::create_dir_all(&other_dir).unwrap();
    let open_path = dir.path().join("open.md");
    let state = SessionState::default();
    let session = open_session(&state, &open_path, "open");
    let data =
      rename_entry_session(&state, other_dir.to_str().unwrap(), "renamed_dir").into_result().unwrap();
    assert!(data.is_dir && data.session_path.is_none());
    assert!(!other_dir.exists());
    assert!(dir.path().join("renamed_dir").is_dir());
    assert_eq!(require_session_document(&state, &session).unwrap(), PathBuf::from(&session));
  }

  #[test]
  fn renaming_a_prefix_named_folder_does_not_match_sibling_session() {
    let dir = tempdir().unwrap();
    let prefix_dir = dir.path().join("a");
    let sibling_dir = dir.path().join("ab");
    fs::create_dir_all(&prefix_dir).unwrap();
    fs::create_dir_all(&sibling_dir).unwrap();
    let doc_path = sibling_dir.join("doc.md");
    let state = SessionState::default();
    let session = open_session(&state, &doc_path, "sibling");
    let data = rename_entry_session(&state, prefix_dir.to_str().unwrap(), "a_new").into_result().unwrap();
    assert!(data.is_dir && data.session_path.is_none());
    assert!(!prefix_dir.exists());
    assert!(dir.path().join("a_new").is_dir());
    assert!(doc_path.exists());
    assert_eq!(require_session_document(&state, &session).unwrap(), PathBuf::from(&session));
  }

  #[test]
  fn renaming_a_linked_folder_renames_the_link_not_its_target() {
    let dir = tempdir().unwrap();
    let real = dir.path().join("real");
    fs::create_dir_all(&real).unwrap();
    let doc = real.join("doc.md");
    let link = dir.path().join("link");
    if !rename::make_dir_link(&real, &link) {
      eprintln!("skipped: this system cannot create a directory link");
      return;
    }
    let state = SessionState::default();
    // Opened through the link: the session reports the real file.
    let session = open_session(&state, &link.join("doc.md"), "body");
    let data = rename_entry_session(&state, link.to_str().unwrap(), "link2").into_result().unwrap();
    assert!(data.is_dir);
    assert!(data.session_path.is_none());
    assert!(Path::new(&data.path).ends_with("link2"), "{data:?}");
    assert!(real.is_dir(), "the link's target was renamed");
    assert!(!dir.path().join("real2").exists());
    assert!(fs::symlink_metadata(&link).is_err());
    assert!(fs::symlink_metadata(dir.path().join("link2")).unwrap().file_type().is_symlink());
    assert_eq!(fs::read_to_string(&doc).unwrap(), "body");
    save_document_session(&state, &session, "next", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(&doc).unwrap(), "next");
  }

  #[test]
  fn renaming_an_externally_deleted_path_returns_not_found() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("gone.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "original");
    let before = lock_mutex(&state.current_document).clone();
    fs::remove_file(&path).unwrap();
    assert_eq!(err_code(rename_entry_session(&state, &session, "moved.md")), "NOT_FOUND");
    assert!(!dir.path().join("moved.md").exists());
    assert_eq!(*lock_mutex(&state.current_document), before);
  }

  fn remove_for_test(entry: &Path, _permanent: bool) -> DiskDelete {
    let removed = if entry.is_dir() { fs::remove_dir_all(entry) } else { fs::remove_file(entry) };
    match removed {
      Ok(()) => DiskDelete::Deleted,
      Err(_) => DiskDelete::Failed(-1),
    }
  }

  fn never_delete(entry: &Path, _permanent: bool) -> DiskDelete {
    panic!("the deleter ran for {entry:?}");
  }

  #[test]
  fn deleting_the_open_file_closes_the_session_and_drops_its_draft() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    let target = inspect_delete_session(&state, &session).into_result().unwrap();
    assert!(target.contains_session);
    assert!(!target.is_dir);
    assert_eq!(target.name, "note.md");
    assert!(path.exists(), "inspecting must not delete");
    let mut calls = Vec::new();
    let result = delete_entry_session(&state, &session, false, |entry, permanent| {
      calls.push(permanent);
      remove_for_test(entry, permanent)
    })
    .into_result()
    .unwrap();
    assert_eq!(calls, [false]);
    assert!(result.closed_session);
    assert!(!result.permanent);
    assert!(!path.exists());
    assert!(lock_mutex(&state.current_document).is_none());
    // A save queued before the deletion can never write the file back.
    assert_eq!(err_code(save_document_session(&state, &session, "draft", None)), "NO_DOCUMENT");
    assert!(!path.exists());
  }

  #[test]
  fn deleting_a_parent_folder_closes_the_session_but_a_prefix_named_sibling_does_not() {
    let dir = tempdir().unwrap();
    let drafts = dir.path().join("drafts");
    let draft = dir.path().join("draft");
    fs::create_dir_all(drafts.join("deep")).unwrap();
    fs::create_dir_all(&draft).unwrap();
    fs::write(draft.join("other.md"), "other").unwrap();
    let state = SessionState::default();
    open_session(&state, &drafts.join("deep").join("note.md"), "body");
    assert!(!inspect_delete_session(&state, draft.to_str().unwrap()).into_result().unwrap().contains_session);
    let sibling =
      delete_entry_session(&state, draft.to_str().unwrap(), false, remove_for_test).into_result().unwrap();
    assert!(sibling.is_dir);
    assert!(!sibling.closed_session);
    assert!(!draft.exists());
    assert!(lock_mutex(&state.current_document).is_some());
    let parent =
      delete_entry_session(&state, drafts.to_str().unwrap(), false, remove_for_test).into_result().unwrap();
    assert!(parent.closed_session);
    assert!(!drafts.exists());
    assert!(lock_mutex(&state.current_document).is_none());
  }

  #[test]
  fn an_entry_that_cannot_be_recycled_stays_until_permanent_deletion_is_asked_for() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    assert_eq!(
      err_code(delete_entry_session(&state, &session, false, |_, _| DiskDelete::NotRecyclable)),
      "RECYCLE_UNAVAILABLE"
    );
    let refused = crate::i18n::with_language(crate::i18n::Language::English, || {
      delete_entry_session(&state, &session, false, |_, _| DiskDelete::NotRecyclable)
    });
    let trash = if cfg!(windows) { "Recycle Bin" } else { "Trash" };
    let err = refused.into_result().unwrap_err();
    assert_eq!(
      (err.code, err.message),
      (
        "RECYCLE_UNAVAILABLE".to_string(),
        format!("This location doesn't support the {trash}, or the item is too large to fit in it.")
      )
    );
    assert_eq!(fs::read_to_string(&path).unwrap(), "body");
    assert!(lock_mutex(&state.current_document).is_some());
    let mut asked = None;
    let result = delete_entry_session(&state, &session, true, |entry, permanent| {
      asked = Some(permanent);
      remove_for_test(entry, permanent)
    })
    .into_result()
    .unwrap();
    assert_eq!(asked, Some(true));
    assert!(result.permanent);
    assert!(result.closed_session);
    assert!(!path.exists());
  }

  #[test]
  fn a_failed_deletion_keeps_the_session_unless_the_entry_is_gone() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    // ERROR_SHARING_VIOLATION as an HRESULT: another program holds the file.
    let sharing = 0x8007_0020_u32 as i32;
    assert_eq!(
      err_code(delete_entry_session(&state, &session, false, |_, _| DiskDelete::Failed(sharing))),
      "DELETE_FAILED"
    );
    assert!(path.exists());
    assert!(lock_mutex(&state.current_document).is_some());
    // Reported as failed, but the entry is gone: the session must not outlive it.
    let gone = delete_entry_session(&state, &session, false, |entry, _| {
      fs::remove_file(entry).unwrap();
      DiskDelete::Failed(-1)
    })
    .into_result()
    .unwrap();
    assert!(gone.closed_session);
    assert!(lock_mutex(&state.current_document).is_none());
  }

  #[test]
  fn links_other_files_and_unsafe_paths_are_refused_before_anything_is_deleted() {
    let dir = tempdir().unwrap();
    let state = SessionState::default();
    let text = dir.path().join("notes.txt");
    fs::write(&text, "x").unwrap();
    assert_eq!(
      err_code(delete_entry_session(&state, text.to_str().unwrap(), false, never_delete)),
      "UNSUPPORTED_FILE_TYPE"
    );
    assert!(text.exists());
    let missing = dir.path().join("missing.md");
    assert_eq!(
      err_code(delete_entry_session(&state, missing.to_str().unwrap(), false, never_delete)),
      "NOT_FOUND"
    );
    let root = if cfg!(windows) { "C:\\" } else { "/" };
    for path in ["", "relative.md", root] {
      assert_eq!(
        err_code(delete_entry_session(&state, path, false, never_delete)),
        "INVALID_ARGUMENT",
        "{path}"
      );
    }
    let real = dir.path().join("real");
    fs::create_dir_all(&real).unwrap();
    fs::write(real.join("doc.md"), "keep").unwrap();
    let link = dir.path().join("link");
    if !rename::make_dir_link(&real, &link) {
      eprintln!("skipped the link case: this system cannot create a directory link");
      return;
    }
    assert_eq!(
      err_code(delete_entry_session(&state, link.to_str().unwrap(), false, never_delete)),
      "UNSUPPORTED_LINK"
    );
    assert_eq!(fs::read_to_string(real.join("doc.md")).unwrap(), "keep");
    assert!(fs::symlink_metadata(&link).is_ok());
  }

  #[test]
  fn moving_the_open_file_into_a_folder_moves_the_session_and_keeps_dirty_state() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    let archive = dir.path().join("archive");
    fs::create_dir(&archive).unwrap();
    let state = SessionState::default();
    let session = open_session(&state, &path, "body");
    let target = inspect_move_session(&state, &session, archive.to_str().unwrap()).into_result().unwrap();
    assert!(target.contains_session);
    assert!(!target.same_folder);
    assert!(!target.is_dir);
    assert!(Path::new(&target.target).ends_with(Path::new("archive").join("note.md")), "{target:?}");
    assert!(path.exists(), "inspecting must not move");
    let result = move_entry_session(&state, &session, archive.to_str().unwrap()).into_result().unwrap();
    let moved_session = result.session_path.clone().expect("session moved");
    assert_eq!(moved_session, result.path);
    assert!(!path.exists());
    assert_eq!(err_code(save_document_session(&state, &session, "draft", None)), "SESSION_MISMATCH");
    save_document_session(&state, &moved_session, "draft", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(archive.join("note.md")).unwrap(), "draft");
  }

  #[test]
  fn moving_a_folder_takes_the_open_document_inside_it_along() {
    let dir = tempdir().unwrap();
    let drafts = dir.path().join("drafts");
    let published = dir.path().join("published");
    fs::create_dir_all(drafts.join("deep")).unwrap();
    fs::create_dir(&published).unwrap();
    let state = SessionState::default();
    open_session(&state, &drafts.join("deep").join("note.md"), "body");
    let result = move_entry_session(&state, drafts.to_str().unwrap(), published.to_str().unwrap())
      .into_result()
      .unwrap();
    assert!(result.is_dir);
    let session = PathBuf::from(result.session_path.unwrap());
    let expected = Path::new("published").join("drafts").join("deep").join("note.md");
    assert!(session.ends_with(&expected), "{session:?}");
    save_document_session(&state, session.to_str().unwrap(), "next", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(dir.path().join(&expected)).unwrap(), "next");
    assert!(!drafts.exists());
  }

  #[test]
  fn moves_never_replace_nest_a_folder_in_itself_or_leave_markdown() {
    let dir = tempdir().unwrap();
    let root = dir.path().to_str().unwrap();
    let path = dir.path().join("a.md");
    let sub = dir.path().join("sub");
    let folder = dir.path().join("folder");
    fs::create_dir_all(&sub).unwrap();
    fs::create_dir_all(folder.join("inner")).unwrap();
    fs::write(sub.join("a.md"), "keep").unwrap();
    let state = SessionState::default();
    let session = open_session(&state, &path, "mine");
    let before = lock_mutex(&state.current_document).clone();
    assert_eq!(err_code(move_entry_session(&state, &session, sub.to_str().unwrap())), "TARGET_EXISTS");
    assert_eq!(fs::read_to_string(sub.join("a.md")).unwrap(), "keep");
    assert_eq!(fs::read_to_string(&path).unwrap(), "mine");
    assert_eq!(*lock_mutex(&state.current_document), before);
    for into in [folder.clone(), folder.join("inner")] {
      assert_eq!(
        err_code(move_entry_session(&state, folder.to_str().unwrap(), into.to_str().unwrap())),
        "INVALID_TARGET",
        "{into:?}"
      );
    }
    assert!(folder.join("inner").is_dir());
    // Already in that folder: nothing changes and the session stays put.
    assert!(inspect_move_session(&state, &session, root).into_result().unwrap().same_folder);
    let same = move_entry_session(&state, &session, root).into_result().unwrap();
    assert!(same.session_path.is_none());
    assert!(path.exists());
    assert_eq!(*lock_mutex(&state.current_document), before);
    let text = dir.path().join("notes.txt");
    fs::write(&text, "x").unwrap();
    assert_eq!(
      err_code(move_entry_session(&state, text.to_str().unwrap(), sub.to_str().unwrap())),
      "UNSUPPORTED_FILE_TYPE"
    );
    let missing = dir.path().join("missing");
    assert_eq!(err_code(move_entry_session(&state, &session, missing.to_str().unwrap())), "NOT_FOUND");
    assert_eq!(err_code(move_entry_session(&state, &session, text.to_str().unwrap())), "NOT_A_DIRECTORY");
    for (from, into) in [("", root), ("relative.md", root), (session.as_str(), ""), (session.as_str(), "sub")]
    {
      assert_eq!(err_code(move_entry_session(&state, from, into)), "INVALID_ARGUMENT", "{from} -> {into}");
    }
    assert!(text.exists());
    assert!(path.exists());
    assert_eq!(*lock_mutex(&state.current_document), before);
  }

  #[test]
  fn moving_a_linked_folder_moves_the_link_not_its_target() {
    let dir = tempdir().unwrap();
    let real = dir.path().join("real");
    let elsewhere = dir.path().join("elsewhere");
    fs::create_dir_all(&real).unwrap();
    fs::create_dir_all(&elsewhere).unwrap();
    let doc = real.join("doc.md");
    let link = dir.path().join("link");
    if !rename::make_dir_link(&real, &link) {
      eprintln!("skipped: this system cannot create a directory link");
      return;
    }
    let state = SessionState::default();
    let session = open_session(&state, &link.join("doc.md"), "body");
    let result =
      move_entry_session(&state, link.to_str().unwrap(), elsewhere.to_str().unwrap()).into_result().unwrap();
    assert!(result.is_dir);
    assert!(result.session_path.is_none());
    assert!(fs::symlink_metadata(elsewhere.join("link")).unwrap().file_type().is_symlink());
    assert!(fs::symlink_metadata(&link).is_err());
    assert_eq!(fs::read_to_string(&doc).unwrap(), "body");
    save_document_session(&state, &session, "next", None).into_result().unwrap();
    assert_eq!(fs::read_to_string(&doc).unwrap(), "next");
  }

  #[test]
  fn inspect_rename_reports_canonical_paths_and_refuses_bad_names_without_changes() {
    let dir = tempdir().unwrap();
    let state = SessionState::default();
    let session = open_session(&state, &dir.path().join("a.md"), "# a\n");
    fs::write(dir.path().join("b.md"), "b").unwrap();
    let before = lock_mutex(&state.current_document).clone();
    let data = inspect_rename_session(&state, &session, "c.md").into_result().unwrap();
    let parent = fs::canonicalize(dir.path()).unwrap();
    assert_eq!(PathBuf::from(&data.path), parent.join("a.md"));
    assert_eq!(PathBuf::from(&data.parent), parent);
    assert_eq!(PathBuf::from(&data.target), parent.join("c.md"));
    assert!(data.contains_session && !data.is_dir);
    assert_eq!(err_code(inspect_rename_session(&state, &session, "b.md")), "TARGET_EXISTS");
    assert_eq!(err_code(inspect_rename_session(&state, &session, "bad|name.md")), "INVALID_NAME");
    assert_eq!(err_code(inspect_rename_session(&state, &session, "a.txt")), "INVALID_NAME");
    assert_eq!(
      err_code(inspect_rename_session(&state, dir.path().join("gone.md").to_str().unwrap(), "x.md")),
      "NOT_FOUND"
    );
    // A case-only rename of the same entry is not a conflict.
    let same = inspect_rename_session(&state, &session, "A.md").into_result().unwrap();
    assert_eq!(PathBuf::from(&same.target), parent.join("A.md"));
    assert!(dir.path().join("a.md").exists() && !dir.path().join("c.md").exists());
    assert_eq!(*lock_mutex(&state.current_document), before);
    assert!(is_open_document(&state, &parent.join("a.md")));
    assert!(!is_open_document(&state, &parent.join("b.md")));
  }

  #[test]
  fn inspect_rename_tells_a_non_ascii_case_change_from_a_real_conflict() {
    let dir = tempdir().unwrap();
    let state = SessionState::default();
    let upper = dir.path().join("\u{dc}.md");
    fs::write(&upper, "u").unwrap();
    let upper = upper.to_str().unwrap();
    let case_insensitive = fs::symlink_metadata(dir.path().join("\u{fc}.md")).is_ok();
    #[cfg(windows)]
    assert!(case_insensitive, "NTFS folders are case-insensitive by default");
    // `Ü.md` -> `ü.md` names the same entry where the volume folds case (NTFS),
    // and a free name where it does not: neither is a conflict.
    let same = inspect_rename_session(&state, upper, "\u{fc}.md").into_result().unwrap();
    assert!(same.target.ends_with("\u{fc}.md"), "{}", same.target);
    assert!(Path::new(upper).exists());
    if !case_insensitive {
      // A different entry whose name only differs in case is a real conflict.
      fs::write(dir.path().join("\u{fc}.md"), "l").unwrap();
      assert_eq!(err_code(inspect_rename_session(&state, upper, "\u{fc}.md")), "TARGET_EXISTS");
    }
    // Another entry under another name is always a conflict, whatever its case.
    fs::write(dir.path().join("\u{e4}.md"), "a").unwrap();
    assert_eq!(err_code(inspect_rename_session(&state, upper, "\u{e4}.md")), "TARGET_EXISTS");
  }

  #[test]
  fn opening_waits_for_a_running_document_operation() {
    use std::sync::{mpsc, Arc};
    use std::time::Duration;
    let dir = tempdir().unwrap();
    let path = dir.path().join("note.md");
    fs::write(&path, "# note\n").unwrap();
    let state = Arc::new(SessionState::default());
    // Stands in for a wiki link rewrite that has checked this file is not the
    // open document and has not written it yet.
    let operation = lock_mutex(&state.document_operation);
    let (done_tx, done_rx) = mpsc::channel();
    let worker_state = Arc::clone(&state);
    let worker_path = path.to_str().unwrap().to_string();
    let worker = std::thread::spawn(move || {
      done_tx.send(open_document_session(&worker_state, &worker_path)).unwrap();
    });
    assert!(done_rx.recv_timeout(Duration::from_millis(300)).is_err(), "open must wait");
    assert!(lock_mutex(&state.current_document).is_none());
    fs::write(&path, "# rewritten\n").unwrap();
    drop(operation);
    let opened = done_rx.recv().unwrap().into_result().unwrap();
    worker.join().unwrap();
    // The open read the finished write, so its baseline is the rewritten text.
    assert_eq!(opened.document.content, "# rewritten\n");
    assert!(is_open_document(&state, Path::new(&opened.document.path)));
  }
  #[test]
  fn deleting_a_folder_whose_name_ends_in_an_ideographic_space_removes_that_folder() {
    let dir = tempdir().unwrap();
    let plain = dir.path().join("drafts");
    let spaced = dir.path().join("drafts\u{3000}");
    fs::create_dir_all(&plain).unwrap();
    fs::create_dir_all(&spaced).unwrap();
    let state = SessionState::default();
    delete_entry_session(&state, spaced.to_str().unwrap(), false, remove_for_test).into_result().unwrap();
    assert!(plain.exists());
    assert!(!spaced.exists());
  }
  #[test]
  fn moving_into_a_folder_whose_name_ends_in_an_ideographic_space_lands_there() {
    let dir = tempdir().unwrap();
    let plain = dir.path().join("drafts");
    let spaced = dir.path().join("drafts\u{3000}");
    fs::create_dir_all(&plain).unwrap();
    fs::create_dir_all(&spaced).unwrap();
    let note = dir.path().join("note.md");
    fs::write(&note, "x").unwrap();
    let state = SessionState::default();
    move_entry_session(&state, note.to_str().unwrap(), spaced.to_str().unwrap()).into_result().unwrap();
    assert!(spaced.join("note.md").exists());
    assert!(!plain.join("note.md").exists());
  }

  #[test]
  fn adopt_line_ending_updates_baseline_only_when_text_is_equivalent() {
    let dir = tempdir().unwrap();
    let note = dir.path().join("note.md");
    fs::write(&note, "# T\n\nbody\n").unwrap();
    let state = SessionState::default();
    let opened = open_document_session(&state, note.to_str().unwrap()).into_result().unwrap();
    let path = opened.document.path.as_str();

    // Line-ending / BOM only change: baseline is updated and subsequent save succeeds.
    fs::write(&note, "\u{feff}# T\r\n\r\nbody\r\n").unwrap();
    let adopted = adopt_line_ending_session(&state, path, "# T\n\nbody\n").into_result().unwrap();
    assert_eq!(adopted.document.content, "\u{feff}# T\r\n\r\nbody\r\n");

    // Real content change racing with adoption: rejected and baseline stays untouched,
    // so a subsequent save still catches FILE_CHANGED instead of overwriting disk.
    fs::write(&note, "\u{feff}# T\r\n\r\nexternal edit\r\n").unwrap();
    match adopt_line_ending_session(&state, path, &adopted.document.content) {
      CommandResult::Err { code, .. } => assert_eq!(code, "CONTENT_CHANGED"),
      _ => panic!("expected CONTENT_CHANGED"),
    }
    match save_document_session(&state, path, "\u{feff}# T\r\n\r\nlocal edit\r\n", None) {
      CommandResult::Err { code, .. } => assert_eq!(code, "FILE_CHANGED"),
      _ => panic!("expected FILE_CHANGED after rejected adoption"),
    }
    assert_eq!(fs::read_to_string(&note).unwrap(), "\u{feff}# T\r\n\r\nexternal edit\r\n");
  }
}
