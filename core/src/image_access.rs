//! Local image resolution. The native view consumes decoded bytes directly;
//! the data-URL shape is kept for parity tests with the frozen baseline.

use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};

use base64::{engine::general_purpose::STANDARD as BASE64, Engine};

use crate::i18n::text;
use crate::path_policy::resolve_document_relative_path;
use crate::types::{CommandResult, ImagePayload};

pub const DEFAULT_MAX_MARKDOWN_IMAGE_BYTES: u64 = 10 * 1024 * 1024;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AuthorizedImage {
  pub path: PathBuf,
  pub mime: &'static str,
  pub size: u64,
  pub modified_at: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ResolvedImage {
  pub path: PathBuf,
  pub mime: &'static str,
  pub bytes: Vec<u8>,
  pub modified_at: String,
}

fn mime_for_extension(ext: &str) -> Option<&'static str> {
  match ext.to_ascii_lowercase().as_str() {
    "png" => Some("image/png"),
    "jpg" | "jpeg" => Some("image/jpeg"),
    "gif" => Some("image/gif"),
    "webp" => Some("image/webp"),
    "bmp" => Some("image/bmp"),
    _ => None,
  }
}

fn has_protocol(value: &str) -> bool {
  let bytes = value.as_bytes();
  if bytes.is_empty() || !bytes[0].is_ascii_alphabetic() {
    return false;
  }
  for (i, b) in bytes.iter().enumerate() {
    if *b == b':' {
      return i > 0;
    }
    if !(b.is_ascii_alphanumeric() || *b == b'+' || *b == b'.' || *b == b'-') {
      return false;
    }
  }
  false
}

struct OpenedLocalImage {
  file: fs::File,
  metadata: fs::Metadata,
  path: PathBuf,
  mime: &'static str,
  limit: u64,
}

fn open_authorized_local_image<T>(
  document_path: &str,
  raw_src: &str,
  max_bytes: Option<u64>,
) -> Result<OpenedLocalImage, CommandResult<T>> {
  if document_path.trim().is_empty() {
    return Err(CommandResult::failure("INVALID_ARGUMENT", text("文件路径无效。", "Invalid file path.")));
  }
  if raw_src.trim().is_empty() {
    return Err(CommandResult::failure("INVALID_ARGUMENT", text("图片路径无效。", "Invalid image path.")));
  }

  let trimmed = raw_src.trim();
  let cleaned = trimmed.split(['?', '#']).next().unwrap_or(trimmed);

  if has_protocol(cleaned) || Path::new(cleaned).is_absolute() {
    return Err(CommandResult::failure(
      "UNSUPPORTED_IMAGE_SOURCE",
      text(
        "仅支持当前 Markdown 文件旁的相对路径图片。",
        "Only images with a relative path next to this Markdown file are supported.",
      ),
    ));
  }

  let extension = Path::new(cleaned).extension().and_then(|e| e.to_str()).unwrap_or("");
  let Some(mime) = mime_for_extension(extension) else {
    return Err(CommandResult::failure(
      "UNSUPPORTED_IMAGE_TYPE",
      text("不支持该图片类型。", "This image type isn't supported."),
    ));
  };

  let Some(image_path) = resolve_document_relative_path(Path::new(document_path), cleaned) else {
    return Err(CommandResult::failure(
      "UNSUPPORTED_IMAGE_SOURCE",
      text(
        "仅支持当前 Markdown 文件旁的相对路径图片。",
        "Only images with a relative path next to this Markdown file are supported.",
      ),
    ));
  };

  let file = match open_image_file(&image_path) {
    Ok(file) => file,
    Err(err) if err.kind() == std::io::ErrorKind::NotFound => {
      return Err(CommandResult::failure("IMAGE_NOT_FOUND", "Image no longer exists."));
    }
    Err(_) => return Err(CommandResult::failure("IMAGE_READ_FAILED", "Cannot open image.")),
  };
  // Validate the opened object, not just the earlier pathname lookup.
  if !opened_image_matches(&file, &image_path) {
    return Err(CommandResult::failure("UNSUPPORTED_IMAGE_SOURCE", "Image path changed while opening."));
  }
  let metadata = match file.metadata() {
    Ok(m) => m,
    Err(err) if err.kind() == std::io::ErrorKind::NotFound => {
      return Err(CommandResult::failure(
        "IMAGE_NOT_FOUND",
        text("图片不存在或已被移动。", "The image doesn't exist or has been moved."),
      ));
    }
    Err(_) => {
      return Err(CommandResult::failure(
        "IMAGE_READ_FAILED",
        text(
          "无法读取图片，请检查权限或文件状态。",
          "Can't read the image. Check its permissions and status.",
        ),
      ));
    }
  };

  if !metadata.is_file() {
    return Err(CommandResult::failure(
      "IMAGE_NOT_FOUND",
      text("图片不存在或已被移动。", "The image doesn't exist or has been moved."),
    ));
  }

  let limit = max_bytes.unwrap_or(DEFAULT_MAX_MARKDOWN_IMAGE_BYTES);
  if metadata.len() > limit {
    return Err(CommandResult::failure(
      "IMAGE_TOO_LARGE",
      text("图片过大，已跳过。", "Image too large; skipped."),
    ));
  }

  Ok(OpenedLocalImage { file, metadata, path: image_path, mime, limit })
}

fn metadata_modified_token(metadata: &fs::Metadata) -> String {
  let Ok(modified) = metadata.modified() else {
    return String::new();
  };
  match modified.duration_since(std::time::UNIX_EPOCH) {
    Ok(d) => format!("{}.{:09}", d.as_secs(), d.subsec_nanos()),
    Err(before) => {
      let d = before.duration();
      format!("-{}.{:09}", d.as_secs(), d.subsec_nanos())
    }
  }
}

/// Authorize a local image (path boundary, extension, open-handle canonical match,
/// and metadata size limit) without reading file payload bytes.
pub fn authorize_local_image(
  document_path: &str,
  raw_src: &str,
  max_bytes: Option<u64>,
) -> CommandResult<AuthorizedImage> {
  let opened = match open_authorized_local_image(document_path, raw_src, max_bytes) {
    Ok(opened) => opened,
    Err(failure) => return failure,
  };
  let modified_at = metadata_modified_token(&opened.metadata);
  CommandResult::success(AuthorizedImage {
    path: opened.path,
    mime: opened.mime,
    size: opened.metadata.len(),
    modified_at,
  })
}

/// Resolve and read a local image. Shared by every image entry point so a new
/// view cannot bypass the size, type, or directory-boundary rules.
pub fn read_local_image(
  document_path: &str,
  raw_src: &str,
  max_bytes: Option<u64>,
) -> CommandResult<ResolvedImage> {
  let opened = match open_authorized_local_image(document_path, raw_src, max_bytes) {
    Ok(opened) => opened,
    Err(failure) => return failure,
  };

  let modified_at = metadata_modified_token(&opened.metadata);
  let capacity = usize::try_from(opened.metadata.len()).unwrap_or(0);
  let mut bytes = Vec::with_capacity(capacity);
  let read_result = opened.file.take(opened.limit.saturating_add(1)).read_to_end(&mut bytes);
  match read_result {
    Ok(_) => {}
    Err(err) if err.kind() == std::io::ErrorKind::NotFound => {
      return CommandResult::failure(
        "IMAGE_NOT_FOUND",
        text("图片不存在或已被移动。", "The image doesn't exist or has been moved."),
      );
    }
    Err(_) => {
      return CommandResult::failure(
        "IMAGE_READ_FAILED",
        text(
          "无法读取图片，请检查权限或文件状态。",
          "Can't read the image. Check its permissions and status.",
        ),
      );
    }
  };

  if bytes.len() as u64 > opened.limit {
    return CommandResult::failure("IMAGE_TOO_LARGE", "Image exceeds the size limit.");
  }

  CommandResult::success(ResolvedImage { path: opened.path, mime: opened.mime, bytes, modified_at })
}

// Windows returns the normalized path for this actual open handle. This closes
// the canonicalize/open race if a file or parent directory becomes a reparse point.
#[cfg(windows)]
fn opened_image_matches(file: &fs::File, expected: &Path) -> bool {
  use std::os::windows::ffi::OsStringExt;
  use std::os::windows::io::AsRawHandle;
  use windows_sys::Win32::Storage::FileSystem::GetFinalPathNameByHandleW;
  let mut buffer = vec![0u16; 512];
  loop {
    let length = unsafe {
      GetFinalPathNameByHandleW(file.as_raw_handle() as _, buffer.as_mut_ptr(), buffer.len() as u32, 0)
    } as usize;
    if length == 0 || length > 32768 {
      return false;
    }
    if length >= buffer.len() {
      buffer.resize(length + 1, 0);
      continue;
    }
    let actual = PathBuf::from(std::ffi::OsString::from_wide(&buffer[..length]));
    return actual == expected;
  }
}

// Unix has no handle-to-path call, so check the opened object from both sides:
// the canonical path must still name exactly the inode that was opened (device
// and inode match), and on Linux /proc/self/fd must report that same path for
// the descriptor. A file or parent swapped for a symlink after canonicalize()
// fails one of the two checks.
#[cfg(unix)]
fn opened_image_matches(file: &fs::File, expected: &Path) -> bool {
  use std::os::unix::fs::MetadataExt;
  let Ok(opened) = file.metadata() else {
    return false;
  };
  if !fs::canonicalize(expected).is_ok_and(|actual| actual == expected) {
    return false;
  }
  let Ok(named) = fs::metadata(expected) else {
    return false;
  };
  if opened.dev() != named.dev() || opened.ino() != named.ino() {
    return false;
  }
  #[cfg(any(target_os = "linux", target_os = "android"))]
  {
    use std::os::unix::io::AsRawFd;
    // /proc may be absent in a minimal container; the inode check above holds.
    if let Ok(actual) = fs::read_link(format!("/proc/self/fd/{}", file.as_raw_fd())) {
      return actual == expected;
    }
  }
  true
}

#[cfg(not(any(unix, windows)))]
fn opened_image_matches(_file: &fs::File, expected: &Path) -> bool {
  fs::canonicalize(expected).is_ok_and(|actual| actual == expected)
}

/// Opens an image for reading. On Unix, O_NONBLOCK keeps a FIFO or device that
/// carries an image extension from blocking the open (the caller then rejects
/// anything that is not a regular file); it has no effect on regular files.
#[cfg(unix)]
fn open_image_file(path: &Path) -> std::io::Result<fs::File> {
  use std::os::unix::fs::OpenOptionsExt;
  fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK).open(path)
}

#[cfg(not(unix))]
fn open_image_file(path: &Path) -> std::io::Result<fs::File> {
  fs::File::open(path)
}

/// Data-URL form used by the frozen baseline and by parity tests.
pub fn resolve_local_image(
  document_path: &str,
  raw_src: &str,
  max_bytes: Option<u64>,
) -> CommandResult<ImagePayload> {
  match read_local_image(document_path, raw_src, max_bytes) {
    CommandResult::Ok { data, .. } => CommandResult::success(ImagePayload {
      src: format!("data:{};base64,{}", data.mime, BASE64.encode(&data.bytes)),
      mime: data.mime.to_string(),
    }),
    CommandResult::Err { ok: _, code, message, conflict_token } => {
      CommandResult::Err { ok: false, code, message, conflict_token }
    }
  }
}

#[cfg(test)]
mod tests {
  use super::*;
  use std::io::Write;
  use tempfile::tempdir;

  #[test]
  fn resolves_relative_png() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    let img = dir.path().join("pic.png");
    fs::write(&doc, "# d").unwrap();
    fs::write(&img, b"\x89PNG\r\n\x1a\nfake").unwrap();

    match resolve_local_image(doc.to_str().unwrap(), "pic.png", None) {
      CommandResult::Ok { data, .. } => {
        assert!(data.src.starts_with("data:image/png;base64,"));
        assert_eq!(data.mime, "image/png");
      }
      CommandResult::Err { code, message, .. } => panic!("{code}: {message}"),
    }
  }

  #[test]
  fn image_sources_keep_plus_signs_and_decode_escapes_once() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    fs::write(&doc, "# d").unwrap();
    for (src, file) in
      [("c++.png", "c++.png"), ("a+b.png", "a+b.png"), ("c%2B%2B.png", "c++.png"), ("C%23.png", "C#.png")]
    {
      fs::write(dir.path().join(file), b"\x89PNG\r\n\x1a\nfake").unwrap();
      match resolve_local_image(doc.to_str().unwrap(), src, None) {
        CommandResult::Ok { data, .. } => assert_eq!(data.mime, "image/png", "{src}"),
        CommandResult::Err { code, message, .. } => panic!("{src}: {code}: {message}"),
      }
    }
  }

  #[test]
  fn rejects_parent_traversal_image() {
    let dir = tempdir().unwrap();
    let nested = dir.path().join("notes");
    fs::create_dir(&nested).unwrap();
    let doc = nested.join("doc.md");
    fs::write(&doc, "# d").unwrap();
    let outside = dir.path().join("secret.png");
    fs::write(&outside, b"x").unwrap();

    match resolve_local_image(doc.to_str().unwrap(), "../secret.png", None) {
      CommandResult::Err { code, .. } => assert_eq!(code, "UNSUPPORTED_IMAGE_SOURCE"),
      _ => panic!("expected failure"),
    }
  }

  #[test]
  fn rejects_oversized_image() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    let img = dir.path().join("big.png");
    fs::write(&doc, "# d").unwrap();
    let mut f = fs::File::create(&img).unwrap();
    f.write_all(&[0u8; 64]).unwrap();

    match resolve_local_image(doc.to_str().unwrap(), "big.png", Some(16)) {
      CommandResult::Err { code, .. } => assert_eq!(code, "IMAGE_TOO_LARGE"),
      _ => panic!("expected failure"),
    }
  }

  #[test]
  fn rejects_unsupported_type() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    fs::write(&doc, "# d").unwrap();
    match resolve_local_image(doc.to_str().unwrap(), "a.svg", None) {
      CommandResult::Err { code, .. } => assert_eq!(code, "UNSUPPORTED_IMAGE_TYPE"),
      _ => panic!("expected failure"),
    }
  }

  #[test]
  fn decoded_bytes_match_the_file_and_keep_the_resolved_path() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    let img = dir.path().join("pic.jpg");
    fs::write(&doc, "# d").unwrap();
    fs::write(&img, b"jpeg-bytes").unwrap();

    let resolved = read_local_image(doc.to_str().unwrap(), "pic.jpg", None).into_result().unwrap();
    assert_eq!(resolved.bytes, b"jpeg-bytes");
    assert_eq!(resolved.mime, "image/jpeg");
    assert!(resolved.path.ends_with("pic.jpg"));
  }

  #[test]
  fn absolute_and_protocol_sources_are_rejected() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    fs::write(&doc, "# d").unwrap();
    for src in ["C:/Windows/win.ini", "https://example.com/a.png", "data:image/png;base64,AA"] {
      match read_local_image(doc.to_str().unwrap(), src, None) {
        CommandResult::Err { code, .. } => assert_eq!(code, "UNSUPPORTED_IMAGE_SOURCE", "{src}"),
        other => panic!("expected rejection for {src}, got {other:?}"),
      }
    }
  }
  #[test]
  fn fresh_reads_revalidate_changed_removed_and_oversized_images() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    let img = dir.path().join("pic.gif");
    fs::write(&doc, "# doc").unwrap();
    fs::write(&img, b"GIF89a").unwrap();
    let first = read_local_image(doc.to_str().unwrap(), "pic.gif", Some(6)).into_result().unwrap();
    assert_eq!(first.bytes, b"GIF89a");
    fs::write(&img, b"GIF87a").unwrap();
    let second = read_local_image(doc.to_str().unwrap(), "pic.gif", Some(6)).into_result().unwrap();
    assert_eq!(second.bytes, b"GIF87a");
    assert_eq!(first.bytes, b"GIF89a", "returned snapshot must remain owned");
    fs::write(&img, b"GIF89ax").unwrap();
    assert!(
      matches!(read_local_image(doc.to_str().unwrap(), "pic.gif", Some(6)), CommandResult::Err { code, .. } if code == "IMAGE_TOO_LARGE")
    );
    fs::remove_file(&img).unwrap();
    assert!(
      matches!(read_local_image(doc.to_str().unwrap(), "pic.gif", None), CommandResult::Err { code, .. } if code == "IMAGE_NOT_FOUND")
    );
  }

  #[test]
  fn authorize_local_image_validates_metadata_without_reading_payload() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    let img = dir.path().join("photo.webp");
    fs::write(&doc, "# doc").unwrap();
    fs::write(&img, b"RIFF1234WEBP").unwrap();

    let authorized =
      authorize_local_image(doc.to_str().unwrap(), "photo.webp?v=1", None).into_result().unwrap();
    assert_eq!(authorized.mime, "image/webp");
    assert_eq!(authorized.size, 12);
    assert!(authorized.path.ends_with("photo.webp"));

    assert!(matches!(
      authorize_local_image(doc.to_str().unwrap(), "photo.webp", Some(8)),
      CommandResult::Err { code, .. } if code == "IMAGE_TOO_LARGE"
    ));
    assert!(matches!(
      authorize_local_image(doc.to_str().unwrap(), "../photo.webp", None),
      CommandResult::Err { code, .. } if code == "UNSUPPORTED_IMAGE_SOURCE"
    ));
  }

  #[test]
  #[cfg(windows)]
  fn opened_handle_must_match_authorized_canonical_object() {
    let dir = tempdir().unwrap();
    let image = dir.path().join("image.png");
    let other = dir.path().join("other.png");
    fs::write(&image, b"image").unwrap();
    fs::write(&other, b"other").unwrap();
    let file = fs::File::open(&image).unwrap();
    assert!(opened_image_matches(&file, &fs::canonicalize(&image).unwrap()));
    assert!(!opened_image_matches(&file, &fs::canonicalize(&other).unwrap()));
  }

  #[cfg(unix)]
  #[test]
  fn fifo_with_an_image_name_is_rejected_without_blocking() {
    let dir = tempfile::tempdir().unwrap();
    let doc = dir.path().join("doc.md");
    fs::write(&doc, "").unwrap();
    let fifo = dir.path().join("pipe.png");
    let name = std::ffi::CString::new(fifo.to_str().unwrap()).unwrap();
    if unsafe { libc::mkfifo(name.as_ptr(), 0o600) } != 0 {
      eprintln!("skipped: mkfifo is not available here");
      return;
    }
    let result = read_local_image(doc.to_str().unwrap(), "pipe.png", None);
    assert!(matches!(result, CommandResult::Err { ref code, .. } if code == "IMAGE_NOT_FOUND"), "{result:?}");
  }

  #[cfg(unix)]
  #[test]
  fn opened_file_must_be_the_inode_the_path_names() {
    let dir = tempfile::tempdir().unwrap();
    let image = dir.path().join("a.png");
    let other = dir.path().join("b.png");
    fs::write(&image, b"a").unwrap();
    fs::write(&other, b"b").unwrap();
    let expected = fs::canonicalize(&image).unwrap();
    let file = fs::File::open(&expected).unwrap();
    assert!(opened_image_matches(&file, &expected));
    // Swap another file in under the authorized name after the open.
    fs::rename(&other, &image).unwrap();
    assert!(!opened_image_matches(&file, &expected));
  }
}
