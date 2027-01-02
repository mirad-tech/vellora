#include <QtWidgets>
#include <QtTest>
#include <QDeadlineTimer>
#include <functional>
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "export.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "revisions.h"
#include "settings_page.h"
#include "source_view.h"
#include "tab_strip.h"
#include "test_helpers.h"
#include "theme.h"
#include "wiki_index.h"
#include "wiki_ui.h"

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
  // Each dialog's message, in the order they came.
  QStringList messages_;
  // The button to press: the first of these "|"-separated labels a dialog has.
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
  void runWhenDialogReady(const QString& objectName, std::function<bool(QDialog*)> isReady,
                          std::function<void(QDialog*)> action, int timeoutMs = 5000,
                          std::function<void(QDialog*)> onTimeout = {}) {
    auto* timer = new QTimer(this);
    timer->setInterval(15);
    const QDeadlineTimer deadline(timeoutMs);
    connect(timer, &QTimer::timeout, this,
            [timer, deadline, objectName, isReady = std::move(isReady), action = std::move(action),
             onTimeout = std::move(onTimeout)]() mutable {
              QDialog* dlg = nullptr;
              for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* d = qobject_cast<QDialog*>(w); d && d->objectName() == objectName && d->isVisible()) {
                  dlg = d;
                  break;
                }
              }
              if (!dlg) {
                if (deadline.hasExpired()) {
                  timer->stop();
                  timer->deleteLater();
                }
                return;
              }
              if (!isReady(dlg)) {
                if (deadline.hasExpired()) {
                  timer->stop();
                  timer->deleteLater();
                  if (onTimeout) onTimeout(dlg);
                  else dlg->reject();
                }
                return;
              }
              timer->stop();
              timer->deleteLater();
              action(dlg);
            });
    timer->start();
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
        const QStringList wanted = answer_.split(QLatin1Char('|'));
        for (auto* button : dialog->findChildren<QPushButton*>()) labels << button->text();
        for (const QString& choice : wanted) {
          for (auto* button : dialog->findChildren<QPushButton*>())
            if (!choice.isEmpty() && button->text() == choice) { target = button; break; }
          if (target) break;
        }
        QStringList text;
        for (auto* label : dialog->findChildren<QLabel*>()) text << label->text();
        messages_ << text.join(QLatin1Char('\n'));
        dialogs_ << labels.join(QLatin1Char('|'));
        if (target) target->click();
        else QTest::keyClick(dialog, Qt::Key_Escape);
      }
    });
    dialogTimer_.start(10);
    // Never the real recycle bin: deleted here.
    bridge::setDiskDeleterForTesting([](const QString& path, bool) {
      const bool removed = QFileInfo(path).isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
      return removed ? 0 : static_cast<int>(0x80004005u);
    });
  }
  void cleanupTestCase() { bridge::setDiskDeleterForTesting({}); }
  void init() {
    dialogs_.clear();
    messages_.clear();
    answer_.clear();
  }

  void tabMotionFollowsEachTabNotItsName() {
    // With motion on, whatever the machine's setting (CI runners turn it off).
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restore = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QWidget host;
    host.resize(900, 60);
    TabStrip strip(&host);
    strip.setGeometry(0, 0, 900, 40);
    host.show();
    QTest::qWait(20);
    auto item = [](quint64 id, const QString& title, const QString& path = QString()) {
      TabStrip::Item it;
      it.id = id;
      it.title = title;
      it.tooltip = path;
      return it;
    };
    const QString blank = QStringLiteral("blank");
    strip.setItems({item(1, QStringLiteral("a.md"), QStringLiteral("/x/a.md"))}, 0);
    // A new tab is there at full width at once; only the ones after it move.
    strip.setItems({item(1, QStringLiteral("a.md"), QStringLiteral("/x/a.md")), item(2, blank)}, 1);
    QCOMPARE(strip.shownTabRect(1).width(), strip.tabRect(1).width());
    // Two blank tabs share a name but not a place.
    strip.setItems({item(1, QStringLiteral("a.md"), QStringLiteral("/x/a.md")), item(2, blank), item(3, blank)}, 2);
    QTRY_COMPARE_WITH_TIMEOUT(strip.shownTabRect(2), strip.tabRect(2), 1000);
    QCOMPARE(strip.shownTabRect(1), strip.tabRect(1));
    QVERIFY(strip.shownTabRect(1).right() < strip.shownTabRect(2).left());
    // The blank tab gets its file: the same tab, so it does not open again
    // from nothing.
    strip.setItems({item(1, QStringLiteral("a.md"), QStringLiteral("/x/a.md")), item(2, blank),
                    item(3, QStringLiteral("b.md"), QStringLiteral("/x/b.md"))}, 2);
    QVERIFY(strip.shownTabRect(2).width() >= strip.tabRect(2).width() / 2);
    QCOMPARE(strip.shownTabRect(2).left(), strip.tabRect(2).left());
  }

  void reflowHitTestingMatchesShownTabsAndCloseMenuHoverAndDrag_data() {
    QTest::addColumn<qreal>("dpr");
    QTest::newRow("100%") << 1.0;
    QTest::newRow("150%") << 1.5;
  }

  void reflowHitTestingMatchesShownTabsAndCloseMenuHoverAndDrag() {
    QFETCH(qreal, dpr);
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restore = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QWidget host;
    host.resize(900, 60);
    TabStrip strip(&host);
    strip.setGeometry(0, 0, 900, 40);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    auto renderFrame = [&] {
      const QSize px(qRound(strip.width() * dpr), qRound(strip.height() * dpr));
      QImage image(px, QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(dpr);
      image.fill(Qt::transparent);
      strip.render(&image);
    };
    auto item = [](quint64 id, const QString& title, const QString& path) {
      TabStrip::Item it;
      it.id = id;
      it.title = title;
      it.tooltip = path;
      return it;
    };
    const QVector<TabStrip::Item> three{
        item(1, QStringLiteral("Alpha"), QStringLiteral("/x/a.md")),
        item(2, QStringLiteral("Beta"), QStringLiteral("/x/b.md")),
        item(3, QStringLiteral("Gamma"), QStringLiteral("/x/c.md")),
    };
    const QVector<TabStrip::Item> two{three.at(1), three.at(2)};
    auto startReflow = [&] {
      strip.setUpdatesEnabled(true);
      strip.setItems(three, 2);
      QTRY_COMPARE_WITH_TIMEOUT(strip.shownTabRect(2), strip.tabRect(2), 1000);
      renderFrame();
      strip.setItems(two, 1);  // Keep Gamma active while Beta slides left.
      QVERIFY(strip.shownTabRect(0).left() > strip.tabRect(0).left() + 20);
    };
    QSignalSpy activated(&strip, &TabStrip::activated);
    QSignalSpy closed(&strip, &TabStrip::closeRequested);
    QSignalSpy menu(&strip, &TabStrip::menuRequested);
    QSignalSpy moved(&strip, &TabStrip::moved);

    // Before the next repaint after removing Alpha: clicking Alpha's cached
    // frame rect must miss rather than fall through; Beta's cached rect maps
    // by stable id to its new index 0.
    strip.setItems(three, 2);
    QTRY_COMPARE_WITH_TIMEOUT(strip.shownTabRect(2), strip.tabRect(2), 1000);
    renderFrame();
    const QRect staleAlpha = strip.paintedTabRect(0);
    const QRect staleBeta = strip.paintedTabRect(1);
    QVERIFY(!staleAlpha.isEmpty() && !staleBeta.isEmpty());
    strip.setUpdatesEnabled(false);
    strip.setItems(two, 1);
    QTest::mouseClick(&strip, Qt::MiddleButton, Qt::NoModifier, staleAlpha.center());
    QCOMPARE(closed.count(), 0);
    QTest::mouseClick(&strip, Qt::LeftButton, Qt::NoModifier, QPoint(staleBeta.left() + 18, staleBeta.center().y()));
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.last().at(0).toInt(), 0);
    strip.setUpdatesEnabled(true);
    activated.clear();

    // Freeze on one rendered mid-flight frame, let motion::now() advance, and
    // verify click, close button, middle-click, context menu, and hover all
    // hit the last actually painted Beta rectangle rather than live Gamma.
    startReflow();
    renderFrame();
    const QRect paintedB = strip.paintedTabRect(0);
    const QRect targetC = strip.tabRect(1);
    QVERIFY(!paintedB.isEmpty());
    QVERIFY(paintedB.left() > strip.tabRect(0).left() + 20);
    strip.setUpdatesEnabled(false);
    QTRY_VERIFY_WITH_TIMEOUT(paintedB.left() - strip.shownTabRect(0).left() >= 10, 500);
    const QPoint paintedBody(paintedB.left() + 18, paintedB.center().y());
    const QRect paintedCloseB(paintedB.right() - 24, paintedB.top() + (paintedB.height() - 18) / 2, 18, 18);
    const QPoint staleRight(paintedB.right() - 6, paintedB.center().y());
    QVERIFY(targetC.contains(paintedBody));
    QVERIFY(targetC.contains(paintedCloseB.center()));
    QVERIFY(paintedB.contains(staleRight));
    QVERIFY(!strip.shownTabRect(0).contains(staleRight));
    QVERIFY(strip.shownTabRect(1).contains(staleRight));

    QTest::mouseClick(&strip, Qt::LeftButton, Qt::NoModifier, paintedBody);
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.last().at(0).toInt(), 0);

    QTest::mouseClick(&strip, Qt::LeftButton, Qt::NoModifier, paintedCloseB.center());
    QCOMPARE(closed.count(), 1);
    QCOMPARE(closed.last().at(0).toInt(), 0);

    // Middle-click inside the last painted Beta rect where live Gamma has
    // already moved underneath must still close Beta (0), never Gamma (1).
    QTest::mouseClick(&strip, Qt::MiddleButton, Qt::NoModifier, staleRight);
    QCOMPARE(closed.count(), 2);
    QCOMPARE(closed.last().at(0).toInt(), 0);

    QContextMenuEvent ctx(QContextMenuEvent::Mouse, staleRight, strip.mapToGlobal(staleRight));
    QApplication::sendEvent(&strip, &ctx);
    QCOMPARE(menu.count(), 1);
    QCOMPARE(menu.last().at(0).toInt(), 0);

    // Hover tracks the painted tab under a stationary pointer until the next
    // frame redraws with Gamma underneath.
    QMouseEvent hover(QEvent::MouseMove, staleRight, strip.mapToGlobal(staleRight), Qt::NoButton, Qt::NoButton,
                      Qt::NoModifier);
    QApplication::sendEvent(&strip, &hover);
    QCOMPARE(strip.toolTip(), QStringLiteral("/x/b.md"));
    strip.setUpdatesEnabled(true);
    QTRY_COMPARE_WITH_TIMEOUT(strip.shownTabRect(0), strip.tabRect(0), 1000);
    renderFrame();
    QTRY_COMPARE_WITH_TIMEOUT(strip.toolTip(), QStringLiteral("/x/c.md"), 1000);

    // Starting a drag from the last painted mid-flight rect grabs Beta and
    // reorders properly.
    startReflow();
    renderFrame();
    const QRect dragPaintedB = strip.paintedTabRect(0);
    const QPoint dragStart(dragPaintedB.left() + 18, dragPaintedB.center().y());
    const QPoint dragEnd(strip.tabRect(1).right() - 8, dragStart.y());
    QTest::mousePress(&strip, Qt::LeftButton, Qt::NoModifier, dragStart);
    for (int step = 1; step <= 4; ++step) {
      const QPoint at = dragStart + (dragEnd - dragStart) * step / 4;
      QMouseEvent dragMove(QEvent::MouseMove, at, strip.mapToGlobal(at), Qt::NoButton, Qt::LeftButton,
                           Qt::NoModifier);
      QApplication::sendEvent(&strip, &dragMove);
    }
    QTest::mouseRelease(&strip, Qt::LeftButton, Qt::NoModifier, dragEnd);
    QCOMPARE(moved.count(), 1);
    QCOMPARE(moved.at(0).at(0).toInt(), 0);
    QCOMPARE(moved.at(0).at(1).toInt(), 1);
  }

  void draggedTabCardPaintsAboveOtherTabs() {
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restore = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QWidget host;
    host.resize(600, 60);
    TabStrip strip(&host);
    strip.setGeometry(0, 0, 600, 40);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    auto item = [](quint64 id, const QString& title) {
      TabStrip::Item it;
      it.id = id;
      it.title = title;
      return it;
    };
    strip.setItems({item(1, QString()), item(2, QStringLiteral("WWWWWWWWWW"))}, 0);
    QTRY_COMPARE_WITH_TIMEOUT(strip.shownTabRect(1), strip.tabRect(1), 1000);
    const QRect tab0 = strip.tabRect(0);
    const QRect tab1 = strip.tabRect(1);
    const qreal dpr = strip.devicePixelRatioF();
    // Sample inside tab 1's label area where the dragged blank part of tab 0
    // will cover it (left of tab 0's close button, right of tab 0's left edge).
    const QRect sample(tab1.left() + 12, tab1.top() + 8, 26, tab1.height() - 16);
    const QImage before = strip.grab().toImage();
    int glyphPixels = 0;
    for (int y = qCeil(sample.top() * dpr); y < qFloor(sample.bottom() * dpr); ++y) {
      for (int x = qCeil(sample.left() * dpr); x < qFloor(sample.right() * dpr); ++x) {
        if (before.pixelColor(x, y) != theme::bg() && before.pixelColor(x, y) != theme::raised()) ++glyphPixels;
      }
    }
    QVERIFY2(glyphPixels > 0, "Expected tab 1 label pixels in sample region before drag");
    const QPoint press(tab0.left() + 16, tab0.center().y());
    const QPoint move(press.x() + 70, press.y());
    QTest::mousePress(&strip, Qt::LeftButton, Qt::NoModifier, press);
    QMouseEvent dragMove(QEvent::MouseMove, move, strip.mapToGlobal(move), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&strip, &dragMove);
    const QImage after = strip.grab().toImage();
    const QColor expected = theme::raised();
    for (int y = qCeil(sample.top() * dpr); y < qFloor(sample.bottom() * dpr); ++y) {
      for (int x = qCeil(sample.left() * dpr); x < qFloor(sample.right() * dpr); ++x) {
        QVERIFY2(after.pixelColor(x, y) == expected,
                 qPrintable(QStringLiteral("pixel (%1,%2) was %3 expected %4")
                                .arg(x).arg(y).arg(after.pixelColor(x, y).name(), expected.name())));
      }
    }
    QTest::mouseRelease(&strip, Qt::LeftButton, Qt::NoModifier, move);
  }
  void historyProtectsPendingFormulaAndSurvivesFailedOpen() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "alpha\n");
    const QString b = write(dir + "/b.md", "beta $x$\n");
    const QString c = write(dir + "/c.md", "gamma\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.openPath(b); waitIdle(w);
    auto* doc = view(w);
    QVERIFY(doc->editMathAt(doc->document()->toPlainText().indexOf(QChar::ObjectReplacementCharacter)));
    doc->setMathEditorText("x+17");
    answer_ = "继续编辑";
    w.goBack(); waitIdle(w);
    QCOMPARE(dialogs_.size(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), b));
    answer_ = "保存并切换";
    w.goBack(); waitIdle(w);
    QVERIFY(read(b).contains("x+17"));
    w.goForward(); waitIdle(w);
    w.openPath(c); waitIdle(w);
    w.goBack(); waitIdle(w);
    answer_ = "知道了";
    w.openPath(dir + "/missing.md"); waitIdle(w);
    w.goForward(); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), c));
    w.goBack(); waitIdle(w);
    w.goBack(); waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
  }

  void saveAsDuringCloseKeepsOtherDrafts_data() {
    QTest::addColumn<bool>("exitWindow");
    QTest::newRow("close-tab") << false;
    QTest::newRow("exit-window") << true;
  }
  void saveAsDuringCloseKeepsOtherDrafts() {
    QFETCH(bool, exitWindow);
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "alpha\n");
    const QString b = write(dir + "/b.md", "beta\n");
    const QString c = write(dir + "/c.md", "gamma\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.openPathInNewTab(b); waitIdle(w);
    type(w, "beta", " first");
    w.openPathInNewTab(c); waitIdle(w);
    type(w, "gamma", " important");
    if (exitWindow) w.openPathInNewTab(write(dir + "/d.md", "delta\n"));
    else w.activateTab(1);
    waitIdle(w);
    QVERIFY(QFile::remove(b));
    w.saveAsPathHook = [&] { return a; };
    if (exitWindow) {
      answer_ = "保存并退出|另存为…";
      QVERIFY(w.close());
      QCOMPARE(dialogs_.size(), 3);
    } else {
      answer_ = "保存并关闭|另存为…";
      w.closeTab(1); waitIdle(w);
      QCOMPARE(w.tabCount(), 1);
      QVERIFY(FileTreePanel::samePath(w.documentPath(), c));
      QVERIFY(w.tabDirty(0));
      key(w, Qt::Key_S, Qt::ControlModifier);
    }
    QCOMPARE(read(a), QString("beta first\n"));
    QCOMPARE(read(c), QString("gamma important\n"));
  }

  void multiplePinsAndDeletingSiblingTabs() {
    const QString dir = folder();
    const QString sub = dir + "/sub";
    QVERIFY(QDir().mkdir(sub));
    const QString a = write(sub + "/a.md", "alpha\n");
    const QString b = write(sub + "/b.md", "beta\n");
    const QString c = write(dir + "/c.md", "gamma\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w); w.pinTab(0, true);
    w.openPath(b); waitIdle(w); w.pinTab(1, true);
    w.activateTab(0); waitIdle(w);
    w.openPath(dir + "/missing.md"); waitIdle(w);
    QCOMPARE(w.currentTab(), 0);
    w.openPath(c); waitIdle(w);
    QVERIFY(w.tabPinned(0) && w.tabPinned(1) && !w.tabPinned(2));
    w.activateTab(0); waitIdle(w);
    answer_ = "删除";
    w.deletePath(sub); waitIdle(w);
    QVERIFY(!QFileInfo::exists(sub));
    QCOMPARE(w.tabCount(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), c));
  }

  void linkedFolderUsesOneTabAndHighlightsTheSameRow() {
    const QString dir = folder();
    const QString real = dir + "/real", alias = dir + "/alias";
    QVERIFY(QDir().mkpath(real + "/sub"));
    const QString file = write(real + "/sub/a.md", "alpha\n");
#ifdef Q_OS_WIN
    if (QProcess::execute("cmd.exe", {"/d", "/c", "mklink", "/J", QDir::toNativeSeparators(alias),
                                      QDir::toNativeSeparators(real)}) != 0) QSKIP("Junctions unavailable");
#else
    if (!QFile::link(real, alias)) QSKIP("Symlinks unavailable");
#endif
    MainWindow w; start(w);
    w.openFolder(alias);
    w.openPath(file); waitIdle(w);
    type(w, "alpha", " draft");
    w.openPath(alias + "/sub/a.md"); waitIdle(w);
    QVERIFY(dialogs_.isEmpty());
    QCOMPARE(w.tabCount(), 1);
    QVERIFY(w.tabDirty(0));
    auto* panel = w.findChild<FileTreePanel*>();
    QVERIFY(panel);
    QVERIFY(FileTreePanel::samePath(panel->rootPath(), alias));
    QTRY_VERIFY(panel->indexForPath(file).isValid());
    QTRY_VERIFY(panel->isCurrentIndex(panel->indexForPath(file)));
    QTRY_VERIFY(panel->isExpandedIndex(panel->indexForPath(real + "/sub")));
    QVERIFY(panel->isCurrentDirty());
    w.openPathInNewTab(write(real + "/b.md", "beta\n")); waitIdle(w);
    w.openPathInNewTab(alias + "/sub/a.md"); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 0);
    QVERIFY(w.tabDirty(0));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(file), QString("alpha draft\n"));
  }

  void declinedDiskContentBelongsToOneFileOnly() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "alpha\n");
    const QString b = write(dir + "/b.md", "beta\n");
    MainWindow w; w.restoreWorkspace(); start(w);
    auto prefs = w.preferences();
    prefs.externalChange = app_settings::ExternalChange::Ask;
    w.setPreferences(prefs);
    w.openPath(a); waitIdle(w);
    answer_ = "保留当前内容";
    write(a, "shared\n");
    QTRY_COMPARE(dialogs_.size(), 1);
    w.openPath(b); waitIdle(w);
    write(b, "shared\n");
    QTRY_COMPARE(dialogs_.size(), 2);
    write(b, "");
    QTRY_COMPARE(dialogs_.size(), 3);
  }

  void rememberViewFollowsActivatedTab() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString dir = folder();
    MainWindow w; w.restoreWorkspace(); start(w);
    auto p = w.preferences();
    p.defaultView = app_settings::DefaultView::Remember;
    w.setPreferences(p);
    w.openPath(write(dir + "/a.md", "alpha\n")); waitIdle(w);
    w.openPathInNewTab(write(dir + "/b.md", "beta\n")); waitIdle(w);
    w.showSourceMode(); waitIdle(w);
    QVERIFY(w.currentSourceView()->isVisible());
    w.activateTab(0); waitIdle(w);
    QVERIFY(view(w));
    w.openPath(write(dir + "/c.md", "gamma\n")); waitIdle(w);
    QVERIFY(view(w));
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
    const int cTab = w.currentTab();
    QVERIFY(FileTreePanel::samePath(w.tabPath(cTab), c));
    w.activateTab(0); waitIdle(w);
    answer_ = QStringLiteral("删除");
    w.deletePath(c);
    QTRY_COMPARE(w.tabCount(), 2);
    QVERIFY(!QFileInfo::exists(c));
    for (int i = 0; i < w.tabCount(); ++i) QVERIFY(!FileTreePanel::samePath(w.tabPath(i), c));
    QCOMPARE(w.currentTab(), 0);
  }

  // Background tabs keep the core's own spelling of their path when their file
  // or a folder above it is renamed or moved, so they can be shown and saved.
  void backgroundTabsSaveAfterTheirFileOrFolderIsRenamedOrMoved() {
    const QString dir = folder();
    QVERIFY(QDir().mkpath(dir + "/sub"));
    QVERIFY(QDir().mkpath(dir + "/dest"));
    const QString a = write(dir + "/sub/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n");
    MainWindow w; start(w);
    // This case is about the tabs following a move; asking first has its own test.
    auto preferences = w.preferences();
    preferences.confirmMove = false;
    w.setPreferences(preferences);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" 1"));
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.currentTab(), 1);
    // The file itself.
    QVERIFY(w.renameEntry(a, QStringLiteral("a2.md")).value("ok").toBool());
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), dir + "/sub/a2.md"));
    w.activateTab(0); waitIdle(w);
    QCOMPARE(w.currentTab(), 0);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(dir + "/sub/a2.md"), QStringLiteral("# A\n\nalpha 1\n"));
    QCOMPARE(dialogs_, QStringList());
    // Its folder.
    type(w, QStringLiteral("alpha 1"), QStringLiteral("2"));
    w.activateTab(1); waitIdle(w);
    QVERIFY(w.renameEntry(dir + "/sub", QStringLiteral("sub2")).value("ok").toBool());
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), dir + "/sub2/a2.md"));
    w.activateTab(0); waitIdle(w);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(dir + "/sub2/a2.md"), QStringLiteral("# A\n\nalpha 12\n"));
    // Moved to another folder.
    type(w, QStringLiteral("alpha 12"), QStringLiteral("3"));
    w.activateTab(1); waitIdle(w);
    w.movePath(dir + "/sub2/a2.md", dir + "/dest");
    waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), dir + "/dest/a2.md"));
    w.activateTab(0); waitIdle(w);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(dir + "/dest/a2.md"), QStringLiteral("# A\n\nalpha 123\n"));
    // Its folder moved into another one.
    QVERIFY(QDir().mkpath(dir + "/outer"));
    type(w, QStringLiteral("alpha 123"), QStringLiteral("4"));
    w.activateTab(1); waitIdle(w);
    w.movePath(dir + "/dest", dir + "/outer");
    waitIdle(w);
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), dir + "/outer/dest/a2.md"));
    w.activateTab(0); waitIdle(w);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(dir + "/outer/dest/a2.md"), QStringLiteral("# A\n\nalpha 1234\n"));
    QCOMPARE(dialogs_, QStringList());
    QVERIFY(!w.tabDirty(0));
  }

  // [[ completes in whichever tab is shown, also after the newest tab closed.
  void wikiCompletionWorksInEveryTab() {
    const QString dir = folder();
    write(dir + "/target note.md", "# T\n");
    const QString a = write(dir + "/a.md", "Alpha\n");
    const QString b = write(dir + "/b.md", "Beta\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(w.wikiIndex()->ready(), 5000);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("Alpha"), QStringLiteral(" x"));
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QVERIFY(popup);
    // Empty when [[ offered the note, else what happened instead.
    auto completes = [&](const QString& anchor) -> QString {
      DocumentView* shown = view(w);
      if (!shown || shown != w.currentDocumentView()) return QStringLiteral("not the shown tab's view");
      w.activateWindow();
      shown->setFocus();
      if (!shown->revealText(anchor)) return QStringLiteral("anchor not found");
      QTest::keyClick(shown, Qt::Key_End);
      QTest::keyClicks(shown, QStringLiteral(" [[tar"));
      const bool open = QTest::qWaitFor([&] { return popup->isVisible(); }, 2000);
      const QString first = popup->items().value(0).title;
      QTest::keyClick(shown, Qt::Key_Escape);
      if (!open) return QStringLiteral("no list; focus=%1 draft=%2")
                            .arg(QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : QStringLiteral("none"),
                                 test_helpers::windowDraft(w));
      return first == QStringLiteral("target note") ? QString() : QStringLiteral("offered ") + first;
    };
    QString failure = completes(QStringLiteral("Beta"));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    w.activateTab(0); waitIdle(w);
    QVERIFY(!popup->isVisible());
    failure = completes(QStringLiteral("Alpha"));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    // The newest tab closes: the one left still completes.
    answer_ = QStringLiteral("不保存");
    w.closeTab(1);
    QTRY_COMPARE(w.tabCount(), 1);
    failure = completes(QStringLiteral("Alpha"));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
  }

  // Deleting a file a background tab has unsaved changes in warns first; the
  // tab keeps them, and saving or closing it recreates the file or saves it
  // elsewhere, though the core no longer holds its session.
  void deletingADirtyBackgroundTabsFileWarnsAndItsDraftCanBeRecovered() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString c = write(dir + "/c.md", "# C\n\ngamma\n");
    const QString b = write(dir + "/b.md", "# B\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" mine"));
    w.openPath(c); waitIdle(w);
    w.pinTab(w.currentTab(), true);
    type(w, QStringLiteral("gamma"), QStringLiteral(" mine"));
    w.openPath(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 3);
    answer_ = QStringLiteral("删除");
    w.deletePath(a);
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY2(messages_.first().contains(QStringLiteral("a.md")) &&
                 messages_.first().contains(QStringLiteral("未保存")),
             qPrintable(messages_.first()));
    QVERIFY(!QFileInfo::exists(a));
    QCOMPARE(w.tabCount(), 3);
    // Ctrl+S on it: recreated where it was.
    const int aTab = [&] { for (int i = 0; i < w.tabCount(); ++i) if (QFileInfo(w.tabPath(i)).fileName() == "a.md") return i; return -1; }();
    QVERIFY(aTab >= 0);
    w.activateTab(aTab); waitIdle(w);
    answer_ = QStringLiteral("在原位置重新创建");
    key(w, Qt::Key_S, Qt::ControlModifier);
    QTRY_COMPARE(read(a), QStringLiteral("# A\n\nalpha mine\n"));
    QVERIFY(!w.tabDirty(w.currentTab()));
    // The pinned one, deleted too, then closed with "save": saved elsewhere.
    w.activateTab(w.tabCount() - 1); waitIdle(w);
    dialogs_.clear();
    answer_ = QStringLiteral("删除");
    w.deletePath(c);
    QTRY_COMPARE(dialogs_.size(), 1);
    QVERIFY(!QFileInfo::exists(c));
    const QString kept = dir + "/kept.md";
    w.saveAsPathHook = [&] { return kept; };
    const int cTab = [&] { for (int i = 0; i < w.tabCount(); ++i) if (QFileInfo(w.tabPath(i)).fileName() == "c.md") return i; return -1; }();
    QVERIFY(cTab >= 0);
    w.pinTab(cTab, false);
    const int unpinned = [&] { for (int i = 0; i < w.tabCount(); ++i) if (QFileInfo(w.tabPath(i)).fileName() == "c.md") return i; return -1; }();
    answer_ = QStringLiteral("保存并关闭|另存为…");
    w.closeTab(unpinned);
    QTRY_COMPARE(read(kept), QStringLiteral("# C\n\ngamma mine\n"));
    QTRY_COMPARE(w.tabCount(), 2);
  }

  void theStripFollowsEditsAndSavesAndSaveAsNeverMakesTwoTabsOnOneFile() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    const QString c = write(dir + "/c.md", "# C\n\ngamma\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    QVERIFY(!strip(w)->items().at(0).dirty);
    type(w, QStringLiteral("alpha"), QStringLiteral(" x"));
    QTRY_VERIFY(strip(w)->items().at(0).dirty);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QTRY_VERIFY(!strip(w)->items().at(0).dirty);
    // b replaces a (saved); c opens beside it once b has changes.
    w.openPathInNewTab(b); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    type(w, QStringLiteral("beta"), QStringLiteral(" y"));
    // Saved as a, which the other tab holds without changes: that tab goes.
    QVERIFY(w.saveShownTo(a));
    QCOMPARE(w.tabCount(), 1);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QCOMPARE(read(a), QStringLiteral("# B\n\nbeta y\n"));
    QCOMPARE(strip(w)->items().at(0).title, QStringLiteral("a.md"));
    // c with unsaved changes in another tab: saving over it is refused.
    w.openPathInNewTab(c); waitIdle(w);
    type(w, QStringLiteral("gamma"), QStringLiteral(" z"));
    w.activateTab(0); waitIdle(w);
    type(w, QStringLiteral("beta y"), QStringLiteral("y"));
    answer_ = QStringLiteral("知道了");
    QVERIFY(!w.saveShownTo(c));
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(read(c), QStringLiteral("# C\n\ngamma\n"));
    QVERIFY(w.tabDirty(1));
    w.activateTab(1); waitIdle(w);
    key(w, Qt::Key_S, Qt::ControlModifier);
    QCOMPARE(read(c), QStringLiteral("# C\n\ngamma z\n"));
    answer_ = QStringLiteral("不保存");
  }

  void closingTheWindowAsksOnceForEachTabWithUnsavedChanges() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    const QString c = write(dir + "/c.md", "# C\n\ngamma\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    type(w, QStringLiteral("alpha"), QStringLiteral(" 1"));
    w.openPath(b); waitIdle(w);
    type(w, QStringLiteral("beta"), QStringLiteral(" 2"));
    w.openPath(c); waitIdle(w);
    type(w, QStringLiteral("gamma"), QStringLiteral(" 3"));
    // Closing from the middle tab: each tab is asked about exactly once.
    w.activateTab(1); waitIdle(w);
    answer_ = QStringLiteral("不保存并退出");
    QVERIFY(w.close());
    QCOMPARE(dialogs_.size(), 3);
    QCOMPARE(read(a), QStringLiteral("# A\n\nalpha\n"));
    QCOMPARE(read(b), QStringLiteral("# B\n\nbeta\n"));
    QCOMPARE(read(c), QStringLiteral("# C\n\ngamma\n"));
  }

  void readingWidthAndTextSizeReachBackgroundTabs() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nalpha\n");
    const QString b = write(dir + "/b.md", "# B\n\nbeta\n");
    MainWindow w; start(w);
    w.openPath(a); waitIdle(w);
    w.openPathInNewTab(b); waitIdle(w);
    auto preferences = w.preferences();
    preferences.readingWidth = app_settings::ReadingWidth::Narrow;
    preferences.textSize = app_settings::TextSize::Larger;
    w.setPreferences(preferences);
    waitIdle(w);
    const qreal width = w.currentDocumentView()->document()->textWidth();
    const qreal points = w.currentSourceView()->font().pointSizeF();
    w.activateTab(0); waitIdle(w);
    QCOMPARE(w.currentDocumentView()->document()->textWidth(), width);
    QCOMPARE(w.currentSourceView()->font().pointSizeF(), points);
    preferences.readingWidth = app_settings::ReadingWidth::Standard;
    preferences.textSize = app_settings::TextSize::Standard;
    w.setPreferences(preferences);
  }

  void pinnedTabsStayFirstWhenDraggedAndDeletingTheShownTabLeavesNoEmptyTab() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n");
    const QString b = write(dir + "/b.md", "# B\n");
    const QString c = write(dir + "/c.md", "# C\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    w.openPath(a); waitIdle(w);
    w.openPathInNewTab(b); waitIdle(w);
    w.openPathInNewTab(c); waitIdle(w);
    w.pinTab(0, true);
    QApplication::processEvents();
    TabStrip* tabs = strip(w);
    auto settleTabs = [&] {
      for (int i = 0; i < tabs->count(); ++i)
        QTRY_COMPARE_WITH_TIMEOUT(tabs->paintedTabRect(i), tabs->tabRect(i), 1000);
    };
    auto drag = [&](int from, const QPoint& to) {
      settleTabs();
      const QPoint start = tabs->tabRect(from).center();
      QTest::mousePress(tabs, Qt::LeftButton, Qt::NoModifier, start);
      for (int step = 1; step <= 4; ++step) {
        const QPoint at = start + (to - start) * step / 4;
        QMouseEvent move(QEvent::MouseMove, at, tabs->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tabs, &move);
      }
      QTest::mouseRelease(tabs, Qt::LeftButton, Qt::NoModifier, to);
      QApplication::processEvents();
    };
    // An unpinned tab dropped before the pinned one stays after it.
    drag(2, tabs->tabRect(0).topLeft() + QPoint(2, 5));
    QVERIFY(w.tabPinned(0));
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), a));
    QVERIFY(FileTreePanel::samePath(w.tabPath(1), c));
    // The pinned tab dropped at the end stays first.
    drag(0, tabs->tabRect(2).topRight() + QPoint(-2, 5));
    QVERIFY(FileTreePanel::samePath(w.tabPath(0), a));
    QVERIFY(w.tabPinned(0));
    // The shown tab's file deleted: its tab goes, a neighbour is shown.
    w.activateTab(2); waitIdle(w);
    const QString shown = w.documentPath();
    answer_ = QStringLiteral("删除");
    w.deletePath(shown);
    QTRY_COMPARE(w.tabCount(), 2);
    QVERIFY(!w.documentPath().isEmpty());
    for (int i = 0; i < w.tabCount(); ++i) QVERIFY(!w.tabPath(i).isEmpty());
  }

  // Settings > Editing > Open documents: "in a new tab" gives every document
  // opened with a plain click its own tab; one already open is shown, an empty
  // tab takes the first, and Back/Forward stay within their tab.
  void theNewTabChoiceOpensEachDocumentInItsOwnTab() {
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\n[to c](c.md) and [[e]]\n");
    const QString b = write(dir + "/b.md", "# B\n");
    const QString c = write(dir + "/c.md", "# C\n");
    const QString d = write(dir + "/d.md", "# D\n");
    const QString e = write(dir + "/e.md", "# E\n");
    MainWindow w; start(w);
    w.openFolder(dir);
    QTRY_VERIFY_WITH_TIMEOUT(w.wikiIndex()->ready(), 5000);
    auto preferences = w.preferences();
    preferences.openTarget = app_settings::OpenTarget::NewTab;
    w.setPreferences(preferences);
    // Clicks in the file panel (openPath with offerSave, as openFromTree does).
    w.openPath(a, false, true); waitIdle(w);
    QCOMPARE(w.tabCount(), 1);
    w.openPath(b, false, true); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 1);
    w.openPath(a, false, true); waitIdle(w);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 0);
    // A relative link and a wiki link from a.
    emit w.currentDocumentView()->linkActivated(QStringLiteral("c.md"));
    waitIdle(w);
    QCOMPARE(w.tabCount(), 3);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), c));
    w.activateTab(0); waitIdle(w);
    emit w.currentDocumentView()->linkActivated(QStringLiteral("vellora-wikilink:e"));
    waitIdle(w);
    QCOMPARE(w.tabCount(), 4);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), e));
    QCOMPARE(dialogs_, QStringList());
    // "In this tab" again: a saved tab is replaced, and gains history.
    preferences.openTarget = app_settings::OpenTarget::CurrentTab;
    w.setPreferences(preferences);
    const int shown = w.currentTab();
    w.openPath(d, false, true); waitIdle(w);
    QCOMPARE(w.tabCount(), 4);
    QCOMPARE(w.currentTab(), shown);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), d));
    // Back and Forward stay in that tab whatever the choice.
    preferences.openTarget = app_settings::OpenTarget::NewTab;
    w.setPreferences(preferences);
    w.goBack(); waitIdle(w);
    QCOMPARE(w.tabCount(), 4);
    QCOMPARE(w.currentTab(), shown);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), e));
    w.goForward(); waitIdle(w);
    QCOMPARE(w.tabCount(), 4);
    QVERIFY(FileTreePanel::samePath(w.documentPath(), d));
    preferences.openTarget = app_settings::OpenTarget::CurrentTab;
    w.setPreferences(preferences);
  }

  void aSinglePinnedTabAndTabsHeldBackByADialogComeBack() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n");
    const QString b = write(dir + "/b.md", "# B\n");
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
    }
    {
      MainWindow w;
      w.restoreWorkspace();
      start(w);
      QVERIFY(w.openLastFile());
      QTRY_VERIFY_WITH_TIMEOUT(FileTreePanel::samePath(w.documentPath(), a), 5000);
      QTRY_VERIFY_WITH_TIMEOUT(w.tabPinned(0), 5000);
      QCOMPARE(w.tabCount(), 1);
      w.openPathInNewTab(b); waitIdle(w);
      QCOMPARE(w.tabCount(), 2);
    }
    // A dialog open while the tabs come back: they wait for it, none is lost.
    {
      MainWindow w;
      w.restoreWorkspace();
      start(w);
      w.holdModalForTest(true);
      QVERIFY(w.openLastFile());
      QTest::qWait(600);
      w.holdModalForTest(false);
      QTRY_COMPARE_WITH_TIMEOUT(w.tabCount(), 2, 5000);
      QTRY_VERIFY_WITH_TIMEOUT(w.tabPinned(0), 5000);
      QVERIFY(FileTreePanel::samePath(w.tabPath(0), a));
      QVERIFY(FileTreePanel::samePath(w.tabPath(1), b));
    }
    // The file shown last is gone: the other tabs still come back.
    QVERIFY(QFile::remove(b));
    {
      MainWindow w;
      w.restoreWorkspace();
      start(w);
      QVERIFY(w.openLastFile());
      QTRY_VERIFY_WITH_TIMEOUT(FileTreePanel::samePath(w.documentPath(), a), 5000);
      QCOMPARE(w.tabCount(), 1);
    }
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

  void autoHideToolbarDocksWhenSwitchingToTopTabAndKeepsMiddleScroll_data() {
    QTest::addColumn<bool>("motion");
    QTest::newRow("motion") << true;
    QTest::newRow("reduced-motion") << false;
  }

  void autoHideToolbarDocksWhenSwitchingToTopTabAndKeepsMiddleScroll() {
    QFETCH(bool, motion);
    qApp->setProperty("velloraTestSurfaceMotion", motion);
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    const QString dir = folder();
    auto longDoc = [](const QString& title) {
      QString text = QStringLiteral("# %1\n\n").arg(title);
      for (int i = 0; i < 100; ++i)
        text += QStringLiteral("Paragraph %1 with enough text to scroll past the auto-hiding toolbar.\n\n").arg(i);
      return text.toUtf8();
    };
    const QString a = write(dir + "/a.md", longDoc(QStringLiteral("Doc A")));
    const QString b = write(dir + "/b.md", longDoc(QStringLiteral("Doc B")));
    const QString mid = write(dir + "/mid.md", longDoc(QStringLiteral("Doc M")));
    const QString shortDoc = write(dir + "/short.md", "# Short\n\nOne paragraph.\n");

    MainWindow w;
    start(w);
    auto* toolbar = w.findChild<Toolbar*>();
    QVERIFY(toolbar);
    app_settings::Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    w.openPath(a);
    waitIdle(w);
    w.openPathInNewTab(b);
    waitIdle(w);

    auto allAnimationsStopped = [](const QObject* root, const QString& name) {
      const auto anims = root->findChildren<QVariantAnimation*>(name);
      for (const auto* item : anims) {
        if (item && item->state() != QAbstractAnimation::Stopped) return false;
      }
      return true;
    };
    auto waitToolbarMotion = [&] {
      QTRY_VERIFY_WITH_TIMEOUT(allAnimationsStopped(&w, QStringLiteral("toolbarMotion")), 2500);
    };
    auto pointAtDocument = [&] {
      DocumentView* v = view(w);
      QVERIFY(v);
      const QPoint centre = v->viewport()->rect().center();
      if (toolbar->isVisibleTo(&w)) QTest::mouseMove(toolbar, toolbar->rect().center());
      QTest::mouseMove(v->viewport(), centre - QPoint(7, 7));
      QTest::mouseMove(v->viewport(), centre);
      QTRY_VERIFY(!toolbar->underMouse());
      if (TabStrip* s = strip(w); s && s->isVisibleTo(&w)) QTRY_VERIFY(!s->underMouse());
    };
    auto topChromeBottom = [&]() -> int {
      int edge = 0;
      if (toolbar->isVisibleTo(&w))
        edge = qMax(edge, toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
      if (TabStrip* s = strip(w); s && s->isVisibleTo(&w))
        edge = qMax(edge, s->mapTo(&w, QPoint(0, s->height())).y());
      return edge;
    };
    auto verifyTopUnobstructed = [&](DocumentView* v) {
      QVERIFY(v);
      const int chromeEdge = topChromeBottom();
      const int viewTop = v->viewport()->mapTo(&w, QPoint(0, 0)).y();
      const int viewBottom = v->viewport()->mapTo(&w, QPoint(0, v->viewport()->height())).y();
      QVERIFY2(viewTop >= chromeEdge,
               qPrintable(QStringLiteral("viewTop=%1 chromeEdge=%2").arg(viewTop).arg(chromeEdge)));
      QTextBlock first = v->document()->begin();
      while (first.isValid() && first.text().trimmed().isEmpty()) first = first.next();
      QVERIFY(first.isValid());
      const QRectF docRect = v->document()->documentLayout()->blockBoundingRect(first);
      const QPoint firstTop = v->viewport()->mapTo(&w, QPoint(0, qRound(docRect.top() + 32 - v->scrollValue())));
      const QPoint firstBottom =
          v->viewport()->mapTo(&w, QPoint(0, qRound(docRect.bottom() + 32 - v->scrollValue())));
      QVERIFY2(firstTop.y() >= chromeEdge,
               qPrintable(QStringLiteral("firstTop=%1 chromeEdge=%2").arg(firstTop.y()).arg(chromeEdge)));
      QVERIFY2(firstBottom.y() <= viewBottom,
               qPrintable(QStringLiteral("firstBottom=%1 viewBottom=%2").arg(firstBottom.y()).arg(viewBottom)));
    };
    auto hideToolbarByScrolling = [&] {
      pointAtDocument();
      QScrollBar* bar = view(w)->verticalScrollBar();
      const int base = qMax(toolbar->height() * 2, bar->value());
      if (base > bar->maximum() - 200) bar->setValue(toolbar->height() * 2);
      bar->setValue(bar->value() + qMax(200, toolbar->height() * 4));
      waitToolbarMotion();
      QVERIFY(w.toolbarHidden() && !toolbar->isVisibleTo(&w));
    };

    // Clicking back to tab A (at scroll 0) docks the hidden toolbar above A.
    QCOMPARE(w.currentTab(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(strip(w)->shownTabRect(0), strip(w)->tabRect(0), 1000);
    hideToolbarByScrolling();
    QTest::mouseClick(strip(w), Qt::LeftButton, {}, strip(w)->tabRect(0).center());
    waitToolbarMotion();
    QCOMPARE(w.currentTab(), 0);
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(view(w)->verticalScrollBar()->value(), 0);
    verifyTopUnobstructed(view(w));

    // Ctrl+Tab back to tab A (at scroll 0) docks the hidden toolbar above A.
    w.activateTab(1);
    hideToolbarByScrolling();
    key(w, Qt::Key_Tab, Qt::ControlModifier);
    waitToolbarMotion();
    QCOMPARE(w.currentTab(), 0);
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(view(w)->verticalScrollBar()->value(), 0);
    verifyTopUnobstructed(view(w));

    // Switching back to a tab with a shallow scroll (< toolbar height) docks
    // the toolbar without shifting the tab's saved scroll position.
    const int shallow = qBound(1, 20, toolbar->height() - 1);
    view(w)->verticalScrollBar()->setValue(shallow);
    QCOMPARE(view(w)->verticalScrollBar()->value(), shallow);
    w.activateTab(1);
    hideToolbarByScrolling();
    w.activateTab(0);
    waitToolbarMotion();
    QCOMPARE(w.currentTab(), 0);
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(view(w)->verticalScrollBar()->value(), shallow);
    QVERIFY(view(w)->viewport()->mapTo(&w, QPoint(0, 0)).y() >= topChromeBottom());
    view(w)->verticalScrollBar()->setValue(0);

    auto tabIndex = [&](const QString& targetPath) {
      for (int i = 0; i < w.tabCount(); ++i)
        if (FileTreePanel::samePath(w.tabPath(i), targetPath)) return i;
      return -1;
    };

    // Switching back to a tab parked mid-document preserves its exact scroll position.
    w.openPathInNewTab(mid);
    waitIdle(w);
    QVERIFY(tabIndex(mid) >= 0 && tabIndex(b) >= 0);
    QScrollBar* midBar = view(w)->verticalScrollBar();
    const int targetMiddle = qMax(toolbar->height() * 4, midBar->maximum() / 2);
    midBar->setValue(targetMiddle);
    waitToolbarMotion();
    const int savedMiddleScroll = midBar->value();
    QVERIFY(savedMiddleScroll > toolbar->height());
    w.activateTab(tabIndex(b));
    hideToolbarByScrolling();
    w.activateTab(tabIndex(mid));
    waitToolbarMotion();
    QVERIFY(FileTreePanel::samePath(w.documentPath(), mid));
    QCOMPARE(view(w)->verticalScrollBar()->value(), savedMiddleScroll);

    // Closing a scrolled tab returns to an unscrollable short tab with the bar docked.
    w.closeTab(tabIndex(mid));
    w.activateTab(tabIndex(b));
    w.openPathInNewTab(shortDoc);
    waitIdle(w);
    QCOMPARE(view(w)->verticalScrollBar()->maximum(), 0);
    w.activateTab(tabIndex(b));
    hideToolbarByScrolling();
    w.closeTab(tabIndex(b));
    waitToolbarMotion();
    QVERIFY(FileTreePanel::samePath(w.documentPath(), shortDoc));
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(view(w)->verticalScrollBar()->value(), 0);
    verifyTopUnobstructed(view(w));

    // Closing a scrolled tab returns to a long tab at 0 with its first line visible.
    w.openPathInNewTab(b);
    waitIdle(w);
    w.closeTab(tabIndex(shortDoc));  // Remove shortDoc so closing B returns directly to A.
    QCOMPARE(w.tabCount(), 2);
    w.activateTab(tabIndex(b));
    hideToolbarByScrolling();
    w.closeTab(tabIndex(b));
    waitToolbarMotion();
    QVERIFY(FileTreePanel::samePath(w.documentPath(), a));
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(view(w)->verticalScrollBar()->value(), 0);
    verifyTopUnobstructed(view(w));
  }
  // An open formula editor holds an edit the tab has not seen. Leaving the tab
  // applies it, so closing that tab in the background, or the window, asks
  // instead of dropping it.
  void leavingATabAppliesTheOpenFormulaEditor_data() {
    QTest::addColumn<bool>("closeWindow");
    QTest::newRow("close-tab") << false;
    QTest::newRow("close-window") << true;
  }
  void leavingATabAppliesTheOpenFormulaEditor() {
    QFETCH(bool, closeWindow);
    const QString dir = folder();
    const QString a = write(dir + "/a.md", "# A\n\nmath $x+1$ here\n");
    const QString b = write(dir + "/b.md", "# B\n");
    dialogs_.clear();
    answer_ = QStringLiteral("不保存");
    auto* w = new MainWindow; start(*w);
    w->openPath(a); waitIdle(*w);
    w->pinTab(0, true);
    w->openPath(b); waitIdle(*w);
    w->pinTab(0, false);
    QCOMPARE(w->tabCount(), 2);
    w->activateTab(0); waitIdle(*w);
    DocumentView* v = view(*w);
    const int at = v->document()->toPlainText().indexOf(QChar::ObjectReplacementCharacter);
    QVERIFY(at >= 0 && v->editMathAt(at));
    v->setMathEditorText("y+2");
    w->activateTab(1); waitIdle(*w);
    if (closeWindow) w->close(); else w->closeTab(0);
    QTRY_COMPARE(dialogs_.size(), 1);
    QCOMPARE(read(a), QStringLiteral("# A\n\nmath $x+1$ here\n"));
    delete w;
  }

  void revisionsStoragePrivacyQuotasBomAndValidation() {
    const revisions::Limits defaults;
    QCOMPARE(defaults.maxPerFile, 50);
    QCOMPARE(defaults.maxBytesPerFile, qint64(64) * 1024 * 1024);
    QCOMPARE(defaults.maxTotalBytes, qint64(256) * 1024 * 1024);
    QCOMPARE(defaults.maxSnapshotBytes, qint64(16) * 1024 * 1024);
    QCOMPARE(defaults.largeSnapshotBytes, qint64(2) * 1024 * 1024);
    QCOMPARE(defaults.autoSaveMinIntervalMs, qint64(60) * 1000);
    QCOMPARE(defaults.largeAutoSaveMinIntervalMs, qint64(5) * 60 * 1000);

    // Under VELLORA_CONFLICT_TEST_HOOKS without an override, default root stays inside temp.
    revisions::setRootOverrideForTesting(QString());
    const QString defaultTestRoot = FileTreePanel::expandedPath(revisions::storageRoot());
    const QString tempPrefix = FileTreePanel::expandedPath(QDir::tempPath());
    QVERIFY(!defaultTestRoot.isEmpty());
    QVERIFY2(defaultTestRoot.startsWith(tempPrefix, Qt::CaseInsensitive),
             qPrintable(defaultTestRoot + QStringLiteral(" vs ") + tempPrefix));

    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
      revisions::setSaveTargetPickerForTesting({});
    });

    const QString dir = folder();
    const QString doc = write(dir + QStringLiteral("/secret_note_name.md"), "# init\n");
    const QString doc2 = write(dir + QStringLiteral("/second_secret_file.md"), "# two\n");

    QVERIFY(!revisions::record(QString(), QStringLiteral("ignored")));

    // Empty snapshot is preserved and deduplicated.
    QVERIFY(revisions::record(doc, QString()));
    QVERIFY(revisions::record(doc, QString()));
    auto entries = revisions::list(doc);
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().byteSize, 0);
    const auto emptyBody = revisions::read(doc, entries.first().id);
    QVERIFY(emptyBody.has_value());
    QVERIFY(emptyBody->isEmpty());

    // UTF-8 BOM is preserved end-to-end; A -> B -> A keeps all three distinct steps.
    const QString withBom = QString(QChar(0xFEFF)) + QStringLiteral("# Title\nbody\n");
    QVERIFY(revisions::record(doc, withBom));
    QVERIFY(revisions::record(doc, withBom));  // deduplicated
    QVERIFY(revisions::record(doc, QStringLiteral("# Title\nbody v2\n")));
    QVERIFY(revisions::record(doc, withBom));
    entries = revisions::list(doc);
    QCOMPARE(entries.size(), 4);
    const auto bomBody = revisions::read(doc, entries.first().id);
    QVERIFY(bomBody.has_value());
    QCOMPARE(*bomBody, withBom);
    QVERIFY(bomBody->startsWith(QChar(0xFEFF)));

    // Privacy check: no file name, folder name, or absolute path leaked on disk.
    bool sawBomBytes = false;
    QDirIterator it(revRoot.path(), QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
      const QString entryPath = it.next();
      const QString rel = QDir(revRoot.path()).relativeFilePath(entryPath);
      QVERIFY(!rel.contains(QStringLiteral("secret_note_name"), Qt::CaseInsensitive));
      QVERIFY(!rel.contains(QFileInfo(dir).fileName(), Qt::CaseInsensitive));
      if (QFileInfo(entryPath).isFile()) {
        const QByteArray raw = test_helpers::readBytes(entryPath);
        QVERIFY(!raw.contains("secret_note_name"));
        if (raw.startsWith("\xEF\xBB\xBF")) sawBomBytes = true;
      }
    }
    QVERIFY(sawBomBytes);

    // Hash integrity check and read size cap.
    const QString newestId = entries.first().id;
    QString newestFilePath;
    {
      QDirIterator fit(revRoot.path(), {newestId + QStringLiteral(".rev")}, QDir::Files, QDirIterator::Subdirectories);
      if (fit.hasNext()) newestFilePath = fit.next();
    }
    QVERIFY(!newestFilePath.isEmpty());
    {
      revisions::Limits tinyCap;
      tinyCap.maxSnapshotBytes = 4;
      revisions::setLimitsForTesting(tinyCap);
      QVERIFY(!revisions::read(doc, newestId).has_value());
      revisions::setLimitsForTesting(std::nullopt);
      QVERIFY(revisions::read(doc, newestId).has_value());
    }
    const QByteArray originalRevBytes = test_helpers::readBytes(newestFilePath);
    QVERIFY(test_helpers::writeBytes(newestFilePath, originalRevBytes + "tampered"));
    QVERIFY(!revisions::read(doc, newestId).has_value());
    QVERIFY(test_helpers::writeBytes(newestFilePath, originalRevBytes));
    QVERIFY(revisions::read(doc, newestId).has_value());

    // Per-file count, per-file byte quota, snapshot cap, and global quota pruning.
    const QString unrelated = QFileInfo(newestFilePath).dir().filePath(QStringLiteral("unrelated.rev"));
    QVERIFY(test_helpers::writeBytes(unrelated, "keep"));
    QVERIFY(revisions::clear(doc));
    QCOMPARE(test_helpers::readBytes(unrelated), QByteArray("keep"));
    QVERIFY(revisions::list(doc).isEmpty());

    revisions::Limits limits;
    limits.maxPerFile = 3;
    limits.maxBytesPerFile = 64;
    limits.maxTotalBytes = 80;
    limits.maxSnapshotBytes = 32;
    revisions::setLimitsForTesting(limits);

    QVERIFY(!revisions::record(doc, QString(40, QLatin1Char('x'))));  // exceeds maxSnapshotBytes
    for (int i = 0; i < 5; ++i) {
      QVERIFY(revisions::record(doc, QStringLiteral("rev-%1-payload").arg(i)));
    }
    entries = revisions::list(doc);
    QCOMPARE(entries.size(), 3);
    QCOMPARE(revisions::read(doc, entries.first().id).value_or(QString()), QStringLiteral("rev-4-payload"));

    // Write enough across doc2 to trigger global quota eviction of oldest entries.
    for (int i = 0; i < 4; ++i) {
      QVERIFY(revisions::record(doc2, QStringLiteral("other-%1-").arg(i) + QString(16, QLatin1Char('a' + i))));
    }
    revisions::flushBackgroundTasks();
    qint64 totalBytes = 0;
    for (const auto& e : revisions::list(doc)) totalBytes += e.byteSize;
    for (const auto& e : revisions::list(doc2)) totalBytes += e.byteSize;
    QVERIFY(totalBytes <= limits.maxTotalBytes);

    QVERIFY(revisions::clear(doc));
    QVERIFY(revisions::clear(doc2));
    QVERIFY(revisions::list(doc).isEmpty());
    QVERIFY(revisions::list(doc2).isEmpty());
  }

  void revisionsGlobalCleanupPrefersLatestAndPreservesMeta() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    auto findRevFile = [&](const QString& id) -> QString {
      QDirIterator it(revRoot.path(), {id + QStringLiteral(".rev")}, QDir::Files, QDirIterator::Subdirectories);
      return it.hasNext() ? it.next() : QString();
    };
    auto ageSnapshot = [&](const revisions::Entry& entry, qint64 deltaMs) -> bool {
      revisions::flushBackgroundTasks();
      const QString file = findRevFile(entry.id);
      if (file.isEmpty()) return false;
      const qint64 aged = qMax<qint64>(1, entry.savedAtMs - deltaMs);
      const QString tsHex = QString::number(static_cast<quint64>(aged), 16).rightJustified(16, QLatin1Char('0'));
      const QString newId = tsHex + entry.id.mid(16);
      return QFile::rename(file, QFileInfo(file).dir().filePath(newId + QStringLiteral(".rev")));
    };

    const QString dir = folder();
    const QString oldDoc = write(dir + QStringLiteral("/old.md"), "old");
    const QString busyDoc = write(dir + QStringLiteral("/busy.md"), "busy");

    // Phase 1: Global cleanup evicts non-latest snapshots of busyDoc first so
    // oldDoc keeps its single (oldest overall) latest snapshot and `.meta`.
    revisions::Limits limits;
    limits.maxPerFile = 10;
    limits.maxSnapshotBytes = 64;
    limits.maxBytesPerFile = 256;
    limits.maxTotalBytes = 100;
    revisions::setLimitsForTesting(limits);

    const QString oldPayload = QStringLiteral("old-") + QString(36, QLatin1Char('o'));
    QVERIFY(revisions::record(oldDoc, oldPayload));
    const auto oldEntries = revisions::list(oldDoc);
    QCOMPARE(oldEntries.size(), 1);
    const QString oldBucketDir = QFileInfo(findRevFile(oldEntries.first().id)).absolutePath();
    QVERIFY(QFileInfo::exists(QDir(oldBucketDir).filePath(QStringLiteral(".meta"))));
    QVERIFY(ageSnapshot(oldEntries.first(), 7200LL * 1000));
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);

    for (int i = 0; i < 3; ++i) {
      QVERIFY(revisions::record(busyDoc, QStringLiteral("busy-%1-").arg(i) + QString(23, QLatin1Char('a' + i))));
    }
    revisions::flushBackgroundTasks();

    const auto keptOld = revisions::list(oldDoc);
    const auto keptBusy = revisions::list(busyDoc);
    QCOMPARE(keptOld.size(), 1);
    QCOMPARE(revisions::read(oldDoc, keptOld.first().id).value_or(QString()), oldPayload);
    QVERIFY(QFileInfo::exists(QDir(oldBucketDir).filePath(QStringLiteral(".meta"))));
    QVERIFY(!keptBusy.isEmpty());
    QCOMPARE(revisions::read(busyDoc, keptBusy.first().id).value_or(QString()),
             QStringLiteral("busy-2-") + QString(23, QLatin1Char('c')));
    const QString busyBucketDir = QFileInfo(findRevFile(keptBusy.first().id)).absolutePath();
    QVERIFY(QFileInfo::exists(QDir(busyBucketDir).filePath(QStringLiteral(".meta"))));
    qint64 phase1Bytes = 0;
    for (const auto& e : keptOld) phase1Bytes += e.byteSize;
    for (const auto& e : keptBusy) phase1Bytes += e.byteSize;
    QVERIFY(phase1Bytes <= limits.maxTotalBytes);

    // Phase 2: Global soft limit (`maxTotalBytes`) never silently wipes any
    // document's sole/latest recovery point to zero, even when the sum of latest
    // snapshots alone exceeds `maxTotalBytes`.
    QVERIFY(revisions::clearAll());
    limits.maxBytesPerFile = 64;
    limits.maxTotalBytes = 90;
    limits.largeSnapshotBytes = 35;
    revisions::setLimitsForTesting(limits);

    const QString docA = write(dir + QStringLiteral("/docA.md"), "a");
    const QString docB = write(dir + QStringLiteral("/docB.md"), "b");
    const QString docC = write(dir + QStringLiteral("/docC.md"), "c");
    const QString payload40A = QString(40, QLatin1Char('A'));
    const QString payload40B = QString(40, QLatin1Char('B'));
    const QString payload40C = QString(40, QLatin1Char('C'));

    QVERIFY(revisions::record(docA, payload40A));
    const auto aEntries = revisions::list(docA);
    QCOMPARE(aEntries.size(), 1);
    const QString bucketDirA = QFileInfo(findRevFile(aEntries.first().id)).absolutePath();
    QVERIFY(ageSnapshot(aEntries.first(), 7200LL * 1000));

    QVERIFY(revisions::record(docB, payload40B));
    const auto bEntries = revisions::list(docB);
    QCOMPARE(bEntries.size(), 1);
    const QString bucketDirB = QFileInfo(findRevFile(bEntries.first().id)).absolutePath();
    QVERIFY(ageSnapshot(bEntries.first(), 3600LL * 1000));

    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);

    QVERIFY(revisions::record(docC, payload40C));
    revisions::flushBackgroundTasks();

    // All three documents keep their latest snapshot and `.meta` despite 120 > 90 soft limit.
    QCOMPARE(revisions::list(docA).size(), 1);
    QCOMPARE(revisions::read(docA, revisions::list(docA).first().id).value_or(QString()), payload40A);
    QVERIFY(QFileInfo::exists(QDir(bucketDirA).filePath(QStringLiteral(".meta"))));
    QCOMPARE(revisions::list(docB).size(), 1);
    QCOMPARE(revisions::list(docC).size(), 1);
    QVERIFY(revisions::hasHistory(docA, false));
    QVERIFY(revisions::hasHistory(docB, false));
    QVERIFY(revisions::hasHistory(docC, false));
    QVERIFY(QFileInfo::exists(QDir(bucketDirB).filePath(QStringLiteral(".meta"))));

    // Phase 3: When evicting non-latest snapshots to meet the soft limit, large
    // non-latest snapshots are thinned before older small non-latest snapshots.
    QVERIFY(revisions::clearAll());
    limits.maxPerFile = 10;
    limits.maxSnapshotBytes = 64;
    limits.maxBytesPerFile = 256;
    limits.maxTotalBytes = 100;
    limits.largeSnapshotBytes = 35;
    revisions::setLimitsForTesting(limits);

    const QString smallDoc = write(dir + QStringLiteral("/small_old.md"), "s");
    const QString largeDoc = write(dir + QStringLiteral("/large_busy.md"), "l");
    QVERIFY(revisions::record(smallDoc, QStringLiteral("small-v1-123456")));
    QVERIFY(revisions::record(smallDoc, QStringLiteral("small-v2-123456")));
    const auto smallEntries = revisions::list(smallDoc);
    QCOMPARE(smallEntries.size(), 2);
    QVERIFY(ageSnapshot(smallEntries.last(), 7200LL * 1000));
    QVERIFY(ageSnapshot(smallEntries.first(), 3600LL * 1000));
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);

    QVERIFY(revisions::record(largeDoc, QString(45, QLatin1Char('L'))));
    QVERIFY(revisions::record(largeDoc, QString(45, QLatin1Char('M'))));
    revisions::flushBackgroundTasks();

    // Total was 15+15+45+45 = 120 > 100; evicting largeDoc's older 45B snapshot
    // drops total to 75 <= 100 while preserving both snapshots of smallDoc.
    QCOMPARE(revisions::list(smallDoc).size(), 2);
    QCOMPARE(revisions::list(largeDoc).size(), 1);
    QCOMPARE(revisions::read(largeDoc, revisions::list(largeDoc).first().id).value_or(QString()),
             QString(45, QLatin1Char('M')));
  }

  void revisionsAsyncOrderedQueueLifecycleAndSafety() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    const QString dir = folder();
    const QString doc = write(dir + QStringLiteral("/ordered.md"), "# init\n");
    const QString renamed = dir + QStringLiteral("/ordered-renamed.md");

    // 1. Ordered async writes preserve strict FIFO order and are visible immediately
    //    to list()/read() without manual flush.
    QVector<revisions::RecordStatus> statuses;
    QObject receiver;
    for (int i = 1; i <= 4; ++i) {
      revisions::recordAsync(doc, QStringLiteral("version-%1").arg(i), revisions::SaveKind::Manual, &receiver,
                             [&](revisions::RecordStatus st) { statuses.push_back(st); });
    }
    const auto entries = revisions::list(doc);
    QCOMPARE(entries.size(), 4);
    QCOMPARE(revisions::read(doc, entries.first().id).value_or(QString()), QStringLiteral("version-4"));
    QCOMPARE(revisions::read(doc, entries.last().id).value_or(QString()), QStringLiteral("version-1"));
    QTRY_COMPARE(statuses.size(), 4);
    for (const auto st : statuses) QCOMPARE(st, revisions::RecordStatus::Recorded);

    // 2. Destroying the callback context while async writes are in flight never
    //    dangles or crashes, and the snapshot still lands safely on disk.
    {
      auto ephemeral = std::make_unique<QObject>();
      bool callbackRan = false;
      revisions::recordAsync(doc, QStringLiteral("after-ephemeral-destroy"), revisions::SaveKind::Manual,
                             ephemeral.get(), [&](revisions::RecordStatus) { callbackRan = true; });
      ephemeral.reset();
      revisions::flushPendingWrites();
      QCoreApplication::processEvents();
      QVERIFY(!callbackRan);
    }
    const auto afterEphemeral = revisions::list(doc);
    QCOMPARE(afterEphemeral.size(), 5);
    QCOMPARE(revisions::read(doc, afterEphemeral.first().id).value_or(QString()),
             QStringLiteral("after-ephemeral-destroy"));

    // 3. Rekey drains pending writes before migrating so fresh snapshots follow rename.
    revisions::recordAsync(doc, QStringLiteral("before-rekey"), revisions::SaveKind::Manual);
    QVERIFY(revisions::rekey(doc, renamed));
    QVERIFY(revisions::list(doc).isEmpty());
    const auto moved = revisions::list(renamed);
    QCOMPARE(moved.size(), 6);
    QCOMPARE(revisions::read(renamed, moved.first().id).value_or(QString()), QStringLiteral("before-rekey"));

    // 4. Clear cancels/waits safely so queued writes never resurrect cleared history.
    for (int i = 0; i < 8; ++i) {
      revisions::recordAsync(renamed, QStringLiteral("burst-%1").arg(i), revisions::SaveKind::Manual);
    }
    QVERIFY(revisions::clear(renamed));
    revisions::flushBackgroundTasks();
    QVERIFY(revisions::list(renamed).isEmpty());

    // 5. Status reporting distinguishes TooLarge, Failed, Deduplicated, and Throttled,
    //    and leaves existing snapshots untouched on error/oversize.
    revisions::Limits limits;
    limits.maxSnapshotBytes = 32;
    limits.maxBytesPerFile = 128;
    revisions::setLimitsForTesting(limits);
    QCOMPARE(revisions::recordWithStatus(QString(), QStringLiteral("bad")), revisions::RecordStatus::Failed);
    QCOMPARE(revisions::recordWithStatus(renamed, QStringLiteral("ok-snap")), revisions::RecordStatus::Recorded);
    QCOMPARE(revisions::recordWithStatus(renamed, QStringLiteral("ok-snap")), revisions::RecordStatus::Deduplicated);
    QCOMPARE(revisions::recordWithStatus(renamed, QString(40, QLatin1Char('x'))), revisions::RecordStatus::TooLarge);
    QCOMPARE(revisions::list(renamed).size(), 1);
    QCOMPARE(revisions::read(renamed, revisions::list(renamed).first().id).value_or(QString()),
             QStringLiteral("ok-snap"));

    // 6. AutoSave burst coalescing avoids unbounded queue buildup.
    const QString burstDoc = write(dir + QStringLiteral("/autosave_burst.md"), "# b\n");
    int recordedCount = 0;
    int throttledCount = 0;
    QObject burstReceiver;
    for (int i = 0; i < 20; ++i) {
      revisions::recordAsync(burstDoc, QStringLiteral("auto-%1").arg(i), revisions::SaveKind::AutoSave, &burstReceiver,
                             [&](revisions::RecordStatus st) {
                               if (st == revisions::RecordStatus::Recorded) ++recordedCount;
                               else if (st == revisions::RecordStatus::Throttled) ++throttledCount;
                             });
    }
    revisions::flushPendingWrites();
    QTRY_COMPARE(recordedCount + throttledCount, 20);
    QCOMPARE(recordedCount, 1);
    QCOMPARE(throttledCount, 19);
    QCOMPARE(revisions::list(burstDoc).size(), 1);
  }

  void revisionsLargeSnapshotDistributionAndCadence() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    auto findRevFile = [&](const QString& id) -> QString {
      QDirIterator it(revRoot.path(), {id + QStringLiteral(".rev")}, QDir::Files, QDirIterator::Subdirectories);
      return it.hasNext() ? it.next() : QString();
    };
    auto ageSnapshot = [&](const revisions::Entry& entry, qint64 deltaMs) -> QString {
      revisions::flushBackgroundTasks();
      const QString file = findRevFile(entry.id);
      if (file.isEmpty()) return {};
      const qint64 aged = qMax<qint64>(1, entry.savedAtMs - deltaMs);
      const QString tsHex = QString::number(static_cast<quint64>(aged), 16).rightJustified(16, QLatin1Char('0'));
      const QString newId = tsHex + entry.id.mid(16);
      return QFile::rename(file, QFileInfo(file).dir().filePath(newId + QStringLiteral(".rev"))) ? newId : QString();
    };

    const QString dir = folder();
    const QString largeDoc = write(dir + QStringLiteral("/large_cadence.md"), "# large\n");
    const QString smallDoc = write(dir + QStringLiteral("/small_cadence.md"), "# small\n");

    // 1. Large snapshots (>= largeSnapshotBytes) use the longer auto-save cadence
    //    (5 min default) while small snapshots keep 1 min and manual saves stay immediate.
    revisions::Limits limits;
    limits.maxPerFile = 20;
    limits.maxSnapshotBytes = 512;
    limits.maxBytesPerFile = 4096;
    limits.maxTotalBytes = 8192;
    limits.largeSnapshotBytes = 200;
    limits.autoSaveMinIntervalMs = 60LL * 1000;
    limits.largeAutoSaveMinIntervalMs = 5LL * 60LL * 1000;
    revisions::setLimitsForTesting(limits);

    const QString big1 = QStringLiteral("BIG1-") + QString(220, QLatin1Char('a'));
    const QString big2 = QStringLiteral("BIG2-") + QString(220, QLatin1Char('b'));
    const QString big3 = QStringLiteral("BIG3-") + QString(220, QLatin1Char('c'));
    const QString bigManual = QStringLiteral("BIGM-") + QString(220, QLatin1Char('m'));

    QCOMPARE(revisions::recordWithStatus(largeDoc, big1, revisions::SaveKind::AutoSave),
             revisions::RecordStatus::Recorded);
    // Age 2 minutes: past 1-minute normal window, still inside 5-minute large window.
    QVERIFY(!ageSnapshot(revisions::list(largeDoc).first(), 2LL * 60LL * 1000).isEmpty());
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);
    QCOMPARE(revisions::recordWithStatus(largeDoc, big2, revisions::SaveKind::AutoSave),
             revisions::RecordStatus::Throttled);
    // Manual save is never throttled even inside the 5-minute large auto-save window.
    QCOMPARE(revisions::recordWithStatus(largeDoc, bigManual, revisions::SaveKind::Manual),
             revisions::RecordStatus::Recorded);
    // Age both past 6 minutes: next large auto-save is recorded.
    const auto largeNow = revisions::list(largeDoc);
    QCOMPARE(largeNow.size(), 2);
    for (const auto& entry : largeNow)
      QVERIFY(!ageSnapshot(entry, 6LL * 60LL * 1000).isEmpty());
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);
    QCOMPARE(revisions::recordWithStatus(largeDoc, big3, revisions::SaveKind::AutoSave),
             revisions::RecordStatus::Recorded);
    QCOMPARE(revisions::list(largeDoc).size(), 3);

    // Control check: small snapshot (< largeSnapshotBytes) aged 2 minutes records normally.
    QCOMPARE(revisions::recordWithStatus(smallDoc, QStringLiteral("small-1"), revisions::SaveKind::AutoSave),
             revisions::RecordStatus::Recorded);
    QVERIFY(!ageSnapshot(revisions::list(smallDoc).first(), 2LL * 60LL * 1000).isEmpty());
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::setLimitsForTesting(limits);
    QCOMPARE(revisions::recordWithStatus(smallDoc, QStringLiteral("small-2"), revisions::SaveKind::AutoSave),
             revisions::RecordStatus::Recorded);
    QCOMPARE(revisions::list(smallDoc).size(), 2);

    // 2. Large snapshots constrained by maxBytesPerFile preserve distant checkpoints
    //    (7d, 1d, 3h) by progressively coarsening dense recent saves instead of wiping oldest.
    QVERIFY(revisions::clearAll());
    limits.maxPerFile = 50;
    limits.maxSnapshotBytes = 200;
    limits.maxBytesPerFile = 550;  // fits at most 5 snapshots of 100 B each
    limits.maxTotalBytes = 4096;
    limits.largeSnapshotBytes = 80;
    revisions::setLimitsForTesting(limits);

    const QString distDoc = write(dir + QStringLiteral("/dist.md"), "# dist\n");
    auto make100 = [](QChar ch) { return QString(100, ch); };

    struct Seed {
      QChar ch;
      qint64 ageMs;
      QString id;
    };
    QVector<Seed> seeds = {
        {QLatin1Char('A'), 7LL * 24LL * 3600LL * 1000},
        {QLatin1Char('B'), 24LL * 3600LL * 1000},
        {QLatin1Char('C'), 3LL * 3600LL * 1000},
        {QLatin1Char('D'), 10LL * 60LL * 1000},
        {QLatin1Char('E'), 5LL * 60LL * 1000},
    };
    for (Seed& seed : seeds) {
      QVERIFY(revisions::record(distDoc, make100(seed.ch)));
      const auto cur = revisions::list(distDoc);
      seed.id = ageSnapshot(cur.first(), seed.ageMs);
      QVERIFY(!seed.id.isEmpty());
      revisions::setRootOverrideForTesting(revRoot.path());
      revisions::setLimitsForTesting(limits);
    }

    // Two new dense saves push total to 700 B > 550 B; recent dense saves ('D'/'E')
    // must thin out while distant checkpoints 7d ('A'), 1d ('B'), 3h ('C') survive.
    QVERIFY(revisions::record(distDoc, make100(QLatin1Char('F'))));
    QVERIFY(revisions::record(distDoc, make100(QLatin1Char('G'))));

    const auto kept = revisions::list(distDoc);
    qint64 keptBytes = 0;
    QSet<QString> keptIds;
    for (const auto& e : kept) {
      keptBytes += e.byteSize;
      keptIds.insert(e.id);
    }
    QVERIFY(keptBytes <= limits.maxBytesPerFile);
    QCOMPARE(kept.size(), 5);
    QVERIFY2(keptIds.contains(seeds[0].id), "7-day checkpoint should survive large-snapshot pruning");
    QVERIFY2(keptIds.contains(seeds[1].id), "1-day checkpoint should survive large-snapshot pruning");
    QVERIFY2(keptIds.contains(seeds[2].id), "3-hour checkpoint should survive large-snapshot pruning");
    QCOMPARE(revisions::read(distDoc, kept.first().id).value_or(QString()), make100(QLatin1Char('G')));
  }

  void revisionsBackgroundWriteCost() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    revisions::setRootOverrideForTesting(root.path());
    const auto reset = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setRootOverrideForTesting({});
    });
    const bool large = qEnvironmentVariableIsSet("VELLORA_LARGE_HISTORY");
    const QString path = root.filePath("large.md");
    const QString first(large ? 15 * 1024 * 1024 : 32768, 'a');
    const QString second(first.size(), 'b');
    QObject receiver;
    int completed = 0;
    QElapsedTimer timer;
    timer.start();
    for (const auto& text : {first, second}) {
      revisions::recordAsync(path, text, revisions::SaveKind::Manual, &receiver,
                             [&](revisions::RecordStatus status) {
        QCOMPARE(status, revisions::RecordStatus::Recorded);
        ++completed;
      });
    }
    const auto enqueueMs = timer.elapsed();
    QCOMPARE(completed, 0);
    QTRY_COMPARE_WITH_TIMEOUT(completed, 2, 15000);
    qInfo() << "Two snapshots" << first.size() << "bytes each; enqueue ms:" << enqueueMs
            << "completion observed ms:" << timer.elapsed();
    if (large) QVERIFY(enqueueMs < 100);
    const auto entries = revisions::list(path);
    QCOMPARE(entries.size(), 2);
    QCOMPARE(revisions::read(path, entries[0].id).value_or(QString()), second);
    QCOMPARE(revisions::read(path, entries[1].id).value_or(QString()), first);
  }

  void revisionsOversizedSaveFeedbackDistinguishesSuccessAndSkip() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::Limits limits;
    limits.maxSnapshotBytes = 32;
    limits.maxBytesPerFile = 128;
    revisions::setLimitsForTesting(limits);
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    const QString dir = folder();
    const QString initial = QStringLiteral("# Oversized History Test\n") + QString(40, QLatin1Char('x')) + QLatin1Char('\n');
    const QString path = write(dir + QStringLiteral("/oversized.md"), initial.toUtf8());

    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.autoSave = app_settings::AutoSave::Off;
    w.setPreferences(prefs);
    start(w);
    w.openPath(path, true);
    waitIdle(w);

    auto* statusLabel = w.findChild<QLabel*>(QStringLiteral("documentStatusLabel"));
    QVERIFY(statusLabel);
    auto currentStatus = [&] {
      const QString tip = statusLabel->toolTip();
      return tip.isEmpty() ? statusLabel->text() : tip;
    };

    // Edit and save: document save must succeed on disk and clear dirty state,
    // while status distinguishes "saved" from "history skipped due to size limit".
    auto* src = w.currentSourceView();
    QVERIFY(src);
    src->setFocus();
    QTest::keyClicks(src, QStringLiteral("EDITED "));
    QTRY_VERIFY(w.tabDirty(0));

    key(w, Qt::Key_S, Qt::ControlModifier);
    QVERIFY(!w.tabDirty(0));
    QVERIFY(read(path).contains(QStringLiteral("EDITED ")));
    QTRY_COMPARE(currentStatus(), ui::tr("已保存（超过 16 MiB，未记入历史）"));
    QVERIFY(revisions::list(path).isEmpty());

    // Subsequent normal-sized save recovers cleanly without being blocked as a save failure.
    revisions::setLimitsForTesting(std::nullopt);
    QTest::keyClicks(src, QStringLiteral("AGAIN "));
    QTRY_VERIFY(w.tabDirty(0));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QVERIFY(!w.tabDirty(0));
    QVERIFY(read(path).contains(QStringLiteral("AGAIN ")));
    QTRY_COMPARE(currentStatus(), ui::tr("已保存"));
    QCOMPARE(revisions::list(path).size(), 1);
  }

  // History keeps the version a save overwrites. For a large document an
  // auto-save shortly after Ctrl+S used to be throttled, so the manually saved
  // version vanished from disk and from history. Closing the tab (auto-save on
  // leave) must keep it as well.
  void revisionsLargeAutoSaveKeepsManuallySavedVersion() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    revisions::Limits limits;
    limits.largeSnapshotBytes = 16;  // Every snapshot here counts as large.
    revisions::setLimitsForTesting(limits);
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    const QString dir = folder();
    const QString path = write(dir + QStringLiteral("/large-cadence.md"),
                               "# Large cadence\n\nbody text long enough\n");

    MainWindow w;
    w.restoreWorkspace();
    auto prefs = w.preferences();
    prefs.autoSave = app_settings::AutoSave::AfterPause;
    prefs.autoSaveDelaySeconds = 1;
    w.setPreferences(prefs);
    start(w);
    w.openPath(path, true);
    waitIdle(w);

    const auto historyHas = [&](const QString& expected) {
      revisions::flushPendingWrites();
      for (const auto& entry : revisions::list(path)) {
        const auto body = revisions::read(path, entry.id);
        if (body && *body == expected) return true;
      }
      return false;
    };

    auto* src = w.currentSourceView();
    QVERIFY(src);
    src->setFocus();
    src->moveCursor(QTextCursor::End);

    // Ctrl+S writes MANUAL-ONE (the opened version goes to history).
    QTest::keyClicks(src, QStringLiteral("MANUAL-ONE "));
    QTRY_VERIFY(w.tabDirty(0));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QVERIFY(!w.tabDirty(0));
    const QString manualOne = read(path);
    QVERIFY(manualOne.contains(QStringLiteral("MANUAL-ONE ")));

    // An auto-save seconds later overwrites it: MANUAL-ONE must reach history.
    QTest::keyClicks(src, QStringLiteral("AUTO-ONE "));
    QTRY_VERIFY_WITH_TIMEOUT(read(path).contains(QStringLiteral("AUTO-ONE ")), 8000);
    QTRY_VERIFY(!w.tabDirty(0));
    const QString autoOne = read(path);
    QVERIFY(historyHas(manualOne));

    // Opening a different file resets its own save origin. Returning to this
    // tab must restore the auto-save origin along with the saved content.
    w.openPath(write(dir + QStringLiteral("/other.md"), "other document\n"), true, false, true);
    waitIdle(w);
    QCOMPARE(w.currentTab(), 1);
    w.activateTab(0);
    waitIdle(w);
    QCOMPARE(w.currentSourceView(), src);
    src->setFocus();

    // A second auto-save within the window may coalesce AUTO-ONE: that version
    // only ever existed as an auto-save.
    QTest::keyClicks(src, QStringLiteral("AUTO-TWO "));
    QTRY_VERIFY_WITH_TIMEOUT(read(path).contains(QStringLiteral("AUTO-TWO ")), 8000);
    QTRY_VERIFY(!w.tabDirty(0));
    QVERIFY(!historyHas(autoOne));

    // Ctrl+S again, then close the tab with auto-save on leave: the version
    // written by Ctrl+S is kept even though the close saves automatically.
    prefs.autoSave = app_settings::AutoSave::OnLeave;
    w.setPreferences(prefs);
    QTest::keyClicks(src, QStringLiteral("MANUAL-TWO "));
    QTRY_VERIFY(w.tabDirty(0));
    key(w, Qt::Key_S, Qt::ControlModifier);
    QVERIFY(!w.tabDirty(0));
    const QString manualTwo = read(path);
    QVERIFY(manualTwo.contains(QStringLiteral("MANUAL-TWO ")));
    QTest::keyClicks(src, QStringLiteral("LEAVE-ONE "));
    QTRY_VERIFY(w.tabDirty(0));
    w.closeTab(0);
    waitIdle(w);
    QVERIFY(read(path).contains(QStringLiteral("LEAVE-ONE ")));
    QVERIFY(historyHas(manualTwo));
    QVERIFY(historyHas(manualOne));
  }

  void revisionsDirectoryMigrationCleanupAndSymlinkSafety() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
    });

    auto bucketDirOf = [&](const QString& docPath) -> QString {
      const auto entries = revisions::list(docPath);
      if (entries.isEmpty()) return {};
      QDirIterator it(revRoot.path(), {entries.first().id + QStringLiteral(".rev")}, QDir::Files,
                      QDirIterator::Subdirectories);
      return it.hasNext() ? QFileInfo(it.next()).absolutePath() : QString();
    };

    const QString base = folder();
    const QString oldDir = base + QStringLiteral("/old-tree");
    const QString newDir = base + QStringLiteral("/new-tree");
    QVERIFY(QDir().mkpath(oldDir + QStringLiteral("/sub")));
    QVERIFY(QDir().mkpath(oldDir + QStringLiteral("/empty_sub")));

    const QString oldModern = write(oldDir + QStringLiteral("/modern.md"), "# modern\n");
    const QString oldNested = write(oldDir + QStringLiteral("/sub/nested.md"), "# nested\n");
    const QString oldBare = write(oldDir + QStringLiteral("/sub/bare.md"), "# bare\n");
    const QString oldPlain = write(oldDir + QStringLiteral("/empty_sub/plain.md"), "# plain\n");

    QVERIFY(revisions::record(oldModern, QStringLiteral("modern-v1")));
    QVERIFY(revisions::record(oldNested, QStringLiteral("nested-v1")));
    QVERIFY(revisions::record(oldBare, QStringLiteral("bare-v1")));

    // A bucket without `.meta` (0.6.7 kept the snapshot when that write
    // failed) still belongs to its own file, but directory operations, which
    // find buckets by their `.meta`, pass it by and never touch it.
    const QString bareBucketDir = bucketDirOf(oldBare);
    QVERIFY(!bareBucketDir.isEmpty());
    const QString bareMeta = QDir(bareBucketDir).filePath(QStringLiteral(".meta"));
    QVERIFY(QFile::remove(bareMeta));

    QVERIFY(revisions::hasHistory(oldModern, false));
    QVERIFY(revisions::hasHistory(oldBare, false));
    QVERIFY(!revisions::hasHistory(oldPlain, false));
    QVERIFY(revisions::hasHistory(oldDir, true));
    QVERIFY(revisions::hasHistory(oldDir + QStringLiteral("/sub"), true));
    QVERIFY(!revisions::hasHistory(oldDir + QStringLiteral("/empty_sub"), true));

    // Directory migration moves every `.meta`-indexed bucket.
    QVERIFY(QDir().rename(oldDir, newDir));
    QCOMPARE(revisions::rekeyForDirectory(oldDir, newDir), 2);

    const QString newModern = newDir + QStringLiteral("/modern.md");
    const QString newNested = newDir + QStringLiteral("/sub/nested.md");
    const QString newBare = newDir + QStringLiteral("/sub/bare.md");
    QVERIFY(revisions::list(oldModern).isEmpty());
    QVERIFY(revisions::list(oldNested).isEmpty());
    const auto modernEntries = revisions::list(newModern);
    const auto nestedEntries = revisions::list(newNested);
    QCOMPARE(modernEntries.size(), 1);
    QCOMPARE(nestedEntries.size(), 1);
    QCOMPARE(revisions::read(newModern, modernEntries.first().id).value_or(QString()), QStringLiteral("modern-v1"));
    QCOMPARE(revisions::read(newNested, nestedEntries.first().id).value_or(QString()), QStringLiteral("nested-v1"));
    // The bucket without `.meta` stays where it was, whole and readable.
    QVERIFY(revisions::list(newBare).isEmpty());
    const auto bareEntries = revisions::list(oldBare);
    QCOMPARE(bareEntries.size(), 1);
    QCOMPARE(revisions::read(oldBare, bareEntries.first().id).value_or(QString()), QStringLiteral("bare-v1"));
    QVERIFY(!QFileInfo::exists(bareMeta));

    // Its file's next record (here after a restart, with nothing cached),
    // even one with unchanged text, writes the missing `.meta`.
    revisions::setRootOverrideForTesting(revRoot.path());
    QCOMPARE(revisions::recordWithStatus(oldBare, QStringLiteral("bare-v1")), revisions::RecordStatus::Deduplicated);
    QVERIFY(QFileInfo(bareMeta).isFile());
    QVERIFY(QFile::remove(bareMeta));

    const QString outsideDoc = write(base + QStringLiteral("/outside.md"), "# out\n");
    QVERIFY(revisions::record(outsideDoc, QStringLiteral("outside-v1")));
    QVERIFY(!bucketDirOf(outsideDoc).isEmpty());

    // Clearing a directory already removed from disk finds its buckets by `.meta`.
    QVERIFY(revisions::hasHistory(newDir, true));
    QVERIFY(QDir(newDir).removeRecursively());
    QCOMPARE(revisions::clearForDirectory(newDir), 2);
    QVERIFY(revisions::list(newModern).isEmpty());
    QVERIFY(revisions::list(newNested).isEmpty());
    QVERIFY(!revisions::hasHistory(newDir, true));
    QCOMPARE(revisions::clearForDirectory(newDir), 0);
    // Buckets outside the deleted directory, and the one without `.meta`, stay intact.
    QCOMPARE(revisions::list(outsideDoc).size(), 1);
    QCOMPARE(revisions::list(oldBare).size(), 1);
    QVERIFY(revisions::clear(outsideDoc));
    QVERIFY(revisions::clear(oldBare));
    QVERIFY(!QFileInfo::exists(bareBucketDir));

    // Symlinks / NTFS junctions must never be followed during query, collection,
    // directory migration, or directory clearing.
    const QString targetDir = base + QStringLiteral("/real-target");
    const QString wrapperDir = base + QStringLiteral("/wrapper");
    const QString wrapperMoved = base + QStringLiteral("/wrapper-moved");
    const QString dirLink = base + QStringLiteral("/link-root");
    const QString nestedLink = wrapperDir + QStringLiteral("/link-child");
    const QString movedNestedLink = wrapperMoved + QStringLiteral("/link-child");
    QVERIFY(QDir().mkpath(targetDir));
    QVERIFY(QDir().mkpath(wrapperDir));

    const QString targetModern = write(targetDir + QStringLiteral("/modern.md"), "# t1\n");
    const QString targetBare = write(targetDir + QStringLiteral("/bare.md"), "# t2\n");
    QVERIFY(revisions::record(targetModern, QStringLiteral("target-modern-v1")));
    QVERIFY(revisions::record(targetBare, QStringLiteral("target-bare-v1")));
    const QString targetBareBucketDir = bucketDirOf(targetBare);
    QVERIFY(!targetBareBucketDir.isEmpty());
    QVERIFY(QFile::remove(QDir(targetBareBucketDir).filePath(QStringLiteral(".meta"))));

    auto makeDirLink = [](const QString& target, const QString& link) -> bool {
#ifdef Q_OS_WIN
      return QProcess::execute(QStringLiteral("cmd.exe"),
                               {QStringLiteral("/d"), QStringLiteral("/c"), QStringLiteral("mklink"),
                                QStringLiteral("/J"), QDir::toNativeSeparators(link),
                                QDir::toNativeSeparators(target)}) == 0;
#else
      return QFile::link(target, link);
#endif
    };
    auto removeDirLink = [](const QString& link) {
#ifdef Q_OS_WIN
      QDir().rmdir(link);
#else
      QFile::remove(link);
#endif
    };
    const auto unlinkCleanup = qScopeGuard([&] {
      removeDirLink(dirLink);
      removeDirLink(nestedLink);
      removeDirLink(movedNestedLink);
    });

    if (makeDirLink(targetDir, dirLink) && makeDirLink(targetDir, nestedLink)) {
      QVERIFY(!revisions::hasHistory(dirLink, true));
      QVERIFY(!revisions::hasHistory(dirLink + QLatin1Char('/'), true));
      QCOMPARE(revisions::clearForDirectory(dirLink), 0);

      QVERIFY(!revisions::hasHistory(wrapperDir, true));
      QVERIFY(QDir().rename(wrapperDir, wrapperMoved));
      QCOMPARE(revisions::rekeyForDirectory(wrapperDir, wrapperMoved), 0);
      QCOMPARE(revisions::clearForDirectory(wrapperMoved), 0);

      // Target directory's snapshots (with and without `.meta`) remain untouched.
      QCOMPARE(revisions::list(targetModern).size(), 1);
      QCOMPARE(revisions::list(targetBare).size(), 1);
    }
  }

  void revisionsRecordNothingWhenTheBucketIndexCannotBeWritten() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setRootOverrideForTesting(QString());
    });
    const QString doc = write(folder() + QStringLiteral("/indexed.md"), "# indexed\n");
    QCOMPARE(revisions::recordWithStatus(doc, QStringLiteral("v1")), revisions::RecordStatus::Recorded);
    const auto first = revisions::list(doc);
    QCOMPARE(first.size(), 1);
    QDirIterator it(revRoot.path(), {first.first().id + QStringLiteral(".rev")}, QDir::Files,
                    QDirIterator::Subdirectories);
    QVERIFY(it.hasNext());
    const QString bucketDir = QFileInfo(it.next()).absolutePath();
    const QString meta = QDir(bucketDir).filePath(QStringLiteral(".meta"));

    // `.meta` cannot be written (a folder stands in its place): a snapshot
    // directory moves and deletes could never find is not written at all, and
    // the document and the earlier snapshot are left as they were.
    QVERIFY(QFile::remove(meta));
    QVERIFY(QDir().mkdir(meta));
    revisions::setRootOverrideForTesting(revRoot.path());
    QCOMPARE(revisions::recordWithStatus(doc, QStringLiteral("v2")), revisions::RecordStatus::Failed);
    QCOMPARE(revisions::list(doc).size(), 1);
    QCOMPARE(QDir(bucketDir).entryList({QStringLiteral("*.rev")}, QDir::Files).size(), 1);
    QCOMPARE(revisions::read(doc, first.first().id).value_or(QString()), QStringLiteral("v1"));
    QCOMPARE(read(doc), QStringLiteral("# indexed\n"));

    // Once it can be written again, the next record writes both.
    QVERIFY(QDir().rmdir(meta));
    QCOMPARE(revisions::recordWithStatus(doc, QStringLiteral("v2")), revisions::RecordStatus::Recorded);
    QVERIFY(QFileInfo(meta).isFile());
    QCOMPARE(revisions::list(doc).size(), 2);
    QVERIFY(revisions::hasHistory(QFileInfo(doc).absolutePath(), true));

    // Even with a warm cache, removing `.meta` externally heals on the next
    // record (including deduplicated writes).
    QVERIFY(QFile::remove(meta));
    QCOMPARE(revisions::recordWithStatus(doc, QStringLiteral("v2")), revisions::RecordStatus::Deduplicated);
    QVERIFY(QFileInfo(meta).isFile());
  }

  void revisionsBoundedDiffAndDegradation() {
    // Empty and identical.
    {
      const auto d = revisions::computeDiff(QString(), QString());
      QVERIFY(d.identical);
      QCOMPARE(d.added, 0);
      QCOMPARE(d.removed, 0);
      QVERIFY(!d.truncated);
    }
    {
      const auto d = revisions::computeDiff(QString(), QStringLiteral("a\nb\n"));
      QVERIFY(!d.identical);
      QCOMPARE(d.added, 2);
      QCOMPARE(d.removed, 0);
      QVERIFY(!d.truncated);
    }
    // Line-ending only difference.
    {
      const auto d = revisions::computeDiff(QStringLiteral("one\ntwo\n"), QStringLiteral("one\r\ntwo\r\n"));
      QVERIFY(!d.identical);
      QVERIFY(d.lineEndingOnly);
      QCOMPARE(d.added, 0);
      QCOMPARE(d.removed, 0);
    }
    // Exact Myers diff round-trip check.
    {
      const QString before = QStringLiteral("alpha\nbeta\ngamma\ndelta\nepsilon\n");
      const QString after = QStringLiteral("alpha\nbeta-mod\ngamma\ninserted\nepsilon\n");
      const auto d = revisions::computeDiff(before, after);
      QVERIFY(!d.truncated);
      QCOMPARE(d.added, 2);
      QCOMPARE(d.removed, 2);
      QStringList rebuiltBefore, rebuiltAfter;
      for (const auto& line : d.lines) {
        if (line.kind != revisions::DiffLine::Kind::Added) rebuiltBefore << line.text;
        if (line.kind != revisions::DiffLine::Kind::Removed) rebuiltAfter << line.text;
      }
      QCOMPARE(rebuiltBefore.join(QLatin1Char('\n')) + QLatin1Char('\n'), before);
      QCOMPARE(rebuiltAfter.join(QLatin1Char('\n')) + QLatin1Char('\n'), after);
    }
    // Large file with small localized edit stays exact via prefix/suffix trimming.
    {
      QStringList lines;
      lines.reserve(6000);
      for (int i = 0; i < 6000; ++i) lines << QStringLiteral("line-%1").arg(i);
      const QString before = lines.join(QLatin1Char('\n'));
      lines[3000] = QStringLiteral("line-3000-edited");
      lines.insert(3001, QStringLiteral("line-3000-extra"));
      const QString after = lines.join(QLatin1Char('\n'));
      const auto d = revisions::computeDiff(before, after);
      QCOMPARE(d.added, 2);
      QCOMPARE(d.removed, 1);
      QVERIFY(!d.truncated);
    }
    // Huge divergent diff triggers bounded degradation instead of hanging.
    {
      QStringList a, b;
      a.reserve(1600);
      b.reserve(1600);
      for (int i = 0; i < 1600; ++i) {
        a << QStringLiteral("old-row-%1").arg(i);
        b << QStringLiteral("new-row-%1").arg(i);
      }
      QElapsedTimer timer;
      timer.start();
      const auto d = revisions::computeDiff(a.join(QLatin1Char('\n')), b.join(QLatin1Char('\n')));
      QVERIFY(d.truncated);
      QCOMPARE(d.removed, 1600);
      QCOMPARE(d.added, 1600);
      QVERIFY(timer.elapsed() < 5000);
    }
    // Newline-dense text caps splitLines and degrades safely.
    {
      const QString manyA = QString(25000, QLatin1Char('\n')) + QStringLiteral("tailA");
      const QString manyB = QString(25000, QLatin1Char('\n')) + QStringLiteral("tailB");
      const auto d = revisions::computeDiff(manyA, manyB);
      QVERIFY(d.truncated);
    }
  }

  void revisionsBrowseAndShowDiffUi() {
    QTemporaryDir revRoot;
    QVERIFY(revRoot.isValid());
    revisions::setRootOverrideForTesting(revRoot.path());
    const auto cleanup = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setLimitsForTesting(std::nullopt);
      revisions::setRootOverrideForTesting(QString());
      revisions::setSaveTargetPickerForTesting({});
    });

    QWidget host;
    host.resize(1000, 680);
    host.show();
    QTest::qWait(20);

    // 1. Standalone showDiff: normal diff + long Base64 single-line clipping banner.
    {
      QString seenStats;
      QString seenText;
      int selectionCount = 0;
      runWhenDialogReady(
          QStringLiteral("revisionDiffDialog"),
          [](QDialog* dlg) {
            auto* view = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView"));
            return view && !view->toPlainText().isEmpty();
          },
          [&](QDialog* dlg) {
            if (auto* stats = dlg->findChild<QLabel*>(QStringLiteral("diffStatsLabel"))) seenStats = stats->text();
            if (auto* view = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView"))) {
              seenText = view->toPlainText();
              selectionCount = static_cast<int>(view->extraSelections().size());
            }
            dlg->reject();
          });
      revisions::showDiff(&host, QStringLiteral("line1\ndisk\nline3\n"), QStringLiteral("line1\ndraft\nline3\n"));
      QVERIFY(seenStats.contains(QStringLiteral("+1")) && seenStats.contains(QStringLiteral("-1")));
      QVERIFY(seenText.contains(QStringLiteral("- disk")) && seenText.contains(QStringLiteral("+ draft")));
      QVERIFY(selectionCount >= 2);
    }
    {
      bool bannerVisible = false;
      qsizetype shownLen = 0;
      const QString longBase64 = QStringLiteral("data:image/png;base64,") + QString(6000, QLatin1Char('A'));
      runWhenDialogReady(
          QStringLiteral("revisionDiffDialog"),
          [](QDialog* dlg) {
            auto* view = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView"));
            return view && !view->toPlainText().isEmpty();
          },
          [&](QDialog* dlg) {
            if (auto* banner = dlg->findChild<QLabel*>(QStringLiteral("diffDegradedBanner")))
              bannerVisible = !banner->isHidden();
            if (auto* view = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView")))
              shownLen = view->toPlainText().size();
            dlg->reject();
          });
      revisions::showDiff(&host, QStringLiteral("old\n"), longBase64);
      QVERIFY(bannerVisible);
      QVERIFY(shownLen < 4000);
    }

    // 2. Browse history: async initial load, lazy preview, save-as refusing original file,
    //    save-as new file, restore confirmation cancel & accept, and history clearing.
    const QString dir = folder();
    const QString doc = write(dir + QStringLiteral("/article.md"), "# Current Disk\n");
    const QString exported = dir + QStringLiteral("/article-copy.md");
    const QString longSnap = QStringLiteral("# Older\n") + QString(3000, QLatin1Char('B')) + QLatin1Char('\n');
    QVERIFY(revisions::record(doc, QString()));
    QVERIFY(revisions::record(doc, longSnap));

    bool previewLazyBeforeClick = false;
    bool previewLoadedAfterClick = false;
    bool refusedOriginal = false;
    bool stayedOpenAfterCancel = false;
    int listCount = 0;
    QString diffStats;

    runWhenDialogReady(
        QStringLiteral("revisionHistoryDialog"),
        [](QDialog* dlg) {
          auto* list = dlg->findChild<QListWidget*>(QStringLiteral("revisionList"));
          auto* diffView = dlg->findChild<QPlainTextEdit*>(QStringLiteral("revisionDiffView"));
          auto* saveAsBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionSaveAsButton"));
          auto* restoreBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionRestoreButton"));
          return list && diffView && saveAsBtn && restoreBtn && list->count() == 3 &&
                 saveAsBtn->isEnabled() && restoreBtn->isEnabled() && !diffView->toPlainText().isEmpty();
        },
        [&](QDialog* dlg) {
          auto* list = dlg->findChild<QListWidget*>(QStringLiteral("revisionList"));
          auto* stats = dlg->findChild<QLabel*>(QStringLiteral("revisionStatsLabel"));
          auto* preview = dlg->findChild<QPlainTextEdit*>(QStringLiteral("revisionPreviewView"));
          auto* previewTab = dlg->findChild<QPushButton*>(QStringLiteral("revisionPreviewTab"));
          auto* saveAsBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionSaveAsButton"));
          auto* restoreBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionRestoreButton"));
          if (!list || !stats || !preview || !previewTab || !saveAsBtn || !restoreBtn) {
            dlg->reject();
            return;
          }

          listCount = list->count();
          diffStats = stats->text();
          // Preview should stay empty until the user actually clicks the preview tab.
          previewLazyBeforeClick = preview->toPlainText().isEmpty();
          previewTab->click();
          previewLoadedAfterClick = preview->toPlainText().contains(QStringLiteral("# Older"));

          // Save As targeting the original file must be refused without modifying it.
          dialogs_.clear();
          answer_ = QStringLiteral("知道了");
          revisions::setSaveTargetPickerForTesting([&](QWidget*, const QString&) { return doc; });
          saveAsBtn->click();
          refusedOriginal = !dialogs_.isEmpty();

          // Save As targeting a new file writes the full unclipped snapshot content.
          dialogs_.clear();
          revisions::setSaveTargetPickerForTesting([&](QWidget*, const QString&) { return exported; });
          saveAsBtn->click();

          // Restore confirmation: Cancel keeps dialog open, Confirm accepts and returns text.
          answer_ = QStringLiteral("取消");
          restoreBtn->click();
          stayedOpenAfterCancel = dlg->isVisible();

          answer_ = QStringLiteral("确认恢复");
          restoreBtn->click();
        });

    const auto restored = revisions::browse(&host, doc, QStringLiteral("# Current Draft\n"));
    QCOMPARE(listCount, 3);  // Current + 2 snapshots (newest + empty)
    QVERIFY(!diffStats.isEmpty());
    QVERIFY(previewLazyBeforeClick);
    QVERIFY(previewLoadedAfterClick);
    QVERIFY(refusedOriginal);
    QCOMPARE(read(doc), QStringLiteral("# Current Disk\n"));
    QCOMPARE(read(exported), longSnap);
    QVERIFY(stayedOpenAfterCancel);
    QVERIFY(restored.has_value());
    QCOMPARE(*restored, longSnap);

    // 3. Clearing history inside browse leaves only the Current item and returns nullopt.
    int countAfterClear = -1;
    runWhenDialogReady(
        QStringLiteral("revisionHistoryDialog"),
        [](QDialog* dlg) {
          auto* list = dlg->findChild<QListWidget*>(QStringLiteral("revisionList"));
          auto* clearBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionClearButton"));
          return list && clearBtn && list->count() > 1 && clearBtn->isEnabled();
        },
        [&](QDialog* dlg) {
          auto* list = dlg->findChild<QListWidget*>(QStringLiteral("revisionList"));
          auto* clearBtn = dlg->findChild<QPushButton*>(QStringLiteral("revisionClearButton"));
          if (clearBtn && list) {
            answer_ = QStringLiteral("确认清理");
            clearBtn->click();
            countAfterClear = list->count();
          }
          dlg->reject();
        });
    const auto afterClear = revisions::browse(&host, doc, QStringLiteral("# Current Draft\n"));
    QVERIFY(!afterClear.has_value());
    QCOMPARE(countAfterClear, 1);
    QVERIFY(revisions::list(doc).isEmpty());

    // The tab's saved baseline is independent of stored snapshots. It may
    // even be an empty document, and may differ from today's file on disk.
    runWhenDialogReady(
        QStringLiteral("revisionHistoryDialog"),
        [](QDialog* dlg) {
          auto* restore = dlg->findChild<QPushButton*>("revisionRestoreButton");
          return restore && restore->isEnabled();
        },
        [&](QDialog* dlg) {
          answer_ = QStringLiteral("确认恢复");
          dlg->findChild<QPushButton*>("revisionRestoreButton")->click();
        });
    const auto baseline = revisions::browse(&host, doc, QStringLiteral("Draft"), QString());
    QVERIFY(baseline.has_value());
    QVERIFY(baseline->isEmpty());
    QCOMPARE(read(doc), QStringLiteral("# Current Disk\n"));
    QVERIFY(revisions::list(doc).isEmpty());
  }

  void revisionsDiffScrollsToFirstChangedLine() {
    QTemporaryDir store;
    QTemporaryDir docs;
    QVERIFY(store.isValid() && docs.isValid());
    revisions::setRootOverrideForTesting(store.path());
    const auto restoreRoot = qScopeGuard([] {
      revisions::flushBackgroundTasks();
      revisions::setRootOverrideForTesting({});
    });

    QStringList baseLines;
    for (int i = 1; i <= 60; ++i) baseLines << QStringLiteral("unchanged line %1").arg(i);
    const QString before = baseLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    QStringList afterLines = baseLines;
    afterLines[44] = QStringLiteral("MODIFIED LINE 45");
    const QString after = afterLines.join(QLatin1Char('\n')) + QLatin1Char('\n');

    const QString doc = docs.filePath(QStringLiteral("scroll-diff.md"));
    QVERIFY(test_helpers::writeBytes(doc, after.toUtf8()));
    QVERIFY(revisions::record(doc, before));

    QWidget host;
    host.resize(1024, 720);
    host.show();

    int standaloneScroll = -1;
    auto captureDiffScroll = [&](QDialog* dlg) {
      if (auto* diff = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView"))) {
        standaloneScroll = diff->verticalScrollBar()->value();
      }
      dlg->reject();
    };
    runWhenDialogReady(
        QStringLiteral("revisionDiffDialog"),
        [](QDialog* dlg) {
          auto* diff = dlg->findChild<QPlainTextEdit*>(QStringLiteral("diffView"));
          return diff && diff->verticalScrollBar()->value() >= 30;
        },
        captureDiffScroll, 5000, captureDiffScroll);
    revisions::showDiff(&host, before, after);
    QVERIFY2(standaloneScroll >= 30, qPrintable(QStringLiteral("standaloneScroll=%1").arg(standaloneScroll)));

    int historyScroll = -1;
    auto captureHistoryScroll = [&](QDialog* dlg) {
      if (auto* diff = dlg->findChild<QPlainTextEdit*>(QStringLiteral("revisionDiffView"))) {
        historyScroll = diff->verticalScrollBar()->value();
      }
      dlg->reject();
    };
    runWhenDialogReady(
        QStringLiteral("revisionHistoryDialog"),
        [](QDialog* dlg) {
          auto* diff = dlg->findChild<QPlainTextEdit*>(QStringLiteral("revisionDiffView"));
          return diff && diff->verticalScrollBar()->value() >= 30;
        },
        captureHistoryScroll, 5000, captureHistoryScroll);
    QVERIFY(!revisions::browse(&host, doc, after).has_value());
    QVERIFY2(historyScroll >= 30, qPrintable(QStringLiteral("historyScroll=%1").arg(historyScroll)));
  }

  void contextMenuUnifiesExportIntoDialog() {
    test_helpers::ScopedIsolatedSettings isolated;
    QVERIFY(isolated.isValid());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("export-entry.md"));
    QVERIFY(test_helpers::writeBytes(path, "# Export Test\n\nBody\n"));

    MainWindow w;
    w.restoreWorkspace();
    w.show();
    w.openPath(path, false);
    QTRY_VERIFY(!w.isAsyncBusy());

    // 1. Reading view context menu exposes a single "导出…" item and opens exportDialog.
    QStringList docLabels;
    bool docOpenedDialog = false;
    QTimer::singleShot(40, this, [&] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      if (!menu) return;
      QAction* exportAct = nullptr;
      for (QAction* act : menu->actions()) {
        docLabels << act->text();
        if (act->text() == ui::tr("导出…")) exportAct = act;
      }
      if (exportAct) {
        menu->close();
        runWhenDialogReady(
            QStringLiteral("exportDialog"),
            [](QDialog*) { return true; },
            [&](QDialog* dlg) {
              docOpenedDialog = dlg->isVisible();
              dlg->reject();
            });
        exportAct->trigger();
      } else {
        menu->close();
      }
    });
    auto* docView = w.findChild<DocumentView*>();
    QVERIFY(docView);
    QContextMenuEvent docEv(QContextMenuEvent::Keyboard, docView->viewport()->rect().center(),
                            docView->viewport()->mapToGlobal(docView->viewport()->rect().center()));
    QApplication::sendEvent(docView->viewport(), &docEv);
    QTRY_VERIFY(docOpenedDialog);
    QVERIFY(docLabels.contains(ui::tr("导出…")));
    QVERIFY(!docLabels.contains(ui::tr("导出为 HTML…")));
    QVERIFY(!docLabels.contains(ui::tr("导出为 PDF…")));
    QVERIFY(!docLabels.contains(ui::tr("导出为 PNG…")));

    // 2. Source view context menu also exposes the unified "导出…" entry.
    w.showSourceMode();
    QTRY_VERIFY(!w.isAsyncBusy());
    QStringList srcLabels;
    QTimer::singleShot(40, this, [&] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      if (!menu) return;
      for (QAction* act : menu->actions()) srcLabels << act->text();
      menu->close();
    });
    auto* srcView = w.currentSourceView();
    QVERIFY(srcView);
    QContextMenuEvent srcEv(QContextMenuEvent::Keyboard, srcView->viewport()->rect().center(),
                            srcView->viewport()->mapToGlobal(srcView->viewport()->rect().center()));
    QApplication::sendEvent(srcView->viewport(), &srcEv);
    QVERIFY(srcLabels.contains(ui::tr("导出…")));
    QVERIFY(!srcLabels.contains(ui::tr("导出为 HTML…")));

    // 3. Export dialog uses ToggleSwitch/SelectBox controls, debounces preview refresh (120 ms),
    //    switches formats, and updates target extension and options.
    exporting::Options defaults;
    QString pdfConfirmText;
    QString pdfMetaText;
    QString pdfTargetText;
    QSize dialogSize;
    QRect dialogFrameRect;
    QMargins dialogFrameMargins;
    bool customControlsOnly = false;
    runWhenDialogReady(
        QStringLiteral("exportDialog"),
        [](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          return meta && !meta->text().isEmpty();
        },
        [&](QDialog* dlg) {
          dialogSize = dlg->size();
          dialogFrameRect = dlg->frameGeometry();
          if (const QWindow* wh = dlg->windowHandle()) {
            dialogFrameMargins = wh->frameMargins();
          }
          if (dialogFrameMargins.isNull() && dialogFrameRect.isValid() && dlg->geometry().isValid() &&
              dialogFrameRect != dlg->geometry()) {
            const QRect g = dlg->geometry();
            dialogFrameMargins = QMargins(qMax(0, g.left() - dialogFrameRect.left()),
                                          qMax(0, g.top() - dialogFrameRect.top()),
                                          qMax(0, dialogFrameRect.right() - g.right()),
                                          qMax(0, dialogFrameRect.bottom() - g.bottom()));
          }
          auto* pdfBtn = dlg->findChild<QPushButton*>(QStringLiteral("exportFormatPdf"));
          auto* embedImages = dlg->findChild<ToggleSwitch*>(QStringLiteral("exportEmbedImagesCheck"));
          auto* printLight = dlg->findChild<ToggleSwitch*>(QStringLiteral("exportPrintLightCheck"));
          auto* paper = dlg->findChild<SelectBox*>(QStringLiteral("exportPaperCombo"));
          auto* margin = dlg->findChild<SelectBox*>(QStringLiteral("exportMarginCombo"));
          auto* pngScale = dlg->findChild<SelectBox*>(QStringLiteral("exportPngScaleCombo"));
          auto* targetEdit = dlg->findChild<QLineEdit*>(QStringLiteral("exportTargetEdit"));
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          auto* saveDefaults = dlg->findChild<ToggleSwitch*>(QStringLiteral("exportSaveDefaultsCheck"));
          auto* confirm = dlg->findChild<QPushButton*>(QStringLiteral("exportConfirmButton"));
          customControlsOnly = embedImages && printLight && paper && margin && pngScale && saveDefaults &&
                               dlg->findChildren<QComboBox*>().isEmpty() &&
                               dlg->findChildren<QCheckBox*>().isEmpty();
          if (pdfBtn && paper && margin && targetEdit && meta && saveDefaults && confirm) {
            pdfBtn->click();
            paper->setCurrent(1);   // Letter
            margin->setCurrent(2);  // Wide (25.4 mm)
            saveDefaults->setChecked(true);
            QApplication::processEvents();
            pdfConfirmText = confirm->text();
            pdfTargetText = targetEdit->text();
            auto* waitMeta = new QTimer(dlg);
            waitMeta->setInterval(20);
            const QDeadlineTimer deadline(3000);
            connect(waitMeta, &QTimer::timeout, dlg,
                    [dlg, waitMeta, deadline, meta, confirm, &pdfMetaText] {
                      const QString text = meta->text();
                      if ((text.contains(QStringLiteral("Letter")) && text.contains(QStringLiteral("25.4"))) ||
                          deadline.hasExpired()) {
                        waitMeta->stop();
                        pdfMetaText = text;
                        confirm->click();
                      }
                    });
            waitMeta->start();
          } else {
            dlg->reject();
          }
        });
    const auto chosen = exporting::chooseOptions(
        &w, path, QStringLiteral("# Export Test\n\nBody paragraph.\n"), defaults, exporting::Format::Html);
    QVERIFY(chosen.has_value());
    QVERIFY(customControlsOnly);
    const QRect avail = w.screen() ? w.screen()->availableGeometry()
                                   : (QGuiApplication::primaryScreen()
                                          ? QGuiApplication::primaryScreen()->availableGeometry()
                                          : QRect());
    const exporting::DialogGeometry expectedGeom =
        exporting::computeDialogGeometry(avail, std::nullopt, dialogFrameMargins);
    QVERIFY(dialogSize.width() >= expectedGeom.minimumSize.width());
    QVERIFY(dialogSize.height() >= expectedGeom.minimumSize.height());
    if (avail.isValid() && dialogFrameRect.isValid() &&
        avail.width() > dialogFrameMargins.left() + dialogFrameMargins.right() &&
        avail.height() > dialogFrameMargins.top() + dialogFrameMargins.bottom()) {
      QVERIFY2(avail.contains(dialogFrameRect),
               qPrintable(QStringLiteral("frame=%1,%2 %3x%4 avail=%5,%6 %7x%8")
                              .arg(dialogFrameRect.x())
                              .arg(dialogFrameRect.y())
                              .arg(dialogFrameRect.width())
                              .arg(dialogFrameRect.height())
                              .arg(avail.x())
                              .arg(avail.y())
                              .arg(avail.width())
                              .arg(avail.height())));
    }
    QCOMPARE(pdfConfirmText, ui::tr("导出为 PDF"));
    QVERIFY(pdfTargetText.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive));
    QVERIFY2(pdfMetaText.contains(QStringLiteral("Letter")) && pdfMetaText.contains(QStringLiteral("25.4")),
             qPrintable(pdfMetaText));
    QCOMPARE(chosen->format, exporting::Format::Pdf);
    QCOMPARE(chosen->options.paper, exporting::Paper::Letter);
    QCOMPARE(chosen->options.marginMillimeters, 25.4);
    QVERIFY(chosen->saveAsDefaults);
    QVERIFY(chosen->targetPath.endsWith(QStringLiteral("export-entry.pdf"), Qt::CaseInsensitive));
  }

  void exportDialogSmallScreenGeometryBounds() {
    // 1. Standard desktop screen.
    {
      const QRect avail(0, 0, 1920, 1080);
      const auto g = exporting::computeDialogGeometry(avail);
      QCOMPARE(g.minimumSize, QSize(780, 520));
      QCOMPARE(g.size, QSize(1080, 950));
      QVERIFY(g.hasPosition);
      QVERIFY(g.position.x() >= avail.left() && g.position.x() + g.size.width() - 1 <= avail.right());
      QVERIFY(g.position.y() >= avail.top() && g.position.y() + g.size.height() - 1 <= avail.bottom());
    }

    // 2. Small / high-DPI scaled logical screens must never overflow or invert qBound ranges.
    for (const QRect& avail : {QRect(0, 0, 800, 600), QRect(0, 0, 910, 512), QRect(100, 50, 640, 480)}) {
      const auto g = exporting::computeDialogGeometry(avail);
      QVERIFY(g.minimumSize.width() <= g.size.width());
      QVERIFY(g.minimumSize.height() <= g.size.height());
      QVERIFY(g.size.width() <= avail.width());
      QVERIFY(g.size.height() <= avail.height());
      QVERIFY(g.hasPosition);
      QVERIFY(g.position.x() >= avail.left() && g.position.x() + g.size.width() - 1 <= avail.right());
      QVERIFY(g.position.y() >= avail.top() && g.position.y() + g.size.height() - 1 <= avail.bottom());

      // Out-of-bounds preferred centers remain clamped inside availableGeometry.
      const auto topLeftClamped = exporting::computeDialogGeometry(avail, QPoint(-500, -500));
      QCOMPARE(topLeftClamped.position, avail.topLeft());
      const auto bottomRightClamped = exporting::computeDialogGeometry(avail, QPoint(9999, 9999));
      QCOMPARE(bottomRightClamped.position,
               QPoint(avail.right() - bottomRightClamped.size.width() + 1,
                      avail.bottom() - bottomRightClamped.size.height() + 1));
    }

    // 3. Extreme tiny screen keeps safe lower floor without inverted bounds.
    {
      const QRect tiny(100, 50, 320, 240);
      const auto g = exporting::computeDialogGeometry(tiny, QPoint(260, 170));
      QCOMPARE(g.minimumSize, QSize(288, 208));
      QCOMPARE(g.size, g.minimumSize);
      QVERIFY(g.hasPosition);
      QVERIFY(tiny.contains(QRect(g.position, g.size)));
    }

    // 4. Invalid screen rect falls back cleanly with optional preferredCenter.
    {
      const auto noCenter = exporting::computeDialogGeometry(QRect());
      QCOMPARE(noCenter.minimumSize, QSize(780, 520));
      QCOMPARE(noCenter.size, QSize(780, 560));
      QVERIFY(!noCenter.hasPosition);

      const auto withCenter = exporting::computeDialogGeometry(QRect(), QPoint(500, 400));
      QVERIFY(withCenter.hasPosition);
      QCOMPARE(withCenter.position, QPoint(500 - 780 / 2, 400 - 560 / 2));
    }

    // 5. Windows 1280x720 at 150% DPI scaling (853x480 logical, ~853x448 with
    //    taskbar) with native title bar + border frame margins must keep the
    //    full outer frame inside availableGeometry.
    for (const QRect& avail : {QRect(0, 0, 853, 448), QRect(0, 0, 853, 480), QRect(0, 0, 853, 432)}) {
      for (const QMargins& frame : {QMargins(8, 32, 8, 8), QMargins(1, 31, 1, 1), QMargins(8, 40, 8, 8)}) {
        const int frameW = frame.left() + frame.right();
        const int frameH = frame.top() + frame.bottom();
        const auto g = exporting::computeDialogGeometry(avail, std::nullopt, frame);
        const QSize outerSize(g.size.width() + frameW, g.size.height() + frameH);
        const QRect outerRect(g.position, outerSize);
        const QRect clientRect(g.position + QPoint(frame.left(), frame.top()), g.size);

        QVERIFY(g.hasPosition);
        QVERIFY(g.minimumSize.width() <= g.size.width());
        QVERIFY(g.minimumSize.height() <= g.size.height());
        QVERIFY(g.minimumSize.width() + frameW <= avail.width());
        QVERIFY(g.minimumSize.height() + frameH <= avail.height());
        QVERIFY2(avail.contains(outerRect),
                 qPrintable(QStringLiteral("outer=%1,%2 %3x%4 avail=%5,%6 %7x%8")
                                .arg(outerRect.x())
                                .arg(outerRect.y())
                                .arg(outerRect.width())
                                .arg(outerRect.height())
                                .arg(avail.x())
                                .arg(avail.y())
                                .arg(avail.width())
                                .arg(avail.height())));
        QVERIFY(avail.contains(clientRect));

        // Bottom-right preferred center must still keep title bar & bottom border inside avail.
        const auto clampedBottomRight = exporting::computeDialogGeometry(avail, QPoint(9999, 9999), frame);
        const QRect clampedOuter(clampedBottomRight.position,
                                 QSize(clampedBottomRight.size.width() + frameW,
                                       clampedBottomRight.size.height() + frameH));
        QVERIFY(avail.contains(clampedOuter));
        QCOMPARE(clampedOuter.bottom(), avail.bottom());
        QCOMPARE(clampedOuter.right(), avail.right());

        const auto clampedTopLeft = exporting::computeDialogGeometry(avail, QPoint(-500, -500), frame);
        QCOMPARE(clampedTopLeft.position, avail.topLeft());
      }
    }

    // 6. Frame margins larger than or near availableGeometry still clamp safely without inverted bounds.
    {
      const QRect cramped(0, 0, 320, 48);
      const QMargins tallFrame(8, 40, 8, 8);
      const auto g = exporting::computeDialogGeometry(cramped, QPoint(999, 999), tallFrame);
      QVERIFY(g.minimumSize.width() >= 1 && g.minimumSize.height() >= 1);
      QVERIFY(g.size.width() >= g.minimumSize.width() && g.size.height() >= g.minimumSize.height());
      QVERIFY(g.hasPosition);
      QVERIFY(g.position.x() >= cramped.left());
      QVERIFY(g.position.y() >= cramped.top());
    }
  }

  void exportDialogPngHeightGuardAndScaleRecovery() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString docPath = dir.filePath(QStringLiteral("tall.md"));
    // 450 short paragraphs (~1350 chars, well below 24 KiB preview slice limit):
    // logical height ~15,000 px => exceeds 32,768 px at 3x, fits comfortably at 1x.
    const QString tallMarkdown = QStringLiteral("P\n\n").repeated(450);
    QVERIFY(test_helpers::writeBytes(docPath, tallMarkdown.toUtf8()));

    QWidget host;
    host.resize(1024, 720);
    host.show();

    exporting::Options defaults;
    defaults.pngScale = 3.0;

    bool warnedAt3x = false;
    bool disabledAt3x = false;
    bool stayedOpenOnDisabledClick = false;
    QString metaAt3x;
    bool enabledAt1x = false;
    bool clearedWarningAt1x = false;
    QString metaAt1x;

    runWhenDialogReady(
        QStringLiteral("exportDialog"),
        [](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          return meta && !meta->text().isEmpty();
        },
        [&](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          auto* pngScale = dlg->findChild<SelectBox*>(QStringLiteral("exportPngScaleCombo"));
          auto* confirm = dlg->findChild<QPushButton*>(QStringLiteral("exportConfirmButton"));
          if (!meta || !pngScale || !confirm) {
            dlg->reject();
            return;
          }

          metaAt3x = meta->text();
          warnedAt3x = meta->property("warning").toBool();
          disabledAt3x = !confirm->isEnabled();
          confirm->click();
          QCoreApplication::processEvents();
          stayedOpenOnDisabledClick = dlg->isVisible();

          // Lowering PNG scale from 3x to 1x clears the warning and re-enables export.
          pngScale->setCurrent(0);
          QCoreApplication::processEvents();
          metaAt1x = meta->text();
          enabledAt1x = confirm->isEnabled();
          clearedWarningAt1x = !meta->property("warning").toBool();
          if (enabledAt1x) confirm->click();
          else dlg->reject();
        });

    const auto chosen = exporting::chooseOptions(&host, docPath, tallMarkdown, defaults, exporting::Format::Png);
    QVERIFY2(warnedAt3x, qPrintable(metaAt3x));
    QVERIFY2(metaAt3x.contains(QStringLiteral("超出高度上限")), qPrintable(metaAt3x));
    QVERIFY(disabledAt3x);
    QVERIFY(stayedOpenOnDisabledClick);
    QVERIFY2(enabledAt1x, qPrintable(metaAt1x));
    QVERIFY2(clearedWarningAt1x, qPrintable(metaAt1x));
    QVERIFY2(metaAt1x.contains(QStringLiteral("PNG 1×")) && !metaAt1x.contains(QStringLiteral("超出高度上限")),
             qPrintable(metaAt1x));
    QVERIFY(chosen.has_value());
    QCOMPARE(chosen->format, exporting::Format::Png);
    QCOMPARE(chosen->options.pngScale, 1.0);
  }

  void exportDialogResolvesRelativeTargetAgainstDocumentDir() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString docDir = dir.filePath(QStringLiteral("nested/doc-dir"));
    QVERIFY(QDir().mkpath(docDir));
    const QString docPath = QDir(docDir).filePath(QStringLiteral("note.md"));
    const QString markdown = QStringLiteral("# Relative Target\n\nBody.\n");
    QVERIFY(test_helpers::writeBytes(docPath, markdown.toUtf8()));
    QVERIFY(QDir::cleanPath(docDir) != QDir::cleanPath(QDir::currentPath()));

    QWidget host;
    host.resize(1024, 720);
    host.show();

    // 1. Direct relative path resolves relative to the document's directory, not process CWD.
    runWhenDialogReady(
        QStringLiteral("exportDialog"),
        [](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          return meta && !meta->text().isEmpty();
        },
        [](QDialog* dlg) {
          auto* targetEdit = dlg->findChild<QLineEdit*>(QStringLiteral("exportTargetEdit"));
          auto* confirm = dlg->findChild<QPushButton*>(QStringLiteral("exportConfirmButton"));
          if (targetEdit && confirm) {
            targetEdit->setText(QStringLiteral("exports/custom.html"));
            QCoreApplication::processEvents();
            if (confirm->isEnabled()) {
              confirm->click();
              return;
            }
          }
          dlg->reject();
        });
    const auto htmlChosen = exporting::chooseOptions(&host, docPath, markdown, {}, exporting::Format::Html);
    QVERIFY(htmlChosen.has_value());
    const QString expectedHtml =
        QDir::cleanPath(QFileInfo(docPath).absoluteDir().absoluteFilePath(QStringLiteral("exports/custom.html")));
    QCOMPARE(QDir::cleanPath(htmlChosen->targetPath), expectedHtml);

    // 2. Switching format after typing a relative path keeps it anchored to the document directory.
    runWhenDialogReady(
        QStringLiteral("exportDialog"),
        [](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          return meta && !meta->text().isEmpty();
        },
        [](QDialog* dlg) {
          auto* targetEdit = dlg->findChild<QLineEdit*>(QStringLiteral("exportTargetEdit"));
          auto* pdfBtn = dlg->findChild<QPushButton*>(QStringLiteral("exportFormatPdf"));
          auto* confirm = dlg->findChild<QPushButton*>(QStringLiteral("exportConfirmButton"));
          if (targetEdit && pdfBtn && confirm) {
            targetEdit->setText(QStringLiteral("sub/report.html"));
            pdfBtn->click();
            QCoreApplication::processEvents();
            if (confirm->isEnabled()) {
              confirm->click();
              return;
            }
          }
          dlg->reject();
        });
    const auto pdfChosen = exporting::chooseOptions(&host, docPath, markdown, {}, exporting::Format::Html);
    QVERIFY(pdfChosen.has_value());
    QCOMPARE(pdfChosen->format, exporting::Format::Pdf);
    const QString expectedPdf =
        QDir::cleanPath(QFileInfo(docPath).absoluteDir().absoluteFilePath(QStringLiteral("sub/report.pdf")));
    QCOMPARE(QDir::cleanPath(pdfChosen->targetPath), expectedPdf);
  }

  void exportDialogShortScreenControlsReachable() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString docPath = dir.filePath(QStringLiteral("compact-screen.md"));
    const QString markdown = QStringLiteral("# Compact Screen\n\nParagraph for export dialog layout check.\n");
    QVERIFY(test_helpers::writeBytes(docPath, markdown.toUtf8()));

    QWidget host;
    host.resize(853, 448);
    host.show();

    // Simulate Windows 1280x720 @ 150% (853x448 logical available area) with title bar + borders.
    const QRect win150Avail(0, 0, 853, 448);
    const QMargins winFrame(8, 32, 8, 8);
    const exporting::DialogGeometry shortGeom =
        exporting::computeDialogGeometry(win150Avail, std::nullopt, winFrame);

    QSize actualSize;
    bool confirmReachable = false;
    bool cancelReachable = false;
    bool saveDefaultsReachable = false;
    bool footerDisjointFromScroll = false;
    bool browseScrollableIntoView = false;

    runWhenDialogReady(
        QStringLiteral("exportDialog"),
        [](QDialog* dlg) {
          auto* meta = dlg->findChild<QLabel*>(QStringLiteral("exportPreviewMeta"));
          return meta && !meta->text().isEmpty();
        },
        [&](QDialog* dlg) {
          dlg->setMinimumSize(shortGeom.minimumSize);
          dlg->resize(shortGeom.size);
          QCoreApplication::processEvents();
          actualSize = dlg->size();

          auto* sideScroll = dlg->findChild<QScrollArea*>(QStringLiteral("exportSideScroll"));
          auto* confirm = dlg->findChild<QPushButton*>(QStringLiteral("exportConfirmButton"));
          auto* cancel = dlg->findChild<QPushButton*>(QStringLiteral("exportCancelButton"));
          auto* saveDefaults = dlg->findChild<ToggleSwitch*>(QStringLiteral("exportSaveDefaultsCheck"));
          auto* browse = dlg->findChild<QPushButton*>(QStringLiteral("exportBrowseButton"));
          auto* footer = dlg->findChild<QFrame*>(QStringLiteral("exportSideFooter"));

          auto mappedRect = [dlg](const QWidget* w) {
            return w ? QRect(w->mapTo(dlg, QPoint(0, 0)), w->size()) : QRect();
          };

          if (sideScroll && confirm && cancel && saveDefaults && browse && footer) {
            const QRect dlgRect = dlg->rect();
            const QRect confirmRect = mappedRect(confirm);
            const QRect cancelRect = mappedRect(cancel);
            const QRect saveRect = mappedRect(saveDefaults);
            const QRect scrollVpRect = mappedRect(sideScroll->viewport());
            const QRect footerRect = mappedRect(footer);

            confirmReachable = confirm->isVisible() && confirm->isEnabled() && dlgRect.contains(confirmRect);
            cancelReachable = cancel->isVisible() && dlgRect.contains(cancelRect);
            saveDefaultsReachable = saveDefaults->isVisible() && dlgRect.contains(saveRect);
            footerDisjointFromScroll = !scrollVpRect.intersects(footerRect);

            sideScroll->ensureWidgetVisible(browse, 0, 0);
            QCoreApplication::processEvents();
            const QRect browseInVp(browse->mapTo(sideScroll->viewport(), QPoint(0, 0)), browse->size());
            browseScrollableIntoView = sideScroll->viewport()->rect().contains(browseInVp);

            if (confirmReachable) {
              confirm->click();
              return;
            }
          }
          dlg->reject();
        });

    const auto chosen = exporting::chooseOptions(&host, docPath, markdown, {}, exporting::Format::Html);
    QVERIFY(chosen.has_value());
    QCOMPARE(actualSize, shortGeom.size);
    QVERIFY(actualSize.height() + winFrame.top() + winFrame.bottom() <= win150Avail.height());
    QVERIFY(confirmReachable);
    QVERIFY(cancelReachable);
    QVERIFY(saveDefaultsReachable);
    QVERIFY(footerDisjointFromScroll);
    QVERIFY(browseScrollableIntoView);
  }

  void exportPreviewCacheByteAndCountLimits() {
    constexpr qint64 kMiB = 1024LL * 1024;
    QCOMPARE(exporting::kMaxPreviewCacheEntries, 10);
    QCOMPARE(exporting::kMaxPreviewCacheBytes, 64 * kMiB);

    // 1. Byte budget (64 MiB) evicts oldest entries when inserting a new entry.
    {
      const QVector<qint64> cached = {24 * kMiB, 24 * kMiB, 16 * kMiB};  // 64 MiB total
      const auto p1 = exporting::planPreviewCacheInsert(cached, -1, 16 * kMiB);
      QVERIFY(p1.shouldCache);
      QVERIFY(!p1.removeExisting);
      QCOMPARE(p1.evictCount, 1);  // drops 24 MiB => 40 + 16 = 56 MiB <= 64 MiB

      const auto p2 = exporting::planPreviewCacheInsert(cached, -1, 48 * kMiB);
      QVERIFY(p2.shouldCache);
      QCOMPARE(p2.evictCount, 2);  // drops 24 + 24 MiB => 16 + 48 = 64 MiB

      const auto p3 = exporting::planPreviewCacheInsert(cached, -1, 64 * kMiB);
      QVERIFY(p3.shouldCache);
      QCOMPARE(p3.evictCount, 3);  // exact 64 MiB entry evicts all older entries
    }

    // 2. Entry-count cap (10) remains enforced even when total bytes are tiny.
    {
      const QVector<qint64> tenTiny(10, 1024);
      const auto p = exporting::planPreviewCacheInsert(tenTiny, -1, 1024);
      QVERIFY(p.shouldCache);
      QVERIFY(!p.removeExisting);
      QCOMPARE(p.evictCount, 1);
    }

    // 3. Oversized entry (> 64 MiB) is skipped without evicting unrelated entries;
    //    if it replaces an existing key, that stale entry is still marked for removal.
    {
      const QVector<qint64> cached = {20 * kMiB, 20 * kMiB, 10 * kMiB};
      const auto oversizedNew = exporting::planPreviewCacheInsert(cached, -1, 64 * kMiB + 1);
      QVERIFY(!oversizedNew.shouldCache);
      QVERIFY(!oversizedNew.removeExisting);
      QCOMPARE(oversizedNew.evictCount, 0);

      const auto oversizedUpdate = exporting::planPreviewCacheInsert(cached, 1, 80 * kMiB);
      QVERIFY(!oversizedUpdate.shouldCache);
      QVERIFY(oversizedUpdate.removeExisting);
      QCOMPARE(oversizedUpdate.evictCount, 0);
    }

    // 4. Replacing an existing key subtracts its old bytes before eviction checks.
    {
      const QVector<qint64> cached = {20 * kMiB, 30 * kMiB, 10 * kMiB};  // 60 MiB
      const auto fits = exporting::planPreviewCacheInsert(cached, 1, 34 * kMiB);
      QVERIFY(fits.shouldCache);
      QVERIFY(fits.removeExisting);
      QCOMPARE(fits.evictCount, 0);  // 20 + 10 + 34 = 64 MiB

      const auto evictsOne = exporting::planPreviewCacheInsert(cached, 1, 40 * kMiB);
      QVERIFY(evictsOne.shouldCache);
      QVERIFY(evictsOne.removeExisting);
      QCOMPARE(evictsOne.evictCount, 1);  // drops 20 MiB => 10 + 40 = 50 MiB
    }

    // 5. Invalid/disabled budgets reject caching cleanly without evicting unrelated entries.
    {
      const QVector<qint64> cached = {kMiB};
      const auto zeroBytes = exporting::planPreviewCacheInsert(cached, -1, 0, 10, 0);
      QVERIFY(!zeroBytes.shouldCache);
      QCOMPARE(zeroBytes.evictCount, 0);

      const auto negIncoming = exporting::planPreviewCacheInsert(cached, -1, -1);
      QVERIFY(!negIncoming.shouldCache);
      QCOMPARE(negIncoming.evictCount, 0);
    }
  }
};

QTEST_MAIN(TabRegressions)
#include "tab_regressions.moc"
