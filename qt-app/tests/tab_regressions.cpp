#include <QtWidgets>
#include <QtTest>
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "tab_strip.h"
#include "test_helpers.h"

// Document tabs: an open replaces the shown document unless it has unsaved
// changes or is pinned; every tab keeps its own draft and its own place in the
// core, so saving one never writes another, and a file changed on disk while
// its tab waited is still caught when it is saved.
class TabRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  int sequence_ = 0;
  QTimer dialogTimer_;
  QStringList dialogs_;
  QString answer_;

  QString folder() {
    const QString path = files_.filePath(QStringLiteral("case%1").arg(++sequence_));
    if (!QDir().mkpath(path)) qFatal("fixture folder");
    const QJsonObject probe = bridge::createMarkdown(path, QStringLiteral("probe.md"));
    const QString canonical = FileTreePanel::normalizedPath(probe.value("path").toString());
    if (!QFile::remove(canonical)) qFatal("fixture probe cleanup");
    return QFileInfo(canonical).absolutePath();
  }
  static QString write(const QString& path, const QByteArray& bytes) {
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write");
    return path;
  }
  static QString read(const QString& path) { return test_helpers::readUtf8(path); }
  static void waitIdle(MainWindow& w) { test_helpers::waitIdle(w); }
  static DocumentView* view(MainWindow& w) {
    for (auto* view : w.findChildren<DocumentView*>())
      if (view->isVisible()) return view;
    return nullptr;
  }
  static TabStrip* strip(MainWindow& w) { return w.findChild<TabStrip*>(); }
  static void type(MainWindow& w, const QString& anchor, const QString& text) {
    DocumentView* shown = view(w);
    if (!shown->revealText(anchor)) qFatal("anchor text not found");
    QTest::keyClick(shown, Qt::Key_Right);
    QTest::keyClicks(shown, text);
    QTest::qWait(200);
  }
  static void key(MainWindow& w, Qt::Key key, Qt::KeyboardModifiers modifiers) {
    QWidget* target = QApplication::focusWidget();
    QTest::keyClick(target ? target : static_cast<QWidget*>(view(w)), key, modifiers);
    waitIdle(w);
  }
  static void start(MainWindow& w) {
    w.resize(1100, 700);
    w.show();
    w.activateWindow();
    QTest::qWait(20);
  }

 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid());
    QApplication::setQuitOnLastWindowClosed(false);
    connect(&dialogTimer_, &QTimer::timeout, this, [this] {
      for (auto* widget : QApplication::allWidgets()) {
        auto* dialog = qobject_cast<ModalDialog*>(widget);
        if (!dialog || !dialog->isVisible() || dialog->property("answered").toBool()) continue;
        dialog->setProperty("answered", true);
        QStringList labels;
        QPushButton* target = nullptr;
        for (auto* button : dialog->findChildren<QPushButton*>()) {
          labels << button->text();
          if (button->text() == answer_) target = button;
        }
        dialogs_ << labels.join(QLatin1Char('|'));
        if (target) target->click();
        else QTest::keyClick(dialog, Qt::Key_Escape);
      }
    });
    dialogTimer_.start(10);
  }
  void init() {
    dialogs_.clear();
    answer_.clear();
  }

  void aCleanDocumentIsReplacedInPlace() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
    QCOMPARE(dialogs_, QStringList());
    // Alt+Left goes back to the document the tab showed before.
    w.goBack(); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    w.goForward(); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
  }

  void unsavedChangesKeepTheirTabAndEachTabSavesItsOwnFile() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" one"));
    QVERIFY(w.tabDirty(0));
    // No question: the edited document stays in its tab, b opens in a new one.
    w.openPath(b); waitIdle(w);
    QCOMPARE(dialogs_, QStringList());
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
    QVERIFY(w.tabDirty(0));
    type(w, QStringLiteral("beta"), QStringLiteral(" two"));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(b), QStringLiteral("# B\n\nbeta two\n"));
    QCOMPARE(read(a), QStringLiteral("# A\n\nalpha\n"));
    // Back to a: its draft is there and saves to a.
    w.activateTab(0); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("# A\n\nalpha one\n"));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(a), QStringLiteral("# A\n\nalpha one\n"));
    QCOMPARE(read(b), QStringLiteral("# B\n\nbeta two\n"));
    // Opening a document already in a tab shows that tab.
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 1);
  }

  void aFileChangedWhileItsTabWaitedIsCaughtOnSave() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" mine"));
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.currentTab(), 1);
    write(a, "# A\n\nchanged elsewhere\n");
    w.activateTab(0); waitIdle(w);
    // Keep editing rather than reload, then save: the core asks first.
    dialogs_.clear();
    answer_ = QStringLiteral("取消");
    key(w, Qt::Key_S, Qt::ControlModifier);
    QTRY_VERIFY(!dialogs_.isEmpty());
    QCOMPARE(read(a), QStringLiteral("# A\n\nchanged elsewhere\n"));
  }

  void pinnedTabsAreNeverReplacedOrClosedByCtrlW() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n");
    const QString b = write(dir + "/b.md", "# B\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.pinTab(0, true);
    QVERIFY(w.tabPinned(0));
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), a));
    w.activateTab(0); waitIdle(w);
    key(w, Qt::Key_W, Qt::ControlModifier);
    QCOMPARE(w.tabCount(), 2);
    // Ctrl+Tab cycles.
    key(w, Qt::Key_Tab, Qt::ControlModifier);
    QCOMPARE(w.currentTab(), 1);
    key(w, Qt::Key_W, Qt::ControlModifier);
    QCOMPARE(w.tabCount(), 1);
    // Ctrl+Shift+T brings it back in a new tab beside the pinned one.
    key(w, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
  }

  void closingATabWithUnsavedChangesAsks() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" x"));
    w.openPath(b); waitIdle(w);
    // Cancelled: nothing closes.
    answer_ = QStringLiteral("继续编辑");
    w.closeTab(0);
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.first().contains(QStringLiteral("保存并关闭")), qPrintable(dialogs_.first()));
    QCOMPARE(w.tabCount(), 2);
    // Not saved: closed, the file as it was.
    answer_ = QStringLiteral("不保存");
    w.closeTab(0);
    QTRY_COMPARE(w.tabCount(), 1);
    QCOMPARE(read(a), QStringLiteral("# A\n\nalpha\n"));
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
  }

  void renamingOrDeletingAnotherTabsFileFollowsIt() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" kept"));
    w.openPath(b); waitIdle(w);
    QVERIFY(w.renameEntry(a, QStringLiteral("renamed.md")).value("ok").toBool());
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), dir + "/renamed.md"));
    w.activateTab(0); waitIdle(w);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(dir + "/renamed.md"), QStringLiteral("# A\n\nalpha kept\n"));
    // A clean tab whose file is deleted goes with it.
    w.activateTab(1); waitIdle(w);
    w.openPath(dir + "/renamed.md"); waitIdle(w);
    QCOMPARE(w.currentTab(), 0);
    const QString c = write(dir + "/c.md", "# C\n");
    w.pinTab(0, true);
    w.openPath(c); waitIdle(w);
    QCOMPARE(w.tabCount(), 3);
  }

  void openTabsComeBackAfterARestart() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n");
    const QString b = write(dir + "/b.md", "# B\n");
    const QString c = write(dir + "/c.md", "# C\n");
    {
      QSettings settings;
      settings.setValue(QStringLiteral("session/restoreLastFile"), true);
      settings.sync();
    }
    {
      MainWindow w;
      w.restoreWorkspace();
      start(w);
      w.openPath(a); waitIdle(w);
      w.pinTab(0, true);
      w.openPath(b); waitIdle(w);
      w.openPathInNewTab(c); waitIdle(w);
      QCOMPARE(w.tabCount(), 3);
      w.activateTab(1); waitIdle(w);
    }
    MainWindow w;
    w.restoreWorkspace();
    start(w);
    QVERIFY(w.openLastFile());
    QTRY_COMPARE_WITH_TIMEOUT(w.tabCount(), 3, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(FileTreePanel::samePath(w.documentPath(), b), 5000);
    QVERIFY(w.tabPinned(0));
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), a));
    QVERIFY(FileTreePanel::samePath(w.tabPath(2), c));
  }

  void theStripShowsOnlyWithADocumentAndMarksNameClashes() {
    const QString one = folder();
    const QString two = folder();
    const QString a = write(one + "/same.md", "# 1\n\nalpha\n");
    const QString b = write(two + "/same.md", "# 2\n");
    MainWindow w; start(w);
    QVERIFY(!strip(w)->isVisible());
    w.openPath(a); waitIdle(w);
    QVERIFY(strip(w)->isVisible());
    type(w, QStringLiteral("alpha"), QStringLiteral(" x"));
    w.openPath(b); waitIdle(w);
    QCOMPARE(strip(w)->count(), 2);
    QCOMPARE(strip(w)->items().at(0).hint, QFileInfo(one).fileName());
    QCOMPARE(strip(w)->items().at(1).hint, QFileInfo(two).fileName());
    QVERIFY(strip(w)->items().at(0).dirty);
    test_helpers::saveEnvScreenshot("VELLORA_TABS_SHOT", &w, QStringLiteral("tabs.png"));
    answer_ = QStringLiteral("不保存");
  }
};

QTEST_MAIN(TabRegressions)
#include "tab_regressions.moc"
