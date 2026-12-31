//! In-place renames for the file tree. A rename keeps the entry in its parent
//! directory, so every document-relative image and link stays valid, and it never
//! replaces an existing file or folder.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};

use crate::file_access::is_markdown_path;
use crate::i18n::text;
use crate::types::{CommandResult, EmptyPayload, EntryPayload};

/// Returns true for Unicode bidirectional format/control characters that can
/// visually reorder or spoof file names without affecting normal text.
pub fn is_bidi_control(c: char) -> bool {
  matches!(c, '\u{061C}' | '\u{200E}' | '\u{200F}' | '\u{202A}'..='\u{202E}' | '\u{2066}'..='\u{2069}')
}

fn is_forbidden_char(c: char) -> bool {
  c.is_control() || is_bidi_control(c) || matches!(c, '/' | '\\' | '<' | '>' | ':' | '"' | '|' | '?' | '*')
}

/// Returns true when `name` uses a Windows reserved device name (such as
/// `CON`, `NUL`, `COM1`..`COM9`, `LPT1`..`LPT9`, or superscript variants
/// `COM¹`..`COM³` / `LPT¹`..`LPT³`), with or without extensions or trailing
/// spaces/periods.
pub fn is_reserved_windows_name(name: &str) -> bool {
  let trimmed = name.trim_end_matches([' ', '.']);
  let stem = trimmed.split('.').next().unwrap_or(trimmed).trim_end_matches(' ').to_ascii_uppercase();
  if matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL") {
    return true;
  }
  let Some(suffix) = stem.strip_prefix("COM").or_else(|| stem.strip_prefix("LPT")) else {
    return false;
  };
  let mut chars = suffix.chars();
  matches!(chars.next(), Some('1'..='9' | '\u{00B9}' | '\u{00B2}' | '\u{00B3}')) && chars.next().is_none()
}

/// Checks a proposed file or folder name. The rules follow Windows on every host
/// so a renamed document stays portable; Markdown files keep a Markdown extension.
pub fn validate_new_name(name: &str, is_markdown_file: bool) -> Result<(), &'static str> {
  if name.is_empty() {
    return Err(text("名称不能为空。", "Name can't be empty."));
  }
  if name.trim() != name {
    return Err(text("名称首尾不能有空格。", "Name can't start or end with a space."));
  }
  if name.ends_with('.') {
    return Err(text("名称不能以句点结尾。", "Name can't end with a period."));
  }
  if name.chars().any(is_forbidden_char) {
    return Err(text(
      "名称不能包含 \\ / : * ? \" < > | 或控制字符。",
      "Name can't contain \\ / : * ? \" < > | or control characters.",
    ));
  }
  if name.encode_utf16().count() > 255 {
    return Err(text("名称过长。", "Name is too long."));
  }
  if is_reserved_windows_name(name) {
    return Err(text(
      "这是 Windows 保留的名称，请换一个。",
      "This name is reserved by Windows. Choose another.",
    ));
  }
  if is_markdown_file && !is_markdown_path(Path::new(name)) {
    return Err(text("文件扩展名必须是 .md 或 .markdown。", "File extension must be .md or .markdown."));
  }
  Ok(())
}

/// Resolves `path` for a rename without following the entry itself. Only the
/// parent folder is made canonical, so a symlink or junction stays the link and
/// a rename never reaches the folder or file it points to. Returns the entry and
/// its own (not followed) metadata.
pub fn resolve_entry(path: &Path) -> io::Result<(PathBuf, fs::Metadata)> {
  let name =
    path.file_name().ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "path has no file name"))?;
  let parent = match path.parent() {
    Some(parent) if !parent.as_os_str().is_empty() => parent,
    _ => Path::new("."),
  };
  let entry = fs::canonicalize(parent)?.join(name);
  let own = fs::symlink_metadata(&entry)?;
  if own.file_type().is_symlink() {
    return Ok((entry, own));
  }
  // Not a link: canonicalizing now only adopts the spelling the disk uses.
  Ok((fs::canonicalize(&entry)?, own))
}

/// Renames `from` to `to` without ever replacing an existing entry. A link is
/// renamed as itself.
#[cfg(windows)]
pub fn rename_no_replace(from: &Path, to: &Path) -> io::Result<()> {
  use windows_sys::Win32::Storage::FileSystem::MoveFileExW;
  let (source, target) = (crate::reliable_save::wide_path(from), crate::reliable_save::wide_path(to));
  // Flags 0: no MOVEFILE_REPLACE_EXISTING, so an existing target fails with
  // ERROR_ALREADY_EXISTS, and no MOVEFILE_COPY_ALLOWED, so nothing is copied.
  // NTFS still allows a case-only change of the same entry.
  if unsafe { MoveFileExW(source.as_ptr(), target.as_ptr(), 0) } == 0 {
    return Err(io::Error::last_os_error());
  }
  Ok(())
}

/// Renames `from` to `to` without replacing a different existing entry.
///
/// On Linux this is atomic: `renameat2(RENAME_NOREPLACE)` refuses an existing
/// target in the kernel, so nothing can appear between a check and the rename.
/// macOS uses `renamex_np(RENAME_EXCL)` the same way. Filesystems or kernels that
/// lack the flag, and a case-only rename that names the same entry on a
/// case-insensitive filesystem, use the portable check-then-rename below.
#[cfg(not(windows))]
pub fn rename_no_replace(from: &Path, to: &Path) -> io::Result<()> {
  #[cfg(any(target_os = "linux", target_os = "android", target_os = "macos", target_os = "ios"))]
  match atomic_rename_no_replace(from, to) {
    Ok(()) => return Ok(()),
    // The target exists. Only a different name for the same entry (a case-only
    // change on a case-insensitive filesystem) may still go ahead.
    Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {
      let target = std::fs::symlink_metadata(to)?;
      if !same_entry(&std::fs::symlink_metadata(from)?, &target) {
        return Err(error);
      }
    }
    Err(error) if atomic_rename_unsupported(&error) => {}
    Err(error) => return Err(error),
  }
  check_then_rename(from, to)
}

/// Portable fallback. The check and the rename are not atomic, so it only runs
/// where the kernel or filesystem cannot refuse an existing target itself.
#[cfg(not(windows))]
fn check_then_rename(from: &Path, to: &Path) -> io::Result<()> {
  match std::fs::symlink_metadata(to) {
    Ok(target) => {
      if !same_entry(&std::fs::symlink_metadata(from)?, &target) {
        return Err(io::Error::new(io::ErrorKind::AlreadyExists, "target exists"));
      }
    }
    Err(error) if error.kind() == io::ErrorKind::NotFound => {}
    Err(error) => return Err(error),
  }
  std::fs::rename(from, to)
}

#[cfg(unix)]
fn c_path(path: &Path) -> io::Result<std::ffi::CString> {
  use std::os::unix::ffi::OsStrExt;
  std::ffi::CString::new(path.as_os_str().as_bytes())
    .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "path contains a NUL byte"))
}

/// Errors that mean "this kernel or filesystem cannot do an exclusive rename",
/// not "the rename itself failed".
#[cfg(any(target_os = "linux", target_os = "android", target_os = "macos", target_os = "ios"))]
fn atomic_rename_unsupported(error: &io::Error) -> bool {
  matches!(
    error.raw_os_error(),
    Some(code) if code == libc::ENOSYS || code == libc::EINVAL || code == libc::EXDEV
      || code == libc::ENOTSUP || code == libc::EOPNOTSUPP
  )
}

#[cfg(any(target_os = "linux", target_os = "android"))]
fn atomic_rename_no_replace(from: &Path, to: &Path) -> io::Result<()> {
  let (source, target) = (c_path(from)?, c_path(to)?);
  // The raw syscall avoids depending on glibc 2.28's renameat2() wrapper, so the
  // binary still loads on older distributions; old kernels answer ENOSYS.
  let result = unsafe {
    libc::syscall(
      libc::SYS_renameat2,
      libc::AT_FDCWD,
      source.as_ptr(),
      libc::AT_FDCWD,
      target.as_ptr(),
      libc::RENAME_NOREPLACE,
    )
  };
  if result != 0 {
    return Err(io::Error::last_os_error());
  }
  Ok(())
}

#[cfg(any(target_os = "macos", target_os = "ios"))]
fn atomic_rename_no_replace(from: &Path, to: &Path) -> io::Result<()> {
  let (source, target) = (c_path(from)?, c_path(to)?);
  if unsafe { libc::renamex_np(source.as_ptr(), target.as_ptr(), libc::RENAME_EXCL) } != 0 {
    return Err(io::Error::last_os_error());
  }
  Ok(())
}

#[cfg(unix)]
fn same_entry(a: &std::fs::Metadata, b: &std::fs::Metadata) -> bool {
  use std::os::unix::fs::MetadataExt;
  a.dev() == b.dev() && a.ino() == b.ino()
}

#[cfg(not(any(unix, windows)))]
fn same_entry(_: &std::fs::Metadata, _: &std::fs::Metadata) -> bool {
  false
}

fn create_failure<T>(error: &io::Error) -> CommandResult<T> {
  match error.kind() {
    io::ErrorKind::NotFound => CommandResult::folder_not_found(),
    io::ErrorKind::AlreadyExists => CommandResult::target_exists(),
    io::ErrorKind::PermissionDenied => CommandResult::failure(
      "CREATE_FAILED",
      text("无法新建文件：没有写入权限。", "Can't create the file: no write permission."),
    ),
    _ => CommandResult::failure(
      "CREATE_FAILED",
      format!("{}{error}", text("无法新建文件：", "Can't create the file: ")),
    ),
  }
}

fn create_new_file(path: &Path) -> io::Result<()> {
  fs::OpenOptions::new().write(true).create_new(true).open(path).map(drop)
}

/// Creates an empty Markdown file in `directory`, never replacing an existing
/// entry. An empty `name` picks the first free "未命名.md", "未命名 2.md", ...
pub fn create_markdown_entry(directory: &str, name: &str) -> CommandResult<EntryPayload> {
  // Used as given (see session::resolve_tree_entry): trim() also strips U+3000.
  let trimmed = directory;
  // Keep the folder as the caller named it: canonicalizing would follow a
  // junction or symlink, and the file tree would no longer find the new file.
  let directory = Path::new(trimmed);
  if trimmed.trim().is_empty() || !directory.is_absolute() {
    return CommandResult::invalid_path();
  }
  match fs::metadata(directory) {
    Ok(metadata) if metadata.is_dir() => {}
    Ok(_) => {
      return CommandResult::failure(
        "NOT_A_DIRECTORY",
        text("选择的路径不是文件夹。", "The selected path isn't a folder."),
      )
    }
    Err(error) => return create_failure(&error),
  }
  let created = |path: PathBuf| {
    let name = path.file_name().map(|name| name.to_string_lossy().into_owned()).unwrap_or_default();
    let real = fs::canonicalize(&path).unwrap_or_else(|_| path.clone());
    CommandResult::success(EntryPayload {
      path: path.to_string_lossy().into_owned(),
      name,
      real_path: real.to_string_lossy().into_owned(),
    })
  };
  if !name.is_empty() {
    if let Err(message) = validate_new_name(name, true) {
      return CommandResult::failure("INVALID_NAME", message);
    }
    let path = directory.join(name);
    return match create_new_file(&path) {
      Ok(()) => created(path),
      Err(error) => create_failure(&error),
    };
  }
  // Base name of a new file: "未命名" in Chinese, "Untitled" in English.
  let untitled = text("未命名", "Untitled");
  for index in 1..=999u32 {
    let candidate = if index == 1 { format!("{untitled}.md") } else { format!("{untitled} {index}.md") };
    let path = directory.join(candidate);
    match create_new_file(&path) {
      Ok(()) => return created(path),
      Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {}
      Err(error) => return create_failure(&error),
    }
  }
  CommandResult::failure(
    "CREATE_FAILED",
    text(
      "无法新建文件：未命名文件过多，请先整理文件夹。",
      "Can't create the file: too many untitled files. Tidy up the folder first.",
    ),
  )
}

/// Removes a Markdown file that was created for the user and then abandoned.
/// Only an empty regular file is removed: anything with content, a link, a
/// folder or another file type is left in place. A missing file counts as done.
pub fn remove_empty_markdown(path: &str) -> CommandResult<EmptyPayload> {
  // Used as given (see session::resolve_tree_entry): trim() also strips U+3000.
  let trimmed = path;
  if trimmed.trim().is_empty() {
    return CommandResult::invalid_path();
  }
  let path = Path::new(trimmed);
  if !is_markdown_path(path) {
    return CommandResult::failure(
      "UNSUPPORTED_FILE_TYPE",
      text("只能删除 .md 或 .markdown 文件。", "Only .md or .markdown files can be deleted."),
    );
  }
  let remove_failed = |error: io::Error| {
    CommandResult::failure(
      "REMOVE_FAILED",
      format!("{}{error}", text("无法删除文件：", "Can't delete the file: ")),
    )
  };
  let metadata = match fs::symlink_metadata(path) {
    Ok(metadata) => metadata,
    Err(error) if error.kind() == io::ErrorKind::NotFound => return CommandResult::success(EmptyPayload {}),
    Err(error) => return remove_failed(error),
  };
  if !metadata.is_file() {
    return CommandResult::not_a_file();
  }
  if metadata.len() != 0 {
    return CommandResult::failure(
      "NOT_EMPTY",
      text("文件已有内容，未删除。", "The file has content, so it wasn't deleted."),
    );
  }
  match fs::remove_file(path) {
    Ok(()) => CommandResult::success(EmptyPayload {}),
    Err(error) if error.kind() == io::ErrorKind::NotFound => CommandResult::success(EmptyPayload {}),
    Err(error) => remove_failed(error),
  }
}

#[cfg(test)]
pub(crate) fn make_dir_link(target: &Path, link: &Path) -> bool {
  #[cfg(unix)]
  {
    std::os::unix::fs::symlink(target, link).is_ok()
  }
  #[cfg(windows)]
  {
    // Directory symlinks need a privilege; a junction does not.
    std::os::windows::fs::symlink_dir(target, link).is_ok()
      || std::process::Command::new("cmd")
        .arg("/C")
        .arg("mklink")
        .arg("/J")
        .arg(link)
        .arg(target)
        .output()
        .is_ok_and(|output| output.status.success())
  }
  #[cfg(not(any(unix, windows)))]
  {
    false
  }
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn accepts_ordinary_names() {
    for name in [
      "note.md",
      "说明.markdown",
      "A B.MD",
      "v0.1.5.md",
      "console.md",
      "café.md",
      "日本語-ノート.md",
      "مرحبا.md",
      "שלום.md",
      "x².md",
    ] {
      assert_eq!(validate_new_name(name, true), Ok(()), "{name}");
    }
    assert_eq!(validate_new_name("设计", false), Ok(()));
  }

  #[test]
  fn rejects_unsafe_or_non_portable_names() {
    for name in [
      "",
      " a.md",
      "a.md ",
      "a.md.",
      "..",
      "a/b.md",
      "a\\b.md",
      "a:b.md",
      "bad?.md",
      "x*.md",
      "tab\t.md",
      "con.md",
      "LPT1.md",
      "COM\u{00B9}.md",
      "LPT\u{00B2}.md",
      "com\u{00B3}.md",
      "nul",
      "a\u{202E}dm.md",
      "a\u{200E}b.md",
      "a\u{200F}b.md",
      "a\u{061C}b.md",
      "a\u{2066}b\u{2069}.md",
    ] {
      assert!(validate_new_name(name, true).is_err(), "{name:?}");
    }
    assert!(validate_new_name("COM9", false).is_err());
    assert!(validate_new_name("COM0.md", true).is_ok());
    assert!(validate_new_name("lpt0.md", true).is_ok());
    assert!(validate_new_name("notes.txt", true).is_err());
    assert!(validate_new_name(&"a".repeat(256), false).is_err());
  }

  #[test]
  fn untitled_files_never_replace_existing_ones() {
    let dir = tempfile::tempdir().unwrap();
    fs::write(dir.path().join("未命名.md"), "keep").unwrap();
    let created = create_markdown_entry(dir.path().to_str().unwrap(), "").into_result().unwrap();
    assert_eq!(created.name, "未命名 2.md");
    assert_eq!(fs::read_to_string(dir.path().join("未命名.md")).unwrap(), "keep");
    assert!(fs::read(dir.path().join("未命名 2.md")).unwrap().is_empty());
  }

  #[test]
  fn english_names_new_files_untitled_and_explains_refusals_in_english() {
    use crate::i18n::{with_language, Language};
    let dir = tempfile::tempdir().unwrap();
    let directory = dir.path().to_str().unwrap();
    let names = with_language(Language::English, || {
      [create_markdown_entry(directory, ""), create_markdown_entry(directory, "")]
        .map(|result| result.into_result().unwrap().name)
    });
    assert_eq!(names, ["Untitled.md".to_string(), "Untitled 2.md".to_string()]);
    assert_eq!(validate_new_name("", true), Err("名称不能为空。"));
    with_language(Language::English, || {
      assert_eq!(validate_new_name("", true), Err("Name can't be empty."));
      assert_eq!(validate_new_name("a.md ", true), Err("Name can't start or end with a space."));
      assert_eq!(validate_new_name("a.", false), Err("Name can't end with a period."));
      assert_eq!(
        validate_new_name("a?.md", true),
        Err("Name can't contain \\ / : * ? \" < > | or control characters.")
      );
      assert_eq!(validate_new_name("con.md", true), Err("This name is reserved by Windows. Choose another."));
      assert_eq!(validate_new_name("notes.txt", true), Err("File extension must be .md or .markdown."));
      let err = create_markdown_entry("relative", "").into_result().unwrap_err();
      assert_eq!((err.code.as_str(), err.message.as_str()), ("INVALID_ARGUMENT", "Invalid path."));
    });
  }

  #[test]
  fn named_creation_validates_and_refuses_existing_entries() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path().to_str().unwrap();
    create_markdown_entry(root, "notes.md").into_result().unwrap();
    assert_eq!(create_markdown_entry(root, "notes.md").into_result().unwrap_err().code, "TARGET_EXISTS");
    if cfg!(windows) {
      assert_eq!(create_markdown_entry(root, "NOTES.md").into_result().unwrap_err().code, "TARGET_EXISTS");
    }
    for name in ["notes.txt", "bad?.md", "con.md", " lead.md"] {
      assert_eq!(create_markdown_entry(root, name).into_result().unwrap_err().code, "INVALID_NAME", "{name}");
    }
    let missing = dir.path().join("missing");
    assert_eq!(
      create_markdown_entry(missing.to_str().unwrap(), "").into_result().unwrap_err().code,
      "NOT_FOUND"
    );
    let file = dir.path().join("notes.md");
    assert_eq!(
      create_markdown_entry(file.to_str().unwrap(), "").into_result().unwrap_err().code,
      "NOT_A_DIRECTORY"
    );
  }

  #[test]
  fn new_files_keep_a_linked_folder_and_report_the_real_file_too() {
    let dir = tempfile::tempdir().unwrap();
    let real = dir.path().join("real");
    fs::create_dir_all(&real).unwrap();
    let link = dir.path().join("link");
    if !make_dir_link(&real, &link) {
      eprintln!("skipped: this system cannot create a directory link");
      return;
    }
    let created = create_markdown_entry(link.to_str().unwrap(), "").into_result().unwrap();
    assert!(Path::new(&created.path).starts_with(&link), "{created:?}");
    assert_eq!(PathBuf::from(&created.real_path), fs::canonicalize(real.join("未命名.md")).unwrap());
    assert_eq!(create_markdown_entry("relative", "").into_result().unwrap_err().code, "INVALID_ARGUMENT");
  }

  #[test]
  fn only_empty_regular_markdown_files_are_removed() {
    let dir = tempfile::tempdir().unwrap();
    let empty = dir.path().join("empty.md");
    fs::write(&empty, "").unwrap();
    remove_empty_markdown(empty.to_str().unwrap()).into_result().unwrap();
    assert!(!empty.exists());
    remove_empty_markdown(empty.to_str().unwrap()).into_result().unwrap();

    let written = dir.path().join("written.md");
    fs::write(&written, "keep").unwrap();
    assert_eq!(remove_empty_markdown(written.to_str().unwrap()).into_result().unwrap_err().code, "NOT_EMPTY");
    assert_eq!(fs::read_to_string(&written).unwrap(), "keep");

    let text = dir.path().join("empty.txt");
    fs::write(&text, "").unwrap();
    assert_eq!(
      remove_empty_markdown(text.to_str().unwrap()).into_result().unwrap_err().code,
      "UNSUPPORTED_FILE_TYPE"
    );
    assert!(text.exists());

    let folder = dir.path().join("folder.md");
    fs::create_dir(&folder).unwrap();
    assert_eq!(remove_empty_markdown(folder.to_str().unwrap()).into_result().unwrap_err().code, "NOT_A_FILE");
    assert!(folder.is_dir());
  }

  #[test]
  fn rename_no_replace_moves_and_never_replaces() {
    let dir = tempfile::tempdir().unwrap();
    let a = dir.path().join("a.md");
    let b = dir.path().join("b.md");
    let c = dir.path().join("c.md");
    fs::write(&a, "a").unwrap();
    fs::write(&b, "b").unwrap();
    let error = rename_no_replace(&a, &b).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::AlreadyExists, "{error:?}");
    assert_eq!(fs::read_to_string(&a).unwrap(), "a");
    assert_eq!(fs::read_to_string(&b).unwrap(), "b");
    rename_no_replace(&a, &c).unwrap();
    assert!(!a.exists());
    assert_eq!(fs::read_to_string(&c).unwrap(), "a");
    // A folder is never replaced either, even an empty one.
    let folder = dir.path().join("folder");
    fs::create_dir(&folder).unwrap();
    assert_eq!(rename_no_replace(&c, &folder).unwrap_err().kind(), io::ErrorKind::AlreadyExists);
    assert_eq!(fs::read_to_string(&c).unwrap(), "a");
  }

  #[cfg(unix)]
  #[test]
  fn rename_no_replace_renames_a_link_as_itself() {
    let dir = tempfile::tempdir().unwrap();
    let real = dir.path().join("real");
    fs::create_dir(&real).unwrap();
    let link = dir.path().join("link");
    std::os::unix::fs::symlink(&real, &link).unwrap();
    let renamed = dir.path().join("renamed");
    rename_no_replace(&link, &renamed).unwrap();
    assert!(fs::symlink_metadata(&renamed).unwrap().file_type().is_symlink());
    assert!(real.is_dir());
  }

  #[test]
  fn reserved_windows_name_catches_extensions_and_trailing_dots_or_spaces() {
    for reserved in [
      "CON",
      "con",
      "CON.backup",
      "NUL.foo",
      "LPT1.assets",
      "COM9.tar.gz",
      "COM\u{00B9}",
      "com\u{00B2}.png",
      "COM\u{00B3} .txt",
      "LPT\u{00B9}.assets",
      "lpt\u{00B2}",
      "LPT\u{00B3}...",
      "PRN .txt",
      "AUX. ",
      "nul...",
    ] {
      assert!(is_reserved_windows_name(reserved), "expected reserved: {reserved:?}");
    }
    for allowed in [
      "",
      "   ",
      "...",
      "console",
      "LPT10",
      "COM0",
      "com0.txt",
      "LPT0",
      "lpt0.assets",
      "COM\u{00B9}0",
      "COM\u{2074}",
      "my.CON",
      "backup.nul",
      "image-1",
      "x\u{00B2}",
    ] {
      assert!(!is_reserved_windows_name(allowed), "expected allowed: {allowed:?}");
    }
  }
}
