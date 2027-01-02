#include <QtWidgets>
#include <QtTest>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include "app_settings.h"
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "image_transfer.h"
#include "main_window.h"
#include "revisions.h"
#include "settings_page.h"
#include "single_instance.h"
#include "source_view.h"
#include "test_helpers.h"
#include "wiki_index.h"
#ifdef Q_OS_UNIX
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {
// A directory link the document session must not follow: an NTFS junction on
// Windows (no privilege needed), a symbolic link elsewhere. Returns an error.
QString makeDirLink(const QString& link, const QString& target) {
#ifdef Q_OS_WIN
  auto literal = [](QString value) { return "'" + value.replace("'", "''") + "'"; };
  const QString command = "$ErrorActionPreference='Stop'; New-Item -ItemType Junction -Path "
      + literal(QDir::toNativeSeparators(link)) + " -Target " + literal(QDir::toNativeSeparators(target)) + " | Out-Null";
  const QByteArray encoded(reinterpret_cast<const char*>(command.utf16()), command.size() * 2);
  QProcess process;
  process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
    args->flags |= CREATE_NO_WINDOW;
  });
  const QString powershell = QDir(qEnvironmentVariable("SystemRoot"))
      .filePath("System32/WindowsPowerShell/v1.0/powershell.exe");
  process.start(powershell, {"-NoProfile", "-NonInteractive", "-EncodedCommand", QString::fromLatin1(encoded.toBase64())});
  if (!process.waitForStarted(5000)) return process.errorString();
  if (!process.waitForFinished(10000)) {
    process.kill(); process.waitForFinished(5000); return "Junction creation timed out";
  }
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    return "Junction creation failed: " + QString::fromLocal8Bit(process.readAllStandardError());
  const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()));
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    return "Fixture directory is not a reparse point";
  return {};
#else
  if (!QFile::link(target, link)) return "Cannot create the fixture symlink";
  if (!QFileInfo(link).isSymLink()) return "Fixture directory is not a symlink";
  return {};
#endif
}

bool removeDirLink(const QString& link) {
#ifdef Q_OS_WIN
  if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()))) return true;
  qWarning() << "Cannot remove test junction" << link << GetLastError();
  return false;
#else
  if (QFile::remove(link)) return true;
  qWarning() << "Cannot remove test symlink" << link;
  return false;
#endif
}
}  // namespace

class ConflictRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  int sequence_ = 0;
  static QPushButton* button(ModalDialog* dialog, const QString& text) { return test_helpers::findButtonByText(dialog, text); }
  static ModalDialog* conflict(MainWindow& w) { return w.findChild<ModalDialog*>("conflictModal"); }
  QString fixture(const QByteArray& text = "# Title\n\nbody\n") {
    const QString path = files_.filePath(QString::number(++sequence_) + ".md");
    if (!test_helpers::writeBytes(path, text)) qFatal("fixture write");
    return path;
  }
  static QJsonObject changed(const QString& token) {
    return {{"ok", false}, {"code", "FILE_CHANGED"}, {"message", "disk changed"}, {"conflictToken", token}};
  }
  static void waitIdle(MainWindow& w) { test_helpers::waitIdle(w); }
  static void edit(MainWindow& w, bool source) {
    if (source) {
      w.showSourceMode(); waitIdle(w); auto* view=w.findChild<SourceView*>();
      view->moveCursor(QTextCursor::End); QTest::keyClicks(view,"LOCAL");
    } else {
      auto* view=w.findChild<DocumentView*>(); view->revealText("body");
      QTest::keyClick(view,Qt::Key_Right); QTest::keyClicks(view,"LOCAL");
    }
  }
  static QString draft(MainWindow& w, bool source) {
    if (!source) return test_helpers::windowDraft(w);
    // The shown tab's source view (each tab has its own).
    for (auto* view : w.findChildren<SourceView*>()) if (view->isVisible()) return view->toPlainText();
    return w.findChild<SourceView*>()->toPlainText();
  }
  static void save(MainWindow& w) { emit w.findChild<Toolbar*>()->saveRequested(); }
  static QByteArray readBytes(const QString& path) { return test_helpers::readBytes(path); }
  static void writeBytes(const QString& path, const QByteArray& bytes) {
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write");
  }
  // Plain prompts (ModalDialog::ask), not the conflict modal: each is recorded
  // as "text [buttons]" and answered with the next label in prompts_, or Esc.
  QTimer promptTimer_;
  QStringList prompts_;
  QStringList promptsSeen_;
  void answerPrompts(const QStringList& answers) {
    prompts_ = answers; promptsSeen_.clear();
    promptTimer_.disconnect();
    connect(&promptTimer_, &QTimer::timeout, this, [this] {
      for (QWidget* widget : QApplication::allWidgets()) {
        auto* dialog = qobject_cast<ModalDialog*>(widget);
        if (!dialog || !dialog->isVisible() || dialog->objectName() == QStringLiteral("conflictModal") ||
            dialog->property("answered").toBool()) continue;
        dialog->setProperty("answered", true);
        QStringList texts, labels; QPushButton* target = nullptr;
        for (auto* label : dialog->findChildren<QLabel*>()) if (!label->text().isEmpty()) texts << label->text();
        for (auto* b : dialog->findChildren<QPushButton*>()) {
          labels << b->text();
          if (!target && !prompts_.isEmpty() && b->text() == prompts_.first()) target = b;
        }
        promptsSeen_ << texts.join(QLatin1Char('\n')) + QStringLiteral(" [") + labels.join(QLatin1Char('|')) + QLatin1Char(']');
        if (!prompts_.isEmpty() && prompts_.first() == QStringLiteral("<Return>")) {
          prompts_.removeFirst();
          auto* keep = button(dialog, QStringLiteral("删除并保留历史"));
          const bool safeDefault = keep && keep->isDefault();
          QTest::keyClick(dialog, Qt::Key_Return);
          if (!dialog->result()) QTest::keyClick(dialog, Qt::Key_Escape);
          QVERIFY(safeDefault);
        } else if (target) { prompts_.removeFirst(); target->click(); }
        else QTest::keyClick(dialog, Qt::Key_Escape);
        return;
      }
    });
    promptTimer_.start(20);
  }
  void stopPrompts() { promptTimer_.stop(); promptTimer_.disconnect(); }
 private slots:
  void initTestCase() { QVERIFY(files_.isValid()); QApplication::setQuitOnLastWindowClosed(false); }
  void askDefaultAndHistoryPreferenceRoundTrip() {
    QSettings store(files_.filePath("prefs.ini"), QSettings::IniFormat);
    auto prefs = app_settings::loadPreferences(store);
    QCOMPARE(prefs.externalChange, app_settings::ExternalChange::Ask);
    QVERIFY(prefs.keepHistory);
    prefs.externalChange = app_settings::ExternalChange::Reload;
    prefs.keepHistory = false;
    app_settings::savePreferences(store, prefs);
    QCOMPARE(app_settings::loadPreferences(store), prefs);
    app_settings::savePreferences(store, {});
    QVERIFY(store.allKeys().isEmpty());
  }
  void sparseHistoryKeepsOldCheckpointAndManualSaves() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    revisions::setRootOverrideForTesting(root.path());
    const auto reset = qScopeGuard([] { revisions::setRootOverrideForTesting({}); });
    const QString path = fixture();
    using revisions::SaveKind;
    QVERIFY(revisions::record(path, "start", SaveKind::AutoSave));
    for (int i = 0; i < 60; ++i)
      QVERIFY(revisions::record(path, QString::number(i), SaveKind::AutoSave));
    auto entries = revisions::list(path);
    QCOMPARE(entries.size(), 1);
    QCOMPARE(revisions::read(path, entries.front().id).value_or(QString()), QString("start"));
    QVERIFY(revisions::record(path, "manual"));
    QCOMPARE(revisions::list(path).size(), 2);

    // Age the first snapshot on disk and invalidate the in-memory cache.
    const auto first = entries.first();
    QDirIterator it(root.path(), {first.id + ".rev"}, QDir::Files, QDirIterator::Subdirectories);
    QVERIFY(it.hasNext());
    const QString file = it.next();
    const QString timestamp = QString::number(first.savedAtMs - 7200000, 16).rightJustified(16, '0');
    const QString oldId = timestamp + first.id.mid(16);
    QVERIFY(QFile::rename(file, QFileInfo(file).dir().filePath(oldId + ".rev")));
    revisions::setRootOverrideForTesting(root.path());
    for (int i = 0; i < 70; ++i) QVERIFY(revisions::record(path, QString::number(i)));
    entries = revisions::list(path);
    QCOMPARE(entries.size(), 50);
    QCOMPARE(entries.last().id, oldId);
    QCOMPARE(revisions::read(path, entries.first().id).value_or(QString()), QString("69"));
  }
  void recyclingAndRestoringRetainsHistory() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    revisions::setRootOverrideForTesting(isolated.path() + "/versions");
    const auto reset = qScopeGuard([this] {
      stopPrompts();
      bridge::setDiskDeleterForTesting({});
      revisions::setRootOverrideForTesting({});
    });
    const QString path = fixture();
    const QString trash = path + ".trash";
    bridge::setDiskDeleterForTesting([&](const QString& source, bool permanent) {
      if (permanent || !FileTreePanel::samePath(path, source)) return -1;
      return QFile::rename(source, trash) ? 0 : -1;
    });
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    QVERIFY(w.preferences().moveToTrash);
    QVERIFY(revisions::record(path, "old"));
    answerPrompts({QStringLiteral("删除")});
    w.deletePath(path);
    QVERIFY(!promptsSeen_.join(' ').contains("历史"));
    QVERIFY(QFile::rename(trash, path));
    const auto versions = revisions::list(path);
    QCOMPARE(versions.size(), 1);
    QCOMPARE(revisions::read(path, versions.first().id).value_or(QString()), QString("old"));
  }
  void historyFollowsTreeAndCanBeClearedFromSettings() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    revisions::setRootOverrideForTesting(isolated.path() + "/versions");
    const auto reset = qScopeGuard([this] {
      stopPrompts();
      revisions::setRootOverrideForTesting({});
    });
    const QString folder = files_.filePath("old-folder");
    QVERIFY(QDir().mkpath(folder + "/sub"));
    const QString original = folder + "/sub/note.md";
    writeBytes(original, "draft");
    QVERIFY(revisions::record(original, "first"));
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.moveToTrash = false;
    w.setPreferences(prefs);
    w.show();
    const auto renamed = w.renameEntry(folder, "new-folder");
    QVERIFY2(renamed.value("ok").toBool(), qPrintable(renamed.value("message").toString()));
    const QString moved = renamed.value("path").toString() + "/sub/note.md";
    QVERIFY(revisions::list(original).isEmpty());
    QCOMPARE(revisions::list(moved).size(), 1);
    const auto file = w.renameEntry(moved, "after.md");
    QVERIFY(file.value("ok").toBool());
    QVERIFY(revisions::list(moved).isEmpty());
    QCOMPARE(revisions::list(file.value("path").toString()).size(), 1);
    answerPrompts({QStringLiteral("删除并清除历史")});
    w.deletePath(renamed.value("path").toString());
    QVERIFY(!revisions::hasAny());

    const QString keep = fixture();
    QVERIFY(revisions::record(keep, "keep this"));
    answerPrompts({QStringLiteral("<Return>")});
    w.deletePath(keep);
    QCOMPARE(revisions::list(keep).size(), 1);
    if (QFileInfo::exists(keep)) {
      answerPrompts({QStringLiteral("删除并保留历史")});
      w.deletePath(keep);
    }
    QVERIFY(!QFileInfo::exists(keep));
    QCOMPARE(revisions::list(keep).size(), 1);
    const QString empty = fixture();
    answerPrompts({QStringLiteral("永久删除")});
    w.deletePath(empty);
    QVERIFY(!QFileInfo::exists(empty));
    QVERIFY(!promptsSeen_.join(' ').contains("历史"));

    const auto path = fixture();
    QVERIFY(revisions::record(path, "one"));
    QVERIFY(revisions::record(fixture(), "two"));
    w.openSettings();
    auto* toggle = w.settingsPage()->findChild<ToggleSwitch*>("keepHistoryToggle");
    auto* clear = w.settingsPage()->findChild<QPushButton*>("clearHistoryButton");
    QVERIFY(toggle && clear);
    answerPrompts({QStringLiteral("取消")});
    toggle->click();
    QVERIFY(!w.preferences().keepHistory);
    QVERIFY(revisions::hasAny());
    answerPrompts({QStringLiteral("清除全部")});
    clear->click();
    QVERIFY(!revisions::hasAny());
  }
  void exportPreviewRerendersWhenWindowWidens() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    w.openPath(fixture());
    waitIdle(w);
    bool grew = false;
    QTimer::singleShot(0, &w, [&] {
      auto* dialog = w.findChild<QDialog*>("exportDialog");
      if (!dialog) return;
      const auto close = qScopeGuard([&] { dialog->reject(); });
      auto* pdf = dialog->findChild<QPushButton*>("exportFormatPdf");
      auto* canvas = dialog->findChild<QWidget*>("exportPreviewCanvas");
      QVERIFY(pdf && canvas);
      pdf->click();
      dialog->resize(760, dialog->height());
      QTest::qWait(250);
      const int narrow = canvas->minimumHeight();
      dialog->resize(1150, dialog->height());
      QTRY_VERIFY(canvas->minimumHeight() > narrow);
      grew = true;
    });
    w.openExportDialog();
    QVERIFY(grew);
  }

  // Dragging the dialog onto another screen only re-renders the preview: it
  // must not resize the window or move it back while the drag goes on.
  void exportScreenChangeRerendersWithoutMovingTheWindow() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    w.openPath(fixture());
    waitIdle(w);
    bool checked = false;
    QTimer::singleShot(0, &w, [&] {
      auto* dialog = w.findChild<QDialog*>("exportDialog");
      if (!dialog) return;
      const auto close = qScopeGuard([&] { dialog->reject(); });
      auto* timer = dialog->findChild<QTimer*>("exportPreviewTimer");
      auto* meta = dialog->findChild<QLabel*>("exportPreviewMeta");
      QWindow* handle = dialog->windowHandle();
      QVERIFY(timer && handle && meta);
      // Let the dialog's own first placement finish.
      QTest::qWait(100);
      QTRY_VERIFY(!timer->isActive());
      // A size and place the user chose, half past the screen's edge as in the
      // middle of a drag to the next screen.
      const QRect avail = dialog->screen()->availableGeometry();
      dialog->resize(qMax(dialog->minimumWidth(), 640), qMax(dialog->minimumHeight(), 420));
      dialog->move(avail.right() - dialog->width() / 2, avail.top() + 10);
      QTest::qWait(200);
      QTRY_VERIFY(!timer->isActive());
      const QRect before = dialog->geometry();
      // Even a cache hit on the same screen must refresh the preview metadata.
      const QString expected = meta->text();
      QVERIFY(!expected.isEmpty());
      meta->clear();
      emit handle->screenChanged(handle->screen());
      QVERIFY(timer->isActive());
      QTRY_COMPARE(meta->text(), expected);
      QVERIFY(!timer->isActive());
      QCOMPARE(dialog->geometry(), before);
      // Optional native run: exercise Windows' actual screen and DPI events.
      if (qEnvironmentVariableIsSet("VELLORA_TEST_DUAL_SCREEN")) {
        auto screens = handle->screen()->virtualSiblings();
        screens.removeAll(handle->screen());
        QVERIFY2(!screens.isEmpty(), "Two screens on the same desktop are required");
        auto* target = screens.first();
        const qreal oldDpr = handle->devicePixelRatio();
        QSignalSpy changed(handle, &QWindow::screenChanged);
        meta->clear();
        dialog->move(target->availableGeometry().center() - dialog->rect().center());
        QTRY_COMPARE(handle->screen(), target);
        QVERIFY(!changed.isEmpty());
        QTRY_COMPARE(meta->text(), expected);
        QTRY_VERIFY(!timer->isActive());
        QCOMPARE(handle->screen(), target);
        QCOMPARE(handle->devicePixelRatio(), target->devicePixelRatio());
        qInfo() << "Export preview screen change, DPR:" << oldDpr << "->" << handle->devicePixelRatio();
      }
      checked = true;
    });
    w.openExportDialog();
    QVERIFY(checked);
  }

  void cancelExportOverwriteLeavesDefaultsAlone() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    MainWindow w;
    w.restoreWorkspace();
    const QString path = fixture();
    const QString destination = path + ".html";
    writeBytes(destination, "keep");
    w.show();
    w.openPath(path);
    waitIdle(w);
    const auto defaults = w.preferences();
    answerPrompts({QStringLiteral("取消")});
    const auto cleanup = qScopeGuard([this] { stopPrompts(); });
    QTimer::singleShot(0, &w, [&] {
      auto* dialog = w.findChild<QDialog*>("exportDialog");
      if (!dialog) return;
      dialog->findChild<QLineEdit*>("exportTargetEdit")->setText(destination);
      dialog->findChild<ToggleSwitch*>("exportEmbedImagesCheck")->setChecked(!defaults.exportEmbedImages);
      dialog->findChild<ToggleSwitch*>("exportSaveDefaultsCheck")->setChecked(true);
      dialog->findChild<QPushButton*>("exportConfirmButton")->click();
      if (dialog->isVisible()) dialog->reject();
    });
    w.openExportDialog();
    QCOMPARE(promptsSeen_.size(), 1);
    QCOMPARE(w.preferences(), defaults);
    QVERIFY(!w.exportJob());
    QCOMPARE(readBytes(destination), QByteArray("keep"));
  }
  void automaticReloadRetriesIncompleteWriteWithoutAnotherNotification() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString path = fixture("original");
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.externalChange = app_settings::ExternalChange::Reload;
    w.setPreferences(prefs);
    w.show();
    w.openPath(path, true);
    waitIdle(w);
    auto* watcher = w.findChild<QFileSystemWatcher*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(watcher);
    QTRY_VERIFY(!watcher->files().isEmpty());
    QSignalSpy changes(watcher, &QFileSystemWatcher::fileChanged);
    writeBytes(path, "partial\xe4");
    QTRY_VERIFY(!changes.isEmpty());
    const QSignalBlocker silence(watcher);
    QTest::qWait(420);
    QCOMPARE(draft(w, true), QString("original"));
    writeBytes(path, "intermediate");
    QTest::qWait(310);
    QCOMPARE(draft(w, true), QString("original"));
    writeBytes(path, "complete");
    QTRY_COMPARE(draft(w, true), QString("complete"));
    QVERIFY(!w.tabDirty(0));
  }

  void cleanReloadKeepsPosition_data() { overwriteRetry_data(); }
  void cleanReloadKeepsPosition() {
    QFETCH(bool, source);
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    QByteArray text;
    for (int i = 0; i < 160; ++i)
      text += "## Heading " + QByteArray::number(i) + "\n\nA paragraph.\n\n";
    const QString path = fixture(text);
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.externalChange = app_settings::ExternalChange::Reload;
    prefs.rememberReadingPosition = false;
    w.setPreferences(prefs);
    w.show();
    w.openPath(path, source);
    waitIdle(w);
    auto* bar = source ? w.currentSourceView()->verticalScrollBar() : w.currentDocumentView()->verticalScrollBar();
    QTRY_VERIFY(bar->maximum() > 100);
    if (source) {
      QTextCursor cursor(w.currentSourceView()->document());
      cursor.setPosition(3);
      cursor.setPosition(8, QTextCursor::KeepAnchor);
      w.currentSourceView()->setTextCursor(cursor);
    }
    bar->setValue(bar->maximum() / 2);
    QCoreApplication::processEvents();
    const int previous = bar->value();
    // Atomic replacement drops the original watch on some file systems.
    QSaveFile replacement(path);
    QVERIFY(replacement.open(QIODevice::WriteOnly));
    QCOMPARE(replacement.write(text + "external\n"), text.size() + 9);
    QVERIFY(replacement.commit());
    QTRY_VERIFY(draft(w, source).contains("external"));
    waitIdle(w);
    QCOMPARE(w.currentSourceView()->isVisible(), source);
    QTRY_VERIFY(qAbs(bar->value() - previous) < bar->maximum() / 20);
    if (source) {
      QCOMPARE(w.currentSourceView()->textCursor().anchor(), 3);
      QCOMPARE(w.currentSourceView()->textCursor().position(), 8);
    }
    QVERIFY(!w.tabDirty(0));
    writeBytes(path, text + "second change\n");
    QTRY_VERIFY(draft(w, source).contains("second change"));
    waitIdle(w);
    QVERIFY(!w.tabDirty(0));
  }
  void restoreHistoryProtectsDraft_data() { overwriteRetry_data(); }
  void restoreHistoryProtectsDraft() {
    QFETCH(bool, source);
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    revisions::setRootOverrideForTesting(isolated.path() + "/versions");
    const auto cleanup = qScopeGuard([this] {
      stopPrompts();
      revisions::setRootOverrideForTesting({});
    });
    const QByteArray original = "# Title\r\n\r\nbody\r\n";
    const QString path = fixture(original);
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.autoSaveDelaySeconds = 1;
    w.setPreferences(prefs);
    w.show();
    w.openPath(path, source);
    waitIdle(w);
    edit(w, source);
    save(w);
    const QByteArray saved = readBytes(path);
    QVERIFY(saved != original);
    const auto versions = revisions::list(path);
    QCOMPARE(versions.size(), 1);
    QCOMPARE(revisions::read(path, versions.first().id).value_or(QString()).toUtf8(), original);
    if (source) QTest::keyClicks(w.currentSourceView(), "SECOND");
    else QTest::keyClicks(w.currentDocumentView(), "SECOND");
    QVERIFY(draft(w, source).contains("SECOND"));

    QMenu menu;
    if (source) emit w.currentSourceView()->documentToolsRequested(&menu);
    else emit w.currentDocumentView()->documentToolsRequested(&menu);
    QAction* history = nullptr;
    for (auto* action : menu.actions())
      if (action->text() == QStringLiteral("历史版本…")) history = action;
    QVERIFY(history && history->isEnabled());
    answerPrompts({QStringLiteral("确认恢复")});
    QTimer driver;
    bool offeredSavedVersion = false;
    connect(&driver, &QTimer::timeout, &w, [&] {
      auto* dialog = w.findChild<QDialog*>("revisionHistoryDialog");
      if (!dialog || !dialog->isVisible()) return;
      auto* restore = dialog->findChild<QPushButton*>("revisionRestoreButton");
      if (!restore || !restore->isEnabled()) return;
      auto* list = dialog->findChild<QListWidget*>("revisionList");
      offeredSavedVersion = list && list->count() == 3 && list->item(1)->text() == QStringLiteral("最后保存的版本");
      driver.stop();
      restore->click();
    });
    driver.start(20);
    history->trigger();
    QTRY_VERIFY(!driver.isActive());
    waitIdle(w);
    QVERIFY(offeredSavedVersion);
    QVERIFY(w.tabDirty(0));
    QCOMPARE(w.currentSourceView()->isVisible(), source);
    QCOMPARE(draft(w, source), source ? QString("# Title\n\nbody\n") : QString::fromUtf8(original));
    const auto snapshots = revisions::list(path);
    QCOMPARE(snapshots.size(), 2);
    QVERIFY(revisions::read(path, snapshots.first().id).value_or(QString()).contains("SECOND"));
    QTest::qWait(1250);
    QCOMPARE(readBytes(path), saved);
    save(w);
    QCOMPARE(readBytes(path), original);
    QVERIFY(!w.tabDirty(0));
  }
  void imageToolsRoundTripInOpenDraft() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const auto resetPicker = qScopeGuard([] { image_transfer::setFilePickerForTesting({}); });
    const QByteArray original = "Hello\n";
    const QString path = fixture(original);
    const QString png = files_.filePath("dot.png");
    QImage dot(8, 8, QImage::Format_RGB32);
    dot.fill(Qt::red);
    QVERIFY(dot.save(png));
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.autoSave = app_settings::AutoSave::Off;
    w.setPreferences(prefs);
    w.show();

    // 1. Reading view: file-picker embed inserts Base64 image at caret with no extra dialog.
    w.openPath(path, false);
    waitIdle(w);
    image_transfer::setFilePickerForTesting([&](QWidget*, const QString&) { return QStringList{png}; });
    {
      QMenu menu;
      emit w.findChild<DocumentView*>()->documentToolsRequested(&menu);
      QAction* embedAction = nullptr;
      for (auto* action : menu.actions())
        if (action->text() == QStringLiteral("内嵌本地图片…")) embedAction = action;
      QVERIFY(embedAction && embedAction->isEnabled());
      embedAction->trigger();
      QTRY_VERIFY(draft(w, false).contains("data:image/png;base64,"));
      QCOMPARE(readBytes(path), original);
      QVERIFY(w.tabDirty(0));
    }

    // 2. Source view: file-picker embed inserts Base64 at caret and auto-folds it; extract writes file.
    const QString path2 = fixture(original);
    MainWindow w2;
    w2.restoreWorkspace();
    w2.setPreferences(prefs);
    w2.show();
    w2.openPath(path2, true);
    waitIdle(w2);
    {
      QMenu menu;
      emit w2.currentSourceView()->documentToolsRequested(&menu);
      QAction* embedAction = nullptr;
      for (auto* action : menu.actions())
        if (action->text() == QStringLiteral("内嵌本地图片…")) embedAction = action;
      QVERIFY(embedAction && embedAction->isEnabled());
      embedAction->trigger();
      QTRY_COMPARE(w2.currentSourceView()->collapsedBase64ImageCount(), 1);
      QVERIFY(draft(w2, true).contains("data:image/png;base64,"));
      QCOMPARE(readBytes(path2), original);
      QVERIFY(w2.tabDirty(0));
    }
    {
      QMenu menu;
      emit w2.currentSourceView()->documentToolsRequested(&menu);
      QAction* extractAction = nullptr;
      for (auto* action : menu.actions())
        if (action->text() == QStringLiteral("提取内嵌图片…")) extractAction = action;
      QVERIFY(extractAction && extractAction->isEnabled());
      bool accepted = false;
      QTimer driver;
      connect(&driver, &QTimer::timeout, &w2, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* list = dialog->findChild<QListWidget*>("imageTransferList");
        auto* apply = dialog->findChild<QPushButton*>("primaryButton");
        if (!list || list->count() != 1 || !apply || !apply->isEnabled()) {
          dialog->reject();
          return;
        }
        apply->click();
        accepted = dialog->result() == QDialog::Accepted;
        if (!accepted) dialog->reject();
      });
      driver.start(20);
      extractAction->trigger();
      QTRY_VERIFY(accepted);
      driver.stop();
      waitIdle(w2);
      QCOMPARE(readBytes(path2), original);
      QVERIFY(w2.tabDirty(0));
      QCOMPARE(w2.currentSourceView()->collapsedBase64ImageCount(), 0);
      QVERIFY(!draft(w2, true).contains("data:image/png;base64,"));
    }
    const QString rel = QFileInfo(path2).completeBaseName() + ".assets/dot.png";
    QVERIFY(draft(w2, true).contains(QStringLiteral("![dot](%1)").arg(rel)));
    QCOMPARE(readBytes(files_.filePath(rel)), readBytes(png));
    const auto extracted = draft(w2, true);
    w2.currentSourceView()->undo();
    QVERIFY(draft(w2, true).contains("data:image/png;base64,"));
    w2.currentSourceView()->redo();
    QCOMPARE(draft(w2, true), extracted);
    save(w2);
    QCOMPARE(readBytes(path2), draft(w2, true).toUtf8());
  }
  void extractThroughLinkedDocumentDirectory() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString real = root.filePath("real");
    const QString link = root.filePath("alias");
    QVERIFY(QDir().mkpath(real));
    const auto error = makeDirLink(link, real);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const auto unlink = qScopeGuard([&] { removeDirLink(link); });
    QVERIFY(test_helpers::writeSolidPng(real + "/original.png", 8, 8, Qt::red));
    const QByteArray bytes = readBytes(real + "/original.png");
    const QByteArray md = "![dot](data:image/png;base64," + bytes.toBase64() + ")\n";
    writeBytes(real + "/note.md", md);
    QTimer driver;
    connect(&driver, &QTimer::timeout, this, [] {
      auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
      if (!dialog) return;
      auto* apply = dialog->findChild<QPushButton*>("primaryButton");
      if (apply && apply->isEnabled()) apply->click();
      else dialog->reject();
    });
    driver.start(20);
    const auto result = image_transfer::run(nullptr, link + "/note.md", QString::fromUtf8(md));
    driver.stop();
    QVERIFY(result.has_value());
    QCOMPARE(result->content, QString("![dot](note.assets/dot.png)\n"));
    QCOMPARE(readBytes(real + "/note.assets/dot.png"), bytes);
    QVERIFY(image_transfer::rollbackExtracted(*result).isEmpty());
    QVERIFY(!QFileInfo::exists(real + "/note.assets"));
  }
  void renderedExtractionUndoRedo() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(&buffer, "PNG"));
    const QByteArray original = "![dot](data:image/png;base64," + bytes.toBase64() + ")\n";
    const QString path = fixture(original);
    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.keepHistory = false;
    prefs.autoSave = app_settings::AutoSave::Off;
    w.setPreferences(prefs);
    w.show();
    w.openPath(path);
    waitIdle(w);
    auto* view = w.currentDocumentView();
    QMenu menu;
    emit view->documentToolsRequested(&menu);
    QTimer driver;
    connect(&driver, &QTimer::timeout, &w, [&] {
      auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
      if (!dialog) return;
      auto* apply = dialog->findChild<QPushButton*>("primaryButton");
      if (apply && apply->isEnabled()) apply->click();
      else dialog->reject();
    });
    driver.start(20);
    for (auto* action : menu.actions())
      if (action->text() == QStringLiteral("提取内嵌图片…")) action->trigger();
    QTRY_VERIFY(draft(w, false).contains(".assets/dot.png"));
    driver.stop();
    const QString extracted = draft(w, false);
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier);
    waitIdle(w);
    QCOMPARE(draft(w, false).toUtf8(), original);
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    waitIdle(w);
    QCOMPARE(draft(w, false), extracted);
    QCOMPARE(readBytes(path), original);
  }
  void conflictCompareAndSaveAs_data() {
    QTest::addColumn<bool>("watch");
    QTest::newRow("watch") << true;
    QTest::newRow("save") << false;
  }
  void conflictCompareAndSaveAs() {
    QFETCH(bool, watch);
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    MainWindow w;
    if (watch) w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.autoSave = app_settings::AutoSave::Off;
    w.setPreferences(prefs);
    const QString path = fixture();
    const QString copy = path + ".copy.md";
    w.saveAsPathHook = [copy] { return copy; };
    w.show();
    w.openPath(path, true);
    waitIdle(w);
    edit(w, true);
    const QString local = draft(w, true);
    writeBytes(path, "from disk\n");
    bool compared = false, saved = false;
    QTimer driver;
    QElapsedTimer elapsed;
    elapsed.start();
    connect(&driver, &QTimer::timeout, &w, [&] {
      if (elapsed.elapsed() > 6000) qFatal("conflict/compare timeout");
      if (saved) return;
      for (auto* card : w.findChildren<ModalDialog*>()) {
        if (!card->isVisible()) continue;
        auto* compare = button(card, QStringLiteral("查看差异"));
        auto* saveCopy = button(card, QStringLiteral("另存为…"));
        if (!compare || !saveCopy) qFatal("missing conflict actions");
        QTimer::singleShot(20, &w, [&] {
          auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
          if (!dialog) qFatal("missing comparison window");
          compared = true;
          dialog->reject();
        });
        compare->click();
        QCOMPARE(readBytes(path), QByteArray("from disk\n"));
        QCOMPARE(draft(w, true), local);
        saved = true;
        saveCopy->click();
        return;
      }
    });
    driver.start(25);
    if (!watch) save(w);
    QTRY_VERIFY(saved);
    driver.stop();
    QVERIFY(compared);
    QCOMPARE(readBytes(path), QByteArray("from disk\n"));
    QCOMPARE(readBytes(copy), local.toUtf8());
    QVERIFY(!w.tabDirty(0));
  }
  void overwriteRetry_data() { QTest::addColumn<bool>("source"); QTest::newRow("document")<<false; QTest::newRow("source")<<true; }
  void overwriteRetry() {
    QFETCH(bool, source);
    MainWindow w; w.show(); w.activateWindow(); QTest::qWait(20); const QString path=fixture(); w.openPath(path); waitIdle(w); edit(w,source);
    const QString local=draft(w,source);
    int calls=0, stage=0; QPointer<ModalDialog> same; QStringList tokens;
    const QString failure=QStringLiteral("保存失败，无法自动恢复原文件。草稿已保留。备份路径：C:\\docs\\backup.md。");
    w.conflictSaveHook=[&](const QString& p,const QString& text,const QString& token) {
      ++calls; tokens<<token;
      if (QFileInfo(p).canonicalFilePath()!=QFileInfo(path).canonicalFilePath() || text!=local) { qWarning()<<p<<path<<text<<local; qFatal("stale path or draft"); }
      if (calls==1) return changed("one");
      auto* dialog=conflict(w); if (!dialog || dialog!=same) qFatal("dialog replaced");
      auto* confirm=button(dialog,QStringLiteral("确认覆盖"));
      if (!confirm || confirm->isEnabled() || button(dialog,QStringLiteral("继续编辑"))->isEnabled()) qFatal("busy buttons enabled");
      confirm->click(); save(w); QTest::keyClick(dialog,Qt::Key_Escape); dialog->close();
      if (!dialog->isVisible() || calls>4) qFatal("busy dismissal or duplicate save");
      if (calls==2) return QJsonObject{{"ok",false},{"code","SAVE_FAILED"},{"message",failure}};
      if (calls==3) return changed("two");
      return QJsonObject{{"ok",true}};
    };
    QTimer poll; QElapsedTimer time; time.start();
    connect(&poll,&QTimer::timeout,&w,[&] {
      auto* d=conflict(w); if (!d || !d->isVisible()) return;
      if (time.elapsed()>5000) qFatal("conflict test timed out");
      if (d->property("conflictBusy").toBool()) return;
      if(stage==0) {
        same=d; QCOMPARE(QApplication::focusWidget(),button(d,QStringLiteral("继续编辑")));
        button(d,QStringLiteral("覆盖外部版本"))->click();
        QCOMPARE(QApplication::focusWidget(),button(d,QStringLiteral("继续编辑")));
        button(d,QStringLiteral("确认覆盖"))->click(); stage=1;
      } else if(stage==1 && calls==2) {
        QCOMPARE(d,same.data()); auto* error=d->findChild<QLabel*>("conflictError");
        QVERIFY(error->isVisible()); QCOMPARE(error->text(),failure); QCOMPARE(draft(w,source),local);
        QVERIFY(button(d,QStringLiteral("确认覆盖"))->isEnabled());
        button(d,QStringLiteral("确认覆盖"))->click(); stage=2;
      } else if(stage==2 && calls==3) {
        QCOMPARE(d,same.data()); QVERIFY(!d->findChild<QLabel*>("conflictError")->isVisible());
        QVERIFY(!button(d,QStringLiteral("确认覆盖")));
        button(d,QStringLiteral("覆盖外部版本"))->click(); button(d,QStringLiteral("确认覆盖"))->click(); stage=3;
      }
    }); poll.start(5); save(w); poll.stop();
    QCOMPARE(stage,3); QCOMPARE(calls,4); QCOMPARE(tokens,QStringList({"","one","one","two"})); QVERIFY(!conflict(w));
    QCOMPARE(draft(w,source),local);
    QWidget* editor=source?static_cast<QWidget*>(w.findChild<SourceView*>()):w.findChild<DocumentView*>();
    QTest::keyClick(editor,Qt::Key_Z,Qt::ControlModifier); QVERIFY(draft(w,source)!=local);
  }
  void reloadFailure_data() { overwriteRetry_data(); }
  void reloadFailure() {
    QFETCH(bool,source); MainWindow w;w.show();const auto path=fixture();w.openPath(path);waitIdle(w);edit(w,source);
    const QString local=draft(w,source); int reads=0,stage=0;QPointer<ModalDialog> same;
    w.conflictSaveHook=[](const QString&,const QString&,const QString&){return changed("one");};
    w.conflictReloadHook=[&](const QString& p) {
      ++reads; if(QFileInfo(p).canonicalFilePath()!=QFileInfo(path).canonicalFilePath())qFatal("wrong reload path");
      auto* d=conflict(w); if(!d||button(d,QStringLiteral("放弃草稿并重新加载"))->isEnabled())qFatal("reload not busy");
      return QJsonObject{{"ok",false},{"code","READ_FAILED"},{"message","read failed"}};
    };
    QTimer poll;QElapsedTimer time;time.start();
    connect(&poll,&QTimer::timeout,&w,[&]{
      auto* d=conflict(w);if(!d||d->property("conflictBusy").toBool())return;
      if(time.elapsed()>5000)qFatal("reload test timed out");
      if(stage==0){same=d;button(d,QStringLiteral("重新加载"))->click();QCOMPARE(reads,0);button(d,QStringLiteral("放弃草稿并重新加载"))->click();stage=1;}
      else if(stage==1&&reads==1){QCOMPARE(d,same.data());QCOMPARE(draft(w,source),local);QCOMPARE(d->findChild<QLabel*>("conflictError")->text(),QString("read failed"));button(d,QStringLiteral("放弃草稿并重新加载"))->click();stage=2;}
      else if(stage==2&&reads==2){QCOMPARE(d,same.data());button(d,QStringLiteral("继续编辑"))->click();stage=3;}
    });poll.start(5);save(w);poll.stop();QCOMPARE(stage,3);QCOMPARE(reads,2);QCOMPARE(draft(w,source),local);
    QWidget* editor=source?static_cast<QWidget*>(w.findChild<SourceView*>()):w.findChild<DocumentView*>();
    QTest::keyClick(editor,Qt::Key_Z,Qt::ControlModifier);QVERIFY(draft(w,source)!=local);
  }
  void repeatedFindPreservesQuery_data() { overwriteRetry_data(); }
  void repeatedFindPreservesQuery() {
    QFETCH(bool,source);MainWindow w;w.show();w.activateWindow();w.openPath(fixture());waitIdle(w);
    QWidget* editor=nullptr;
    if(source){w.showSourceMode();waitIdle(w);QTest::qWait(20);auto* v=w.findChild<SourceView*>();auto c=v->textCursor();c.setPosition(0);c.setPosition(7,QTextCursor::KeepAnchor);v->setTextCursor(c);editor=v;}
    else {auto* v=w.findChild<DocumentView*>();QVERIFY(v->revealText("body"));editor=v;}
    editor->setFocus();QCoreApplication::processEvents();w.openSearchPanel(false);
    auto* panel=w.findChild<SearchPanel*>();auto fields=panel->findChildren<QLineEdit*>();QCOMPARE(fields.size(),2);
    QVERIFY(!fields[0]->text().isEmpty()); fields[0]->setText("KEEP_QUERY");fields[0]->setFocus();
    QTest::keyClick(fields[0],Qt::Key_F,Qt::ControlModifier);QCOMPARE(fields[0]->text(),QString("KEEP_QUERY"));
    panel->setReplaceVisible(true);fields[1]->setText("OTHER_SELECTION");fields[1]->setFocus();fields[1]->selectAll();
    QTest::keyClick(fields[1],Qt::Key_F,Qt::ControlModifier);QCOMPARE(fields[0]->text(),QString("KEEP_QUERY"));
  }
  void newestQueuedOpenWaitsForConflict() {
    MainWindow w;w.show();const auto first=fixture();const auto middle=fixture("middle\n");const auto last=fixture("latest\n");w.openPath(first);waitIdle(w);edit(w,true);
    w.conflictSaveHook=[](const QString&,const QString&,const QString&){return changed("one");};
    QTimer poll;int stage=0;QElapsedTimer time;time.start();
    connect(&poll,&QTimer::timeout,&w,[&]{
      if(time.elapsed()>5000)qFatal("queue test timed out");
      if(stage==0){auto* d=conflict(w);if(!d)return;w.openPath(middle);w.openPath(last);QVERIFY(draft(w,true).contains("LOCAL"));button(d,QStringLiteral("继续编辑"))->click();stage=1;}
    });poll.start(5);save(w);QTRY_COMPARE_WITH_TIMEOUT(stage,1,3000);poll.stop();
    // The newest queued open goes to a new tab; the edited document keeps its own.
    QTRY_VERIFY_WITH_TIMEOUT(w.tabCount()==2&&!w.isAsyncBusy(),3000);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(w.documentPath()).fileName()==QFileInfo(last).fileName(),3000);
    QVERIFY(w.tabDirty(0));
    QCOMPARE(w.windowTitle(),QString("Vellora"));
    w.showSourceMode();waitIdle(w);QCOMPARE(draft(w,true),QString("latest\n"));
  }
  void cancelReloadOnHistoryFailureKeepsDraft() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    revisions::setRootOverrideForTesting(isolated.path() + "/versions");
    revisions::Limits limits;
    limits.maxSnapshotBytes = 1;
    revisions::setLimitsForTesting(limits);
    const auto cleanup = qScopeGuard([this] {
      stopPrompts();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting({});
    });
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    const auto path = fixture();
    w.openPath(path);
    waitIdle(w);
    edit(w, true);
    const QString local = draft(w, true);
    w.conflictSaveHook = [](const QString&, const QString&, const QString&) { return changed("one"); };
    int reloads = 0;
    w.conflictReloadHook = [&](const QString&) { ++reloads; return QJsonObject{}; };
    answerPrompts({QStringLiteral("继续编辑")});
    QTimer driver;
    int step = 0;
    connect(&driver, &QTimer::timeout, &w, [&] {
      auto* modal = conflict(w);
      if (!modal || modal->property("conflictBusy").toBool()) return;
      if (!step++) {
        button(modal, "重新加载")->click();
        button(modal, "放弃草稿并重新加载")->click();
      } else {
        button(modal, "继续编辑")->click();
      }
    });
    driver.start(10);
    save(w);
    driver.stop();
    QCOMPARE(reloads, 0);
    QVERIFY(promptsSeen_.join(' ').contains("仍然重新加载"));
    QCOMPARE(draft(w, true), local);
    QVERIFY(w.tabDirty(0));
  }
  void reloadSuccessClosesConflict() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    revisions::setRootOverrideForTesting(isolated.path() + "/versions");
    const auto cleanup = qScopeGuard([] { revisions::setRootOverrideForTesting({}); });
    MainWindow w;
    w.restoreWorkspace();
    w.show();const auto path=fixture();w.openPath(path);waitIdle(w);edit(w,true);
    const auto discarded = draft(w, true);
    w.conflictSaveHook=[](const QString&,const QString&,const QString&){return changed("one");};
    QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("external\n");file.close();
    QTimer poll;int stage=0;
    connect(&poll,&QTimer::timeout,&w,[&]{auto* d=conflict(w);if(!d||stage)return;stage=1;
      button(d,QStringLiteral("重新加载"))->click();button(d,QStringLiteral("放弃草稿并重新加载"))->click();
    });poll.start(5);save(w);poll.stop();QCOMPARE(stage,1);QVERIFY(!conflict(w));
    w.showSourceMode();waitIdle(w);QCOMPARE(draft(w,true),QString("external\n"));QVERIFY(!w.findChild<SourceView*>()->document()->isUndoAvailable());
    const auto versions = revisions::list(path);
    QVERIFY(!versions.isEmpty());
    QCOMPARE(revisions::read(path, versions.first().id).value_or(QString()), discarded);
    QCOMPARE(versions.size(), 2);
    QCOMPARE(revisions::read(path, versions.last().id).value_or(QString()), QString("# Title\n\nbody\n"));
  }
  void staleConflictCannotInvokeAction() {
    QWidget host;host.resize(820,900);host.show();bool current=true;int calls=0;
    QTimer::singleShot(10,&host,[&]{current=false;});
    const int answer=ModalDialog::resolveConflict(&host,changed("one"),[&](bool,const QString&){++calls;return QJsonObject{{"ok",true}};},[&]{return current;});
    QVERIFY(answer!=2);QCOMPARE(calls,0);QVERIFY(!host.findChild<ModalDialog*>());
  }
  // A link followed from a document with unsaved changes opens in a new tab:
  // nothing is asked, so no switch waits on a prompt while the disk changes,
  // and the edited document keeps its draft, undo history and session.
  void localLinkFromUnsavedDocumentOpensInNewTab() {
    QTemporaryDir tree; QVERIFY(tree.isValid());
    const QString notes = tree.filePath("notes");
    QVERIFY(QDir().mkpath(notes + "/sub"));
    const QByteArray original = "# Origin\n\nbody\n\n[go](sub/target.md)\n";
    const QString origin = notes + "/origin.md";
    for (const auto& entry : {qMakePair(origin, original), qMakePair(notes + "/sub/target.md", QByteArray("# Inside target\n"))}) {
      QFile file(entry.first); QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(entry.second), qint64(entry.second.size()));
    }
    MainWindow w; w.show(); w.openPath(origin); waitIdle(w); edit(w, false);
    const QString local = draft(w, false);
    auto* view = w.findChild<DocumentView*>();
    QVERIFY(view->hasPendingEdits()); QVERIFY(view->document()->isUndoAvailable());
    stopPrompts();
    emit view->linkActivated("sub/target.md");
    waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(QFileInfo(w.documentPath()).fileName(), QString("target.md"));
    QVERIFY(!view->isVisible());
    w.activateTab(0); waitIdle(w);
    QCOMPARE(draft(w, false), local);
    QVERIFY(view->hasPendingEdits()); QVERIFY(view->document()->isUndoAvailable());
    save(w);
    QFile saved(origin); QVERIFY(saved.open(QIODevice::ReadOnly)); QCOMPARE(saved.readAll(), local.toUtf8());
  }
  // The link's folder is swapped for a junction/symlink to a folder outside
  // the document's after the link was checked: the core checks it again when
  // the link is followed, so the outside file is never opened, in a new tab
  // or any other, and the edited document keeps its draft and session.
  void localLinkRevalidatesWhenItsFolderBecomesALink() {
    QTemporaryDir tree; QVERIFY(tree.isValid());
    const QString notes = tree.filePath("notes");
    const QString sub = notes + "/sub";
    const QString originalSub = notes + "/sub-original";
    const QString outside = tree.filePath("outside");
    QVERIFY(QDir().mkpath(sub)); QVERIFY(QDir().mkpath(outside));
    const QByteArray original = "# Origin\n\nbody\n\n[go](sub/target.md)\n";
    const QByteArray insideBytes = "# Inside target\n";
    const QByteArray outsideBytes = "# Outside target\n";
    const QString origin = notes + "/origin.md";
    for (const auto& entry : {qMakePair(origin, original), qMakePair(sub + "/target.md", insideBytes),
                              qMakePair(outside + "/target.md", outsideBytes)}) {
      QFile file(entry.first); QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(entry.second), qint64(entry.second.size()));
    }
    MainWindow w; w.show(); w.openPath(origin); waitIdle(w); edit(w, false);
    const QString local = draft(w, false);
    const QString originSession = w.documentPath();
    auto* view = w.findChild<DocumentView*>();
    QVERIFY(view->hasPendingEdits()); QVERIFY(view->document()->isUndoAvailable());
    // Checked while the folder is still the real one.
    QVERIFY(bridge::inspectLink(originSession, "sub/target.md").value("ok").toBool());
    QString junction;
    auto cleanup = qScopeGuard([&] { if (!junction.isEmpty()) removeDirLink(junction); });
    QVERIFY(QDir().rename(sub, originalSub));
    const QString fixtureError = makeDirLink(sub, outside);
    if (QFileInfo(sub).isSymLink() || QFileInfo::exists(sub)) junction = sub;
    QVERIFY2(fixtureError.isEmpty(), qPrintable(fixtureError));
    {
      QFile redirected(sub + "/target.md");
      QVERIFY(redirected.open(QIODevice::ReadOnly));
      QCOMPARE(redirected.readAll(), outsideBytes);
    }
    // The core refuses the same link now, however it was checked before.
    QCOMPARE(bridge::inspectLink(originSession, "sub/target.md").value("code").toString(), QString("UNSUPPORTED_LINK"));
    QVERIFY(!bridge::openLink(originSession, "sub/target.md").value("ok").toBool());
    // Followed from the window: refused with a message, no tab is left for it.
    stopPrompts();
    int acknowledged = 0;
    QTimer poll;
    connect(&poll, &QTimer::timeout, &w, [&] {
      for (auto* dialog : w.findChildren<ModalDialog*>()) {
        if (!dialog->isVisible()) continue;
        if (auto* ok = button(dialog, QStringLiteral("知道了"))) { ++acknowledged; ok->click(); return; }
      }
    });
    poll.start(5);
    emit view->linkActivated("sub/target.md");
    QTRY_VERIFY_WITH_TIMEOUT(acknowledged >= 1, 5000);
    waitIdle(w); poll.stop();
    QCOMPARE(w.tabCount(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), originSession));
    QVERIFY(bridge::sessionMatches(originSession).value("matches").toBool());
    QCOMPARE(draft(w, false), local);
    QVERIFY(view->hasPendingEdits()); QVERIFY(view->document()->isUndoAvailable());
    save(w);
    QFile saved(origin); QVERIFY(saved.open(QIODevice::ReadOnly)); QCOMPARE(saved.readAll(), local.toUtf8());
    for (const auto& entry : {qMakePair(originalSub + "/target.md", insideBytes), qMakePair(outside + "/target.md", outsideBytes)}) {
      QFile target(entry.first); QVERIFY(target.open(QIODevice::ReadOnly)); QCOMPARE(target.readAll(), entry.second);
    }
    QVERIFY(removeDirLink(junction));
    junction.clear();
  }
  void newerPathSupersedesLocalLink_data() {
    QTest::addColumn<bool>("duringIme");
    QTest::newRow("discard-confirmation") << false;
    QTest::newRow("ime-wait") << true;
  }
  void newerPathSupersedesLocalLink() {
    QFETCH(bool, duringIme);
    const auto target = fixture("# Local target\n");
    const auto origin = fixture("# Origin\n\nbody\n\n[go](" + QFileInfo(target).fileName().toUtf8() + ")\n");
    const auto newer = fixture("# Newer path\n\nbody\n");
    const auto openedNewer = bridge::openDocument(newer); QVERIFY(openedNewer.value("ok").toBool());
    const QString newerSession = openedNewer.value("document").toObject().value("path").toString();
    MainWindow w; w.show(); w.openPath(origin); waitIdle(w); edit(w, false);
    auto* view = w.findChild<DocumentView*>();
    bool originReplaced = false;
    connect(view->document(), &QTextDocument::contentsChanged, &w, [&] {
      if (!view->document()->toPlainText().contains("Origin")) originReplaced = true;
    });
    int confirmations = 0;
    QTimer poll;
    connect(&poll, &QTimer::timeout, &w, [&] {
      for (auto* dialog : w.findChildren<ModalDialog*>()) {
        if (!dialog->isVisible()) continue;
        if (auto* discard = button(dialog, QStringLiteral("放弃更改"))) { ++confirmations; discard->click(); return; }
      }
    });
    poll.start(5);
    if (duringIme) {
      view->setFocus(); QInputMethodEvent preedit("pending", {});
      QApplication::sendEvent(view, &preedit); QVERIFY(view->isComposing());
    }
    // The unsaved document keeps its tab; the link opens in a new one, which
    // the newer open then replaces (it has no unsaved changes).
    emit view->linkActivated(QFileInfo(target).fileName());
    w.openPath(newer);
    if (duringIme) {
      QInputMethodEvent endComposition; QApplication::sendEvent(view, &endComposition);
    }
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(w.documentPath()).fileName() == QFileInfo(newer).fileName(), 5000);
    waitIdle(w); poll.stop(); QVERIFY(!w.isAsyncBusy());
    QCOMPARE(confirmations, 0);
    QVERIFY(!originReplaced);
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(w.tabDirty(0));
    QVERIFY(bridge::sessionMatches(newerSession).value("matches").toBool());
  }
  void sourceNoopThenDeletionExhaustsOriginalMatches() {
    MainWindow w;w.show();w.openPath(fixture("a A\r\n"),true);waitIdle(w);w.openSearchPanel(true);
    auto* search=w.findChild<SearchPanel*>();auto fields=search->findChildren<QLineEdit*>();fields[0]->setText("a");fields[1]->setText("a");
    auto* source=w.findChild<SourceView*>();emit search->replaceRequested();QCOMPARE(source->toPlainText(),QString("a A\n"));QVERIFY(!source->document()->isUndoAvailable());
    fields[1]->setText("");emit search->replaceRequested();QCOMPARE(source->toPlainText(),QString("a \n"));
    emit search->replaceRequested();QCOMPARE(source->toPlainText(),QString("a \n"));
    QString saved;w.conflictSaveHook=[&](const QString&,const QString& text,const QString&){saved=text;return QJsonObject{{"ok",true}};};save(w);QCOMPARE(saved,QString("a \r\n"));
    QTest::keyClick(source,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(source->toPlainText(),QString("a A\n"));
  }
  void sourceReplacementExhaustion_data() {
    QTest::addColumn<QString>("replacement");QTest::newRow("growth")<<QString("aa");QTest::newRow("no-op")<<QString("a");
  }
  void sourceReplacementExhaustion() {
    QFETCH(QString,replacement);MainWindow w;w.show();w.openPath(fixture("a a a\r\n"),true);waitIdle(w);w.openSearchPanel(true);
    auto* search=w.findChild<SearchPanel*>();auto fields=search->findChildren<QLineEdit*>();QCOMPARE(fields.size(),2);
    fields[0]->setText("a");fields[1]->setText(replacement);auto* source=w.findChild<SourceView*>();
    for(int i=0;i<3;++i)emit search->replaceRequested();
    const QString expected=replacement+" "+replacement+" "+replacement+"\n";
    QCOMPARE(source->toPlainText(),expected);emit search->replaceRequested();QCOMPARE(source->toPlainText(),expected);
    if(replacement=="a")QVERIFY(!source->document()->isUndoAvailable());
    else {QTest::keyClick(source,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(source->toPlainText(),QString("aa aa a\n"));}
  }

  // A file the core keeps a BOM or CR line ends in, saved by Vellora itself,
  // is never reported as changed elsewhere (0.2.6: a prompt after every save
  // and on every activation). A real change made elsewhere still is.
  void ownSavesOfBomAndCrFilesAreNotExternalChanges_data() {
    QTest::addColumn<QByteArray>("bytes");
    QTest::newRow("bom-lf") << QByteArray("\xEF\xBB\xBF# Title\n\nbody\n");
    QTest::newRow("bom-crlf") << QByteArray("\xEF\xBB\xBF# Title\r\n\r\nbody\r\n");
    QTest::newRow("cr") << QByteArray("# Title\r\rbody\r");
    QTest::newRow("bom-cr") << QByteArray("\xEF\xBB\xBF# Title\r\rbody\r");
  }
  void ownSavesOfBomAndCrFilesAreNotExternalChanges() {
    QFETCH(QByteArray, bytes);
    test_helpers::ScopedIsolatedSettings isolated; QVERIFY(isolated.isValid());
    const auto restore = qScopeGuard([this] { stopPrompts(); });
    const bool bom = bytes.startsWith("\xEF\xBB\xBF");
    const QString path = fixture(bytes);
    answerPrompts({QStringLiteral("保留当前内容")});
    MainWindow w; w.restoreWorkspace(); w.show(); w.activateWindow();
    // Auto-save after a one-second pause, external changes asked about.
    app_settings::Preferences prefs; prefs.autoSaveDelaySeconds = 1;
    prefs.externalChange = app_settings::ExternalChange::Ask;
    w.setPreferences(prefs);
    w.openPath(path, true); waitIdle(w); QTest::qWait(500);
    // Just opened, then the file touched with the same bytes (what activating
    // the window checks too): nothing changed.
    writeBytes(path, bytes); QTest::qWait(1000);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    // Ctrl+S.
    auto* view = w.findChild<SourceView*>(); view->setFocus(); view->moveCursor(QTextCursor::End);
    QTest::keyClicks(view, "LOCAL"); save(w);
    QTRY_VERIFY_WITH_TIMEOUT(readBytes(path).contains("LOCAL"), 5000);
    QCOMPARE(readBytes(path).startsWith("\xEF\xBB\xBF"), bom);
    QTest::qWait(1000);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    // Auto-save.
    QTest::keyClicks(view, "AUTO");
    QTRY_VERIFY_WITH_TIMEOUT(readBytes(path).contains("AUTO"), 5000);
    QCOMPARE(readBytes(path).startsWith("\xEF\xBB\xBF"), bom);
    QTest::qWait(1000);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    // The file written again with the same bytes, as a sync tool does, and the
    // window activated again: nothing changed.
    writeBytes(path, readBytes(path));
    w.activateWindow();
    QTest::qWait(1000);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    // A real change made elsewhere is still reported, once.
    writeBytes(path, readBytes(path) + "ELSEWHERE\n");
    QTRY_COMPARE_WITH_TIMEOUT(promptsSeen_.size(), 1, 5000);
    QVERIFY2(promptsSeen_.first().contains(QStringLiteral("已被其他程序修改")), qPrintable(promptsSeen_.first()));
    QTest::qWait(800);
    QCOMPARE(promptsSeen_.size(), 1);
    QVERIFY(view->toPlainText().contains("LOCALAUTO"));
    QVERIFY(!view->toPlainText().contains("ELSEWHERE"));
  }

  // The source view reads its text raw: a no-break space or a U+2028 in the
  // file is neither turned into a space or a line break when saved, nor makes
  // the untouched document look changed.
  void sourceViewKeepsNoBreakSpacesAndLineSeparators_data() {
    QTest::addColumn<QByteArray>("bytes");
    QTest::newRow("nbsp") << QByteArray("# T\n\nA\xC2\xA0" "B keep\n\nbody\n");
    QTest::newRow("line separator") << QByteArray("para\xE2\x80\xA8same line\n\nbody\n");
  }
  void sourceViewKeepsNoBreakSpacesAndLineSeparators() {
    QFETCH(QByteArray, bytes);
    const QString path = fixture(bytes);
    MainWindow w; w.show();
    w.openPath(path, true); waitIdle(w);
    QVERIFY(!w.tabDirty(0));
    emit w.findChild<Toolbar*>()->modeChanged(0); waitIdle(w);
    QVERIFY(!w.tabDirty(0));
    emit w.findChild<Toolbar*>()->modeChanged(1); waitIdle(w);
    QVERIFY(!w.tabDirty(0));
    auto* view = w.currentSourceView(); view->setFocus(); view->moveCursor(QTextCursor::End);
    QTest::keyClicks(view, "X"); save(w); waitIdle(w);
    QCOMPARE(readBytes(path), bytes + "X");
  }

  // Saving from the source view changes line ends only where the text changed:
  // a mixed or CR-only file keeps its other line ends, and a new line takes
  // the file's own (the first line break's) ending.
  void sourceViewSaveKeepsEachLineEnding_data() {
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QByteArray>("expected");
    QTest::newRow("mixed") << QByteArray("first\nsecond\r\nthird\r\n\r\nbody\r\n")
                           << QByteArray("first\nsecond\r\nthird\r\n\r\nbody\r\nX\nY");
    QTest::newRow("cr only") << QByteArray("line1\rline2\r\rbody\r") << QByteArray("line1\rline2\r\rbody\rX\rY");
    QTest::newRow("edit inside") << QByteArray("a\r\nb\nc\r\n") << QByteArray("a\r\nbX\r\nY\nc\r\n");
  }
  void sourceViewSaveKeepsEachLineEnding() {
    QFETCH(QByteArray, bytes);
    QFETCH(QByteArray, expected);
    const QString path = fixture(bytes);
    MainWindow w; w.show();
    w.openPath(path, true); waitIdle(w);
    auto* view = w.currentSourceView(); view->setFocus();
    if (QTest::currentDataTag() == QByteArray("edit inside")) {
      QTextCursor cursor(view->document());
      cursor.setPosition(3);
      view->setTextCursor(cursor);
    } else {
      view->moveCursor(QTextCursor::End);
    }
    QTest::keyClicks(view, "X"); QTest::keyClick(view, Qt::Key_Return); QTest::keyClicks(view, "Y");
    save(w); waitIdle(w);
    QCOMPARE(readBytes(path), expected);
  }

  // Another program changed only the line ends or added a byte order mark:
  // nothing is asked, and typing and auto-saving afterwards raises no conflict.
  // The line ends written elsewhere stay for the text that was not edited.
  void lineEndingOnlyExternalChangeIsNoConflict_data() {
    QTest::addColumn<bool>("source");
    QTest::addColumn<QByteArray>("external");
    QTest::newRow("crlf source") << true << QByteArray("# T\r\n\r\nbody\r\n");
    QTest::newRow("crlf document") << false << QByteArray("# T\r\n\r\nbody\r\n");
    QTest::newRow("bom source") << true << QByteArray("\xEF\xBB\xBF# T\n\nbody\n");
    QTest::newRow("bom document") << false << QByteArray("\xEF\xBB\xBF# T\n\nbody\n");
  }
  void lineEndingOnlyExternalChangeIsNoConflict() {
    QFETCH(bool, source);
    QFETCH(QByteArray, external);
    test_helpers::ScopedIsolatedSettings isolated; QVERIFY(isolated.isValid());
    const auto restore = qScopeGuard([this] { stopPrompts(); });
    const QString path = fixture("# T\n\nbody\n");
    answerPrompts({});
    MainWindow w; w.restoreWorkspace(); w.show(); w.activateWindow();
    app_settings::Preferences prefs; prefs.autoSaveDelaySeconds = 1;
    prefs.externalChange = app_settings::ExternalChange::Ask;
    w.setPreferences(prefs);
    w.openPath(path, source); waitIdle(w); QTest::qWait(500);
    bool conflictShown = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      auto* modal = conflict(w);
      if (!modal || !modal->isVisible()) return;
      conflictShown = true;
      QTest::keyClick(modal, Qt::Key_Escape);
    });
    watch.start(20);
    writeBytes(path, external);
    QTest::qWait(1500);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    QVERIFY(!w.tabDirty(0));
    if (source) {
      auto* view = w.currentSourceView(); view->setFocus(); view->moveCursor(QTextCursor::End);
      QTest::keyClicks(view, "LOCAL");
    } else {
      auto* view = w.currentDocumentView(); view->setFocus(); QVERIFY(view->revealText("body"));
      QTest::keyClick(view, Qt::Key_Right); QTest::keyClicks(view, "LOCAL");
    }
    QTRY_VERIFY_WITH_TIMEOUT(readBytes(path).contains("LOCAL") || conflictShown, 6000);
    QVERIFY(!conflictShown);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    const QByteArray saved = readBytes(path);
    QCOMPARE(saved.startsWith("\xEF\xBB\xBF"), external.startsWith("\xEF\xBB\xBF"));
    if (external.contains("\r\n")) QVERIFY2(saved.startsWith("# T\r\n\r\nbody"), saved.constData());
    QTRY_VERIFY(!w.tabDirty(0));
  }

  // Saving an unedited source-view document right after another program added a
  // BOM (before the file watcher runs) adopts and reloads without raising a
  // false conflict dialog.
  void savingUneditedSourceViewAfterExternalBomRaisesNoConflict() {
    test_helpers::ScopedIsolatedSettings isolated; QVERIFY(isolated.isValid());
    const auto restore = qScopeGuard([this] { stopPrompts(); });
    const QString path = fixture("# T\n\nbody\n");
    answerPrompts({});
    MainWindow w; w.show(); w.activateWindow();
    w.openPath(path, true); waitIdle(w);
    bool conflictShown = false;
    QTimer watch;
    connect(&watch, &QTimer::timeout, this, [&] {
      auto* modal = conflict(w);
      if (!modal || !modal->isVisible()) return;
      conflictShown = true;
      QTest::keyClick(modal, Qt::Key_Escape);
    });
    watch.start(20);
    writeBytes(path, QByteArray("\xEF\xBB\xBF# T\n\nbody\n"));
    save(w);
    waitIdle(w);
    QTest::qWait(200);
    QVERIFY(!conflictShown);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    QVERIFY(!w.tabDirty(0));
    QCOMPARE(readBytes(path), QByteArray("\xEF\xBB\xBF# T\n\nbody\n"));
  }

  // Log off or shutdown: with auto-save on, every edited tab is saved without
  // a prompt. With it off, nothing is asked unless the session manager allows
  // it, and the shutdown is asked to wait; an answer given then is not asked
  // again when the window closes.
  void sessionEndSavesOrAsksOnce() {
    test_helpers::ScopedIsolatedSettings isolated; QVERIFY(isolated.isValid());
    const auto restore = qScopeGuard([this] { stopPrompts(); });
    const QString first = fixture("# One\n\nbody\n");
    const QString second = fixture("# Two\n\nbody\n");
    answerPrompts({});
    {
      MainWindow w; w.restoreWorkspace(); w.show();
      app_settings::Preferences prefs; prefs.autoSaveDelaySeconds = 30; w.setPreferences(prefs);
      w.openPath(first, true); waitIdle(w);
      auto* view = w.currentSourceView(); view->setFocus(); view->moveCursor(QTextCursor::End);
      QTest::keyClicks(view, "ONE");
      w.openPathInNewTab(second); waitIdle(w);
      w.showSourceMode(); waitIdle(w);
      view = w.currentSourceView(); view->setFocus(); view->moveCursor(QTextCursor::End);
      QTest::keyClicks(view, "TWO");
      bool asked = false;
      QVERIFY(w.commitSessionData([&] { asked = true; return false; }));
      QVERIFY(!asked);
      QVERIFY(readBytes(first).contains("ONE"));
      QVERIFY(readBytes(second).contains("TWO"));
      QVERIFY(!w.tabDirty(0) && !w.tabDirty(1));
      QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    }
    {
      MainWindow w; w.restoreWorkspace(); w.show();
      app_settings::Preferences prefs; prefs.autoSave = app_settings::AutoSave::Off; w.setPreferences(prefs);
      w.openPath(first, true); waitIdle(w);
      const QByteArray before = readBytes(first);
      auto* view = w.currentSourceView(); view->setFocus(); view->moveCursor(QTextCursor::End);
      QTest::keyClicks(view, "DRAFT");
      QVERIFY(!w.commitSessionData([] { return false; }));
      QVERIFY(promptsSeen_.isEmpty());
      QVERIFY(w.tabDirty(0));
      answerPrompts({QStringLiteral("不保存并退出")});
      QVERIFY(w.commitSessionData([] { return true; }));
      QCOMPARE(promptsSeen_.size(), 1);
      QVERIFY(w.close());
      QCOMPARE(promptsSeen_.size(), 1);
      QCOMPARE(readBytes(first), before);
    }
  }

  // The open file deleted by another program: saving offers to recreate it where
  // it was or to save the draft as another file (0.2.6: only an error).
  void deletedFileCanBeRecreatedOrSavedAs_data() {
    QTest::addColumn<QString>("answer");
    QTest::newRow("recreate") << QStringLiteral("在原位置重新创建");
    QTest::newRow("save as") << QStringLiteral("另存为…");
    QTest::newRow("keep editing") << QStringLiteral("继续编辑");
  }
  void deletedFileCanBeRecreatedOrSavedAs() {
    QFETCH(QString, answer);
    const auto stop = qScopeGuard([this] { stopPrompts(); });
    MainWindow w; w.show(); w.activateWindow();
    const QString path = fixture(); w.openPath(path, true); waitIdle(w); edit(w, true);
    const QString local = draft(w, true);
    const QString opened = w.documentPath();
    QVERIFY(QFile::remove(path));
    const QString target = files_.filePath(QString::number(++sequence_) + "-saved-as.md");
    int dialogs = 0;
    w.saveAsPathHook = [&] { ++dialogs; return target; };
    answerPrompts({answer});
    save(w);
    QCOMPARE(promptsSeen_.size(), 1);
    QVERIFY2(promptsSeen_.first().contains(QStringLiteral("已被删除或移动")), qPrintable(promptsSeen_.first()));
    QVERIFY2(promptsSeen_.first().contains(QStringLiteral("在原位置重新创建")), qPrintable(promptsSeen_.first()));
    QVERIFY(promptsSeen_.first().contains(QStringLiteral("另存为…")));
    QCOMPARE(draft(w, true), local);
    if (answer == QStringLiteral("继续编辑")) {
      QVERIFY(!QFileInfo::exists(path)); QVERIFY(!QFileInfo::exists(target)); QCOMPARE(dialogs, 0);
      QCOMPARE(w.documentPath(), opened);
      return;
    }
    const QString written = answer == QStringLiteral("另存为…") ? target : path;
    QCOMPARE(dialogs, answer == QStringLiteral("另存为…") ? 1 : 0);
    QCOMPARE(QString::fromUtf8(readBytes(written)), local);
    QCOMPARE(QFileInfo(w.documentPath()).canonicalFilePath(), QFileInfo(written).canonicalFilePath());
    if (written == target) QVERIFY(!QFileInfo::exists(path));
    // The session follows: the next save goes to the same file, with no prompt.
    auto* view = w.findChild<SourceView*>(); view->moveCursor(QTextCursor::End); QTest::keyClicks(view, "MORE");
    save(w);
    QCOMPARE(QString::fromUtf8(readBytes(written)), draft(w, true));
    QVERIFY(readBytes(written).endsWith("MORE"));
    QCOMPARE(promptsSeen_.size(), 1);
  }

  // Auto-save never asks about a deleted file: a prompt on every pause took the
  // keys meant for the text (0.2.7 draft). Ctrl+S still offers recovery.
  // A web link in the document that the system cannot open offers to copy it,
  // the same as the links in Settings; an unsafe link is only refused.
  void unopenedDocumentLinkOffersToCopy() {
    QStringList launched;
    bool succeed = false;
    setUrlOpenerForTesting([&](const QUrl& url) { launched << url.toString(); return succeed; });
    const auto restore = qScopeGuard([this] { setUrlOpenerForTesting({}); stopPrompts(); });
    const QString path = fixture();
    MainWindow w; w.show(); w.openPath(path); waitIdle(w);
    auto* view = w.findChild<DocumentView*>(); QVERIFY(view);
    QGuiApplication::clipboard()->clear();
    answerPrompts({QStringLiteral("继续访问"), QStringLiteral("复制链接")});
    emit view->linkActivated(QStringLiteral("https://example.com/a?b=1"));
    QTRY_COMPARE(promptsSeen_.size(), 2);
    QCOMPARE(launched, QStringList{QStringLiteral("https://example.com/a?b=1")});
    QVERIFY2(promptsSeen_.last().contains(QStringLiteral("无法打开链接")), qPrintable(promptsSeen_.last()));
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("https://example.com/a?b=1"));
    // Opened: no further prompt after the confirmation.
    succeed = true; launched.clear();
    answerPrompts({QStringLiteral("继续访问")});
    emit view->linkActivated(QStringLiteral("https://example.com/"));
    QTRY_COMPARE(launched.size(), 1); QTest::qWait(200);
    QCOMPARE(promptsSeen_.size(), 1);
    // Unsafe: never reaches the launcher.
    launched.clear(); answerPrompts({});
    emit view->linkActivated(QStringLiteral("javascript:alert(1)"));
    QTest::qWait(300);
    QVERIFY(launched.isEmpty());
  }

#if defined(Q_OS_LINUX)
  // Linux: xdg-open starting is not the link opening. When it exits with an
  // error (no browser), the copy offer appears; a clean exit stays quiet.
  void xdgOpenFailureOffersToCopy() {
    QTemporaryDir bin; QVERIFY(bin.isValid());
    const QString log = bin.filePath(QStringLiteral("calls.log"));
    const QString script = bin.filePath(QStringLiteral("xdg-open"));
    auto writeOpener = [&](int code) {
      QFile file(script); QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(QStringLiteral("#!/bin/sh\necho \"$1\" >> '%1'\nexit %2\n").arg(log).arg(code).toUtf8());
      file.close();
      QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    };
    const QByteArray oldPath = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(bin.path()) + ':' + oldPath);
    const auto restore = qScopeGuard([this, oldPath] { qputenv("PATH", oldPath); stopPrompts(); });
    QWidget host; host.resize(640, 480); host.show(); QVERIFY(QTest::qWaitForWindowExposed(&host));
    QGuiApplication::clipboard()->clear();

    writeOpener(3);
    answerPrompts({QStringLiteral("复制链接")});
    QVERIFY(openUrlOrExplain(&host, QUrl(QStringLiteral("https://example.com/a+b?q=1"))));
    QTRY_COMPARE(promptsSeen_.size(), 1);
    QVERIFY2(promptsSeen_.first().contains(QStringLiteral("无法打开链接")), qPrintable(promptsSeen_.first()));
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("https://example.com/a+b?q=1"));

    writeOpener(0);
    answerPrompts({});
    QVERIFY(openUrlOrExplain(&host, QUrl(QStringLiteral("https://example.com/"))));
    const auto calls = [&] {
      QFile file(log);
      return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : qsizetype(0);
    };
    QTRY_COMPARE(calls(), qsizetype(2));
    QTest::qWait(300);
    QVERIFY(promptsSeen_.isEmpty());
  }
#endif

  void autoSaveWaitsWhileTheFileIsMissing() {
    test_helpers::ScopedIsolatedSettings isolated; QVERIFY(isolated.isValid());
    const auto restore = qScopeGuard([this] { stopPrompts(); });
    const QString path = fixture();
    answerPrompts({});
    MainWindow w; w.restoreWorkspace(); w.show(); w.activateWindow();
    app_settings::Preferences prefs; prefs.autoSaveDelaySeconds = 1; w.setPreferences(prefs);
    w.openPath(path, true); waitIdle(w);
    auto* view = w.findChild<SourceView*>(); view->setFocus(); view->moveCursor(QTextCursor::End);
    QVERIFY(QFile::remove(path));
    QTest::keyClicks(view, "AB"); QTest::qWait(2500);
    QTest::keyClicks(view, "CD"); QTest::qWait(2500);
    QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join("; ")));
    QVERIFY(view->toPlainText().endsWith("ABCD"));
    QVERIFY(!QFileInfo::exists(path));
    answerPrompts({QStringLiteral("在原位置重新创建")});
    save(w);
    QCOMPARE(promptsSeen_.size(), 1);
    QVERIFY2(promptsSeen_.first().contains(QStringLiteral("已被删除或移动")), qPrintable(promptsSeen_.first()));
    QVERIFY(readBytes(path).endsWith("ABCD"));
  }

  // The file came back while the recovery prompt was open: "recreate" saves
  // against the original baseline, so the restored file is a conflict and is
  // never overwritten by the draft.
  void recreatingAFileThatCameBackIsAConflict() {
    const auto stop = qScopeGuard([this] { stopPrompts(); });
    MainWindow w; w.show(); w.activateWindow();
    const QString path = fixture(); w.openPath(path, true); waitIdle(w); edit(w, true);
    const QString local = draft(w, true);
    QVERIFY(QFile::remove(path));
    const QByteArray restored("# Restored elsewhere\n");
    bool prompted = false, conflicted = false;
    QTimer driver;
    connect(&driver, &QTimer::timeout, this, [&] {
      for (QWidget* widget : QApplication::allWidgets()) {
        auto* dialog = qobject_cast<ModalDialog*>(widget);
        if (!dialog || !dialog->isVisible()) continue;
        if (dialog->objectName() == QStringLiteral("conflictModal")) {
          conflicted = true; QTest::keyClick(dialog, Qt::Key_Escape); dialog->close(); return;
        }
        if (prompted) continue;
        for (auto* b : dialog->findChildren<QPushButton*>()) {
          if (b->text() != QStringLiteral("在原位置重新创建")) continue;
          prompted = true; writeBytes(path, restored); b->click(); return;
        }
      }
    });
    driver.start(20);
    save(w);
    QTRY_VERIFY_WITH_TIMEOUT(conflicted, 5000);
    driver.stop();
    QVERIFY(prompted);
    QCOMPARE(readBytes(path), restored);
    QCOMPARE(draft(w, true), local);
  }

  // Closing, or opening another file, over a deleted document can keep the
  // edits through Save As instead of only discarding them.
  void leavingDeletedFileOffersSaveAs() {
    const auto stop = qScopeGuard([this] { stopPrompts(); });
    const QString target = files_.filePath(QString::number(++sequence_) + "-closed.md");
    {
      MainWindow w; w.show(); w.activateWindow();
      const QString path = fixture(); w.openPath(path, true); waitIdle(w); edit(w, true);
      const QString local = draft(w, true);
      QVERIFY(QFile::remove(path));
      w.saveAsPathHook = [&] { return target; };
      answerPrompts({QStringLiteral("保存并退出"), QStringLiteral("另存为…")});
      QVERIFY(w.close());
      QCOMPARE(promptsSeen_.size(), 2);
      QVERIFY2(promptsSeen_.at(0).contains(QStringLiteral("已被删除或移动")), qPrintable(promptsSeen_.at(0)));
      QCOMPARE(QString::fromUtf8(readBytes(target)), local);
    }
    {
      MainWindow w; w.show(); w.activateWindow();
      const QString path = fixture(); const QString other = fixture("# Other\n");
      const QString kept = files_.filePath(QString::number(++sequence_) + "-kept.md");
      w.openPath(path, true); waitIdle(w); edit(w, true);
      const QString local = draft(w, true);
      QVERIFY(QFile::remove(path));
      w.saveAsPathHook = [&] { return kept; };
      // Opening another file leaves it in its tab; closing that tab offers Save As.
      promptsSeen_.clear();
      w.openPath(other); waitIdle(w);
      QVERIFY2(promptsSeen_.isEmpty(), qPrintable(promptsSeen_.join(" || ")));
      QCOMPARE(w.tabCount(), 2);
      QCOMPARE(QFileInfo(w.documentPath()).canonicalFilePath(), QFileInfo(other).canonicalFilePath());
      w.activateTab(0); waitIdle(w);
      answerPrompts({QStringLiteral("保存并关闭"), QStringLiteral("另存为…")});
      w.closeTab(0); waitIdle(w);
      QCOMPARE(promptsSeen_.size(), 2);
      QVERIFY2(promptsSeen_.first().contains(QStringLiteral("已被删除或移动")), qPrintable(promptsSeen_.first()));
      QCOMPARE(QString::fromUtf8(readBytes(kept)), local);
      QCOMPARE(w.tabCount(), 1);
      QCOMPARE(QFileInfo(w.documentPath()).canonicalFilePath(), QFileInfo(other).canonicalFilePath());
    }
  }

  // A crashed or killed instance leaves its socket file on Unix. The next launch
  // must recover the endpoint, and must never remove one that is alive.
  void singleInstanceRecoversOnlyStaleEndpoints() {
    const QString name = QStringLiteral("vellora.test.%1.%2").arg(QCoreApplication::applicationPid())
                             .arg(QRandomGenerator::global()->generate());
    int forwards = 0;
    const std::function<bool()> refuse = [&] { ++forwards; return false; };
#ifdef Q_OS_UNIX
    // Windows named pipes accept several listeners on one name, so a second
    // listen() succeeds there; main() forwards to a live instance before it
    // ever claims the endpoint.
    {
      QLocalServer live; QVERIFY(live.listen(name));
      QLocalServer second;
      QCOMPARE(single_instance::claim(second, name, refuse), single_instance::Claim::Failed);
      QVERIFY(forwards > 0); QVERIFY(!second.isListening());
      QVERIFY(single_instance::endpointAlive(name));
      QCOMPARE(single_instance::claim(second, name, [] { return true; }), single_instance::Claim::Forwarded);
      QVERIFY(single_instance::endpointAlive(name));
    }
    QVERIFY(!single_instance::endpointAlive(name));
    // What SIGKILL leaves: a bound socket file nobody listens on.
    const QByteArray file = QFile::encodeName(QDir(QDir::tempPath()).filePath(name));
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    QVERIFY(size_t(file.size()) < sizeof(address.sun_path));
    memcpy(address.sun_path, file.constData(), file.size());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0); QVERIFY(fd >= 0);
    QCOMPARE(::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    ::close(fd);
    QVERIFY(QFileInfo::exists(QString::fromLocal8Bit(file)));
    {
      QLocalServer blocked;
      QVERIFY(!blocked.listen(name));
      QCOMPARE(blocked.serverError(), QAbstractSocket::AddressInUseError);
    }
    QLocalServer server; forwards = 0;
    QCOMPARE(single_instance::claim(server, name, refuse), single_instance::Claim::Listening);
    QVERIFY(server.isListening()); QVERIFY(forwards > 0);
    QVERIFY(single_instance::endpointAlive(name));
#else
    QLocalServer server;
    QCOMPARE(single_instance::claim(server, name, refuse), single_instance::Claim::Listening);
#endif
  }

  // The endpoint never sits in a directory another user can write to, and a
  // launch only forwards its file to a socket owned by this user.
  void singleInstanceEndpointIsPrivatePerUser() {
    const QString endpoint = single_instance::endpointName(QStringLiteral("vellora.test.private"));
#ifdef Q_OS_UNIX
    QVERIFY(!endpoint.isEmpty());
    // A bare name would be put in the shared temp directory by QLocalServer.
    QVERIFY2(QDir::isAbsolutePath(endpoint), qPrintable(endpoint));
    const QString dir = QFileInfo(endpoint).absolutePath();
    QVERIFY2(dir != QFileInfo(QStringLiteral("/tmp")).canonicalFilePath(), qPrintable(endpoint));
    QVERIFY2(single_instance::privateDirectory(dir), qPrintable(dir));

    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    // A world-writable preferred location (a shared /tmp) is not used: the
    // endpoint goes into a 0700 per-user directory under the temp root instead.
    const QString shared = QDir(scratch.path()).filePath(QStringLiteral("shared"));
    QVERIFY(QDir().mkdir(shared));
    QVERIFY(::chmod(QFile::encodeName(shared).constData(), 01777) == 0);
    QVERIFY(!single_instance::privateDirectory(shared));
    const QString chosen = single_instance::privateEndpointDirectory(shared, shared);
    QCOMPARE(chosen, QDir(shared).filePath(QStringLiteral("vellora-%1").arg(::geteuid())));
    QVERIFY(single_instance::privateDirectory(chosen));
    // A squatted name there (a file or a symlink, not a directory of ours) is refused.
    const QString other = QDir(scratch.path()).filePath(QStringLiteral("other"));
    QVERIFY(QDir().mkdir(other));
    QVERIFY(QFile::link(scratch.path(), QDir(other).filePath(QStringLiteral("vellora-%1").arg(::geteuid()))));
    QVERIFY(::chmod(QFile::encodeName(other).constData(), 01777) == 0);
    QCOMPARE(single_instance::privateEndpointDirectory(other, other), QString());

    // Forwarding: never to a missing path, a plain file or a directory; to a
    // socket of this user, yes.
    QVERIFY(!single_instance::mayForwardTo(QDir(chosen).filePath(QStringLiteral("missing"))));
    QFile plain(QDir(chosen).filePath(QStringLiteral("plain")));
    QVERIFY(plain.open(QIODevice::WriteOnly));
    plain.close();
    QVERIFY(!single_instance::mayForwardTo(plain.fileName()));
    QVERIFY(!single_instance::mayForwardTo(chosen));
    // macOS caps socket paths at 104 bytes, so the live socket sits in a short
    // directory rather than the deep scratch path.
    QTemporaryDir shortDir(QStringLiteral("/tmp/vsi-XXXXXX"));
    QVERIFY(shortDir.isValid());
    QLocalServer live;
    QVERIFY(live.listen(QDir(shortDir.path()).filePath(QStringLiteral("live"))));
    QVERIFY(single_instance::mayForwardTo(live.fullServerName()));
#else
    QCOMPARE(endpoint, QStringLiteral("vellora.test.private"));
#endif
  }

  // Files whose names start with '-' open from the command line and from a
  // file association; "--" ends the options.
  void launchArgumentsOpenDashNamedFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString previous = QDir::currentPath();
    const auto restore = qScopeGuard([previous] { QDir::setCurrent(previous); });
    QVERIFY(QDir::setCurrent(dir.path()));
    for (const QString& name : {QStringLiteral("-draft.md"), QStringLiteral("--notes.md")}) {
      QFile file(name);
      QVERIFY(file.open(QIODevice::WriteOnly));
    }
    const auto markdown = [](const QString& path) { return WikiIndex::isMarkdownPath(path); };
    const auto absolute = [&](const QString& name) { return QDir(dir.path()).absoluteFilePath(name); };
    using single_instance::parseLaunchArguments;
    QCOMPARE(parseLaunchArguments({"vellora", "-draft.md"}, markdown).path, absolute("-draft.md"));
    QCOMPARE(parseLaunchArguments({"vellora", "--notes.md"}, markdown).path, absolute("--notes.md"));
    auto request = parseLaunchArguments({"vellora", "--source", "--", "-missing.md"}, markdown);
    QCOMPARE(request.path, absolute("-missing.md"));
    QVERIFY(request.source);
    // Options stay options: an unknown one that is no file is skipped, and
    // "--source" after "--" is a file name, not the option.
    request = parseLaunchArguments({"vellora", "-missing.md", "plain.md"}, markdown);
    QCOMPARE(request.path, absolute("plain.md"));
    QVERIFY(!request.source);
    request = parseLaunchArguments({"vellora", "--", "--source", "x.md"}, markdown);
    QVERIFY(!request.source);
    QCOMPARE(request.path, absolute("x.md"));
    QVERIFY(parseLaunchArguments({"vellora", "--source-mode", "a.md"}, markdown).source);
  }
};
QTEST_MAIN(ConflictRegressions)
#include "conflict_regressions.moc"
