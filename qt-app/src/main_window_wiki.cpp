#include "main_window.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <algorithm>
#include <memory>
#include <utility>

#include "bridge.h"
#include "chrome.h"
#include "document_stats.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "source_view.h"
#include "ui_text.h"
#include "wiki_index.h"
#include "wiki_ui.h"

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <string>
#endif

namespace {
// Replaces only the part of `editor` that differs from `text`, as one undo
// step, so the caret and the rest of the undo history stay where they were.
void replaceChangedText(QPlainTextEdit* editor, const QString& text) {
  const QString old = editor->toPlainText();
  if (old == text) return;
  int head = 0;
  const int shortest = qMin(old.size(), text.size());
  while (head < shortest && old.at(head) == text.at(head)) ++head;
  int tail = 0;
  while (tail < shortest - head && old.at(old.size() - 1 - tail) == text.at(text.size() - 1 - tail)) ++tail;
  QTextCursor cursor(editor->document());
  cursor.beginEditBlock();
  cursor.setPosition(head);
  cursor.setPosition(old.size() - tail, QTextCursor::KeepAnchor);
  cursor.insertText(text.mid(head, text.size() - tail - head));
  cursor.endEditBlock();
}

// A UTF-8 byte order mark stays in block 0 of SourceView while the core's
// column offsets skip it.
int sourceColumnOffset(const QTextBlock& block) {
  return block.blockNumber() == 0 && block.text().startsWith(QChar(0xFEFF)) ? 1 : 0;
}

// Rewrites only the wiki links that changed between `old` (the editor's text)
// and `rewritten` (the core's rewrite of it), right to left inside one undo
// step, so the caret, the selection and the text between links stay. Returns
// false (changing nothing) when the two texts do not line up link by link.
bool replaceWikiLinks(QPlainTextEdit* editor, const QString& old, const QString& rewritten,
                      const QVector<WikiLinkRef>& links) {
  QTextDocument* document = editor->document();
  struct Span {
    int start;
    int end;
    QString text;
  };
  QVector<QPair<int, int>> spans;
  for (const WikiLinkRef& link : links) {
    const QTextBlock block = document->findBlockByNumber(link.line);
    if (!block.isValid()) return false;
    const int start = block.position() + link.column + sourceColumnOffset(block);
    if (old.mid(start, 2) != QStringLiteral("[[")) return false;
    const int close = old.indexOf(QStringLiteral("]]"), start + 2);
    if (close < 0 || close > block.position() + block.length()) return false;
    spans.append({start, close + 2});
  }
  std::sort(spans.begin(), spans.end());
  QVector<Span> changes;
  QString rebuilt;
  int oldAt = 0;
  int newAt = 0;
  for (const auto& span : spans) {
    if (span.first < oldAt) return false;
    const int between = span.first - oldAt;
    if (rewritten.mid(newAt, between) != old.mid(oldAt, between)) return false;
    newAt += between;
    if (rewritten.mid(newAt, 2) != QStringLiteral("[[")) return false;
    const int close = rewritten.indexOf(QStringLiteral("]]"), newAt + 2);
    if (close < 0) return false;
    const QString before = old.mid(span.first, span.second - span.first);
    const QString after = rewritten.mid(newAt, close + 2 - newAt);
    if (before != after) changes.append({span.first, span.second, after});
    rebuilt += old.mid(oldAt, between) + after;
    oldAt = span.second;
    newAt = close + 2;
  }
  if (rewritten.mid(newAt) != old.mid(oldAt) || rebuilt + old.mid(oldAt) != rewritten) return false;
  if (changes.isEmpty()) return true;
  QTextCursor cursor(document);
  cursor.beginEditBlock();
  for (auto it = changes.crbegin(); it != changes.crend(); ++it) {
    cursor.setPosition(it->start);
    cursor.setPosition(it->end, QTextCursor::KeepAnchor);
    cursor.insertText(it->text);
  }
  cursor.endEditBlock();
  return true;
}
}  // namespace

// ---------------------------------------------------------------- Wiki links

namespace {
QString relativeUnder(const QString& path, const QString& root) {
  if (!root.isEmpty() && !WikiIndex::samePath(path, root) && WikiIndex::isWithin(path, root))
    return path.mid(root.endsWith(QLatin1Char('/')) ? root.size() : root.size() + 1);
  return {};
}

template <typename Retarget>
QJsonArray buildLinkEdits(const QVector<WikiLinkRef>& links, Retarget&& retarget) {
  QJsonArray edits;
  for (const WikiLinkRef& link : links) {
    if (link.note.isEmpty()) continue;
    const QString next = retarget(link.note);
    if (!next.isEmpty()) edits.append(QJsonObject{{"id", link.id}, {"note", link.note}, {"target", next}});
  }
  return edits;
}

// What a link naming `note`, written in `fromPath`, should say once `moves`
// have happened, or empty when it can stay as written. `before` and `after`
// are the folder as it is and as it will be. A link changes when what it
// names moves, and also when the same words would name another note
// afterwards (a note of the same name moved next to the linking one, or the
// linking note moved next to one): it keeps naming the note it named, with
// the shortest text that does. `blocked` says that text cannot be written
// inside [[ ]] (it holds # [ ] or |), so the link cannot be updated.
QString retargetLink(const WikiIndex& before, const WikiIndex& after, const QVector<QPair<QString, QString>>& moves,
                     const QString& note, const QString& fromPath, bool* blocked, bool* unreachable = nullptr) {
  if (blocked) *blocked = false;
  if (unreachable) *unreachable = false;
  const QString target = before.resolve(note, fromPath);
  if (target.isEmpty()) return {};
  const QString expected = WikiIndex::movedPath(target, moves);
  const QString from = WikiIndex::movedPath(fromPath, moves);
  if (WikiIndex::samePath(after.resolve(note, from), expected)) return {};
  QString written = note.trimmed();
  written.replace(QLatin1Char('\\'), QLatin1Char('/'));
  const int slash = written.lastIndexOf(QLatin1Char('/'));
  const QString name = WikiIndex::noteName(expected);
  // Keep the folders the link was written with while they still lead there.
  const QString kept = slash >= 0 ? written.left(slash + 1) + name : name;
  const QString chosen =
      WikiIndex::samePath(after.resolve(kept, from), expected) ? kept : after.targetFor(expected, from);
  if (chosen.contains(QLatin1Char('#')) || chosen.contains(QLatin1Char('|')) || chosen.contains(QLatin1Char('[')) ||
      chosen.contains(QLatin1Char(']'))) {
    if (blocked) *blocked = true;
    return {};
  }
  // No spelling names it any more: a note at the folder's top with the same
  // name as one in the linking note's folder (links match path endings, so
  // the nearer one always wins). The link is left as written and counted.
  if (chosen.isEmpty() || !WikiIndex::samePath(after.resolve(chosen, from), expected)) {
    if (unreachable) *unreachable = true;
    return {};
  }
  if (chosen == written) return {};
  return chosen;
}

QString canonicalExisting(const QString& normal) {
  if (normal.isEmpty()) return {};
#ifdef Q_OS_WIN
  // QFileInfo::canonicalFilePath() does not always follow NTFS junctions on
  // Windows; GetFinalPathNameByHandleW matches Rust's std::fs::canonicalize().
  const std::wstring native = QDir::toNativeSeparators(normal).toStdWString();
  const HANDLE handle = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle != INVALID_HANDLE_VALUE) {
    QString resolved;
    const DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed > 0) {
      std::wstring buffer(needed, L'\0');
      const DWORD written =
          GetFinalPathNameByHandleW(handle, buffer.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
      if (written > 0 && written < needed) {
        buffer.resize(written);
        resolved = WikiIndex::normalizedPath(QString::fromStdWString(buffer));
      }
    }
    CloseHandle(handle);
    if (!resolved.isEmpty()) return resolved;
  }
#endif
  return WikiIndex::normalizedPath(QFileInfo(normal).canonicalFilePath());
}

// Resolves symbolic links / junctions on `path`. When `path` no longer exists
// (after a move or delete), resolves the nearest existing ancestor and puts
// the remaining relative segments back.
QString resolvedPath(const QString& path) {
  const QString normal = WikiIndex::normalizedPath(path);
  if (normal.isEmpty()) return {};
  const QString direct = canonicalExisting(normal);
  if (!direct.isEmpty()) return direct;
  QString cursor = normal;
  QStringList tail;
  while (!cursor.isEmpty()) {
    const QFileInfo info(cursor);
    const QString parent = WikiIndex::normalizedPath(info.path());
    if (parent.isEmpty() || parent == cursor) return {};
    const QString name = info.fileName();
    if (!name.isEmpty()) tail.prepend(name);
    cursor = parent;
    const QString canonical = canonicalExisting(cursor);
    if (!canonical.isEmpty()) {
      if (tail.isEmpty()) return canonical;
      const QString joined = tail.join(QLatin1Char('/'));
      return canonical.endsWith(QLatin1Char('/')) ? canonical + joined : canonical + QLatin1Char('/') + joined;
    }
  }
  return {};
}
}  // namespace

WikiIndex* MainWindow::wikiIndexFor(const QString& path) const {
  const auto matchRoot = [this](const QString& candidate) -> WikiIndex* {
    if (candidate.isEmpty()) return nullptr;
    WikiIndex* best = nullptr;
    for (WikiIndex* index : wikiIndexes_) {
      if (index->root().isEmpty() || !(index->isInside(candidate) || WikiIndex::samePath(index->root(), candidate)))
        continue;
      if (!best || index->root().size() > best->root().size()) best = index;
    }
    return best;
  };
  if (WikiIndex* best = matchRoot(path)) return best;
  // WikiIndex keeps the folder's canonical path while the file panel reports
  // paths as opened (through a symbolic link, junction or /var -> /private/var).
  if (WikiIndex* best = matchRoot(resolvedPath(path))) return best;
  // Fall back to the un-resolved root keys in case the link itself is gone.
  const QString targetKey = WikiIndex::pathKey(path);
  if (!targetKey.isEmpty()) {
    WikiIndex* best = nullptr;
    qsizetype bestLength = -1;
    for (auto it = wikiIndexes_.cbegin(); it != wikiIndexes_.cend(); ++it) {
      WikiIndex* index = it.value();
      const QString& key = it.key();
      if (!index || index->root().isEmpty() || key.isEmpty()) continue;
      const bool inside =
          targetKey == key || targetKey.startsWith(key.endsWith(QLatin1Char('/')) ? key : key + QLatin1Char('/'));
      if (inside && key.size() > bestLength) {
        best = index;
        bestLength = key.size();
      }
    }
    if (best) return best;
  }
  return wikiIndex_;
}

WikiIndex* MainWindow::makeWikiIndex() {
  auto* index = new WikiIndex(this);
  connect(index, &WikiIndex::changed, this, [this, index] {
    if (index == wikiIndex_) wikiChangedTimer_.start();
  });
  return index;
}

void MainWindow::syncWikiIndexes() {
  QStringList roots = fileTree_->roots();
  const QString active = fileTree_->activeRoot();
  if (!active.isEmpty() && !roots.contains(active)) roots << active;
  const auto keyOf = [](const QString& root) { return WikiIndex::pathKey(WikiIndex::normalizedPath(root)); };
  QHash<QString, WikiIndex*> kept;
  WikiIndex* first = nullptr;
  for (const QString& root : std::as_const(roots)) {
    const QString key = keyOf(root);
    WikiIndex* index = kept.value(key);
    if (!index) {
      index = wikiIndexes_.value(key);
      if (!index) {
        index = makeWikiIndex();
        index->setRoot(root);
      }
      kept.insert(key, index);
    }
    if (!first) first = index;
  }
  // The active folder's index; with no folder at all one empty index, as
  // before any folder was opened (the current one when it is already empty).
  WikiIndex* next = active.isEmpty() ? nullptr : kept.value(keyOf(active));
  if (!next) next = first;
  if (!next) next = wikiIndex_ && wikiIndex_->root().isEmpty() ? wikiIndex_ : makeWikiIndex();
  // Every other index goes: a removed or replaced folder (the temporary one
  // too) is no longer scanned.
  QSet<WikiIndex*> gone(wikiIndexes_.cbegin(), wikiIndexes_.cend());
  if (wikiIndex_) gone.insert(wikiIndex_);
  for (WikiIndex* index : std::as_const(kept)) gone.remove(index);
  gone.remove(next);
  wikiIndexes_ = kept;
  const bool switched = next != wikiIndex_;
  wikiIndex_ = next;
  for (WikiIndex* index : std::as_const(gone)) index->deleteLater();
  if (!switched) return;
  wikiCompleter_->setIndex(wikiIndex_);
  wikiChangedTimer_.start();
}

void MainWindow::refreshWikiIndexes() {
  for (WikiIndex* index : std::as_const(wikiIndexes_)) index->refresh();
  if (!wikiIndexes_.values().contains(wikiIndex_)) wikiIndex_->refresh();
}

QString MainWindow::folderRelative(const QString& path, const WikiIndex* index) {
  const QString normal = WikiIndex::normalizedPath(path);
  const QString rel = relativeUnder(normal, index ? index->root() : QString());
  return rel.isEmpty() ? QFileInfo(normal).fileName() : rel;
}

MainWindow::WikiRename MainWindow::planWikiRename(const QVector<QPair<QString, QString>>& moves, WikiIndex* index) {
  WikiRename plan;
  plan.moves = moves;
  plan.document = documentPath_;
  // The folder the entries are in: its notes are the ones that link to them.
  plan.index = index;
  if (!index || index->root().isEmpty()) return plan;
  // Into another sidebar folder: links only ever name notes in their own
  // folder, so there is nothing to update there.
  for (const auto& move : moves)
    if (index->isInside(move.first) && !index->isInside(move.second)) return plan;
  // A note or a folder in the opened folder, while the index cannot vouch for
  // every link to it: the rename goes ahead only once the user has been told.
  bool linkable = false;
  for (const auto& move : moves) {
    const QString& source = move.first;
    if (index->isInside(source) && (QFileInfo(source).isDir() || WikiIndex::isMarkdownPath(source)))
      linkable = true;
  }
  if (!index->ready()) {
    plan.incomplete = linkable ? WikiRename::Incomplete::Building : WikiRename::Incomplete::None;
    return plan;
  }
  plan.incomplete =
      linkable && index->truncated() ? WikiRename::Incomplete::Truncated : WikiRename::Incomplete::None;
  const QStringList paths = index->paths();
  bool moving = false;
  for (const QString& path : paths) {
    if (WikiIndex::pathKey(WikiIndex::movedPath(path, moves)) != WikiIndex::pathKey(path)) {
      moving = true;
      break;
    }
  }
  if (!moving) return plan;
  // The folder as it is, and as it will be: a link is updated when what it
  // names would change, and it gets the shortest text that still names it.
  auto before = std::make_shared<WikiIndex>();
  before->copyFrom(*index);
  auto after = std::make_shared<WikiIndex>();
  after->copyFrom(*index);
  after->applyMoves(moves);
  plan.retarget = [before, after, moves](const QString& note, const QString& fromPath) -> QString {
    return retargetLink(*before, *after, moves, note, fromPath, nullptr);
  };
  auto retargetFor = [&](const QString& fromPath) {
    return [&, fromPath](const QString& noteName) {
      bool blocked = false;
      bool unreachable = false;
      const QString next = retargetLink(*before, *after, moves, noteName, fromPath, &blocked, &unreachable);
      if (blocked) ++plan.blocked;
      if (unreachable) ++plan.unreachable;
      return next;
    };
  };
  const QString documentKey = documentPath_.isEmpty() ? QString() : WikiIndex::pathKey(documentPath_);
  for (const QString& path : paths) {
    // The open document's links are counted from what the editor holds.
    if (WikiIndex::pathKey(path) == documentKey) continue;
    const WikiNote* note = index->note(path);
    if (!note) continue;
    const QJsonArray edits = buildLinkEdits(note->links, retargetFor(path));
    if (edits.isEmpty()) continue;
    const QString file = WikiIndex::movedPath(path, moves);
    plan.edits.insert(file, edits);
    plan.files << file;
    plan.count += int(edits.size());
  }
  if (!documentKey.isEmpty() && index->isInside(documentPath_) && !compositionActive()) {
    collectDraft(false);
    const int count =
        int(buildLinkEdits(WikiIndex::linksFrom(bridge::wikiScan(currentMarkdown())), retargetFor(documentPath_)).size());
    if (count > 0) {
      plan.files << WikiIndex::movedPath(documentPath_, moves);
      plan.count += count;
    }
  }
  std::sort(plan.files.begin(), plan.files.end(),
            [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
  return plan;
}

bool MainWindow::confirmWikiRename(const WikiRename& plan, const QString& name, bool move) {
  QStringList files;
  for (const QString& file : plan.files) files << QStringLiteral("· ") + folderRelative(file, plan.index);
  const QString message = ui::tr("其他笔记里有指向“%1”的链接。").arg(name) + QLatin1Char('\n') +
                          ui::tr("将更新 %1中的 %2：")
                              .arg(ui::tr("%n 个文件", int(plan.files.size())), ui::tr("%n 处引用", plan.count)) +
                          QStringLiteral("\n\n") + files.join(QLatin1Char('\n'));
  return ask(move ? ui::tr("移动笔记") : ui::tr("重命名笔记"), message, ui::tr("更新链接"), ui::tr("取消")) == 2;
}

bool MainWindow::confirmWikiPlan(const WikiRename& plan, const QString& name, const QString& newName, bool move,
                                 bool* update) {
  *update = false;
  // A name links cannot spell, links no spelling can keep on their note, or
  // links the index has not read yet: say so before anything else is asked.
  if (plan.blocked > 0 || plan.unreachable > 0 || plan.incomplete != WikiRename::Incomplete::None) {
    QString message;
    if (plan.incomplete != WikiRename::Incomplete::None)
      message += (plan.incomplete == WikiRename::Incomplete::Truncated
                      ? ui::tr("这个文件夹的笔记太多，链接索引只收录了一部分。")
                      : ui::tr("链接索引还在建立中。")) +
                 QLatin1Char('\n') + ui::tr("未收录的笔记里指向“%1”的链接不会自动更新。").arg(name) +
                 QStringLiteral("\n\n");
    if (plan.blocked > 0)
      message += ui::tr("“%1”含有 #、[、] 或 |，链接里写不出这个名称。").arg(newName) + QLatin1Char('\n') +
                 ui::tr("指向它的 %n 处引用无法自动更新，之后会找不到这篇笔记。", plan.blocked) +
                 QStringLiteral("\n\n");
    if (plan.unreachable > 0)
      message += ui::tr("文件夹顶层和子文件夹里有同名笔记，链接写不出只指向“%1”的名称。").arg(name) + QLatin1Char('\n') +
                 ui::tr("%n 处引用无法自动更新，之后会指向另一篇同名笔记。", plan.unreachable) +
                 QStringLiteral("\n\n");
    message += ui::tr("仍要继续吗？");
    if (ask(move ? ui::tr("移动笔记") : ui::tr("重命名笔记"), message,
            move ? ui::tr("仍然移动") : ui::tr("仍然重命名"), ui::tr("取消")) != 2)
      return false;
  }
  if (!plan.files.isEmpty()) {
    if (!confirmWikiRename(plan, name, move)) return false;
    *update = true;
  }
  return true;
}

int MainWindow::retargetOpenDocument(const WikiRename& plan) {
  if (documentPath_.isEmpty() || !plan.retarget || plan.document.isEmpty() || compositionActive()) return 0;
  // A document outside the opened folder is not one of its notes: the
  // confirmation never listed it, so it is neither changed nor saved.
  if (!plan.index || !plan.index->isInside(plan.document)) return 0;
  collectDraft(false);
  const bool wasDirty = dirty_;
  const QString from = plan.document;
  int changed = 0;
  if (documentMode_) {
    changed = documentView_->retargetWikiLinks([&](const QString& label) {
      const QString note = WikiIndex::splitLabel(label).first;
      return note.isEmpty() ? QString() : plan.retarget(note, from);
    });
  } else {
    const QString text = sourceView_->toPlainText();
    const QVector<WikiLinkRef> links = WikiIndex::linksFrom(bridge::wikiScan(text));
    const QJsonArray edits = buildLinkEdits(links, [&](const QString& note) { return plan.retarget(note, from); });
    if (!edits.isEmpty()) {
      const QJsonObject rewritten = bridge::wikiRewrite(text, edits);
      changed = rewritten.value("changed").toInt();
      if (changed > 0) {
        const QString content = rewritten.value("content").toString();
        // Link by link, so the caret and undo history stay; the whole changed
        // stretch only if the texts cannot be lined up.
        if (!replaceWikiLinks(sourceView_, text, content, links)) replaceChangedText(sourceView_, content);
      }
    }
  }
  if (changed == 0) return 0;
  collectDraft(false);
  // A document without other changes is saved, so the folder matches;
  // unsaved edits (or a failed/cancelled save) stay unsaved with updated links.
  if (!wasDirty) {
    if (!save() && dirty_) {
      savedFeedback_ = false;
      refreshIdentity();
      refreshBacklinkCount();
    }
  } else {
    noteDocumentEdited();
  }
  return changed;
}

void MainWindow::applyWikiRename(const WikiRename& plan) {
  QStringList failures;
  const QString documentKey = documentPath_.isEmpty() ? QString() : WikiIndex::pathKey(documentPath_);
  for (const QString& file : plan.files) {
    if (WikiIndex::pathKey(file) == documentKey) continue;
    // Open in another tab with unsaved changes: left alone, so the tab's
    // draft never meets a file rewritten under it.
    const int tab = tabIndexOf(file);
    if (tab >= 0 && tab != activeTab_ && tabDirty(tab)) {
      failures << ui::tr("%1：%2").arg(folderRelative(file, plan.index), ui::tr("在另一个标签中有未保存更改"));
      continue;
    }
    const QJsonObject result = bridge::wikiRewriteFile(file, plan.edits.value(file));
    const QString code = result.value("code").toString();
    // The open document under another name: the core never overwrites it, and
    // its links are updated in the editor below.
    if (code == QStringLiteral("DOCUMENT_OPEN")) continue;
    const int skipped = result.value("skipped").toInt();
    if (result.value("ok").toBool() && skipped == 0) {
      if (plan.index) plan.index->updateFile(file);
      // A saved tab in the background showing this file reads it again when
      // shown, so it never shows the old links or calls the change external.
      markTabsForReload(file);
      continue;
    }
    // Changed on disk since the plan (or a link no longer where it was): the
    // core wrote nothing, and the user hears which file kept its old links.
    QString why = result.value("message").toString();
    if (code == QStringLiteral("FILE_CHANGED") || result.value("ok").toBool())
      why = ui::tr("文件在此期间被修改，%n 处引用没有更新", qMax(1, skipped));
    failures << ui::tr("%1：%2").arg(folderRelative(file, plan.index), why);
    if (plan.index) plan.index->updateFile(file);
  }
  retargetOpenDocument(plan);
  if (!failures.isEmpty()) {
    ask(ui::tr("部分链接没有更新"),
        ui::tr("这些文件里的链接没有更新，仍是原来的名称：") + QStringLiteral("\n\n") + failures.join(QLatin1Char('\n')),
        ui::tr("知道了"), QString());
  }
}

QVector<QPair<QString, QString>> MainWindow::renameMoves(const QJsonObject& inspected) {
  // The core's canonical paths: the same form as the index's own root.
  return {{WikiIndex::normalizedPath(inspected.value("path").toString()),
           WikiIndex::normalizedPath(inspected.value("target").toString())}};
}

QJsonObject MainWindow::renameWithLinks(const QString& path, const QString& newName) {
  if (isBusy()) return renameEntry(path, newName);
  // A name that cannot be used, or one already taken, fails here: nothing is
  // asked about links that would never be updated.
  const QJsonObject inspected = bridge::inspectRename(path, newName);
  if (!inspected.value("ok").toBool()) return inspected;
  return renameWithPlan(path, newName, planWikiRename(renameMoves(inspected), wikiIndexFor(path)));
}

QJsonObject MainWindow::renameWithPlan(const QString& path, const QString& newName, const WikiRename& plan) {
  const QString oldName = QFileInfo(FileTreePanel::normalizedPath(path)).fileName();
  bool update = false;
  if (oldName != newName && !confirmWikiPlan(plan, oldName, newName, false, &update))
    return QJsonObject{{"ok", false}, {"code", "CANCELLED"}, {"message", QString()}};
  const QJsonObject result = renameEntry(path, newName);
  if (!result.value("ok").toBool()) return result;
  // Guarded: a save or prompt below may let the folder be removed meanwhile.
  const QPointer<WikiIndex> index = plan.index ? plan.index.data() : wikiIndexFor(path);
  if (index) index->applyMoves(plan.moves);
  if (update) applyWikiRename(plan);
  if (index) index->refresh();
  refreshBacklinks();
  return result;
}

void MainWindow::openWikiLink(const QString& label) {
  // Only a switch the user confirms may leave a place to go once it opens.
  wikiReveal_ = WikiReveal();
  const auto parts = WikiIndex::splitLabel(label);
  const QString note = parts.first;
  const QString heading = parts.second;
  if (note.isEmpty()) {
    if (!heading.isEmpty()) revealHeadingNamed(heading);
    return;
  }
  if (wikiIndex_->root().isEmpty() || !wikiIndex_->ready()) {
    showError(ui::tr("正在建立链接索引，请稍后再试。"));
    return;
  }
  const QString target = wikiIndex_->resolve(note, documentPath_);
  if (!target.isEmpty() && WikiIndex::samePath(target, documentPath_)) {
    if (!heading.isEmpty()) revealHeadingNamed(heading);
    return;
  }
  if (target.isEmpty()) {
    // A note that does not exist yet: offer to create it beside this one, or
    // in the folder the link names, which must exist inside the open folder.
    QString name = note;
    name.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString root = WikiIndex::normalizedPath(wikiIndex_->root());
    QString folder = QFileInfo(FileTreePanel::normalizedPath(documentPath_)).absolutePath();
    const int slash = name.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) {
      const QString named = name.left(slash);
      // Never outside the open folder: no "..", no absolute path or drive.
      bool outside = named.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(named) ||
                     named.contains(QLatin1Char(':'));
      QStringList segments;
      for (const QString& segment : named.split(QLatin1Char('/'))) {
        if (segment.trimmed() == QStringLiteral("..")) outside = true;
        else if (!segment.isEmpty() && segment != QStringLiteral(".")) segments << segment;
      }
      if (outside) {
        showError(ui::tr("链接里的文件夹“%1”不在打开的文件夹内，无法在那里新建笔记。").arg(named));
        return;
      }
      folder = segments.isEmpty() ? root : QDir(root).filePath(segments.join(QLatin1Char('/')));
      if (!QFileInfo(folder).isDir()) {
        // Never quietly somewhere else: the user makes the folder first.
        showError(ui::tr("文件夹“%1”不存在。请先在文件列表里新建这个文件夹，再按住 Ctrl 点击链接新建笔记。")
                      .arg(segments.join(QLatin1Char('/'))));
        return;
      }
      name = name.mid(slash + 1);
    }
    for (const QLatin1String extension : {QLatin1String(".markdown"), QLatin1String(".md")})
      if (name.endsWith(extension, Qt::CaseInsensitive)) name.chop(extension.size());
    name = name.trimmed();
    if (name.isEmpty()) return;
    // Where the note would really land, symbolic links and junctions followed:
    // the open folder itself or a folder inside it.
    const QString canonicalRoot = WikiIndex::normalizedPath(QFileInfo(root).canonicalFilePath());
    const QString canonical = WikiIndex::normalizedPath(QFileInfo(folder).canonicalFilePath());
    if (canonicalRoot.isEmpty() || canonical.isEmpty() || !WikiIndex::isWithin(canonical, canonicalRoot)) {
      showError(ui::tr("“%1”不在打开的文件夹内，无法在那里新建笔记。").arg(QFileInfo(folder).fileName()));
      return;
    }
    QString where = relativeUnder(canonical, canonicalRoot);
    if (where.isEmpty()) {
      where = QFileInfo(canonicalRoot).fileName();
      if (where.isEmpty()) where = canonicalRoot;
    }
    if (isAsyncBusy() || isOperationBusy() || exportJob_ || !pendingRenames_.isEmpty() || externalPromptOpen_) return;
    if (ask(ui::tr("新建笔记"), ui::tr("“%1”还不存在。要在“%2”里新建这篇笔记吗？").arg(name, where),
            ui::tr("新建"), ui::tr("取消")) != 2)
      return;
    createAndOpenMarkdown(canonical, name + QStringLiteral(".md"), false, openSourceByDefault());
    return;
  }
  // Open in another tab: shown there.
  if (const int tab = tabIndexOf(target); tab >= 0 && tab != activeTab_) {
    activateTab(tab);
    if (activeTab_ == tab) {
      wikiReveal_ = WikiReveal{documentPath_, heading, -1, -1, 0, QString()};
      revealPendingWikiTarget();
    }
    return;
  }
  afterConfirmedSwitch([this, target, heading](quint64) {
    wikiReveal_ = WikiReveal{target, heading, -1, -1, 0, QString()};
    noteHistory(target);
    startOpenFile(target, openSourceByDefault());
  });
}

void MainWindow::openBacklink(const WikiBacklink& backlink, bool newTab) {
  if (isAsyncBusy() || modalOpen_) return;
  const QString label = backlink.link.heading.isEmpty()
      ? backlink.link.note : backlink.link.note + QLatin1Char('#') + backlink.link.heading;
  const WikiReveal reveal{backlink.path, QString(), backlink.link.id, backlink.link.line, backlink.link.column, label};
  // Only a switch the user confirms may leave a place to go once it opens.
  wikiReveal_ = WikiReveal();
  if (!documentPath_.isEmpty() && WikiIndex::samePath(backlink.path, documentPath_)) {
    wikiReveal_ = reveal;
    revealPendingWikiTarget();
    return;
  }
  // Opened from the source view, the note opens there too, its link selected.
  const QString path = backlink.path;
  const bool sourceMode = !documentMode_;
  if (const int tab = tabIndexOf(path); tab >= 0 && tab != activeTab_) {
    activateTab(tab);
    if (activeTab_ == tab) {
      wikiReveal_ = reveal;
      wikiReveal_.path = documentPath_;
      revealPendingWikiTarget();
    }
    return;
  }
  afterConfirmedSwitch([this, reveal, path, sourceMode](quint64) {
    wikiReveal_ = reveal;
    noteHistory(path);
    startOpenFile(path, sourceMode || openSourceByDefault());
  }, newTab);
}

void MainWindow::revealPendingWikiTarget(int attempt) {
  if (wikiReveal_.path.isEmpty()) return;
  if (isAsyncBusy() || compositionActive()) {
    if (attempt < 200) QTimer::singleShot(25, this, [this, attempt] { revealPendingWikiTarget(attempt + 1); });
    else wikiReveal_ = WikiReveal();
    return;
  }
  const WikiReveal reveal = std::exchange(wikiReveal_, WikiReveal());
  if (documentPath_.isEmpty() || !WikiIndex::samePath(reveal.path, documentPath_)) return;
  cancelPendingReadingRestore();
  if (!reveal.heading.isEmpty()) {
    revealHeadingNamed(reveal.heading);
    return;
  }
  if (reveal.line < 0) return;
  if (documentMode_) {
    documentView_->revealWikiLink(reveal.linkId, reveal.label);
    documentView_->setFocus();
    return;
  }
  const QTextBlock block = sourceView_->document()->findBlockByNumber(reveal.line);
  if (!block.isValid()) return;
  QTextCursor cursor(block);
  const int start = qBound(0, reveal.column + sourceColumnOffset(block), qMax(0, block.length() - 1));
  cursor.setPosition(block.position() + start);
  const int close = block.text().indexOf(QStringLiteral("]]"), start);
  if (close >= 0) cursor.setPosition(block.position() + close + 2, QTextCursor::KeepAnchor);
  sourceView_->setTextCursor(cursor);
  sourceView_->ensureCursorVisible();
  sourceView_->setFocus();
}

void MainWindow::revealHeadingAt(int index, bool focus) {
  if (index < 0 || index >= headings_.size()) return;
  cancelPendingReadingRestore();
  if (documentMode_) {
    syncHeadingTopInset();
    documentView_->revealHeading(index);
    if (focus) documentView_->setFocus();
  } else if (index < sourceHeadingPositions_.size()) {
    QTextCursor cursor(sourceView_->document());
    cursor.setPosition(qBound(0, sourceHeadingPositions_.at(index), sourceView_->document()->characterCount() - 1));
    sourceView_->setTextCursor(cursor);
    sourceView_->ensureCursorVisible();
    if (focus) sourceView_->setFocus();
  }
}

bool MainWindow::revealHeadingNamed(const QString& heading) {
  if (documentPath_.isEmpty()) return false;
  collectDraft(false);
  refreshOutlineForDraft(true);
  const QString wanted = heading.simplified().toCaseFolded();
  int found = -1;
  for (int i = 0; i < headings_.size() && found < 0; ++i)
    if (headings_[i].toObject().value("text").toString().simplified().toCaseFolded() == wanted) found = i;
  // Outline ids, with or without their "heading-" prefix, normalized the way
  // the outline makes them (what completion writes for awkward headings).
  // The prefix comes off the text as written: folding first would turn ß into
  // ss before the outline's own (lower-case) rule sees it.
  QString slug = heading.trimmed();
  if (slug.startsWith(QStringLiteral("heading-"), Qt::CaseInsensitive)) slug.remove(0, 8);
  const QString wantedId = QStringLiteral("heading-") + WikiIndex::headingSlug(slug);
  for (int i = 0; i < headings_.size() && found < 0; ++i) {
    const QString id = headings_[i].toObject().value("id").toString();
    if (id.compare(QStringLiteral("heading-") + wanted, Qt::CaseInsensitive) == 0 ||
        id.compare(wantedId, Qt::CaseInsensitive) == 0)
      found = i;
  }
  if (found < 0) return false;
  revealHeadingAt(found, true);
  updateActiveHeading();
  return true;
}

void MainWindow::refreshBacklinks() {
  if (!backlinksPopup_ || !wikiIndex_) return;
  // The top bar's count follows the index; so does the card while it is open.
  QVector<WikiBacklink> backlinks;
  if (!documentPath_.isEmpty() && !wikiIndex_->root().isEmpty() && wikiIndex_->ready())
    backlinks = wikiIndex_->backlinks(documentPath_);
  backlinkCount_ = int(backlinks.size());
  backlinkCountPath_ = documentPath_;
  if (backlinksPopup_->isVisible()) {
    if (backlinks.isEmpty()) backlinksPopup_->dismiss();
    else backlinksPopup_->setBacklinks(backlinks, wikiIndex_->truncated());
  }
  refreshBacklinkCount();
}

void MainWindow::refreshBacklinkCount() {
  if (!toolbar_) return;
  // Only beside the steady states ("Markdown document", unsaved, saved), for
  // the document it was counted for; never while opening, saving or failing.
  const bool steady = !opening_ && !busy_ && failure_.isEmpty() && !(dirty_ && autoSavePaused());
  const bool current = !documentPath_.isEmpty() && backlinkCountPath_ == documentPath_;
  toolbar_->setBacklinkCount(steady && current ? backlinkCount_ : 0);
}

void MainWindow::toggleBacklinks(bool selectFirst) {
  if (backlinksPopup_->isVisible()) {
    backlinksPopup_->dismiss();
    return;
  }
  // The press on the count that just closed the card is not a new request.
  if (backlinksPopup_->takeClosedByAnchorPress()) return;
  if (modalOpen_ || isAsyncBusy() || documentPath_.isEmpty() || toolbar_->backlinkCount() == 0) return;
  const QVector<WikiBacklink> backlinks = wikiIndex_->backlinks(documentPath_);
  if (backlinks.isEmpty()) return;
  if (statsPopup_ && statsPopup_->isVisible()) statsPopup_->dismiss();
  // An auto-hidden top bar comes back to hold the count the card hangs from.
  revealToolbar();
  backlinksPopup_->setBacklinks(backlinks, wikiIndex_->truncated());
  backlinksPopup_->open(toolbar_->backlinksButton(), selectFirst);
}

void MainWindow::toggleDocumentStats() {
  if (statsPopup_ && statsPopup_->isVisible()) {
    statsPopup_->dismiss();
    return;
  }
  // A press on the filename that just closed the card must not reopen it.
  if (statsPopup_ && statsPopup_->takeClosedByAnchorPress()) return;
  openDocumentStats();
}

void MainWindow::openDocumentStats() {
  if (modalOpen_ || isAsyncBusy() || documentPath_.isEmpty() ||
      !toolbar_ || !toolbar_->nameLabel() || settingsPage_) {
    return;
  }
  if (backlinksPopup_ && backlinksPopup_->isVisible()) backlinksPopup_->dismiss();
  doc_stats::DocumentStats stats;
  const auto range = documentView_->selectionState();
  stats.hasSelection = documentMode_ ? range.first != range.second : sourceView_->textCursor().hasSelection();
  if (stats.hasSelection) {
    QString selection;
    if (documentMode_) selection = documentView_->selectedStatsText();
    const bool markdown = !documentMode_ && !sourceView_->insideCodeBlock(&selection);
    if (markdown) selection = sourceView_->selectedText();
    stats.selection = doc_stats::calculateSelectionStats(selection, markdown);
  } else {
    if (!compositionActive()) collectDraft(false);
    stats = doc_stats::calculateDocumentStats(currentMarkdown(), headings_.size());
  }
  revealToolbar();
  if (!statsPopup_) {
    statsPopup_ = new DocumentStatsPopup(this);
    connect(statsPopup_, &DocumentStatsPopup::visibilityChanged, this, [this](bool open) {
      toolbar_->setDocumentStatsOpen(open);
      updateToolbarAutoHide();
    });
  }
  statsPopup_->setStats(stats);
  QWidget* returnFocus = documentMode_ ? static_cast<QWidget*>(documentView_) : static_cast<QWidget*>(sourceView_);
  statsPopup_->open(toolbar_->nameLabel(), returnFocus);
}
