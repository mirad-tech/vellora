// Thin wrapper over the Rust C ABI (native/bridge). Every call returns JSON that
// the UI renders or reports; the UI never reads files or opens links itself.
#pragma once

#include <functional>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace bridge {

struct ImageReadResult {
  QJsonObject status;
  quint8* data = nullptr;
  qsizetype size = 0;

  ImageReadResult() = default;
  ImageReadResult(const ImageReadResult&) = delete;
  ImageReadResult& operator=(const ImageReadResult&) = delete;
  ImageReadResult(ImageReadResult&& other) noexcept;
  ImageReadResult& operator=(ImageReadResult&& other) noexcept;
  ~ImageReadResult();

  bool ok() const { return status.value(QStringLiteral("ok")).toBool(); }

  QByteArray rawView() const {
    return (data != nullptr && size > 0)
               ? QByteArray::fromRawData(reinterpret_cast<const char*>(data), size)
               : QByteArray();
  }

  QByteArray ownedBytes() const {
    return (data != nullptr && size > 0)
               ? QByteArray(reinterpret_cast<const char*>(data), size)
               : QByteArray();
  }
};

QJsonObject openDocument(const QString& path);
QJsonObject planFor(const QString& markdown);
// Export as HTML: {ok, title, parts}; see vellora_export_html_n in bridge/src/lib.rs.
QJsonObject exportHtml(const QString& markdown);
// Export as PDF: {ok, frontMatter, plan}; see vellora_export_plan_n.
QJsonObject exportPlan(const QString& markdown);
QJsonObject saveDocument(const QString& path, const QString& content, const QString& conflictToken);
ImageReadResult readImage(const QString& documentPath, const QString& source);
QJsonObject statImage(const QString& documentPath, const QString& source);
QJsonObject resolveImage(const QString& documentPath, const QString& source);
// Image embed / extract workflow (AST-guided, offline-only, bounded memory).
QJsonObject scanImageTransfer(const QString& documentPath, const QString& markdown, bool embed);
QJsonObject embedImages(const QString& documentPath, const QString& markdown, const QJsonArray& ids);
QJsonObject extractImages(const QString& documentPath, const QString& targetDir,
                          const QString& markdown, const QJsonArray& ids);
QJsonObject inspectLink(const QString& documentPath, const QString& href);
QJsonObject openLink(const QString& documentPath, const QString& href);
QJsonObject spliceSegments(const QString& content, const QJsonArray& edits);
QJsonObject sessionMatches(const QString& path);
// Tabs: the current document stays open in a tab that is left (park), comes
// back with its save baseline (activate), or is forgotten when its tab closes.
// `dirty`: the tab keeps unsaved changes, so link updates never rewrite its file.
QJsonObject parkDocument(const QString& path, bool dirty = false);
QJsonObject activateDocument(const QString& path);
QJsonObject closeParked(const QString& path);
// Wiki links ([[note]]). Pure: the links and headings of a text, as
// {ok, links: [{id, line, column, note, heading, alias, display, context,
// contextStart, contextLength}], headings}.
QJsonObject wikiScan(const QString& markdown);
// The Markdown files under a folder: {ok, root, files: [{path, modifiedAt, size}], truncated}.
QJsonObject wikiList(const QString& root);
// One file read for the folder index: {ok, path, modifiedAt, size, links},
// the links as wikiScan lists them. No headings (a note without [[ is not
// even parsed); wikiHeadings reads them for one note.
QJsonObject wikiRead(const QString& path);
// One file's heading texts: {ok, path, headings}.
QJsonObject wikiHeadings(const QString& path);
// Points links at other notes. `edits` is [{id, note, target}]: the link with
// that id, while it still names `note` (compared without case, `\` as `/`),
// gets `target` as its note; its #heading and |alias stay. A duplicate id or an
// empty note fails with INVALID_ARGUMENT. wikiRewrite returns {ok, content,
// changed, skipped, rejected}: `skipped` edits no longer matched, `rejected`
// targets could not be written as a link. wikiRewriteFile writes the file
// (only while it still holds what was read, through its canonical path) and
// returns {ok, changed, skipped: 0, path}, or {ok: false, code, message}
// having written nothing: FILE_CHANGED (with `skipped`) when an edit no longer
// matches, INVALID_NAME (with `rejected`), DOCUMENT_OPEN for the open
// document (rewrite its draft instead), FILE_TOO_LARGE, READ_ONLY, ...
QJsonObject wikiRewrite(const QString& markdown, const QJsonArray& edits);
QJsonObject wikiRewriteFile(const QString& path, const QJsonArray& edits);
// Renames a Markdown file or folder in place and moves the session with it.
QJsonObject renameEntry(const QString& path, const QString& newName);
// Checks a rename before it happens and changes nothing: {ok, path, name, isDir,
// target, parent, containsSession}, with the entry, its folder and the new path
// in the canonical form inspectMove reports; or INVALID_NAME, TARGET_EXISTS,
// NOT_FOUND.
QJsonObject inspectRename(const QString& path, const QString& newName);
// Creates an empty Markdown file; an empty name picks a free "未命名.md".
QJsonObject createMarkdown(const QString& directory, const QString& name);
// Removes an abandoned new file, only while it is still empty.
QJsonObject removeEmptyMarkdown(const QString& path);
// Describes moving `path` into `directory` before it happens: {ok, path, name,
// isDir, target, sameFolder, containsSession, relativeReferences, examples}.
// `draft` is the open document's unsaved text, or null. Changes nothing.
QJsonObject inspectMove(const QString& path, const QString& directory, const QString* draft);
// Moves a Markdown file or folder into `directory` on the same drive and moves
// the session with it: {ok, path, name, isDir, sessionPath}.
QJsonObject moveEntry(const QString& path, const QString& directory);
// Describes a file or folder before it is deleted: {ok, path, name, isDir,
// containsSession}. Changes nothing.
QJsonObject inspectDelete(const QString& path);
// Deletes a Markdown file or folder and closes the session when the open
// document goes with it. `permanent` false moves it to the recycle bin and fails
// with RECYCLE_UNAVAILABLE, touching nothing, where that is not possible.
QJsonObject deleteEntry(const QString& path, bool permanent);
// Tests only: replaces the shell for deleteEntry(). Returns 0 when deleted, 1
// when the entry cannot be recycled, otherwise an HRESULT. Empty restores it.
using DiskDeleter = std::function<int(const QString& path, bool permanent)>;
void setDiskDeleterForTesting(DiskDeleter deleter);
// Language of the core's messages, for the whole process: "zh" (default) or "en".
bool setLanguage(const QString& tag);

}  // namespace bridge
