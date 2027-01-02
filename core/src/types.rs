//! Wire-compatible result types shared by the native core and the app layer.
//!
//! The native product has no IPC bridge, but the old command contract is kept
//! verbatim so that error codes, conflict tokens and messages stay testable
//! against the frozen baseline (see docs/native/PARITY.md).

use serde::Serialize;

use crate::i18n::text;

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MarkdownDocument {
  pub path: String,
  pub name: String,
  pub content: String,
  pub modified_at: f64,
  pub size: u64,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(untagged)]
pub enum CommandResult<T> {
  Ok {
    ok: bool,
    #[serde(flatten)]
    data: T,
  },
  Err {
    ok: bool,
    code: String,
    message: String,
    #[serde(rename = "conflictToken", skip_serializing_if = "Option::is_none")]
    conflict_token: Option<String>,
  },
}

impl<T> CommandResult<T> {
  pub fn success(data: T) -> Self {
    Self::Ok { ok: true, data }
  }

  pub fn failure(code: impl Into<String>, message: impl Into<String>) -> Self {
    Self::Err { ok: false, code: code.into(), message: message.into(), conflict_token: None }
  }

  pub fn file_changed(token: String) -> Self {
    Self::Err {
      ok: false,
      code: "FILE_CHANGED".to_string(),
      message: text(
        "文件已被其他程序修改，请选择保留草稿、重新加载或确认覆盖。",
        "The file was changed by another program. Keep your draft, reload it, or overwrite it.",
      )
      .to_string(),
      conflict_token: Some(token),
    }
  }

  pub(crate) fn invalid_file_path() -> Self {
    Self::failure("INVALID_ARGUMENT", text("文件路径无效。", "Invalid file path."))
  }

  pub(crate) fn invalid_folder_path() -> Self {
    Self::failure("INVALID_ARGUMENT", text("文件夹路径无效。", "Invalid folder path."))
  }

  pub(crate) fn invalid_path() -> Self {
    Self::failure("INVALID_ARGUMENT", text("路径无效。", "Invalid path."))
  }

  pub(crate) fn file_not_found() -> Self {
    Self::failure("NOT_FOUND", text("文件不存在或已被移动。", "The file doesn't exist or has been moved."))
  }

  pub(crate) fn folder_not_found() -> Self {
    Self::failure(
      "NOT_FOUND",
      text("文件夹不存在或已被移动。", "The folder doesn't exist or has been moved."),
    )
  }

  pub(crate) fn entry_not_found() -> Self {
    Self::failure(
      "NOT_FOUND",
      text("文件或文件夹不存在或已被移动。", "The file or folder doesn't exist or has been moved."),
    )
  }

  pub(crate) fn read_failed() -> Self {
    Self::failure(
      "READ_FAILED",
      text("无法读取文件，请检查权限或文件状态。", "Can't read the file. Check its permissions and status."),
    )
  }

  pub(crate) fn not_utf8() -> Self {
    Self::failure(
      "NOT_UTF8",
      text(
        "无法打开：文件不是 UTF-8 编码（可能是 GBK 或 UTF-16）。Vellora 只能打开 UTF-8 编码的 Markdown 文件，请先在其他编辑器中将它另存为 UTF-8。",
        "Can't open the file: it isn't UTF-8 encoded (it may be GBK or UTF-16). Vellora opens only UTF-8 Markdown files. Save it as UTF-8 in another editor first.",
      ),
    )
  }

  pub(crate) fn not_a_file() -> Self {
    Self::failure("NOT_A_FILE", text("选择的路径不是文件。", "The selected path isn't a file."))
  }

  pub(crate) fn unsupported_markdown_open() -> Self {
    Self::failure(
      "UNSUPPORTED_FILE_TYPE",
      text("只能打开 .md 或 .markdown 文件。", "Only .md or .markdown files can be opened."),
    )
  }

  pub(crate) fn target_exists() -> Self {
    Self::failure(
      "TARGET_EXISTS",
      text("已存在同名的文件或文件夹。", "A file or folder with that name already exists."),
    )
  }

  pub(crate) fn no_document() -> Self {
    Self::failure("NO_DOCUMENT", text("当前没有已打开的文档。", "No document is open."))
  }

  #[cfg(test)]
  pub fn into_result(self) -> Result<T, CommandError> {
    match self {
      Self::Ok { data, .. } => Ok(data),
      Self::Err { ok: _, code, message, conflict_token } => {
        Err(CommandError { code, message, conflict_token })
      }
    }
  }
}

/// An error arm as a `Result` error, for tests that assert on codes.
#[cfg(test)]
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CommandError {
  pub code: String,
  pub message: String,
  pub conflict_token: Option<String>,
}

#[cfg(test)]
impl std::fmt::Display for CommandError {
  fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
    write!(f, "{}: {}", self.code, self.message)
  }
}

#[cfg(test)]
impl std::error::Error for CommandError {}

#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct DocumentPayload {
  pub document: MarkdownDocument,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(untagged)]
pub enum LinkInspectData {
  Markdown { action: String, document: MarkdownDocument },
  External { action: String, url: String },
}

#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct EmptyPayload {}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct EntryPayload {
  /// The new entry as the caller named its folder, links included, so the file
  /// tree finds it under the folder it shows.
  pub path: String,
  pub name: String,
  /// The same file with every link resolved, as an opened document reports it.
  pub real_path: String,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RenamePayload {
  pub path: String,
  pub name: String,
  pub is_dir: bool,
  /// The open document's new path when the rename moved it; `None` otherwise.
  pub session_path: Option<String>,
  /// Documents parked in other tabs that moved with it, each as the core
  /// held it before and holds it now.
  pub parked: Vec<RelocatedPath>,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RelocatedPath {
  pub from: String,
  pub to: String,
}

/// A rename checked before it happens (see `session::inspect_rename_session`).
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RenameTargetPayload {
  /// The entry as it is now, canonical (a link stays the link).
  pub path: String,
  /// The new name.
  pub name: String,
  pub is_dir: bool,
  /// Where the entry would be after the rename: `parent` joined with `name`.
  pub target: String,
  /// The canonical folder holding the entry.
  pub parent: String,
  /// The open document would move with the entry.
  pub contains_session: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MoveTargetPayload {
  pub path: String,
  pub name: String,
  pub is_dir: bool,
  /// Where the entry would be after the move.
  pub target: String,
  /// The entry is already in that folder: moving it changes nothing.
  pub same_folder: bool,
  /// The open document would move with the entry.
  pub contains_session: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DeleteTargetPayload {
  pub path: String,
  pub name: String,
  pub is_dir: bool,
  /// Deleting the entry would delete the open document.
  pub contains_session: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DeletePayload {
  pub path: String,
  pub is_dir: bool,
  pub permanent: bool,
  /// The open document went with the entry and its session is closed.
  pub closed_session: bool,
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn conflict_wire_format_is_camel_case_and_other_errors_are_unchanged() {
    let conflict = CommandResult::<DocumentPayload>::file_changed("token".to_string());
    let value = serde_json::to_value(conflict).unwrap();
    assert_eq!(value["conflictToken"], "token");
    assert_eq!(value["code"], "FILE_CHANGED");
    assert_eq!(value["ok"], false);
    assert!(value.get("conflict_token").is_none());
    let other =
      serde_json::to_value(CommandResult::<DocumentPayload>::failure("NOT_FOUND", "missing")).unwrap();
    assert_eq!(other.as_object().unwrap().len(), 3);
  }

  #[test]
  fn conflict_message_follows_the_language_and_keeps_its_code() {
    use crate::i18n::{with_language, Language};
    let message = |result: CommandResult<DocumentPayload>| result.into_result().unwrap_err();
    let chinese = message(CommandResult::file_changed("t".into()));
    assert_eq!(chinese.message, "文件已被其他程序修改，请选择保留草稿、重新加载或确认覆盖。");
    let english = with_language(Language::English, || message(CommandResult::file_changed("t".into())));
    assert_eq!(english.code, "FILE_CHANGED");
    assert_eq!(english.conflict_token.as_deref(), Some("t"));
    assert_eq!(
      english.message,
      "The file was changed by another program. Keep your draft, reload it, or overwrite it."
    );
  }

  #[test]
  fn success_payload_flattens_document_under_ok() {
    let payload = DocumentPayload {
      document: MarkdownDocument {
        path: "C:/n/a.md".into(),
        name: "a.md".into(),
        content: "# a".into(),
        modified_at: 1.0,
        size: 3,
      },
    };
    let value = serde_json::to_value(CommandResult::success(payload)).unwrap();
    assert_eq!(value["ok"], true);
    assert_eq!(value["document"]["name"], "a.md");
    assert_eq!(value["document"]["modifiedAt"], 1.0);
  }
}
