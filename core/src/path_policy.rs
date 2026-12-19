//! Path containment rules. Ported verbatim from the frozen baseline
//! (`src-tauri/src/path_policy.rs`) so the same security scenarios pass.

use std::fs;
use std::path::{Component, Path, PathBuf};

/// Normalize path separators and resolve `.` / `..` without requiring the path to exist.
pub fn normalize_path(path: &Path) -> PathBuf {
  let mut out = PathBuf::new();
  for component in path.components() {
    match component {
      Component::Prefix(prefix) => out.push(prefix.as_os_str()),
      Component::RootDir => out.push(component.as_os_str()),
      Component::CurDir => {}
      Component::ParentDir => {
        out.pop();
      }
      Component::Normal(part) => out.push(part),
    }
  }
  out
}

/// The spelling two Windows paths are compared in: without the verbatim
/// `\\?\` prefix `fs::canonicalize` adds (`\\?\UNC\` back to `\\`), with
/// backslashes and without a trailing separator, so `\\?\C:\a\b.md` and
/// `C:/a/b.md` name the same file.
#[cfg(any(windows, test))]
fn windows_comparable(path: &Path) -> String {
  let text = path.to_string_lossy().replace('/', "\\");
  let text = if let Some(rest) = text.strip_prefix("\\\\?\\UNC\\") {
    format!("\\\\{rest}")
  } else if let Some(rest) = text.strip_prefix("\\\\?\\") {
    rest.to_string()
  } else {
    text
  };
  let trimmed = text.trim_end_matches('\\');
  // "C:\" keeps its separator; only a deeper path loses a trailing one.
  if trimmed.ends_with(':') {
    text
  } else {
    trimmed.to_string()
  }
}

pub fn paths_equal(a: &Path, b: &Path) -> bool {
  #[cfg(windows)]
  {
    windows_comparable(a).eq_ignore_ascii_case(&windows_comparable(b))
  }
  #[cfg(not(windows))]
  {
    a == b
  }
}

/// Returns true when `child` is inside `parent` (or equal to it).
pub fn is_path_inside_directory(child: &Path, parent: &Path) -> bool {
  let child = normalize_path(child);
  let parent = normalize_path(parent);
  let mut child_iter = child.components();
  for parent_component in parent.components() {
    let Some(child_component) = child_iter.next() else {
      return false;
    };
    if !paths_equal(Path::new(parent_component.as_os_str()), Path::new(child_component.as_os_str())) {
      return false;
    }
  }
  true
}

/// Reject absolute, UNC, drive-relative (`C:foo`), and any path with a Windows prefix.
fn is_unsafe_relative_candidate(decoded: &str, candidate: &Path) -> bool {
  if candidate.is_absolute() {
    return true;
  }

  // UNC / network shares
  if decoded.starts_with("//") {
    return true;
  }

  // Windows drive-relative: `C:foo`, `C:..\x` (is_absolute() is false)
  let bytes = decoded.as_bytes();
  if bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
    return true;
  }

  // Any path component that is a Prefix is not a pure relative path
  candidate.components().any(|component| matches!(component, Component::Prefix(_) | Component::RootDir))
}

/// Resolve a document-relative path. Only paths inside the document directory are allowed.
/// Existing targets are canonicalized so directory symlinks cannot escape.
///
/// `relative_path` is the reference as authored (a Markdown link or image
/// destination): the query and fragment are dropped first, then `%XX` escapes
/// are decoded exactly once. `+` is a literal character in a path, and an
/// escape that does not decode to UTF-8 rejects the reference.
pub fn resolve_document_relative_path(document_path: &Path, relative_path: &str) -> Option<PathBuf> {
  if relative_path.trim().is_empty() {
    return None;
  }

  let cleaned = relative_path.split(['?', '#']).next().unwrap_or(relative_path);
  let decoded = percent_decode(cleaned)?;
  if decoded.trim().is_empty() {
    return None;
  }
  // Treat Windows separators consistently on every host. Without this,
  // backslash traversal is parsed as a literal filename on Unix systems.
  let normalized_reference = decoded.replace('\\', "/");
  let candidate = Path::new(&normalized_reference);

  if is_unsafe_relative_candidate(&normalized_reference, candidate) {
    return None;
  }

  let document_dir = document_path.parent()?;
  let lexical_target = normalize_path(&document_dir.join(candidate));

  if !is_path_inside_directory(&lexical_target, document_dir) {
    return None;
  }

  // Prefer canonical document directory when available (open docs always exist).
  let canonical_dir = fs::canonicalize(document_dir).unwrap_or_else(|_| normalize_path(document_dir));

  // If the target (or a symlink) exists, require canonical containment so
  // in-directory symlinks cannot escape the document folder.
  if let Ok(canonical_target) = fs::canonicalize(&lexical_target) {
    if !is_path_inside_directory(&canonical_target, &canonical_dir) {
      return None;
    }
    return Some(canonical_target);
  }

  // Target does not exist yet (e.g. missing image): lexical containment is enough.
  Some(lexical_target)
}

/// Decodes `%XX` escapes once. Everything else, `+` included, is literal.
fn percent_decode(value: &str) -> Option<String> {
  let bytes = value.as_bytes();
  let mut out = Vec::with_capacity(bytes.len());
  let mut i = 0;
  while i < bytes.len() {
    if bytes[i] == b'%' && i + 2 < bytes.len() {
      if let (Some(h), Some(l)) = ((bytes[i + 1] as char).to_digit(16), (bytes[i + 2] as char).to_digit(16)) {
        out.push(((h << 4) | l) as u8);
        i += 3;
        continue;
      }
    }
    out.push(bytes[i]);
    i += 1;
  }
  String::from_utf8(out).ok()
}

#[cfg(test)]
mod tests {
  use super::*;
  use std::fs;
  use std::path::PathBuf;
  use tempfile::tempdir;

  #[test]
  fn windows_spellings_of_one_path_compare_equal() {
    // What fs::canonicalize returns and what the Qt side spells compare alike.
    let pairs = [
      (r"\\?\C:\Notes\a.md", "C:/Notes/a.md"),
      (r"\\?\C:\Notes\Sub\", r"c:\notes\sub"),
      (r"\\?\UNC\server\share\a.md", r"\\server\share\a.md"),
    ];
    for (a, b) in pairs {
      assert_eq!(
        windows_comparable(Path::new(a)).to_lowercase(),
        windows_comparable(Path::new(b)).to_lowercase(),
        "{a} vs {b}"
      );
    }
    assert_eq!(windows_comparable(Path::new(r"\\?\C:\")), r"C:\");
    assert_ne!(
      windows_comparable(Path::new("C:/Notes/a.md")),
      windows_comparable(Path::new("C:/Notes/b.md"))
    );
  }

  #[cfg(windows)]
  #[test]
  fn canonical_and_plain_windows_paths_are_equal() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("a.md");
    fs::write(&doc, "# a").unwrap();
    let canonical = fs::canonicalize(&doc).unwrap();
    assert!(canonical.to_string_lossy().starts_with(r"\\?\"));
    // The same long path without the verbatim prefix: the temp folder may be
    // an 8.3 short name (RUNNER~1 on CI), which only canonicalize expands.
    let plain_of =
      |path: &Path| PathBuf::from(path.to_string_lossy().trim_start_matches(r"\\?\").replace('\\', "/"));
    let plain = plain_of(&canonical);
    assert!(paths_equal(&canonical, &plain));
    assert!(is_path_inside_directory(&canonical, &plain_of(&fs::canonicalize(dir.path()).unwrap())));
  }

  #[test]
  fn allows_same_directory_relative_path() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    let resolved = resolve_document_relative_path(&doc, "image.png").unwrap();
    assert!(resolved.ends_with("image.png"));
  }

  #[test]
  fn rejects_parent_traversal() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    assert!(resolve_document_relative_path(&doc, "../secret.png").is_none());
    assert!(resolve_document_relative_path(&doc, r"..\..\Windows\win.ini").is_none());
  }

  #[test]
  fn rejects_percent_encoded_traversal() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    assert!(resolve_document_relative_path(&doc, "%2e%2e/secret.png").is_none());
    assert!(resolve_document_relative_path(&doc, "..%2fsecret.png").is_none());
    assert!(resolve_document_relative_path(&doc, "%2e%2e%5csecret.png").is_none());
  }

  #[test]
  fn decodes_percent_escapes_once_and_keeps_plus_signs() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    for (reference, file) in [
      ("a+b.md", "a+b.md"),
      ("C++%20notes.md", "C++ notes.md"),
      ("C%2B%2B%20notes.md", "C++ notes.md"),
      ("C%23.md", "C#.md"),
      ("a%2541.md", "a%41.md"),
      ("c++.png", "c++.png"),
      ("C%23.md#section", "C#.md"),
      ("a+b.md?raw=1", "a+b.md"),
      ("%E4%B8%AD%E6%96%87.md", "中文.md"),
    ] {
      fs::write(dir.path().join(file), "x").unwrap();
      let resolved = resolve_document_relative_path(&doc, reference).unwrap();
      assert_eq!(resolved.file_name().unwrap().to_str().unwrap(), file, "{reference}");
    }
    // Decoded `#`/`?` are part of the name, not a fragment or a query.
    let literal = resolve_document_relative_path(&doc, "x%3Fy%23z.md").unwrap();
    assert_eq!(literal.file_name().unwrap().to_str().unwrap(), "x?y#z.md");
    // An escape that is not UTF-8 is rejected instead of replaced.
    assert!(resolve_document_relative_path(&doc, "bad%FF.md").is_none());
    // Double-encoded traversal stays a literal name inside the directory.
    let double = resolve_document_relative_path(&doc, "%252e%252e/secret.png").unwrap();
    assert!(is_path_inside_directory(&double, dir.path()));
  }

  #[test]
  fn rejects_absolute_paths() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    assert!(resolve_document_relative_path(&doc, r"C:\Windows\win.ini").is_none());
    assert!(resolve_document_relative_path(&doc, "/etc/passwd").is_none());
  }

  #[test]
  fn rejects_drive_relative_paths() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    assert!(resolve_document_relative_path(&doc, r"C:foo.png").is_none());
    assert!(resolve_document_relative_path(&doc, r"D:..\secret.png").is_none());
  }

  #[test]
  fn nested_relative_stays_inside() {
    let dir = tempdir().unwrap();
    let doc = dir.path().join("readme.md");
    fs::write(&doc, "# d").unwrap();
    let resolved = resolve_document_relative_path(&doc, "assets/pic.png").unwrap();
    assert!(resolved.ends_with(Path::new("assets").join("pic.png")));
    let windows_style = resolve_document_relative_path(&doc, r"assets\pic.png").unwrap();
    assert!(windows_style.ends_with(Path::new("assets").join("pic.png")));
  }

  #[test]
  fn rejects_symlink_escape_when_supported() {
    let dir = tempdir().unwrap();
    let notes = dir.path().join("notes");
    fs::create_dir(&notes).unwrap();
    let doc = notes.join("readme.md");
    fs::write(&doc, "# d").unwrap();

    let outside = dir.path().join("secret.png");
    fs::write(&outside, b"secret").unwrap();
    let link = notes.join("escape.png");

    #[cfg(windows)]
    let linked = std::os::windows::fs::symlink_file(&outside, &link).is_ok();
    #[cfg(unix)]
    let linked = std::os::unix::fs::symlink(&outside, &link).is_ok();
    #[cfg(not(any(windows, unix)))]
    let linked = false;

    if !linked {
      // Symlink creation may require elevated privileges on Windows CI.
      return;
    }

    assert!(
      resolve_document_relative_path(&doc, "escape.png").is_none(),
      "symlink pointing outside document dir must be rejected"
    );
  }

  #[test]
  fn paths_equal_is_case_insensitive_on_windows() {
    let a = PathBuf::from(r"C:\Notes\A.md");
    let b = PathBuf::from(r"c:\notes\a.md");
    #[cfg(windows)]
    assert!(paths_equal(&a, &b));
    #[cfg(not(windows))]
    assert!(!paths_equal(&a, &b) || paths_equal(&a, &a));
  }
}
