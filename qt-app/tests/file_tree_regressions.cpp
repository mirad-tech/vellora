#include <QtWidgets>
#include <QtTest>
#include <QScopeGuard>
#include <QSettings>
#include "app_settings.h"
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "theme.h"
#include "test_helpers.h"
#include <QScrollArea>
#include <QScrollBar>
#include "wiki_index.h"
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

// One sidebar holds the file panel and the outline behind two tabs and one
// toolbar toggle. Every change made from it goes through MainWindow: switching
// keeps unsaved work safe, and renames keep the open session.
class FileTreeRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  int sequence_ = 0;
  QTimer dialogTimer_;
  QStringList dialogs_;
  QString answer_;
  // Answers for the next dialogs, in order; answer_ applies once these run out.
  QStringList answers_;
  // Every deletion handed to the shell, which tests replace.
  QVector<QPair<QString, bool>> deletes_;
  bool notRecyclable_ = false;

  QString folder() {
    const QString path = files_.filePath(QStringLiteral("case%1").arg(++sequence_));
    if (!QDir().mkpath(path)) qFatal("fixture folder");
    // Use the core's spelling (long names): a CI temp folder is often an 8.3
    // short path, while the session reports the canonical one.
    const QJsonObject probe = bridge::createMarkdown(path, QStringLiteral("probe.md"));
    if (!probe.value("ok").toBool()) qFatal("fixture probe");
    const QString canonical = FileTreePanel::normalizedPath(probe.value("path").toString());
    if (!QFile::remove(canonical)) qFatal("fixture probe cleanup");
    return QFileInfo(canonical).absolutePath();
  }
  static void write(const QString& path, const QByteArray& bytes) {
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write");
  }
  static QString readAll(const QString& path) { return test_helpers::readUtf8(path); }
  static void waitIdle(MainWindow& w) { test_helpers::waitIdle(w); }
  static SidePanel* side(MainWindow& w) { return w.findChild<SidePanel*>(); }
  static FileTreePanel* panel(MainWindow& w) { return side(w)->files(); }
  static RootsPanel* roots(MainWindow& w) { return side(w)->roots(); }
  // The section listing `path`, else the first one.
  static FileTreePanel* panel(MainWindow& w, const QString& path) {
    FileTreePanel* owner = roots(w)->panelFor(path);
    return owner ? owner : panel(w);
  }
  static QToolButton* named(QWidget* parent, const QString& name) { return test_helpers::findByAccessibleName(parent, name); }
  static void start(MainWindow& w) {
    // Docked: the sidebar floats below 1024 px, like the original outline.
    w.resize(1200, 700); w.show(); w.activateWindow(); QTest::qWait(20);
    side(w)->setCurrentTab(SidePanel::Files);
    if (!side(w)->isVisible()) w.toggleSidebar();
    // These cases are about the move itself; asking first has its own test.
    setConfirmMove(w, false);
  }
  static void setConfirmMove(MainWindow& w, bool on) {
    app_settings::Preferences preferences = w.preferences();
    preferences.confirmMove = on;
    w.setPreferences(preferences);
  }
  // The sidebar's folders scroll together (one section is as tall as its rows).
  static void scrollSidebar(MainWindow& w, bool bottom) {
    auto* area = w.findChild<QScrollArea*>(QStringLiteral("rootsScroll"));
    area->verticalScrollBar()->setValue(bottom ? area->verticalScrollBar()->maximum() : 0);
  }
  static bool listed(MainWindow& w, const QString& path) {
    FileTreePanel* owner = panel(w, path);
    const QModelIndex index = owner ? owner->indexForPath(path) : QModelIndex();
    if (!index.isValid()) return false;
    owner->tree()->scrollTo(index);
    return !owner->tree()->visualRect(index).isEmpty();
  }
  static void click(MainWindow& w, const QString& path) {
    auto* tree = panel(w, path)->tree();
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, tree->visualRect(panel(w, path)->indexForPath(path)).center());
  }
  static void editBody(MainWindow& w) {
    auto* view = w.findChild<DocumentView*>();
    if (!view->revealText(QStringLiteral("body"))) qFatal("body text not found");
    QTest::keyClick(view, Qt::Key_Right);
    QTest::keyClicks(view, "LOCAL");
  }
  static QString draft(MainWindow& w) { QString text; w.splicePendingEdits(&text); return text; }
  // Drags `source` over the row of `onto` (below the last row when empty) and
  // drops it there, as the panel's own drag does. True when the drop was taken.
  static bool dropOn(MainWindow& w, const QString& source, const QString& onto,
                     const QString& format = FileTreePanel::moveMimeType()) {
    FileTreePanel* target = onto.isEmpty() ? panel(w) : panel(w, onto);
    QTreeView* tree = target->tree();
    QPoint position(20, tree->viewport()->height() - 4);
    if (!onto.isEmpty()) {
      const QModelIndex index = target->indexForPath(onto);
      if (!index.isValid()) qFatal("drop target is not listed");
      tree->scrollTo(index);
      position = tree->visualRect(index).center();
    }
    QMimeData data;
    data.setData(format, source.toUtf8());
    QDragEnterEvent enter(position, Qt::MoveAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tree->viewport(), &enter);
    QDragMoveEvent hover(position, Qt::MoveAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tree->viewport(), &hover);
    const bool accepted = hover.isAccepted();
    QDropEvent drop(QPointF(position), Qt::MoveAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tree->viewport(), &drop);
    return accepted && drop.isAccepted();
  }

 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid());
    QApplication::setQuitOnLastWindowClosed(false);
    // Answers each modal once: the button named by answers_ or answer_, otherwise Esc.
    connect(&dialogTimer_, &QTimer::timeout, this, [this] {
      for (auto* widget : QApplication::allWidgets()) {
        auto* dialog = qobject_cast<ModalDialog*>(widget);
        if (!dialog || !dialog->isVisible() || dialog->property("answered").toBool()) continue;
        dialog->setProperty("answered", true);
        QStringList labels;
        QPushButton* target = nullptr;
        const QString wanted = answers_.isEmpty() ? answer_ : answers_.takeFirst();
        for (auto* button : dialog->findChildren<QPushButton*>()) {
          labels << button->text();
          if (button->text() == wanted) target = button;
        }
        dialogs_ << labels.join(QLatin1Char('|'));
        if (target) target->click();
        else QTest::keyClick(dialog, Qt::Key_Escape);
      }
    });
    dialogTimer_.start(10);
    // Never the real recycle bin: deletions are recorded and carried out here.
    bridge::setDiskDeleterForTesting([this](const QString& path, bool permanent) {
      deletes_.append({path, permanent});
      if (notRecyclable_ && !permanent) return 1;
      const bool removed = QFileInfo(path).isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
      return removed ? 0 : static_cast<int>(0x80004005u);
    });
  }
  void cleanupTestCase() { bridge::setDiskDeleterForTesting({}); }
  void init() {
    dialogs_.clear();
    answer_.clear();
    answers_.clear();
    deletes_.clear();
    notRecyclable_ = false;
  }

  void pathsFromTheCoreCompareEqual() {
#ifdef Q_OS_WIN
    QVERIFY(FileTreePanel::samePath(QStringLiteral("\\\\?\\C:\\Notes\\a.md"), QStringLiteral("C:/Notes/a.md")));
#else
    QVERIFY(FileTreePanel::samePath(QStringLiteral("/home/u/Notes/./a.md"), QStringLiteral("/home/u/Notes/a.md")));
    QVERIFY(FileTreePanel::isInside(QStringLiteral("/home/u/Notes/sub/a.md"), QStringLiteral("/home/u/Notes")));
    QVERIFY(!FileTreePanel::isInside(QStringLiteral("/home/u/Notes2/a.md"), QStringLiteral("/home/u/Notes")));
#endif
    QVERIFY(FileTreePanel::isInside(QStringLiteral("C:/Notes/sub/a.md"), QStringLiteral("C:/Notes")));
    QVERIFY(!FileTreePanel::isInside(QStringLiteral("C:/Notes2/a.md"), QStringLiteral("C:/Notes")));
    QVERIFY(!FileTreePanel::isInside(QStringLiteral("C:/Notes"), QStringLiteral("C:/Notes")));
#ifdef Q_OS_WIN
    QVERIFY(FileTreePanel::samePath(QStringLiteral("c:/notes/A.md"), QStringLiteral("C:/Notes/a.md")));
#endif
  }

  void shortWindowsPathsMatchTheCoreSpelling() {
#ifndef Q_OS_WIN
    QSKIP("8.3 short names exist only on Windows");
#else
    QCOMPARE(FileTreePanel::expandedPath(QStringLiteral("C:\\Notes\\a.md")), QStringLiteral("C:/Notes/a.md"));
    const QString dir = folder();
    const QString longFolder = dir + QStringLiteral("/Long Folder Name");
    write(longFolder + "/note.md", "# Note\n\nbody\n");
    const std::wstring native = QDir::toNativeSeparators(longFolder).toStdWString();
    wchar_t buffer[4096];
    const DWORD length = GetShortPathNameW(native.c_str(), buffer, DWORD(sizeof(buffer) / sizeof(buffer[0])));
    const QString shortFolder =
        length > 0 ? FileTreePanel::normalizedPath(QString::fromWCharArray(buffer, int(length))) : QString();
    if (!shortFolder.contains(QLatin1Char('~'))) QSKIP("This volume does not generate 8.3 short names");
    QVERIFY(!FileTreePanel::samePath(shortFolder, longFolder));
    QVERIFY(FileTreePanel::samePath(FileTreePanel::expandedPath(shortFolder), longFolder));
    // A path that does not exist yet keeps its tail and expands the rest.
    QVERIFY(FileTreePanel::samePath(FileTreePanel::expandedPath(shortFolder + "/missing/new.md"),
                                    longFolder + "/missing/new.md"));

    MainWindow w; start(w);
    w.openFolder(shortFolder);
    QVERIFY2(FileTreePanel::samePath(panel(w)->rootPath(), longFolder), qPrintable(panel(w)->rootPath()));
    // The core reports the long spelling. With a short root the file would not
    // count as inside it, and the tree would jump to the file's own folder.
    w.openPath(shortFolder + "/note.md"); waitIdle(w);
    QVERIFY2(FileTreePanel::samePath(panel(w)->rootPath(), longFolder), qPrintable(panel(w)->rootPath()));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, longFolder + "/note.md"), 5000);
    QVERIFY(panel(w)->isCurrentIndex(panel(w)->indexForPath(longFolder + "/note.md")));
#endif
  }

  void oneToggleOpensTheSidebarWithFilesAndOutline() {
    MainWindow w; w.resize(1200, 700); w.show(); QTest::qWait(20);
    auto* sidebar = side(w);
    QVERIFY(sidebar);
    // Files and outline live in the one sidebar: no second panel, no second toggle.
    QCOMPARE(w.findChildren<OutlinePanel*>().size(), 1);
    QVERIFY(sidebar->isAncestorOf(w.findChild<OutlinePanel*>()));
    QVERIFY(sidebar->isAncestorOf(roots(w)));
    QToolButton* toggle = named(w.findChild<Toolbar*>(), QStringLiteral("侧边栏"));
    QVERIFY(toggle);
    QVERIFY(!named(w.findChild<Toolbar*>(), QStringLiteral("目录")));
    QVERIFY(toggle->isEnabled());
    QVERIFY(!sidebar->isVisible());

    toggle->click();
    QVERIFY(sidebar->isVisible());
    QVERIFY(toggle->isChecked());
    QVERIFY(!sidebar->isFloating());
    // The docked sidebar slides in from the window's edge, then settles at it.
    QVERIFY(sidebar->geometry().left() <= 0);
    QTRY_COMPARE_WITH_TIMEOUT(sidebar->geometry().left(), 0, 1000);
    QVERIFY(!sidebar->graphicsEffect());
    QCOMPARE(sidebar->currentTab(), SidePanel::Files);
    QVERIFY(named(sidebar, QStringLiteral("文件")));
    QToolButton* outlineTab = named(sidebar, QStringLiteral("大纲"));
    QVERIFY(outlineTab);
    // No document yet: the outline tab waits, and the file panel offers a folder.
    QVERIFY(!outlineTab->isEnabled());
    bool offered = false;
    for (auto* button : sidebar->findChildren<QPushButton*>()) {
      offered = offered || (button->isVisible() && button->text() == QStringLiteral("添加文件夹"));
    }
    QVERIFY(offered);

    // Below 1024 px it floats over the document and stays open.
    w.resize(900, 700);
    QTRY_VERIFY(sidebar->isFloating());
    QVERIFY(sidebar->isVisible());
    QVERIFY(toggle->isChecked());
    // It moves from its docked place to its floating one instead of jumping.
    QTRY_COMPARE_WITH_TIMEOUT(sidebar->geometry().topLeft(), QPoint(12, 8), 1000);
    QTRY_COMPARE_WITH_TIMEOUT(sidebar->width(), 248, 1000);
    QVERIFY(sidebar->graphicsEffect());
    w.resize(1200, 700);
    QTRY_VERIFY(!sidebar->isFloating());
    QVERIFY(sidebar->isVisible());
    QVERIFY(toggle->isChecked());
    QTRY_COMPARE_WITH_TIMEOUT(sidebar->width(), 232, 1000);
    toggle->click();
    QVERIFY(!sidebar->isVisible());
    QVERIFY(!toggle->isChecked());
  }

  void outlineTabShowsTheDocumentAndReleasesTheFileWatch() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# First\n\nbody\n\n## Second\n");
    MainWindow w; start(w);
    QToolButton* outlineTab = named(side(w), QStringLiteral("大纲"));
    QVERIFY(outlineTab);
    QVERIFY(!outlineTab->isEnabled());
    w.openPath(a); waitIdle(w);
    QVERIFY(outlineTab->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->findChild<QFileSystemModel*>(), 5000);

    outlineTab->click();
    QCOMPARE(side(w)->currentTab(), SidePanel::Outline);
    auto* outline = w.findChild<OutlinePanel*>();
    QTRY_VERIFY(outline->isVisible());
    QVERIFY(!panel(w)->isVisible());
    // A hidden file panel holds no directory watches.
    QVERIFY(!panel(w)->findChild<QFileSystemModel*>());
    const auto labels = [outline] {
      QStringList texts;
      for (auto* button : outline->findChildren<QPushButton*>()) if (button->isVisible()) texts << button->text();
      return texts;
    };
    QTRY_COMPARE(labels(), (QStringList{QStringLiteral("First"), QStringLiteral("Second")}));

    named(side(w), QStringLiteral("文件"))->click();
    QCOMPARE(side(w)->currentTab(), SidePanel::Files);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->findChild<QFileSystemModel*>(), 5000);
    w.toggleSidebar();
    QVERIFY(!side(w)->isVisible());
    QVERIFY(!panel(w)->findChild<QFileSystemModel*>());
  }

  void dockedSidebarTurnsRoundWhereItIs() {
    // With motion on, whatever the machine's setting (CI runners turn it off).
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restore = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# A\n\nbody\n");
    MainWindow w; w.resize(1200, 700); w.show(); w.activateWindow(); QTest::qWait(20);
    w.openPath(a); waitIdle(w);
    if (!side(w)->isVisible()) w.toggleSidebar();
    auto running = [&w]() -> QVariantAnimation* {
      for (auto* motion : w.findChildren<QVariantAnimation*>(QStringLiteral("sidebarMotion")))
        if (motion->state() == QAbstractAnimation::Running) return motion;
      return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(!running(), 1000);
    QVERIFY(!side(w)->isFloating());
    const int open = side(w)->width();
    // Closing, then told to open again part way: it opens from where it got
    // to, never from shut or from fully open.
    w.toggleSidebar();
    QVariantAnimation* closing = running();
    QVERIFY(closing);
    closing->setCurrentTime(60);
    auto* slot = w.findChild<QWidget*>(QStringLiteral("sidebarSlot"));
    QVERIFY(slot);
    const int reached = slot->width();
    QVERIFY2(reached > 0 && reached < open, qPrintable(QString::number(reached)));
    w.toggleSidebar();
    QVERIFY(running());
    QVERIFY(qAbs(slot->width() - reached) <= 1);
    QTRY_VERIFY_WITH_TIMEOUT(!running(), 1000);
    QVERIFY(side(w)->isVisible());
    QCOMPARE(side(w)->width(), open);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!w.findChild<QLabel*>(QStringLiteral("sidebarGhost")));
  }
  void floatingSidebarClosesWithEscapeOrAnOutsideClick() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# A\n\nbody\n");
    MainWindow w; w.resize(900, 700); w.show(); w.activateWindow(); QTest::qWait(20);
    w.openPath(a); waitIdle(w);
    w.toggleSidebar();
    QVERIFY(side(w)->isVisible());
    QVERIFY(side(w)->isFloating());
    QTest::keyClick(&w, Qt::Key_Escape);
    QVERIFY(!side(w)->isVisible());
    w.toggleSidebar();
    QVERIFY(side(w)->isVisible());
    auto* view = w.findChild<DocumentView*>();
    QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(view->viewport()->width() - 24, 24));
    QVERIFY(!side(w)->isVisible());
  }

  void openingAFileListsItsFolderWithoutNoise() {
    const QString dir = folder();
    write(dir + "/a.md", "# A\n\nbody\n");
    write(dir + "/b.markdown", "# B\n");
    write(dir + "/notes.txt", "x");
    write(dir + "/.hidden/x.md", "x");
    write(dir + "/sub/c.md", "# C\n");
    MainWindow w; start(w);
    w.openPath(dir + "/a.md"); waitIdle(w);
    QVERIFY2(FileTreePanel::samePath(panel(w)->rootPath(), dir), qPrintable(panel(w)->rootPath()));
    QTRY_COMPARE_WITH_TIMEOUT(panel(w)->visibleChildNames(dir),
                              (QStringList{QStringLiteral("sub"), QStringLiteral("a.md"), QStringLiteral("b.markdown")}), 5000);
    QVERIFY(panel(w)->isCurrentIndex(panel(w)->indexForPath(dir + "/a.md")));
  }

  // A folder name wider than the header is elided in the middle, like the
  // tree's names, instead of being cut off under the buttons.
  void longRootFolderNameIsElided() {
    const QString name = QStringLiteral("a-very-long-folder-name-that-cannot-fit-in-the-sidebar-header-end");
    const QString dir = files_.filePath(name);
    QVERIFY(QDir().mkpath(dir));
    write(dir + "/a.md", "# A\n");
    MainWindow w; start(w);
    w.openPath(dir + "/a.md"); waitIdle(w);
    auto* label = dynamic_cast<ElidedLabel*>(panel(w)->findChild<QLabel*>(QStringLiteral("fileTreeTitle")));
    QVERIFY(label);
    QCOMPARE(label->text(), name);
    const QString shown = label->displayedText();
    QVERIFY2(shown.contains(QChar(0x2026)), qPrintable(shown));
    QVERIFY(shown.startsWith(QStringLiteral("a-very")));
    QVERIFY(shown.endsWith(QStringLiteral("end")));
    QVERIFY(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width());
    QCOMPARE(label->toolTip(), QDir::toNativeSeparators(panel(w)->rootPath()));
  }

  void clickingSwitchesAndAnUnsavedDocumentKeepsItsTab() {
    const QString dir = folder();
    const QString a = dir + "/a.md", b = dir + "/b.md";
    write(a, "# A\n\nbody\n");
    write(b, "# B\n\nother\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    editBody(w);
    const QString local = draft(w);

    // Nothing is asked: the edited document stays in its tab, b opens in a new one.
    click(w, b); waitIdle(w);
    QCOMPARE(dialogs_.size(), 0);
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
    QVERIFY(!readAll(a).contains(QStringLiteral("LOCAL")));
    QVERIFY(panel(w)->isCurrentIndex(panel(w)->indexForPath(b)));
    // Switching documents keeps the sidebar open on the files.
    QVERIFY(side(w)->isVisible());
    QCOMPARE(side(w)->currentTab(), SidePanel::Files);

    // Clicking a shows its tab again, with the draft.
    click(w, a); waitIdle(w);
    QCOMPARE(dialogs_.size(), 0);
    QCOMPARE(w.currentTab(), 0);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(draft(w), local);
  }

  void renamingAnExpandedFolderKeepsTheSessionAndExpansion() {
    const QString dir = folder();
    const QString c = dir + "/sub/deep/c.md";
    write(c, "# C\n\nbody\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(c); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->isExpandedIndex(panel(w)->indexForPath(dir + "/sub/deep")), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, c), 5000);
    editBody(w);
    const QString local = draft(w);

    // Expanded folders are watched; Windows refuses to rename a watched folder.
    emit panel(w)->renameRequested(dir + "/sub", QStringLiteral("moved"));
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(QFileInfo::exists(dir + "/moved/deep/c.md"));
    QVERIFY(!QFileInfo::exists(dir + "/sub"));
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), dir + "/moved/deep/c.md"), qPrintable(w.documentPath()));
    QCOMPARE(draft(w), local);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->isExpandedIndex(panel(w)->indexForPath(dir + "/moved/deep")), 5000);
  }

  void inlineRenameCommitsWithEnterAndCancelsWithEscape() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# A\n\nbody\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    panel(w)->beginRename(a);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QLineEdit* editor = panel(w)->renameEditor();
    QCOMPARE(editor->text(), QStringLiteral("a.md"));
    QCOMPARE(editor->selectedText(), QStringLiteral("a"));
    editor->selectAll();
    QTest::keyClicks(editor, "alpha.md");
    QTest::keyClick(editor, Qt::Key_Return);
    QVERIFY(!panel(w)->renameEditor());
    // The rename may wait for work still running after the open (it is
    // queued, never dropped), as it does on slower macOS runners.
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir + "/alpha.md"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(FileTreePanel::samePath(w.documentPath(), dir + "/alpha.md"), 5000);
    QCOMPARE(dialogs_, QStringList());

    panel(w)->beginRename(dir + "/alpha.md");
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    editor = panel(w)->renameEditor();
    QTest::keyClicks(editor, "zzz");
    QTest::keyClick(editor, Qt::Key_Escape);
    QVERIFY(!panel(w)->renameEditor());
    QVERIFY(side(w)->isVisible());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), dir + "/alpha.md"));
    QVERIFY(QFileInfo::exists(dir + "/alpha.md"));
  }

  void newFileNeverReplacesAndOpensForNaming() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# A\n");
    write(dir + QStringLiteral("/未命名.md"), "keep");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    const QString created = dir + QStringLiteral("/未命名 2.md");
    QVERIFY(QFileInfo::exists(created));
    QCOMPARE(readAll(dir + QStringLiteral("/未命名.md")), QStringLiteral("keep"));
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), created), qPrintable(w.documentPath()));
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QCOMPARE(panel(w)->renameEditor()->text(), QStringLiteral("未命名 2.md"));
    QTest::keyClick(panel(w)->renameEditor(), Qt::Key_Escape);
    QVERIFY(!panel(w)->renameEditor());
  }

  void clickingOutlineHeadingKeepsDockedSidebarOpenAndClosesFloatingSidebar() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# First\n\n## Second\n\nbody\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    side(w)->setCurrentTab(SidePanel::Outline);
    QTRY_VERIFY_WITH_TIMEOUT(!side(w)->outline()->findChildren<QPushButton*>().isEmpty(), 5000);
    QVERIFY(!side(w)->isFloating());
    side(w)->outline()->findChildren<QPushButton*>().first()->click();
    QVERIFY(side(w)->isVisible());

    w.resize(700, 600);
    QCoreApplication::processEvents();
    if (!side(w)->isVisible()) emit w.findChild<Toolbar*>()->sidebarRequested();
    QVERIFY(side(w)->isVisible());
    QVERIFY(side(w)->isFloating());
    side(w)->setCurrentTab(SidePanel::Outline);
    QTRY_VERIFY_WITH_TIMEOUT(!side(w)->outline()->findChildren<QPushButton*>().isEmpty(), 5000);
    side(w)->outline()->findChildren<QPushButton*>().first()->click();
    QVERIFY(!side(w)->isVisible());
  }

  void preferredOutlineTabWaitsForDocumentAndRefreshesHeadingsOnOpen() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# Alpha\n\n## Beta\n");
    MainWindow w; start(w);
    side(w)->setCurrentTab(SidePanel::Outline);
    QCOMPARE(side(w)->preferredTab(), SidePanel::Outline);
    QCOMPARE(side(w)->currentTab(), SidePanel::Files);
    QVERIFY(side(w)->outline()->findChildren<QPushButton*>().isEmpty());

    w.openPath(a); waitIdle(w);
    QTRY_COMPARE_WITH_TIMEOUT(side(w)->currentTab(), SidePanel::Outline, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(side(w)->outline()->findChildren<QPushButton*>().size() >= 2, 5000);
  }

  void shortcutsToggleSidebarAndSwitchToFilesTab() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# Heading\n\nbody\n");
    MainWindow w;
    w.resize(1000, 700); w.show(); w.activateWindow(); QTest::qWait(20);
    w.openPath(a); waitIdle(w);
    QVERIFY(!side(w)->isVisible());

    QTest::keyClick(&w, Qt::Key_Backslash, Qt::ControlModifier);
    QVERIFY(side(w)->isVisible());
    side(w)->setCurrentTab(SidePanel::Outline);
    QCOMPARE(side(w)->currentTab(), SidePanel::Outline);

    QTest::keyClick(&w, Qt::Key_Backslash, Qt::ControlModifier);
    QVERIFY(!side(w)->isVisible());

    QTest::keyClick(&w, Qt::Key_R, Qt::ControlModifier | Qt::ShiftModifier);
    QVERIFY(side(w)->isVisible());
    QCOMPARE(side(w)->currentTab(), SidePanel::Files);
  }

  void renamingToExistingNameShowsErrorAndLeavesTreeSessionAndDiskUnchanged() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    const QString b = dir + "/b.md";
    write(a, "# A\n\nbody\n");
    write(b, "keep");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a) && listed(w, b), 5000);
    editBody(w);
    const QString local = draft(w);

    panel(w)->beginRename(a);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QLineEdit* editor = panel(w)->renameEditor();
    editor->selectAll();
    QTest::keyClicks(editor, "b.md");
    QTest::keyClick(editor, Qt::Key_Return);
    QCoreApplication::processEvents();

    QCOMPARE(dialogs_.size(), 1);
    QCOMPARE(readAll(b), QStringLiteral("keep"));
    QVERIFY(QFileInfo::exists(a));
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(draft(w), local);
    const QStringList names = panel(w)->visibleChildNames(dir);
    QVERIFY(names.contains(QStringLiteral("a.md")));
    QVERIFY(names.contains(QStringLiteral("b.md")));
  }

  void floatingSidebarClosesWhenActivatingFileAndKeepsOpenOnRenameEscape() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    const QString b = dir + "/b.md";
    write(a, "# A\n");
    write(b, "# B\n");
    MainWindow w;
    w.resize(900, 600);
    w.show();
    w.activateWindow();
    QTest::qWait(20);
    w.openFolder(dir);
    w.openPath(a);
    waitIdle(w);

    if (!side(w)->isVisible()) emit w.findChild<Toolbar*>()->sidebarRequested();
    QVERIFY(side(w)->isVisible());
    QVERIFY(side(w)->isFloating());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a) && listed(w, b), 5000);

    panel(w)->beginRename(a);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QTest::keyClick(panel(w)->renameEditor(), Qt::Key_Escape);
    QVERIFY(!panel(w)->renameEditor());
    QVERIFY(side(w)->isVisible());

    click(w, b);
    waitIdle(w);
    QVERIFY(!side(w)->isVisible());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
  }

  void openingAFileOutsideTheFolderSwitchesToItsFolder() {
    const QString dir = folder();
    const QString other = folder();
    write(dir + "/a.md", "# A\n\nbody\n");
    write(dir + "/sub/b.md", "# B\n");
    write(other + "/x.md", "# X\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(dir + "/a.md"); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, dir + "/a.md"), 5000);
    // Inside the open folder, even in a subfolder: the folder stays.
    w.openPath(dir + "/sub/b.md"); waitIdle(w);
    QVERIFY2(FileTreePanel::samePath(panel(w)->rootPath(), dir), qPrintable(panel(w)->rootPath()));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, dir + "/sub/b.md"), 5000);
    // Ctrl+O, a drop or another window opens a file elsewhere: its folder is
    // listed too, as a temporary section after the remembered folder.
    w.openPath(other + "/x.md"); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), other + "/x.md"));
    QCOMPARE(roots(w)->roots().size(), 2);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), dir));
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(1), other));
    QCOMPARE(roots(w)->rememberedRoots().size(), 1);
    QVERIFY(panel(w, other + "/x.md")->isTemporary());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, other + "/x.md"), 5000);
    QVERIFY(panel(w, other + "/x.md")->isCurrentIndex(panel(w, other + "/x.md")->indexForPath(other + "/x.md")));
    QVERIFY(FileTreePanel::samePath(roots(w)->activeRoot(), other));
    // Back in the remembered folder: it is the active one again.
    w.toggleSidebar();
    QVERIFY(!side(w)->isVisible());
    w.openPath(dir + "/a.md"); waitIdle(w);
    QVERIFY2(FileTreePanel::samePath(roots(w)->activeRoot(), dir), qPrintable(roots(w)->activeRoot()));
    // A third folder takes the temporary section's place.
    const QString third = folder();
    write(third + "/y.md", "# Y\n");
    w.openPath(third + "/y.md"); waitIdle(w);
    QCOMPARE(roots(w)->roots().size(), 2);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(1), third));
  }

  void severalFoldersAreListedAndRemembered() {
    const QString a = folder();
    const QString b = folder();
    write(a + "/one.md", "# One\n");
    write(a + "/sub/inner.md", "# Inner\n");
    write(b + "/two.md", "# Two\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    QCOMPARE(roots(w)->roots().size(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a + "/one.md") && listed(w, b + "/two.md"), 5000);
    // Already there, inside one, or around one: refused, nothing changes.
    w.openFolder(a);
    w.openFolder(a + "/sub");
    QCOMPARE(roots(w)->roots().size(), 2);
    // Clicking opens in the folder it belongs to; [[links]] use that folder.
    click(w, b + "/two.md"); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b + "/two.md"));
    QVERIFY(FileTreePanel::samePath(roots(w)->activeRoot(), b));
    // Reordered, folded and removed from the sidebar: the files stay.
    roots(w)->moveRoot(b, -1);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), b));
    panel(w, a + "/one.md")->setCollapsed(true);
    QVERIFY(!panel(w, a + "/one.md")->tree()->isVisible());
    roots(w)->removeRoot(a);
    QCOMPARE(roots(w)->roots().size(), 1);
    QVERIFY(QFileInfo::exists(a + "/one.md"));
    // An entry dragged onto another folder moves there.
    roots(w)->addRoot(a);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a + "/one.md"), 5000);
    QVERIFY(dropOn(w, b + "/two.md", a + "/sub"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(a + "/sub/two.md"), 5000);
  }

  void abandonedNewFilesAreRemovedAndNamedOrWrittenOnesKept() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    write(a, "# A\n\nbody\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    const auto untitled = [dir] { return QDir(dir).entryList({QStringLiteral("未命名*.md")}, QDir::Files); };

    // Created, opened and left empty: switching away removes it again.
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    const QString first = dir + QStringLiteral("/未命名.md");
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), first), qPrintable(w.documentPath()));
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QTest::keyClick(panel(w)->renameEditor(), Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    click(w, a); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(untitled(), QStringList());

    // Content in it, even written from outside, is never removed.
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), first));
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QTest::keyClick(panel(w)->renameEditor(), Qt::Key_Escape);
    write(first, "external");
    click(w, a); waitIdle(w);
    QCOMPARE(readAll(first), QStringLiteral("external"));

    // Named in the tree: the user's file, kept even while empty.
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    const QString second = dir + QStringLiteral("/未命名 2.md");
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), second), qPrintable(w.documentPath()));
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QLineEdit* editor = panel(w)->renameEditor();
    editor->selectAll();
    QTest::keyClicks(editor, "named.md");
    QTest::keyClick(editor, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir + "/named.md"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    click(w, a); waitIdle(w);
    QVERIFY(QFileInfo::exists(dir + "/named.md"));

    // Closing the window with an untouched new file removes it as well.
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), second));
    QVERIFY(w.close());
    QVERIFY(!QFileInfo::exists(second));
    QVERIFY(QFileInfo::exists(first));
    QVERIFY(QFileInfo::exists(dir + "/named.md"));
  }

  void treeRenamesWaitForBusyWorkAndReportErrorsAfterIt() {
    const QString dir = folder();
    const QString a = dir + "/a.md", b = dir + "/b.md", c = dir + "/c.md", d = dir + "/d.md";
    write(a, "# A\n");
    write(b, "# B\n");
    write(c, "# C\n");
    write(d, "# D\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.openPath(c);
    QVERIFY(w.isAsyncBusy());
    // Typed while an open is still running: kept and retried, not dropped as busy.
    emit panel(w)->renameRequested(b, QStringLiteral("b2.md"));
    emit panel(w)->renameRequested(d, QStringLiteral("c.md"));
    QVERIFY(QFileInfo::exists(b));
    QCOMPARE(dialogs_, QStringList());
    waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir + "/b2.md"), 5000);
    QVERIFY(!QFileInfo::exists(b));
    // The clash is reported once the open has finished, not swallowed.
    QTRY_COMPARE_WITH_TIMEOUT(dialogs_.size(), 1, 5000);
    QVERIFY(QFileInfo::exists(d));
    QCOMPARE(readAll(c), QStringLiteral("# C\n"));
    QVERIFY(FileTreePanel::samePath(w.documentPath(), c));
  }

  void severalFoldersComeBackAfterARestart() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString a = folder();
    const QString b = folder();
    const QString outside = folder();
    write(outside + "/o.md", "# O\n");
    {
      MainWindow w;
      w.restoreWorkspace();
      w.openFolder(a);
      w.openFolder(b);
      // A temporary section is not remembered.
      w.openPath(outside + "/o.md"); waitIdle(w);
      QCOMPARE(roots(w)->roots().size(), 3);
    }
    {
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("sidebar/folders/size")).toInt(), 2);
      QVERIFY(FileTreePanel::samePath(settings.value(QStringLiteral("sidebar/root")).toString(), a));
    }
    MainWindow w;
    w.restoreWorkspace();
    QCOMPARE(roots(w)->roots().size(), 2);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), a));
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(1), b));
  }

  // Restoring the saved folders writes nothing back: the sidebar's saved
  // visibility and tab are read as they were saved.
  void restartKeepsTheSidebarsVisibilityAndTab() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString a = folder();
    const QString b = folder();
    const QString c = folder();
    {
      QSettings settings;
      settings.beginWriteArray(QStringLiteral("sidebar/folders"), 3);
      const QStringList folders{a, b, c};
      for (int i = 0; i < folders.size(); ++i) {
        settings.setArrayIndex(i);
        app_settings::saveFolder(settings, QStringLiteral("path"), folders.at(i));
      }
      settings.endArray();
      app_settings::saveFolder(settings, QStringLiteral("sidebar/root"), a);
      settings.setValue(QStringLiteral("sidebar/visible"), true);
      settings.setValue(QStringLiteral("sidebar/tab"), QStringLiteral("outline"));
      settings.sync();
    }
    MainWindow w;
    w.restoreWorkspace();
    {
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("sidebar/visible")).toBool(), true);
      QCOMPARE(settings.value(QStringLiteral("sidebar/tab")).toString(), QStringLiteral("outline"));
      QCOMPARE(settings.value(QStringLiteral("sidebar/folders/size")).toInt(), 3);
    }
    QCOMPARE(roots(w)->roots().size(), 3);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(2), c));
    QCOMPARE(side(w)->preferredTab(), SidePanel::Outline);
    w.resize(1200, 700);
    w.show();
    QTRY_VERIFY(side(w)->isVisible());
  }

  // Each folder shown has its own link index, the temporary one too: it goes
  // with its section. A folder that cannot be added leaves the sections alone.
  void temporaryFolderIndexesFollowTheirSectionAndFailedAddsChangeNothing() {
    const auto indexRoots = [](MainWindow& w) {
      QStringList list;
      for (auto* index : w.findChildren<WikiIndex*>(Qt::FindDirectChildrenOnly))
        if (!index->root().isEmpty()) list << FileTreePanel::normalizedPath(index->root());
      return list;
    };
    const auto indexed = [&](MainWindow& w, const QString& root) {
      for (const QString& path : indexRoots(w))
        if (FileTreePanel::samePath(path, root)) return true;
      return false;
    };
    const QString base = folder();
    const QString kept = base + "/kept";
    const QString one = base + "/one";
    const QString two = base + "/two";
    write(kept + "/k.md", "# K\n");
    write(one + "/1.md", "# 1\n");
    write(two + "/2.md", "# 2\n");
    MainWindow w; start(w);
    w.openFolder(kept);
    w.openPath(one + "/1.md"); waitIdle(w);
    QVERIFY(panel(w, one + "/1.md")->isTemporary());
    QTRY_VERIFY(indexed(w, one) && indexed(w, kept));
    // Replaced by the next temporary folder: its index goes too.
    w.openPath(two + "/2.md"); waitIdle(w);
    QCOMPARE(roots(w)->roots().size(), 2);
    QTRY_VERIFY(indexed(w, two) && !indexed(w, one));
    QTRY_COMPARE(indexRoots(w).size(), 2);
    // Kept: still listed and indexed, now remembered.
    roots(w)->keepRoot(two);
    QVERIFY(!panel(w, two + "/2.md")->isTemporary());
    QCOMPARE(roots(w)->rememberedRoots().size(), 2);
    QVERIFY(indexed(w, two));
    // Removed from the sidebar while another folder's document is open.
    w.openPath(one + "/1.md"); waitIdle(w);
    QVERIFY(panel(w, one + "/1.md")->isTemporary());
    w.openPath(kept + "/k.md"); waitIdle(w);
    QTRY_VERIFY(indexed(w, one));
    roots(w)->removeRoot(one);
    QCOMPARE(roots(w)->roots().size(), 2);
    QTRY_VERIFY(!indexed(w, one));
    QTRY_COMPARE(indexRoots(w).size(), 2);

    // A folder around the temporary one and a remembered one is refused, and
    // the temporary section stays, wherever it is in the list.
    roots(w)->removeRoot(two);
    w.openPath(one + "/1.md"); waitIdle(w);
    QVERIFY(panel(w, one + "/1.md")->isTemporary());
    roots(w)->moveRoot(one, -1);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), one));
    QCOMPARE(roots(w)->rememberedRoots().size(), 1);
    QString other;
    QCOMPARE(roots(w)->addRoot(base, true, &other), RootsPanel::AddResult::Contains);
    QVERIFY2(FileTreePanel::samePath(other, kept), qPrintable(other));
    QCOMPARE(roots(w)->roots().size(), 2);
    QVERIFY(roots(w)->panelFor(one + "/1.md") && roots(w)->panelFor(one + "/1.md")->isTemporary());
    QVERIFY(indexed(w, one));
#ifndef Q_OS_WIN
    // A link to a folder in the sidebar, or into one, is the same folder.
    QVERIFY(QFile::link(kept, base + "/alias"));
    QCOMPARE(roots(w)->addRoot(base + "/alias"), RootsPanel::AddResult::Exists);
    QDir().mkpath(kept + "/sub");
    QVERIFY(QFile::link(kept + "/sub", files_.filePath(QStringLiteral("alias-sub%1").arg(sequence_))));
    QCOMPARE(roots(w)->addRoot(files_.filePath(QStringLiteral("alias-sub%1").arg(sequence_))),
             RootsPanel::AddResult::Inside);
    QCOMPARE(roots(w)->roots().size(), 2);
    QVERIFY(QFile::remove(base + "/alias"));
#endif
    // A file in a folder around a remembered one: sections never nest, so no
    // section lists it, and no unrelated temporary section is left behind.
    write(base + "/readme.md", "# R\n");
    w.openPath(base + "/readme.md"); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), base + "/readme.md"));
    QCOMPARE(roots(w)->roots().size(), 1);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), kept));
    QTRY_VERIFY(!indexed(w, one));
  }

  // A folded section opens for a new file's name field and for a reveal.
  void foldedSectionsOpenForANewFileAndAReveal() {
    const QString a = folder();
    const QString b = folder();
    write(a + "/x.md", "# X\n");
    write(b + "/y.md", "# Y\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    FileTreePanel* section = panel(w, b + "/y.md");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b + "/y.md"), 5000);
    section->setCollapsed(true);
    QVERIFY(!section->tree()->isVisible());
    // New from the section's header: it opens and the field is usable.
    // (Its button shows while the mouse is over the folder's row.)
    QToolButton* create = named(section, QStringLiteral("新建"));
    QVERIFY(create);
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(create->parentWidget(), &enter);
    QVERIFY(create->isVisible());
    create->click();
    QTRY_VERIFY_WITH_TIMEOUT(section->renameEditor() && section->renameEditor()->isVisible(), 5000);
    QVERIFY(!section->isCollapsed());
    QVERIFY(section->tree()->isVisible());
    QLineEdit* editor = section->renameEditor();
    // Seen once the sidebar has slid in.
    QTRY_VERIFY(!editor->visibleRegion().isEmpty());
    editor->selectAll();
    QTest::keyClicks(editor, "fresh.md");
    QTest::keyClick(editor, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(b + "/fresh.md"), 5000);
    waitIdle(w);
    // Folded again, then a document in it opens elsewhere: listed and shown.
    w.openPath(a + "/x.md"); waitIdle(w);
    section->setCollapsed(true);
    w.openPath(b + "/y.md"); waitIdle(w);
    QTRY_VERIFY(!section->isCollapsed());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b + "/y.md"), 5000);
    QVERIFY(section->isCurrentIndex(section->indexForPath(b + "/y.md")));
    // And a rename asked for while it is folded.
    section->setCollapsed(true);
    roots(w)->beginRename(b + "/y.md");
    QTRY_VERIFY_WITH_TIMEOUT(section->renameEditor() && section->renameEditor()->isVisible(), 5000);
    QVERIFY(!section->isCollapsed());
    QTest::keyClick(section->renameEditor(), Qt::Key_Escape);
    QVERIFY(!section->renameEditor());
    // Focus on a folded section lands on its caret and leaves it folded.
    section->setCollapsed(true);
    roots(w)->focusTree();
    QVERIFY(section->isCollapsed());
  }

  void anOlderSingleFolderSettingStillOpens() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString a = folder();
    {
      QSettings settings;
      settings.setValue(QStringLiteral("sidebar/root"), a);
      settings.sync();
    }
    MainWindow w;
    w.restoreWorkspace();
    QCOMPARE(roots(w)->roots().size(), 1);
    QVERIFY(FileTreePanel::samePath(roots(w)->roots().at(0), a));
  }

  void rememberedSidebarOpensOnlyWhereItDocks() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    {
      QSettings settings;
      settings.setValue(QStringLiteral("sidebar/visible"), true);
      settings.sync();
    }
    {
      // Decided after show: a window that ends up wide gets its sidebar back.
      MainWindow w;
      w.restoreWorkspace();
      w.resize(1200, 700);
      w.show();
      QTRY_VERIFY(side(w)->isVisible());
      QVERIFY(!side(w)->isFloating());
      QVERIFY(named(w.findChild<Toolbar*>(), QStringLiteral("侧边栏"))->isChecked());
    }
    {
      // Too narrow to dock: it stays closed instead of covering the document.
      MainWindow w;
      w.restoreWorkspace();
      w.resize(900, 700);
      w.show();
      QTest::qWait(50);
      QVERIFY(!side(w)->isVisible());
      QVERIFY(!named(w.findChild<Toolbar*>(), QStringLiteral("侧边栏"))->isChecked());
    }
  }

  void portableMarkerKeepsSettingsBesideTheProgram() {
    const auto reset = qScopeGuard([] { app_settings::configure(QString()); });
    const QString stick = folder();
    const QString program = QDir(stick).filePath(QStringLiteral("Vellora"));
    QVERIFY(QDir().mkpath(program));
    const QString ini = QDir(program).filePath(QStringLiteral("Vellora.ini"));

    // Without the marker the copy keeps the per-user store and writes nothing here.
    app_settings::configure(program);
    QVERIFY(!app_settings::isPortable());
    QVERIFY(!QFileInfo::exists(ini));

    write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
    app_settings::configure(program);
    QVERIFY(app_settings::isPortable());
    QVERIFY(FileTreePanel::samePath(app_settings::iniPath(), ini));

    const QString notes = QDir(program).filePath(QStringLiteral("笔记"));
    write(QDir(notes).filePath(QStringLiteral("a.md")), "# a\n");
    {
      MainWindow w;
      w.restoreWorkspace();
      w.openFolder(notes);
    }
    {
      // Stored relative to the program, and as written for a program that moves.
      QSettings stored(ini, QSettings::IniFormat);
      QCOMPARE(stored.value(QStringLiteral("sidebar/rootRelative")).toString(), QStringLiteral("笔记"));
      QVERIFY(FileTreePanel::samePath(stored.value(QStringLiteral("sidebar/root")).toString(), notes));
      QVERIFY(stored.value(QStringLiteral("sidebar/visible")).toBool());
    }

    // The whole folder moves, as a stick does when it gets another drive letter.
    const QString moved = QDir(stick).filePath(QStringLiteral("Moved"));
    QVERIFY(QDir().rename(program, moved));
    app_settings::configure(moved);
    QVERIFY(app_settings::isPortable());
    MainWindow w;
    w.restoreWorkspace();
    QVERIFY(FileTreePanel::samePath(panel(w)->rootPath(), QDir(moved).filePath(QStringLiteral("笔记"))));
  }

  void portableSettingsFindTheFolderAfterTheProgramMovesOnItsDrive() {
    const auto reset = qScopeGuard([] { app_settings::configure(QString()); });
    const QString disk = folder();
    const QString program = QDir(disk).filePath(QStringLiteral("Vellora"));
    const QString notes = QDir(disk).filePath(QStringLiteral("Notes"));
    QVERIFY(QDir().mkpath(program));
    write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
    write(QDir(notes).filePath(QStringLiteral("a.md")), "# a\n");
    app_settings::configure(program);
    QVERIFY(app_settings::isPortable());
    {
      MainWindow w;
      w.restoreWorkspace();
      w.openFolder(notes);
    }
    {
      QSettings stored(QDir(program).filePath(QStringLiteral("Vellora.ini")), QSettings::IniFormat);
      QCOMPARE(stored.value(QStringLiteral("sidebar/rootRelative")).toString(), QStringLiteral("../Notes"));
    }
    // Deeper on the same drive: "../Notes" now misses, the folder as written does not.
    const QString apps = QDir(disk).filePath(QStringLiteral("apps"));
    QVERIFY(QDir().mkpath(apps));
    const QString moved = QDir(apps).filePath(QStringLiteral("Vellora"));
    QVERIFY(QDir().rename(program, moved));
    app_settings::configure(moved);
    QVERIFY(app_settings::isPortable());
    MainWindow w;
    w.restoreWorkspace();
    QVERIFY2(FileTreePanel::samePath(panel(w)->rootPath(), notes), qPrintable(panel(w)->rootPath()));
  }

  void portableMarkerFallsBackWhenSettingsCannotBeSaved() {
    const auto reset = qScopeGuard([] { app_settings::configure(QString()); });
    {
      const QString program = folder();
      write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
      // Something that is not a writable file already holds the name.
      QVERIFY(QDir(program).mkdir(QStringLiteral("Vellora.ini")));
      app_settings::configure(program);
      QVERIFY(!app_settings::isPortable());
      QVERIFY(app_settings::iniPath().isEmpty());
    }
    {
      const QString program = folder();
      write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
      const QString ini = QDir(program).filePath(QStringLiteral("Vellora.ini"));
      write(ini, "[sidebar]\nvisible=true\n");
      QVERIFY(QFile::setPermissions(ini, QFileDevice::ReadOwner | QFileDevice::ReadUser));
      const auto writable = qScopeGuard([ini] {
        QFile::setPermissions(ini, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser);
      });
      app_settings::configure(program);
      QVERIFY(!app_settings::isPortable());
      QCOMPARE(readAll(ini), QStringLiteral("[sidebar]\nvisible=true\n"));
    }
  }

  void portableSettingsKeepOtherDrivesAndSharesAbsolute() {
    const auto reset = qScopeGuard([] { app_settings::configure(QString()); });
    const QString program = folder();
    // Outside portable mode every path is stored exactly as written.
    QCOMPARE(app_settings::storePath(program), program);
    write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
    app_settings::configure(program);
    QVERIFY(app_settings::isPortable());
#ifdef Q_OS_WIN
    // Drive letters and UNC shares exist only on Windows.
    const QChar drive = program.at(0).toUpper();
    const QString other = QStringLiteral("%1:/notes").arg(drive == QLatin1Char('Z') ? QLatin1Char('Y') : QLatin1Char('Z'));
    QCOMPARE(app_settings::storePath(other), other);
    QCOMPARE(app_settings::resolvePath(other), other);
    const QString share = QStringLiteral("//server/share/notes");
    QCOMPARE(app_settings::storePath(share), share);
    QCOMPARE(app_settings::resolvePath(share), share);
#endif
    QCOMPARE(app_settings::storePath(program), QStringLiteral("."));
    QVERIFY(FileTreePanel::samePath(app_settings::resolvePath(QStringLiteral(".")), program));
    QVERIFY(FileTreePanel::samePath(app_settings::resolvePath(app_settings::storePath(QDir(program).filePath(QStringLiteral("../sibling")))),
                                    QDir::cleanPath(QDir(program).filePath(QStringLiteral("../sibling")))));
  }

  void openRowIsOneFullWidthStripWithoutFocusRing() {
    const QString dir = folder();
    const QString deep = dir + "/sub/deep.md";
    write(dir + "/a.md", "# A\n");
    write(deep, "# Deep\n\nbody\n");
    MainWindow w; start(w);
    // Open the parent first: opening the file alone would make sub/ the root
    // and list deep.md at the top level, with no indentation to check.
    w.openFolder(dir);
    w.openPath(deep); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(panel(w)->rootPath(), dir));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, deep), 5000);
    QTreeView* tree = panel(w)->tree();
    const QModelIndex index = panel(w)->indexForPath(deep);
    QVERIFY(panel(w)->isCurrentIndex(index));
    // Keyboard focus on the open row: the case that used to draw a ring.
    tree->setFocus(Qt::OtherFocusReason);
    tree->setCurrentIndex(index);
    QTRY_VERIFY(tree->hasFocus());
    QTest::qWait(30);
    const QRect item = tree->visualRect(index);
    // Nested one level below the root: the item starts after two indentation steps.
    QVERIFY2(item.left() >= 20, qPrintable(QString::number(item.left())));
    const QImage image = tree->viewport()->grab().toImage();
    const qreal ratio = image.devicePixelRatio();
    const auto at = [&](int x, int y) { return image.pixelColor(qRound(x * ratio), qRound(y * ratio)); };
    const auto sameColour = [](const QColor& a, const QColor& b) {
      return qAbs(a.red() - b.red()) <= 4 && qAbs(a.green() - b.green()) <= 4 && qAbs(a.blue() - b.blue()) <= 4 &&
             qAbs(a.alpha() - b.alpha()) <= 4;
    };
    const int y = item.top() + 4;
    // The open row uses the same selected tint as the settings categories.
    // The viewport is transparent over the sidebar, so the grab holds the tint itself.
    const QColor strip = theme::pressed();
    for (const int x : {4, item.left() / 2, item.left() - 2, item.left() + 2, tree->viewport()->width() - 12}) {
      QVERIFY2(sameColour(at(x, y), strip), qPrintable(QStringLiteral("x=%1 %2").arg(x).arg(at(x, y).name())));
    }
    // No focus ring anywhere on the row.
    const QColor ring = theme::focusRing();
    for (int yy = item.top(); yy <= item.bottom(); ++yy) {
      for (int x = 0; x < tree->viewport()->width(); ++x) {
        QVERIFY2(!sameColour(at(x, yy), ring), qPrintable(QStringLiteral("ring at %1,%2").arg(x).arg(yy)));
      }
    }
    // Another row under keyboard focus shows only the lighter hover tint, never the selected strip.
    const QModelIndex other = panel(w)->indexForPath(dir + "/a.md");
    QVERIFY(other.isValid());
    tree->setCurrentIndex(other);
    QTest::qWait(30);
    const QImage after = tree->viewport()->grab().toImage();
    const QRect otherRect = tree->visualRect(other);
    const QColor otherTint = after.pixelColor(qRound(4 * ratio), qRound((otherRect.top() + 4) * ratio));
    QVERIFY2(!sameColour(otherTint, strip), qPrintable(otherTint.name()));
    QVERIFY(sameColour(after.pixelColor(qRound(4 * ratio), qRound(y * ratio)), strip));
  }

  void renameFieldCancelsWhenItsRowIsHiddenAndSurvivesScrolling() {
    const QString dir = folder();
    const QString nested = dir + "/sub/nested.md";
    write(nested, "# N\n");
    for (int i = 0; i < 40; ++i) write(dir + QStringLiteral("/f%1.md").arg(i, 2, 10, QLatin1Char('0')), "# F\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTreeView* tree = panel(w)->tree();

    // Collapsing the folder hides the row: the field goes and nothing is renamed.
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->indexForPath(dir + "/sub").isValid(), 5000);
    tree->expand(panel(w)->indexForPath(dir + "/sub"));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, nested), 5000);
    panel(w)->beginRename(nested);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QLineEdit* editor = panel(w)->renameEditor();
    editor->selectAll();
    QTest::keyClicks(editor, "renamed.md");
    tree->collapse(panel(w)->indexForPath(dir + "/sub"));
    QTRY_VERIFY(!panel(w)->renameEditor());
    QTest::qWait(50);
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(QFileInfo::exists(nested));
    QVERIFY(!QFileInfo::exists(dir + "/sub/renamed.md"));
    // Focus returns to the list, not to nowhere (only checkable in an active window).
    if (w.isActiveWindow()) QVERIFY(tree->hasFocus());

    // Scrolling the row away keeps the field and what was typed.
    const QString first = dir + "/f00.md";
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, first), 5000);
    scrollSidebar(w, false);
    panel(w)->beginRename(first);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    editor = panel(w)->renameEditor();
    editor->selectAll();
    QTest::keyClicks(editor, "kept.md");
    auto* bar = w.findChild<QScrollArea*>(QStringLiteral("rootsScroll"))->verticalScrollBar();
    QTRY_VERIFY(bar->maximum() > 0);
    QTRY_VERIFY(panel(w)->renameEditor() == editor && !editor->visibleRegion().isEmpty());
    scrollSidebar(w, true);
    QTRY_VERIFY(panel(w)->renameEditor() == editor && editor->visibleRegion().isEmpty());
    QCOMPARE(panel(w)->renameEditor(), editor);
    QCOMPARE(editor->text(), QStringLiteral("kept.md"));
    QVERIFY(QFileInfo::exists(first));
    scrollSidebar(w, false);
    QTRY_VERIFY(panel(w)->renameEditor() == editor && !editor->visibleRegion().isEmpty());
    QVERIFY(editor->isVisible());
    QTest::keyClick(editor, Qt::Key_Return);
    QVERIFY(!panel(w)->renameEditor());
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(QFileInfo::exists(dir + "/kept.md"));
    QVERIFY(!QFileInfo::exists(first));
  }

  void deletingAsksEveryTimeAndMovesTheFileToTheRecycleBin() {
    const QString dir = folder();
    const QString a = dir + "/a.md", b = dir + "/b.md";
    write(a, "# A\n\nbody\n");
    write(b, "# B\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    QTreeView* tree = panel(w)->tree();
    tree->setCurrentIndex(panel(w)->indexForPath(b));

    // Cancelled: nothing reaches the shell.
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.first().contains(QStringLiteral("删除")), qPrintable(dialogs_.first()));
    QVERIFY(dialogs_.first().contains(QStringLiteral("取消")));
    QTest::qWait(50);
    QVERIFY(deletes_.isEmpty());
    QVERIFY(QFileInfo::exists(b));

    answer_ = QStringLiteral("删除");
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY(!QFileInfo::exists(b));
    QCOMPARE(dialogs_.size(), 2);
    QCOMPARE(deletes_.size(), 1);
    QVERIFY2(FileTreePanel::samePath(deletes_.first().first, b), qPrintable(deletes_.first().first));
    QVERIFY(!deletes_.first().second);
    // Another file was deleted: the open document stays as it was.
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QVERIFY(side(w)->isVisible());
    QTRY_VERIFY(!panel(w)->indexForPath(b).isValid());
  }

  void deletingTheOpenDocumentWarnsAboutUnsavedChangesAndCloses() {
    const QString dir = folder();
    const QString a = dir + "/a.md", b = dir + "/b.md";
    write(a, "# A\n\nbody\n");
    write(b, "# B\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    editBody(w);
    QTreeView* tree = panel(w)->tree();
    tree->setCurrentIndex(panel(w)->indexForPath(a));
    answer_ = QStringLiteral("放弃更改并删除");
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY(!QFileInfo::exists(a));
    QCOMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.first().contains(QStringLiteral("放弃更改并删除")), qPrintable(dialogs_.first()));
    QVERIFY(w.documentPath().isEmpty());
    QVERIFY(!bridge::sessionMatches(a).value("matches").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    // The discarded draft went with the file: closing asks nothing, writes nothing.
    QVERIFY(w.close());
    QCOMPARE(dialogs_.size(), 1);
    QVERIFY(!QFileInfo::exists(a));
  }

  void unrecyclableEntriesAskAgainBeforeDeletingPermanently() {
    const QString dir = folder();
    const QString notes = dir + "/notes";
    write(notes + "/x.md", "# X\n");
    write(notes + "/picture.png", "png");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, notes), 5000);
    QTreeView* tree = panel(w)->tree();
    notRecyclable_ = true;

    // Confirmed once, then the permanent deletion is declined: all of it stays.
    tree->setCurrentIndex(panel(w)->indexForPath(notes));
    answers_ = {QStringLiteral("删除")};
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_COMPARE(dialogs_.size(), 2);
    QVERIFY2(!dialogs_.at(0).contains(QStringLiteral("永久删除")), qPrintable(dialogs_.at(0)));
    QVERIFY2(dialogs_.at(1).contains(QStringLiteral("永久删除")), qPrintable(dialogs_.at(1)));
    QTest::qWait(50);
    QCOMPARE(deletes_.size(), 1);
    QVERIFY(!deletes_.at(0).second);
    QVERIFY(QFileInfo::exists(notes + "/x.md"));
    QVERIFY(QFileInfo::exists(notes + "/picture.png"));

    QTRY_VERIFY_WITH_TIMEOUT(listed(w, notes), 5000);
    tree->setCurrentIndex(panel(w)->indexForPath(notes));
    answers_ = {QStringLiteral("删除"), QStringLiteral("永久删除")};
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY(!QFileInfo::exists(notes));
    QCOMPARE(dialogs_.size(), 4);
    QCOMPARE(deletes_.size(), 3);
    QVERIFY(!deletes_.at(1).second);
    QVERIFY(deletes_.at(2).second);
    // The panel watches its folder again after a folder was deleted.
    write(dir + "/after.md", "# After\n");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, dir + "/after.md"), 5000);
  }

  void deletingAFolderClosesTheDocumentInsideIt() {
    const QString dir = folder();
    const QString inner = dir + "/sub/inner.md", keep = dir + "/keep.md";
    write(inner, "# Inner\n");
    write(keep, "# Keep\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(inner); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), inner));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, dir + "/sub"), 5000);
    QTreeView* tree = panel(w)->tree();
    tree->setCurrentIndex(panel(w)->indexForPath(dir + "/sub"));
    answer_ = QStringLiteral("删除");
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY(!QFileInfo::exists(dir + "/sub"));
    QCOMPARE(dialogs_.size(), 1);
    QCOMPARE(deletes_.size(), 1);
    QVERIFY(w.documentPath().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, keep), 5000);
    QVERIFY(QFileInfo::exists(keep));
  }

  void draggingAFileOntoAFolderMovesItAndKeepsTheDraft() {
    const QString dir = folder();
    const QString a = dir + "/a.md", b = dir + "/b.md", sub = dir + "/sub";
    write(a, "# A\n\nbody\n");
    write(b, "# B\n");
    write(sub + "/x.md", "# X\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    editBody(w);
    const QString local = draft(w);

    QVERIFY(dropOn(w, a, sub));
    QTRY_VERIFY(QFileInfo::exists(sub + "/a.md"));
    QVERIFY(!QFileInfo::exists(a));
    QCOMPARE(dialogs_, QStringList());
    // The open document followed without reopening: same draft, new session path.
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), sub + "/a.md"), qPrintable(w.documentPath()));
    QCOMPARE(draft(w), local);
    QVERIFY(bridge::sessionMatches(w.documentPath()).value("matches").toBool());

    // Dropped on a file row: it goes into that file's folder.
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub + "/x.md"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    QVERIFY(dropOn(w, b, sub + "/x.md"));
    QTRY_VERIFY(QFileInfo::exists(sub + "/b.md"));
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), sub + "/a.md"));
  }

  void dropsIntoTheSameFolderOrBelowThemselvesAreRefused() {
    const QString dir = folder();
    const QString notes = dir + "/notes", top = dir + "/top.md";
    write(notes + "/inner/i.md", "# I\n");
    write(notes + "/n.md", "# N\n");
    write(top, "# Top\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTreeView* tree = panel(w)->tree();
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, notes), 5000);
    tree->expand(panel(w)->indexForPath(notes));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, notes + "/inner"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, notes + "/n.md"), 5000);
    QVERIFY(!dropOn(w, notes, notes));
    QVERIFY(!dropOn(w, notes, notes + "/inner"));
    QVERIFY(!dropOn(w, notes + "/n.md", notes));
    QVERIFY(!dropOn(w, top, QString()));
    // Only the panel's own drag moves anything.
    QVERIFY(!dropOn(w, top, notes, QStringLiteral("text/plain")));
    QTest::qWait(50);
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(QFileInfo::exists(notes + "/inner/i.md"));
    QVERIFY(QFileInfo::exists(notes + "/n.md"));
    QVERIFY(QFileInfo::exists(top));

    // Below the last row is the open folder itself.
    QVERIFY(dropOn(w, notes + "/n.md", QString()));
    QTRY_VERIFY(QFileInfo::exists(dir + "/n.md"));
    QVERIFY(!QFileInfo::exists(notes + "/n.md"));
  }

  void relativeLinksAskBeforeAFileMoves() {
    const QString dir = folder();
    const QString b = dir + "/b.md", sub = dir + "/sub";
    write(b, "# B\n\n![p](img/p.png) [o](other.md) [web](https://example.com)\n");
    QVERIFY(QDir().mkpath(sub));
    MainWindow w; start(w);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    const QJsonObject info = bridge::inspectMove(b, sub, nullptr);
    QCOMPARE(info.value("relativeReferences").toInt(), 2);
    QCOMPARE(info.value("examples").toArray().size(), 2);

    // Esc on the warning: nothing moves.
    QVERIFY(dropOn(w, b, sub));
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.first().contains(QStringLiteral("仍然移动")), qPrintable(dialogs_.first()));
    QVERIFY(dialogs_.first().contains(QStringLiteral("取消")));
    QTest::qWait(50);
    QVERIFY(QFileInfo::exists(b));

    answer_ = QStringLiteral("仍然移动");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b), 5000);
    QVERIFY(dropOn(w, b, sub));
    QTRY_VERIFY(QFileInfo::exists(sub + "/b.md"));
    QCOMPARE(dialogs_.size(), 2);
    QVERIFY(!QFileInfo::exists(b));
  }

  void movingAFolderTakesTheOpenDocumentAlongWithoutAsking() {
    const QString dir = folder();
    const QString drafts = dir + "/drafts", archive = dir + "/archive";
    const QString note = drafts + "/deep/note.md";
    write(note, "# Note\n\n![p](p.png)\n");
    QVERIFY(QDir().mkpath(archive));
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(note); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, drafts), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, archive), 5000);
    QVERIFY(dropOn(w, drafts, archive));
    const QString moved = archive + "/drafts/deep/note.md";
    QTRY_VERIFY(QFileInfo::exists(moved));
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(!QFileInfo::exists(drafts));
    QVERIFY2(FileTreePanel::samePath(w.documentPath(), moved), qPrintable(w.documentPath()));
    QVERIFY(bridge::sessionMatches(w.documentPath()).value("matches").toBool());
    // The panel watches its folder again after a folder moved.
    write(dir + "/after.md", "# After\n");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, dir + "/after.md"), 5000);
  }

  void movingOntoAnExistingNameReportsItAndChangesNothing() {
    const QString dir = folder();
    const QString a = dir + "/a.md", sub = dir + "/sub";
    write(a, "mine");
    write(sub + "/a.md", "keep");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    QVERIFY(dropOn(w, a, sub));
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.first().contains(QStringLiteral("知道了")), qPrintable(dialogs_.first()));
    QCOMPARE(readAll(a), QStringLiteral("mine"));
    QCOMPARE(readAll(sub + "/a.md"), QStringLiteral("keep"));
  }

  // On by default: a dragged file or folder moves only once the user says so.
  // A file whose relative links already ask asks once, not twice. Turned off
  // in Settings, it moves at once; the choice is stored like the others.
  void movesAskFirstUnlessTurnedOffInSettings() {
    QVERIFY(app_settings::Preferences().confirmMove);
    const QString dir = folder();
    const QString a = dir + "/a.md", linked = dir + "/linked.md", sub = dir + "/sub", box = dir + "/box";
    write(a, "# A\n");
    write(linked, "# L\n\n![p](img/p.png)\n");
    write(sub + "/x.md", "# X\n");
    write(box + "/y.md", "# Y\n");
    MainWindow w; start(w);
    setConfirmMove(w, true);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, box), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    const auto buttons = [&](int i) { return dialogs_.value(i).split(QLatin1Char('|')); };

    // Esc: nothing moves.
    QVERIFY(dropOn(w, a, sub));
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(buttons(0).contains(QStringLiteral("移动")) && buttons(0).contains(QStringLiteral("取消")),
             qPrintable(dialogs_.first()));
    QTest::qWait(50);
    QVERIFY(QFileInfo::exists(a));
    QVERIFY(!QFileInfo::exists(sub + "/a.md"));

    // Confirmed: the file moves, and a folder asks too.
    answer_ = QStringLiteral("移动");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    QVERIFY(dropOn(w, a, sub));
    QTRY_VERIFY(QFileInfo::exists(sub + "/a.md"));
    QCOMPARE(dialogs_.size(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, box), 5000);
    QVERIFY(dropOn(w, box, sub));
    QTRY_VERIFY(QFileInfo::exists(sub + "/box/y.md"));
    QCOMPARE(dialogs_.size(), 3);
    QVERIFY(buttons(2).contains(QStringLiteral("移动")));

    // The relative-link warning is the one question for that file.
    answer_ = QStringLiteral("仍然移动");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, linked), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    QVERIFY(dropOn(w, linked, sub));
    QTRY_VERIFY(QFileInfo::exists(sub + "/linked.md"));
    QCOMPARE(dialogs_.size(), 4);
    QVERIFY(buttons(3).contains(QStringLiteral("仍然移动")));

    // Off: it moves without a word.
    setConfirmMove(w, false);
    answer_.clear();
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub), 5000);
    panel(w)->tree()->expand(panel(w)->indexForPath(sub));
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, sub + "/a.md"), 5000);
    QVERIFY(dropOn(w, sub + "/a.md", QString()));
    QTRY_VERIFY(QFileInfo::exists(a));
    QTest::qWait(50);
    QCOMPARE(dialogs_.size(), 4);

    QTemporaryDir store;
    QSettings settings(store.filePath(QStringLiteral("s.ini")), QSettings::IniFormat);
    app_settings::Preferences chosen;
    chosen.confirmMove = false;
    app_settings::savePreferences(settings, chosen);
    QCOMPARE(settings.value(QStringLiteral("editing/confirmMove")).toBool(), false);
    QCOMPARE(app_settings::loadPreferences(settings), chosen);
    app_settings::savePreferences(settings, app_settings::Preferences());
    QVERIFY(!settings.contains(QStringLiteral("editing/confirmMove")));
  }

  // Hiding and showing the sidebar, or switching to the outline tab and back,
  // releases each folder's file model and rebuilds it on return while keeping
  // the outer sidebar scroll position. An explicit reveal still scrolls to the
  // newly opened file.
  void sidebarScrollSurvivesHidingAndOutlineTabSwitch() {
    const QString a = folder();
    const QString b = folder();
    const QString topDoc = a + "/f00.md";
    const QString otherTopDoc = a + "/f01.md";
    write(topDoc, "# First\n\nbody\n\n## Second\n");
    for (int i = 1; i < 40; ++i) write(a + QStringLiteral("/f%1.md").arg(i, 2, 10, QLatin1Char('0')), "# F\n");
    for (int i = 0; i < 20; ++i) write(b + QStringLiteral("/g%1.md").arg(i, 2, 10, QLatin1Char('0')), "# G\n");
    const QString sub = b + "/sub";
    write(sub + "/x.md", "# X\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    w.openPath(topDoc); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b + "/g19.md"), 5000);
    auto* area = w.findChild<QScrollArea*>(QStringLiteral("rootsScroll"));
    QVERIFY(area);
    QScrollBar* bar = area->verticalScrollBar();
    QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() > 200, 5000);
    const int saved = qMin(bar->maximum(), qMax(120, bar->maximum() * 2 / 3));
    const auto waitReloaded = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(panel(w, topDoc)->visibleChildNames(a).contains(QStringLiteral("f39.md")), 5000);
      QTRY_VERIFY_WITH_TIMEOUT(panel(w, b + "/g19.md")->visibleChildNames(b).contains(QStringLiteral("g19.md")), 5000);
      QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() >= saved, 5000);
      QTRY_COMPARE_WITH_TIMEOUT(bar->value(), saved, 5000);
      QTest::qWait(100);
      QCOMPARE(bar->value(), saved);
    };
    bar->setValue(saved);
    QCOMPARE(bar->value(), saved);

    // Outline tab and back: models are released while hidden, scroll returns.
    QToolButton* outlineTab = named(side(w), QStringLiteral("大纲"));
    QVERIFY(outlineTab && outlineTab->isEnabled());
    outlineTab->click();
    QCOMPARE(side(w)->currentTab(), SidePanel::Outline);
    QVERIFY(!panel(w, topDoc)->findChild<QFileSystemModel*>());
    named(side(w), QStringLiteral("文件"))->click();
    QCOMPARE(side(w)->currentTab(), SidePanel::Files);
    waitReloaded();

    // Closing and reopening the sidebar keeps the scroll position too.
    w.toggleSidebar();
    QVERIFY(!side(w)->isVisible());
    QVERIFY(!panel(w, topDoc)->findChild<QFileSystemModel*>());
    w.toggleSidebar();
    QVERIFY(side(w)->isVisible());
    waitReloaded();

    // Renaming a folder while scrolled down keeps the outer scroll position
    // even when the open document sits at the top of another folder.
    emit panel(w, sub)->renameRequested(sub, QStringLiteral("moved"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(b + "/moved/x.md"), 5000);
    waitReloaded();

    // Opening another document while the sidebar is hidden reveals that file
    // on return instead of overriding it with the previous scroll position.
    w.toggleSidebar();
    QVERIFY(!side(w)->isVisible());
    w.openPath(otherTopDoc); waitIdle(w);
    w.toggleSidebar();
    QVERIFY(side(w)->isVisible());
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, otherTopDoc), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(bar->value() < saved, 5000);
  }

  // A folder in the sidebar reads as the tree's first level: its caret sits
  // where the tree's arrows are, then a folder icon and its name where a row's
  // icon and name are, and its entries one level in below it.
  void sectionHeaderLinesUpWithItsEntries() {
    const QString a = folder();
    const QString b = folder();
    write(a + "/doc.md", "# D\n");
    write(a + "/sub/x.md", "# X\n");
    write(b + "/other.md", "# O\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    w.openPath(a + "/doc.md"); waitIdle(w);
    FileTreePanel* p = panel(w, a + "/doc.md");
    QTRY_VERIFY(p->indexForPath(a + "/sub").isValid());
    auto* caret = p->findChild<QToolButton*>(QStringLiteral("fileTreeCaret"));
    auto* icon = p->findChild<QLabel*>(QStringLiteral("fileTreeFolderIcon"));
    auto* title = p->findChild<QLabel*>(QStringLiteral("fileTreeTitle"));
    QVERIFY(caret && icon && title);
    QVERIFY(caret->isVisible() && icon->isVisible());
    QVERIFY(!icon->pixmap().isNull());
    const auto x = [p](QWidget* widget) { return widget->mapTo(p, QPoint(0, 0)).x(); };
    const int indent = p->tree()->indentation();
    // Root caret in the first indentation column, entries one column in.
    QCOMPARE(x(p->tree()->viewport()), x(caret) + indent);
    QCOMPARE(caret->width(), indent);
    // The folder icon where a first-level row's icon is (indentation + 4).
    QCOMPARE(x(icon) + icon->width() - 16, x(caret) + indent + 4);
    // The name where a first-level row's name is (indentation + 26).
    QCOMPARE(x(title) + title->contentsMargins().left(), x(caret) + indent + 26);
  }

  // Folding a folder in the floating sidebar (narrow window) by its name keeps
  // the sidebar open, and unfolding it, or hiding and showing the sidebar,
  // brings back the folders that were open inside it, however deep.
  void foldingAFolderKeepsTheSidebarAndWhatWasOpen() {
    const QString a = folder();
    const QString b = folder();
    write(a + "/doc.md", "# D\n");
    write(a + "/sub/deeper/x.md", "# X\n");
    write(a + "/sub/y.md", "# Y\n");
    write(b + "/other.md", "# O\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    w.openPath(b + "/other.md"); waitIdle(w);
    w.resize(822, 800);
    QTRY_VERIFY(!side(w)->isVisible() || side(w)->width() > 0);
    if (!side(w)->isVisible()) w.toggleSidebar();
    QTRY_VERIFY(side(w)->isVisible());
    FileTreePanel* p = panel(w, a + "/doc.md");
    QTRY_VERIFY(p->indexForPath(a + "/sub").isValid());
    p->tree()->expand(p->indexForPath(a + "/sub"));
    QTRY_VERIFY(p->indexForPath(a + "/sub/deeper").isValid());
    p->tree()->expand(p->indexForPath(a + "/sub/deeper"));
    const auto stillOpen = [&] {
      QTRY_VERIFY(p->indexForPath(a + "/sub/deeper").isValid());
      QTRY_VERIFY(p->tree()->isExpanded(p->indexForPath(a + "/sub")));
      QTRY_VERIFY(p->tree()->isExpanded(p->indexForPath(a + "/sub/deeper")));
    };
    auto* title = p->findChild<QLabel*>(QStringLiteral("fileTreeTitle"));
    auto* caret = p->findChild<QToolButton*>(QStringLiteral("fileTreeCaret"));
    QVERIFY(title && caret);
    for (QWidget* toggle : {static_cast<QWidget*>(title), static_cast<QWidget*>(caret)}) {
      QTest::mouseClick(toggle, Qt::LeftButton);
      QVERIFY(!p->tree()->isVisible());
      QVERIFY(side(w)->isVisible());
      QTest::mouseClick(toggle, Qt::LeftButton);
      QVERIFY(p->tree()->isVisible());
      QVERIFY(side(w)->isVisible());
      stillOpen();
    }
    // The listings are released while the sidebar is hidden.
    w.toggleSidebar();
    QTRY_VERIFY(!side(w)->isVisible());
    w.toggleSidebar();
    QTRY_VERIFY(side(w)->isVisible());
    stillOpen();
    // A press beside the sidebar still closes it.
    QTest::mouseClick(w.findChild<DocumentView*>()->viewport(), Qt::LeftButton, {}, QPoint(500, 200));
    QTRY_VERIFY(!side(w)->isVisible());
  }

  // The fold-all button folds every folder and remembers which were open; the
  // same button, now "expand all", puts exactly those back, and each folder
  // keeps what was open inside it.
  void foldAllRemembersAndRestoresWhatWasOpen() {
    const QString a = folder();
    const QString b = folder();
    const QString c = folder();
    write(a + "/sub/x.md", "# X\n");
    write(b + "/y.md", "# Y\n");
    write(c + "/z.md", "# Z\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(b);
    w.openFolder(c);
    w.openPath(c + "/z.md"); waitIdle(w);
    FileTreePanel* pa = panel(w, a + "/sub/x.md");
    FileTreePanel* pb = panel(w, b + "/y.md");
    FileTreePanel* pc = panel(w, c + "/z.md");
    QVERIFY(pa != pb && pb != pc);
    QTRY_VERIFY(pa->indexForPath(a + "/sub").isValid());
    pa->tree()->expand(pa->indexForPath(a + "/sub"));
    pb->setCollapsed(true);
    auto* button = named(roots(w), QStringLiteral("全部折叠"));
    QVERIFY(button);
    button->click();
    QVERIFY(pa->isCollapsed() && pb->isCollapsed() && pc->isCollapsed());
    QVERIFY(roots(w)->allFolded());
    QCOMPARE(button->accessibleName(), QStringLiteral("全部展开"));
    button->click();
    QVERIFY(!pa->isCollapsed());
    QVERIFY(pb->isCollapsed());
    QVERIFY(!pc->isCollapsed());
    QVERIFY(pa->tree()->isExpanded(pa->indexForPath(a + "/sub")));
    QCOMPARE(button->accessibleName(), QStringLiteral("全部折叠"));
    // Folded one by one, the button still offers to open them all.
    pa->setCollapsed(true);
    pc->setCollapsed(true);
    QCOMPARE(button->accessibleName(), QStringLiteral("全部展开"));
    button->click();
    QVERIFY(!pa->isCollapsed() && !pb->isCollapsed() && !pc->isCollapsed());
  }

  // A folder inside a sidebar section shows a "new document" button while the
  // mouse is over it, in the same column as the section's own; pressing it
  // asks for a new document in that folder without opening or folding it.
  void hoveredFolderOffersANewDocument() {
    const QString a = folder();
    write(a + "/doc.md", "# D\n");
    write(a + "/sub/x.md", "# X\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(folder());
    w.openPath(a + "/doc.md"); waitIdle(w);
    FileTreePanel* p = panel(w, a + "/doc.md");
    QTRY_VERIFY(p->indexForPath(a + "/sub").isValid());
    const QModelIndex sub = p->indexForPath(a + "/sub");
    const QModelIndex doc = p->indexForPath(a + "/doc.md");
    QWidget* viewport = p->tree()->viewport();
    const QPoint over = p->tree()->visualRect(sub).center();
    QMouseEvent move(QEvent::MouseMove, QPointF(over), viewport->mapToGlobal(QPointF(over)), Qt::NoButton, Qt::NoButton,
                     Qt::NoModifier);
    QApplication::sendEvent(viewport, &move);
    const QRect add = p->addButtonRect(sub);
    QVERIFY(add.isValid());
    QVERIFY(!p->addButtonRect(doc).isValid());
    QSignalSpy requested(p, &FileTreePanel::newFileRequested);
    QSignalSpy opened(p, &FileTreePanel::fileActivated);
    const bool wasExpanded = p->tree()->isExpanded(sub);
    QTest::mouseClick(viewport, Qt::LeftButton, {}, add.center());
    QCOMPARE(requested.count(), 1);
    QVERIFY(FileTreePanel::samePath(requested.at(0).at(0).toString(), a + "/sub"));
    QCOMPARE(p->tree()->isExpanded(sub), wasExpanded);
    QCOMPARE(opened.count(), 0);
  }

  // A sidebar folder's own "new document" button shows only while the mouse
  // is over its row, and keeps its place so the name does not move.
  void sectionNewButtonShowsOnHover() {
    const QString a = folder();
    write(a + "/doc.md", "# D\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(folder());
    w.openPath(a + "/doc.md"); waitIdle(w);
    FileTreePanel* p = panel(w, a + "/doc.md");
    QToolButton* add = named(p, QStringLiteral("新建"));
    auto* title = p->findChild<QLabel*>(QStringLiteral("fileTreeTitle"));
    QVERIFY(add && title);
    QWidget* header = title->parentWidget();
    QVERIFY(!add->isVisible());
    const int width = title->width();
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(header, &enter);
    QVERIFY(add->isVisible());
    QCOMPARE(title->width(), width);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(header, &leave);
    QVERIFY(!add->isVisible());
  }

  // Scrolling the sidebar under a still mouse leaves no "+" on a row that
  // moved away from it.
  void scrollingForgetsTheHoveredFolder() {
    const QString a = folder();
    for (int i = 0; i < 40; ++i) write(a + QStringLiteral("/n%1.md").arg(i, 2, 10, QLatin1Char('0')), "# N\n");
    write(a + "/sub/x.md", "# X\n");
    MainWindow w; start(w);
    w.openFolder(a);
    w.openFolder(folder());
    w.openPath(a + "/n00.md"); waitIdle(w);
    FileTreePanel* p = panel(w, a + "/n00.md");
    QTRY_VERIFY(p->indexForPath(a + "/sub").isValid());
    auto* scroll = side(w)->findChild<QScrollArea*>(QStringLiteral("rootsScroll"));
    QVERIFY(scroll);
    QTRY_VERIFY(scroll->verticalScrollBar()->maximum() > 0);
    scroll->verticalScrollBar()->setValue(0);
    const QModelIndex sub = p->indexForPath(a + "/sub");
    QWidget* viewport = p->tree()->viewport();
    const QPoint over = p->tree()->visualRect(sub).center();
    QMouseEvent move(QEvent::MouseMove, QPointF(over), viewport->mapToGlobal(QPointF(over)), Qt::NoButton, Qt::NoButton,
                     Qt::NoModifier);
    QApplication::sendEvent(viewport, &move);
    QVERIFY(p->addButtonRect(sub).isValid());
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    QVERIFY(!p->addButtonRect(sub).isValid());
  }

  // A note other notes link to, dragged into another sidebar folder, asks
  // first: links only find notes in their own folder. Once asked, the usual
  // move confirmation does not ask again.
  void movingALinkedNoteToAnotherFolderWarns() {
    const QString a = folder();
    const QString b = folder();
    write(a + "/t.md", "# T\n");
    write(a + "/n.md", "# N\n\n[[t]]\n");
    write(a + "/plain.md", "# P\n");
    write(b + "/inbox/x.md", "# X\n");
    MainWindow w; start(w);
    setConfirmMove(w, true);
    w.openFolder(a);
    w.openFolder(b);
    QTRY_VERIFY_WITH_TIMEOUT(w.wikiIndexFor(a + "/t.md")->ready(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!w.wikiIndexFor(a + "/t.md")->backlinks(a + "/t.md").isEmpty(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a + "/t.md"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b + "/inbox"), 5000);
    // Cancelled: nothing moves.
    QVERIFY(dropOn(w, a + "/t.md", b + "/inbox"));
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(dialogs_.at(0).contains(QStringLiteral("仍然移动")), qPrintable(dialogs_.at(0)));
    QTest::qWait(50);
    QVERIFY(QFileInfo::exists(a + "/t.md"));
    // Moved anyway: one question, not two.
    answer_ = QStringLiteral("仍然移动");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a + "/t.md"), 5000);
    QVERIFY(dropOn(w, a + "/t.md", b + "/inbox"));
    QTRY_VERIFY(QFileInfo::exists(b + "/inbox/t.md"));
    QCOMPARE(dialogs_.size(), 2);
    // A note nothing links to gets the usual confirmation.
    answer_ = QStringLiteral("移动");
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a + "/plain.md"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, b + "/inbox"), 5000);
    QVERIFY(dropOn(w, a + "/plain.md", b + "/inbox"));
    QTRY_VERIFY(QFileInfo::exists(b + "/inbox/plain.md"));
    QCOMPARE(dialogs_.size(), 3);
    QVERIFY(!dialogs_.at(2).contains(QStringLiteral("仍然移动")));
  }

  void newFileDuringExportLeavesNoEmptyFileOrPendingRename() {
    const QString dir = folder();
    const QString a = dir + "/a.md";
    QString body = QStringLiteral("# A\n\nInitial body.\n\n");
    for (int i = 0; i < 120; ++i) body += QStringLiteral("Paragraph %1 with content.\n\n").arg(i);
    write(a, body.toUtf8());
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QTRY_VERIFY_WITH_TIMEOUT(listed(w, a), 5000);
    const auto untitled = [dir] { return QDir(dir).entryList({QStringLiteral("未命名*.md")}, QDir::Files); };

    // Clean document (current-tab path) while exporting: blocked before creating a file.
    QVERIFY(w.exportTo(0, dir + "/clean-out.html") != nullptr);
    QVERIFY(w.exportJob() != nullptr);
    emit panel(w)->newFileRequested(dir);
    QCOMPARE(untitled(), QStringList());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(w.tabCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(w.exportJob() == nullptr, 10000);
    waitIdle(w);
    QCOMPARE(untitled(), QStringList());

    // Dirty document (opensInNewTab() path) while exporting: blocked before creating a file.
    editBody(w);
    QVERIFY(w.tabDirty(0));
    QVERIFY(w.exportTo(0, dir + "/dirty-out.html") != nullptr);
    QVERIFY(w.exportJob() != nullptr);
    emit panel(w)->newFileRequested(dir);
    QCOMPARE(untitled(), QStringList());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(w.tabCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(w.exportJob() == nullptr, 10000);
    waitIdle(w);
    QCOMPARE(untitled(), QStringList());
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(w.tabCount(), 1);

    // Once export finishes, creating a file works cleanly with no stale pending rename.
    emit panel(w)->newFileRequested(dir);
    waitIdle(w);
    const QString created = dir + QStringLiteral("/未命名.md");
    QVERIFY(FileTreePanel::samePath(w.documentPath(), created));
    QCOMPARE(w.tabCount(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(panel(w)->renameEditor(), 5000);
    QTest::keyClick(panel(w)->renameEditor(), Qt::Key_Escape);
    answer_ = QStringLiteral("不保存");
  }
};
QTEST_MAIN(FileTreeRegressions)
#include "file_tree_regressions.moc"
