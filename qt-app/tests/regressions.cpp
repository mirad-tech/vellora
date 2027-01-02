#include <QtWidgets>
#include <QtTest>
#include <QLocalSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QNetworkProxy>
#include <QDeadlineTimer>
#include <QCryptographicHash>
#include <QSemaphore>
#include <QThreadPool>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include "bridge.h"
#include "code_highlight.h"
#include "image_decode.h"
#include "chrome.h"
#include "test_helpers.h"
#include "document_view.h"
#include "remote_images.h"
#include "export.h"
#include "main_window.h"
#include "shortcuts.h"
#include "single_instance.h"
#include "source_view.h"
#include "theme.h"
#include "motion.h"

// Hold the shared worker pool at a known boundary without production test hooks.


// The hook-enabled app built beside the suites by build.ps1 / build.sh.
#ifdef Q_OS_WIN
static const char* const testAppPath = "../test-app/vellora.exe";
#elif defined(Q_OS_MACOS)
// build.sh builds the hook-enabled app without a bundle on macOS.
static const char* const testAppPath = "../test-app/Vellora";
#else
static const char* const testAppPath = "../test-app/vellora";
#endif

class ThreadPoolBarrier {
  QThreadPool* pool_ = QThreadPool::globalInstance();
  int previousMaximum_ = pool_->maxThreadCount();
  QSemaphore entered_;
  QSemaphore released_;
  QFuture<void> blocker_;
  bool releasedOnce_ = false;
 public:
  ThreadPoolBarrier() {
    pool_->setMaxThreadCount(1);
    blocker_ = QtConcurrent::run([this] { entered_.release(); released_.acquire(); });
    if (!entered_.tryAcquire(1, 5000)) qFatal("worker barrier did not start");
  }
  void release() {
    if (!releasedOnce_) { releasedOnce_ = true; released_.release(); }
  }
  ~ThreadPoolBarrier() {
    release();
    blocker_.waitForFinished();
    pool_->waitForDone();
    pool_->setMaxThreadCount(previousMaximum_);
  }
};

// Only public widget APIs, real key/input-method events and toolbar signals.
// No private/public macro: that changes MSVC symbol linkage and hides regressions.
class NativeRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  int sequence_ = 0;
  int dialogs_ = 0;
  QTimer cancelDialogs_;
  static QByteArray read(const QString& path) { return test_helpers::readBytes(path); }
  QString fixture(const QByteArray& bytes) {
    const QString path = files_.filePath(QString::number(++sequence_) + ".md");
    if (!test_helpers::writeBytes(path, bytes)) qFatal("Cannot write isolated fixture");
    return path;
  }
  static QString openSessionPath(const QString& path) {
    const QString real = test_helpers::openSessionPath(path);
    if (real.isEmpty()) qFatal("cannot obtain native session path");
    return real;
  }
  static DocumentView* doc(MainWindow& w) { return w.currentDocumentView(); }
  static SourceView* source(MainWindow& w) { return w.currentSourceView(); }
  static void waitIdle(MainWindow& w) { test_helpers::waitIdle(w); }
  static void mode(MainWindow& w, int value) { emit w.findChild<Toolbar*>()->modeChanged(value); waitIdle(w); }
  static void show(MainWindow& w, const QString& path) { w.show(); w.openPath(path); waitIdle(w); w.activateWindow(); QTest::qWait(20); }
  static void sourceAppend(MainWindow& w, const QString& marker) {
    mode(w, 1); source(w)->setFocus(); QTest::keyClick(source(w), Qt::Key_End, Qt::ControlModifier); QTest::keyClicks(source(w), marker);
  }
  static bool documentAppend(MainWindow& w, const QString& needle, const QString& marker) {
    auto* view = doc(w); if (!view->revealText(needle)) return false;
    view->setFocus(); QTest::keyClick(view, Qt::Key_Right); QTest::keyClicks(view, marker); return true;
  }
  static void save(MainWindow& w) { QTest::keyClick(&w, Qt::Key_S, Qt::ControlModifier); }
 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid()); QApplication::setQuitOnLastWindowClosed(false);
    connect(&cancelDialogs_, &QTimer::timeout, this, [this] {
      for (auto* w : QApplication::allWidgets()) {
        auto* dialog = qobject_cast<ModalDialog*>(w);
        if (dialog && dialog->isVisible()) { ++dialogs_; QTest::keyClick(dialog, Qt::Key_Escape); }
      }
    }); cancelDialogs_.start(5);
  }
  void cleanup() { cancelDialogs_.start(5); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
  void unchangedSavePreservesBytes_data() {
    QTest::addColumn<QByteArray>("bytes");
    QTest::newRow("lf") << QByteArray("# Heading\n\nBody **bold** and `code`.\n\n- one\n- two\n");
    QTest::newRow("crlf-bom") << QByteArray("\xef\xbb\xbf# Heading\r\n\r\nBody  \r\nnext\r\n");
  }
  void unchangedSavePreservesBytes() {
    QFETCH(QByteArray, bytes); const auto path = fixture(bytes); MainWindow w; show(w, path);
    QVERIFY(source(w)->hasDeferredMarkdown());
    QVERIFY(source(w)->document()->isEmpty());
    mode(w, 1); mode(w, 0); save(w); QCOMPARE(read(path), bytes);
  }
  void deferredSourceTracksOnlyTheCurrentFile() {
    MainWindow w;
    show(w, fixture("# First\n"));
    mode(w, 1);
    QCOMPARE(source(w)->markdown(), QStringLiteral("# First\n"));
    mode(w, 0);
    w.openPath(fixture("# Second\r\n\r\nBody\r\n"));
    waitIdle(w);
    QVERIFY(source(w)->document()->isEmpty());
    QVERIFY(documentAppend(w, "Body", "EDIT"));
    mode(w, 1);
    QVERIFY(!source(w)->hasDeferredMarkdown());
    QCOMPARE(source(w)->markdown(), QStringLiteral("# Second\n\nBodyEDIT\n"));
    QVERIFY(!source(w)->document()->isUndoAvailable());
  }
  void sourceDocumentSaveAndRoundtrip() {
    const auto path = fixture("# Heading\n\nBody\n"); MainWindow w; show(w, path);
    sourceAppend(w, "MARKER"); // deliberately before the old dirty debounce fires
    mode(w, 0); QVERIFY(doc(w)->document()->toPlainText().contains("MARKER"));
    mode(w, 1); QVERIFY(source(w)->markdown().contains("MARKER"));
    mode(w, 0); save(w); QVERIFY(read(path).contains("MARKER"));
    QCOMPARE(read(path).count("MARKER"), 1);
  }
  void dirtyCloseCancels_data() { QTest::addColumn<bool>("sourceMode"); QTest::newRow("source-immediate") << true; QTest::newRow("document") << false; }
  void dirtyCloseCancels() {
    QFETCH(bool, sourceMode); const QByteArray original("# Heading\n\nBody\n"); const auto path = fixture(original); MainWindow w; show(w, path);
    if (sourceMode) sourceAppend(w, "UNSAVED"); else QVERIFY(documentAppend(w, "Body", "UNSAVED"));
    const int before = dialogs_; QVERIFY(!w.close()); QVERIFY(dialogs_ > before); QVERIFY(w.isVisible()); QCOMPARE(read(path), original);
    mode(w, 1); QVERIFY(source(w)->markdown().contains("UNSAVED"));
  }
  // Opening another file with unsaved changes asks nothing: it opens in a new
  // tab and the edited document keeps its own.
  void dirtyOpenKeepsItsTab() {
    const auto a = fixture("# First\n\nBody\n"); const auto b = fixture("# Second\n"); MainWindow w; show(w, a);
    sourceAppend(w, "UNSAVED"); const int before = dialogs_; w.openPath(b); waitIdle(w); QCOMPARE(dialogs_, before);
    QCOMPARE(w.tabCount(), 2); QVERIFY(doc(w)->document()->toPlainText().contains("Second"));
    w.activateTab(0); waitIdle(w); mode(w, 1);
    QVERIFY(source(w)->markdown().contains("UNSAVED")); QVERIFY(!source(w)->markdown().contains("Second"));
    save(w); QVERIFY(read(a).contains("UNSAVED")); QCOMPARE(read(b), QByteArray("# Second\n"));
  }
  void documentEditPreservesStructure_data() {
    QTest::addColumn<QByteArray>("bytes"); QTest::addColumn<QString>("needle"); QTest::addColumn<QByteArray>("expected");
    QTest::newRow("crlf-edit") << QByteArray("Body\r\n\r\nTail\r\n") << QString("Body") << QByteArray("BodyMARK\r\n\r\nTail\r\n");
    QTest::newRow("heading") << QByteArray("## Heading\n\nUntouched **bold**.\n") << QString("Heading") << QByteArray("## HeadingMARK\n\nUntouched **bold**.\n");
    QTest::newRow("list") << QByteArray("- First\n- Second\n\nUntouched.\n") << QString("First") << QByteArray("- FirstMARK\n- Second\n\nUntouched.\n");
    QTest::newRow("quote") << QByteArray("> Quote\n\nUntouched.\n") << QString("Quote") << QByteArray("> QuoteMARK\n\nUntouched.\n");
    QTest::newRow("ordered-list") << QByteArray("3. First\n4. Second\n") << QString("First") << QByteArray("3. FirstMARK\n4. Second\n");
    QTest::newRow("nested-list") << QByteArray("- First\n  - Child\n- Second\n") << QString("Child") << QByteArray("- First\n  - ChildMARK\n- Second\n");
    QTest::newRow("raw-neighbor") << QByteArray("Body\n\n~~~js\nlet x = 1;\n~~~\n\n[ref]: https://example.com\n") << QString("Body") << QByteArray("BodyMARK\n\n~~~js\nlet x = 1;\n~~~\n\n[ref]: https://example.com\n");
    QTest::newRow("task") << QByteArray("- [x] Task\n- [ ] Later\n") << QString("Task") << QByteArray("- [x] TaskMARK\n- [ ] Later\n");
    QTest::newRow("inline") << QByteArray("Body **bold** and [link](https://example.com).\n\nTail.\n") << QString("Body") << QByteArray("BodyMARK **bold** and [link](https://example.com).\n\nTail.\n");
  }
  void documentEditPreservesStructure() {
    QFETCH(QByteArray, bytes); QFETCH(QString, needle); QFETCH(QByteArray, expected);
    const auto path = fixture(bytes); MainWindow w; show(w, path); QVERIFY(documentAppend(w, needle, "MARK")); save(w); QCOMPARE(read(path), expected);
  }
  void documentUndoRedo() {
    const QByteArray original("# Heading\n\nBody\n"); const auto path = fixture(original); MainWindow w; show(w, path);
    QVERIFY(documentAppend(w, "Body", "X")); QVERIFY(doc(w)->hasPendingEdits());
    QTest::keyClick(doc(w), Qt::Key_Z, Qt::ControlModifier); QVERIFY(!doc(w)->document()->toPlainText().contains("BodyX"));
    QVERIFY(!doc(w)->hasPendingEdits());
    QTest::keyClick(doc(w), Qt::Key_Y, Qt::ControlModifier); QVERIFY(doc(w)->document()->toPlainText().contains("BodyX"));
    save(w); QCOMPARE(read(path), QByteArray("# Heading\n\nBodyX\n"));
  }
  void sourceUndoRedo() {
    const auto path = fixture("Body\n"); MainWindow w; show(w, path); sourceAppend(w, "X");
    QTest::keyClick(source(w), Qt::Key_Z, Qt::ControlModifier); QVERIFY(!source(w)->markdown().contains("X"));
    QTest::keyClick(source(w), Qt::Key_Y, Qt::ControlModifier); QVERIFY(source(w)->markdown().contains("X")); save(w); QVERIFY(read(path).contains("X"));
  }
  void searchPanelAvoidance_data() {
    QTest::addColumn<bool>("sourceMode"); QTest::addColumn<bool>("space");
    QTest::addColumn<bool>("multiple"); QTest::addColumn<int>("width");
    for (bool sourceMode : {false,true}) for (bool space : {false,true})
      for (bool multiple : {false,true}) for (int width : {640,820})
        QTest::newRow(qPrintable(QString("source-%1-space-%2-multiple-%3-width-%4").arg(sourceMode).arg(space).arg(multiple).arg(width)))
            << sourceMode << space << multiple << width;
  }
  void searchPanelAvoidance() {
    QFETCH(bool,sourceMode); QFETCH(bool,space); QFETCH(bool,multiple); QFETCH(int,width);
    const QString target = QString(width == 640 ? 36 : 56, QChar('n')) + " needle\n\n";
    const QString text = (space ? QString("filler paragraph\n\n").repeated(50) : QString()) + target +
        (multiple ? target : QString()) + (space ? QString("tail paragraph\n\n").repeated(60) : QString());
    const QByteArray original = text.toUtf8(); const auto path = fixture(original);
    MainWindow w; w.resize(width,700); show(w,path); if(sourceMode)mode(w,1);
    QCoreApplication::processEvents(); w.openSearchPanel(false);
    auto* panel=w.findChild<SearchPanel*>(); auto* query=panel->findChildren<QLineEdit*>().first();
    auto* editor=sourceMode?static_cast<QAbstractScrollArea*>(source(w)):static_cast<QAbstractScrollArea*>(doc(w));
    auto* bar=editor->verticalScrollBar();
    const QRect editorGeometry=editor->geometry(), viewportGeometry=editor->viewport()->geometry();
    const int minimum=bar->minimum(), maximum=bar->maximum(), inset=source(w)->topInset();
    const bool sourceUndo=source(w)->document()->isUndoAvailable(), documentUndo=doc(w)->document()->isUndoAvailable();
    auto settlePanel=[&] {
      for(auto* animation:panel->findChildren<QVariantAnimation*>())
        if(animation->state()==QAbstractAnimation::Running)animation->setCurrentTime(animation->duration());
      QCoreApplication::processEvents();
    };
    query->setText("needle"); settlePanel();
    auto rects=[&]{return sourceMode?source(w)->activeSearchMatchRects():doc(w)->activeSearchMatchRects();};
    auto panelRect=[&]{return QRect(editor->viewport()->mapFromGlobal(panel->mapToGlobal(QPoint())),panel->size());};
    QVERIFY(!rects().isEmpty());
    if(space) {
      // Put the current result near the top, where native ensure-visible alone
      // considers it visible even though the floating panel covers it.
      const qreal delta=rects().first().top()-48;
      bar->setValue(bar->value()+(sourceMode?qRound(delta/23.8):qRound(delta)));
      QVERIFY(rects().first().intersects(panelRect()));
      emit panel->navigateRequested(1); QCoreApplication::processEvents();
    }
    auto check=[&] {
      QCOMPARE(editor->geometry(),editorGeometry); QCOMPARE(editor->viewport()->geometry(),viewportGeometry);
      QCOMPARE(bar->minimum(),minimum); QCOMPARE(bar->maximum(),maximum); QCOMPARE(source(w)->topInset(),inset);
      QCOMPARE(query->text(),QString("needle")); QCOMPARE(QApplication::focusWidget(),static_cast<QWidget*>(query));
      QCOMPARE(source(w)->document()->isUndoAvailable(),sourceUndo); QCOMPARE(doc(w)->document()->isUndoAvailable(),documentUndo);
      QCOMPARE(read(path),original); QVERIFY(!doc(w)->hasPendingEdits());
      if(space) {for(const auto& rect:rects()) QVERIFY2(!rect.intersects(panelRect()),"Current match is still covered by the search panel");}
      else QCOMPARE(bar->value(),minimum);
    };
    check();
    panel->setReplaceVisible(true); settlePanel(); check();
    panel->setFeedback("Replacement feedback"); settlePanel(); check();
    panel->setFeedback(QString()); panel->setReplaceVisible(false); settlePanel(); check();
    // Geometry events must not move a match which already lies outside the panel.
    bar->setValue(maximum); const int outside=bar->value();
    panel->setFeedback("Feedback outside match"); QCoreApplication::processEvents(); QCOMPARE(bar->value(),outside);
    // SourceView rebuilds its own native margins on a queued resize callback.
    // Verify avoidance after that second viewport resize has settled as well.
    panel->setFeedback(QString()); settlePanel(); emit panel->navigateRequested(1);
    w.resize(width==820?640:820,700); QTest::qWait(25); settlePanel();
    if(space) {for(const auto& rect:rects()) QVERIFY(!rect.intersects(panelRect()));}
    else QCOMPARE(bar->value(),bar->minimum());
    QCOMPARE(query->text(),QString("needle")); QCOMPARE(QApplication::focusWidget(),static_cast<QWidget*>(query));
    const QRect resizedEditor=editor->geometry(), resizedViewport=editor->viewport()->geometry();
    const int resizedMinimum=bar->minimum(), resizedMaximum=bar->maximum();
    const int beforeClose=bar->value(); QTest::keyClick(query,Qt::Key_Escape); QCoreApplication::processEvents();
    QVERIFY(!panel->isVisible()); QCOMPARE(bar->value(),beforeClose);
    QCOMPARE(editor->geometry(),resizedEditor); QCOMPARE(editor->viewport()->geometry(),resizedViewport);
    QCOMPARE(bar->minimum(),resizedMinimum); QCOMPARE(bar->maximum(),resizedMaximum);
    QCOMPARE(read(path),original);
  }
  void searchNavigation() {
    const auto path = fixture("one target two target three target\n"); MainWindow w; show(w, path); w.openSearchPanel(false);
    auto* panel = w.findChild<SearchPanel*>(); const auto inputs = panel->findChildren<QLineEdit*>(); QVERIFY(!inputs.isEmpty());
    inputs.first()->setText("target"); QCOMPARE(doc(w)->searchMatchCount(), 3);
    const int initial = doc(w)->searchActiveIndex(); QVERIFY(initial >= 0);
    emit panel->navigateRequested(1); QCOMPARE(doc(w)->searchActiveIndex(), (initial + 1) % 3);
    emit panel->navigateRequested(1); QCOMPARE(doc(w)->searchActiveIndex(), (initial + 2) % 3);
    emit panel->navigateRequested(1); QCOMPARE(doc(w)->searchActiveIndex(), initial);
    emit panel->navigateRequested(-1); QCOMPARE(doc(w)->searchActiveIndex(), (initial + 2) % 3);
  }
  void documentReplaceAndUndo() {
    const auto path = fixture("# target\n\nA target and target.\n"); MainWindow w; show(w, path);
    doc(w)->setSearchQuery("target", true); QCOMPARE(doc(w)->searchMatchCount(), 3); doc(w)->focusSearchResult(0);
    QVERIFY(doc(w)->replaceCurrent("first")); QVERIFY(doc(w)->document()->toPlainText().contains("first"));
    QCOMPARE(doc(w)->replaceAll("last"), 2); save(w); QCOMPARE(read(path), QByteArray("# first\n\nA last and last.\n"));
    doc(w)->setFocus(); QTest::keyClick(doc(w), Qt::Key_Z, Qt::ControlModifier); save(w);
    QCOMPARE(read(path), QByteArray("# first\n\nA target and target.\n"));
  }
  void externalConflictCancelKeepsDraft() {
    const auto path = fixture("Body\n"); MainWindow w; show(w, path); sourceAppend(w, "DRAFT");
    QFile changed(path); QVERIFY(changed.open(QIODevice::WriteOnly)); QCOMPARE(changed.write("External\n"), qint64(9)); changed.close();
    const int before = dialogs_; save(w); QVERIFY(dialogs_ > before); QCOMPARE(read(path), QByteArray("External\n"));
    QVERIFY(source(w)->markdown().contains("DRAFT")); const int closeBefore = dialogs_; QVERIFY(!w.close()); QVERIFY(dialogs_ > closeBefore);
  }
  void saveThenUndoRemainsSaveable() {
    const QByteArray original("Body\n"); const auto path = fixture(original); MainWindow w; show(w, path);
    QVERIFY(documentAppend(w, "Body", "X")); save(w); QCOMPARE(read(path), QByteArray("BodyX\n"));
    doc(w)->setFocus(); QTest::keyClick(doc(w), Qt::Key_Z, Qt::ControlModifier); save(w); QCOMPARE(read(path), original);
  }
  void selectAllReplaceEndsWithTheFilesOwnLineBreak() {
    // Ctrl+A then typing replaces the first block and removes the rest: the file
    // ends the way it did, with no blank line left behind.
    const QList<QPair<QByteArray, QByteArray>> cases{
      {"# H\n\nBody\n", "X\n\nY\n"}, {"Body\n\n- a\n- b\n", "X\n\nY\n"}, {"---\ntitle: T\n---\n\nBody\n", "X\n\nY\n"},
      {"Body\n\n$$\nx\n$$\n", "X\n\nY\n"}, {"Para one\n\nPara two\n", "X\n\nY\n"}, {"Body\n", "X\n\nY\n"},
      {"a\r\n\r\nb\r\n", "X\r\n\r\nY\r\n"}, {"a\n\nb", "X\n\nY"}};
    for (const auto& [original, expected] : cases) {
      const auto path = fixture(original); MainWindow w; show(w, path); auto* view = doc(w); view->setFocus();
      QTest::keyClick(view, Qt::Key_A, Qt::ControlModifier);
      QTest::keyClicks(view, "X"); QTest::keyClick(view, Qt::Key_Return); QTest::keyClicks(view, "Y"); save(w);
      QCOMPARE(read(path), expected);
    }
  }
  void selectionAcrossStructuresCannotCorrupt() {
    const QByteArray original("# Heading\n\nBody\n\n```txt\nprotected\n```\n");
    const auto path = fixture(original); MainWindow w; show(w, path); auto* view = doc(w); view->setFocus();
    QTest::keyClick(view, Qt::Key_A, Qt::ControlModifier); QTest::keyClicks(view, "X"); save(w);
    // Continuous editing must replace the full mixed-block selection, with undo restoring it.
    QCOMPARE(read(path), QByteArray("X\n"));
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier); save(w); QCOMPARE(read(path), original);
  }
  void gifAdvancesVisiblePixelsWithoutEditing() {
    const auto path=fixture("![animation](animated.gif)\n");QFile gif(files_.filePath("animated.gif"));QVERIFY(gif.open(QIODevice::WriteOnly));
    const QByteArray bytes=QByteArray::fromBase64("R0lGODlhBAAEAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAABAAEAAAICQABCBxIsCCAgAAh+QQBCgABACwAAAAABAAEAIEAAP8AAAAAAAAAAAAICQABCBxIsCCAgAA7");QCOMPARE(gif.write(bytes),qint64(bytes.size()));gif.close();
    QImageReader reader(gif.fileName());QVERIFY(reader.supportsAnimation());QCOMPARE(reader.imageCount(),2);
    DocumentView view;view.resize(820,700);view.show();view.setPlan(bridge::planFor("![animation](animated.gif)\n\n"+QString("Paragraph\n\n").repeated(100)).value("plan").toObject(),path);
    auto colors=[&]{const QImage shot=view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);QPair<bool,bool> seen{false,false};for(int y=0;y<shot.height();++y){const QRgb* row=reinterpret_cast<const QRgb*>(shot.constScanLine(y));for(int x=0;x<shot.width();++x){seen.first|=qRed(row[x])>200&&qBlue(row[x])<50&&qGreen(row[x])<50;seen.second|=qBlue(row[x])>200&&qRed(row[x])<50&&qGreen(row[x])<50;}}return seen;};
    bool red=false,blue=false;for(int i=0;i<60&&!(red&&blue);++i){const auto seen=colors();red|=seen.first;blue|=seen.second;QTest::qWait(25);}QVERIFY(red);QVERIFY(blue);QVERIFY(view.pendingEdits().isEmpty());
    view.setScrollValue(view.verticalScrollBar()->maximum());const auto offscreen=colors();QVERIFY(!offscreen.first&&!offscreen.second);QVERIFY(view.pendingEdits().isEmpty());
  }
  void imageRefreshAndResizeDoNotPolluteUndo() {
    const auto path=fixture("![alt](resize.png)\n\nTail\n");const QString imagePath=files_.filePath("resize.png");QImage image(1200,600,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(imagePath));
    DocumentView view;view.resize(820,800);view.show();view.setPlan(bridge::planFor("![alt](resize.png)\n\nTail\n").value("plan").toObject(),path);view.setFocus();
    QVERIFY(view.revealText("Tail"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClicks(&view,"abc");view.grab();view.resize(640,800);QCoreApplication::processEvents();QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(view.pendingEdits().isEmpty());
    QVERIFY(view.revealText("Tail"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClicks(&view,"abc");image=QImage(1200,1200,QImage::Format_RGB32);image.fill(Qt::blue);QVERIFY(image.save(imagePath));QFocusEvent focus(QEvent::FocusIn);QApplication::sendEvent(&view,&focus);view.grab();QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(view.pendingEdits().isEmpty());
  }
  void backgroundImageReplacementRefreshesOnFocus() {
    const QString keepPath = files_.filePath("keep.png");
    const QString replacePath = files_.filePath("replace.png");
    QImage keepImg(48, 48, QImage::Format_RGB32); keepImg.fill(Qt::green); QVERIFY(keepImg.save(keepPath));
    QImage redImg(48, 48, QImage::Format_RGB32); redImg.fill(Qt::red); QVERIFY(redImg.save(replacePath));
    const QString markdown = "![keep](keep.png)\n\n![replace](replace.png)\n";
    const auto path = fixture(markdown.toUtf8());
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), path);
    auto countColors = [&] {
      const QImage shot = view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);
      int red = 0, green = 0, blue = 0;
      for (int y = 0; y < shot.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(shot.constScanLine(y));
        for (int x = 0; x < shot.width(); ++x) {
          if (qRed(row[x]) > 200 && qGreen(row[x]) < 50 && qBlue(row[x]) < 50) ++red;
          if (qGreen(row[x]) > 120 && qRed(row[x]) < 50 && qBlue(row[x]) < 50) ++green;
          if (qBlue(row[x]) > 200 && qRed(row[x]) < 50 && qGreen(row[x]) < 50) ++blue;
        }
      }
      return std::tuple<int, int, int>{red, green, blue};
    };
    auto [red0, green0, blue0] = countColors();
    QVERIFY(red0 >= 500); QVERIFY(green0 >= 500); QCOMPARE(blue0, 0);
    QTest::qWait(25);
    QImage blueImg(48, 48, QImage::Format_RGB32); blueImg.fill(Qt::blue); QVERIFY(blueImg.save(replacePath));
    QFile touched(replacePath); QVERIFY(touched.open(QIODevice::ReadWrite));
    touched.setFileTime(QDateTime::currentDateTimeUtc().addSecs(2), QFileDevice::FileModificationTime);
    touched.close();
    QFocusEvent focus(QEvent::FocusIn); QApplication::sendEvent(&view, &focus);
    auto [red1, green1, blue1] = countColors();
    QCOMPARE(red1, 0); QVERIFY(green1 >= 500); QVERIFY(blue1 >= 500);
    QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
  }
  void structuralEnterAndMultiDigitIndent() {
    DocumentView view;view.resize(1000,800);view.show();auto open=[&](const QString& text){view.setPlan(bridge::planFor(text).value("plan").toObject(),QString());view.setFocus();};
    auto edited=[&](){QStringList parts;for(const auto& edit:view.pendingEdits())parts<<edit.second;return parts.join("\n");};
    open("## abc\n");QVERIFY(view.revealText("a"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Return);QCOMPARE(edited(),QString("## a\n\n## bc"));
    open("> quote\n");QVERIFY(view.revealText("quote"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClicks(&view,"outside");QCOMPARE(edited(),QString("> quote\n\noutside"));
    open("**bold**\n");QVERIFY(view.revealText("bold"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClicks(&view,"X");QCOMPARE(edited(),QString("**bold**\n\n**X**"));
    open("10. parent\n11. child\n");QVERIFY(view.revealText("child"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Tab);QCOMPARE(edited(),QString("10. parent\n    1. child"));  // indented past "10. ", numbered as a new list
    // Backspace on the marker of an emptied item between two items: the empty line it leaves is not saved as a "&nbsp;" line splitting the list.
    open("- one\n- two\n- three\n");QVERIFY(view.revealText("two"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QCOMPARE(edited(),QString("- one\n- three"));
    open("1. one\n2. two\n3. three\n");QVERIFY(view.revealText("two"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QCOMPARE(edited(),QString("1. one\n2. three"));
    open("- one\n- two\n");QVERIFY(view.revealText("two"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QVERIFY(!edited().startsWith("- one\n- "));QVERIFY(edited().startsWith("- one"));  // the last item still leaves the list
    // Enter, then Backspace, in the middle of a list takes the new item away again: no gap, no "&nbsp;", the list
    // stays tight and the caret is back at the end of the item above. A nested item does not become an empty outer one.
    auto enterBack=[&](const QString& text){QVERIFY(view.revealText(text));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClicks(&view,"X");};
    open("1. one\n2. two\n3. three\n");enterBack("two");QCOMPARE(edited(),QString("1. one\n2. twoX\n3. three"));
    open("- one\n- two\n- three\n");enterBack("two");QCOMPARE(edited(),QString("- one\n- twoX\n- three"));
    open("- [ ] one\n- [ ] two\n- [ ] three\n");enterBack("two");QCOMPARE(edited(),QString("- [ ] one\n- [ ] twoX\n- [ ] three"));
    open("- outer\n  - one\n  - two\n  - three\n");enterBack("two");QCOMPARE(edited(),QString("- outer\n  - one\n  - twoX\n  - three"));
    // The first or last item, emptied the same way, leaves no "&nbsp;" line above or below the list either.
    auto clearItem=[&](const QString& text){QVERIFY(view.revealText(text));QTest::keyClick(&view,Qt::Key_End);for(int i=0;i<=text.size();++i)QTest::keyClick(&view,Qt::Key_Backspace);};
    open("# T\n\n- one\n- two\n- three\n\ntail\n");clearItem("three");QCOMPARE(edited(),QString("- one\n- two"));
    open("# T\n\n- one\n- two\n- three\n\ntail\n");clearItem("one");QCOMPARE(edited(),QString("- two\n- three"));
    open("1. one\n2. two\n");clearItem("two");QCOMPARE(edited(),QString("1. one"));
    open("1. one\n2. two\n");clearItem("one");QCOMPARE(edited(),QString("1. two"));
    // The screen renumbers too, without reopening: also when the marker went with a selected line and the emptied item joins the heading above.
    auto shown=[&](){QStringList lines;for(auto b=view.document()->begin();b.isValid();b=b.next())if(b.text().contains("two")||b.text().contains("three"))lines<<b.text();return lines.join("\n");};
    QCOMPARE(shown(),QString("1. two"));
    open("# T\n\n1. one\n2. two\n3. three\n");QVERIFY(view.revealText("one"));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Home,Qt::ShiftModifier);QTest::keyClick(&view,Qt::Key_Backspace);QTest::keyClick(&view,Qt::Key_Backspace);QCOMPARE(edited(),QString("1. two\n2. three"));QCOMPARE(shown(),QString("1. two\n2. three"));QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(shown(),QString("2. two\n3. three"));QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(edited(),QString());
    open("# T\n\n1. one\n2. two\n3. three\n");QVERIFY(view.revealText("one"));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Home,Qt::ShiftModifier);QTest::keyClick(&view,Qt::Key_Backspace);QVERIFY(view.revealText("T"));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Delete);QCOMPARE(edited(),QString("1. two\n2. three"));QCOMPARE(shown(),QString("1. two\n2. three"));
    open("3. one\n4. two\n5. three\n");clearItem("one");QCOMPARE(edited(),QString("3. two\n4. three"));  // the list keeps its start number
    open("> - one\n> - two\n");clearItem("two");QVERIFY(!edited().contains("nbsp"));QVERIFY(edited().startsWith("> - one"));
    // Leaving the list with Enter and typing keeps the new paragraph; an empty line between two paragraphs is still kept.
    open("- one\n- two\n");QVERIFY(view.revealText("two"));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClick(&view,Qt::Key_Return);QTest::keyClicks(&view,"after");QCOMPARE(edited(),QString("- one\n- two\n\nafter"));
    open("first\n\nsecond\n");QVERIFY(view.revealText("first"));QTest::keyClick(&view,Qt::Key_End);QTest::keyClick(&view,Qt::Key_Return);QVERIFY(edited().contains("&nbsp;"));
  }
  void authorizedImageBytesRevalidateOnRead() {
    const auto path=fixture("# Image\n");const QString imagePath=files_.filePath("checked.png");QImage image(24,24,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(imagePath));
    const auto valid=bridge::readImage(path,"checked.png");QVERIFY(valid.ok());QVERIFY(!valid.status.contains("path"));QCOMPARE(valid.status.value("mime").toString(),QString("image/png"));QVERIFY(valid.rawView().startsWith("\x89PNG\r\n\x1a\n"));
    QFile file(imagePath);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));const QByteArray tooLarge(10*1024*1024+1,'x');QCOMPARE(file.write(tooLarge),qint64(tooLarge.size()));file.close();
    QVERIFY(!bridge::readImage(path,"checked.png").ok());QVERIFY(QFile::remove(imagePath));QVERIFY(!bridge::readImage(path,"checked.png").ok());
  }
  void emptyStateDisablesDocumentActionsAndRetriesFailedOpen() {
    MainWindow w;w.show();QTest::qWait(10);auto* toolbar=w.findChild<Toolbar*>();auto* modes=toolbar->findChild<SegmentedControl*>();QVERIFY(modes);QVERIFY(!modes->isEnabled());
    // The sidebar toggle also opens the file panel, so it works without a document.
    int tools=0;for(auto* button:toolbar->findChildren<QToolButton*>()){if(button->isCheckable()){++tools;QCOMPARE(button->isEnabled(),button->accessibleName()==QStringLiteral("侧边栏"));}}QCOMPARE(tools,2);
    mode(w,1);QVERIFY(!source(w)->isVisible());w.openSearchPanel(false);QVERIFY(!w.findChild<SearchPanel*>()->isVisible());
    const QImage empty=doc(w)->viewport()->grab().toImage();w.openPath(files_.filePath("does-not-exist.md"));waitIdle(w);QVERIFY(!modes->isEnabled());QVERIFY(doc(w)->viewport()->grab().toImage()!=empty);
    const QString error=bridge::openDocument(files_.filePath("does-not-exist.md")).value("message").toString();QVERIFY(!error.isEmpty());bool shown=false;for(auto* label:toolbar->findChildren<QLabel*>())if(label->text()==error)shown=true;QVERIFY(shown);
    const auto path=fixture("# Retried\n\nBody\n");w.openPath(path);waitIdle(w);QVERIFY(modes->isEnabled());QVERIFY(doc(w)->document()->toPlainText().contains("Retried"));
    for(auto* button:toolbar->findChildren<QToolButton*>())if(button->isCheckable())QVERIFY(button->isEnabled());
  }
  void successfulSaveFeedbackClearsOnEdit() {
    const auto path=fixture("Body\n");MainWindow w;show(w,path);QVERIFY(documentAppend(w,"Body","saved"));save(w);
    auto saved=[&]{for(auto* label:w.findChild<Toolbar*>()->findChildren<QLabel*>())if(label->text()==QString::fromUtf8("已保存"))return true;return false;};
    QVERIFY(saved());QVERIFY(documentAppend(w,"Bodysaved","edit"));QVERIFY(!saved());
  }
  void selectionMimePreservesRichTextWithoutClipboard() {
    const auto path=fixture("Body **word** tail\n");MainWindow w;show(w,path);QVERIFY(doc(w)->revealText("word"));
    const auto mime=doc(w)->selectionMime();QCOMPARE(mime.value("text").toString(),QString("word"));QTextDocument pasted;pasted.setHtml(mime.value("html").toString());
    const auto word=pasted.find("word");QVERIFY(!word.isNull());QVERIFY(word.charFormat().fontWeight()>=QFont::DemiBold);QVERIFY(!doc(w)->hasPendingEdits());QCOMPARE(read(path),QByteArray("Body **word** tail\n"));
  }
  void packagedIconResourceExists() { QIcon icon(":/vellora/icon.ico"); QVERIFY(!icon.isNull()); QVERIFY(!icon.pixmap(64,64).isNull()); }
  void blockShortcutSavesAndUndoes_data() {
    QTest::addColumn<int>("key"); QTest::addColumn<int>("modifiers"); QTest::addColumn<QByteArray>("expected");
    for(int level=1;level<=6;++level) QTest::newRow(qPrintable(QString("heading-%1").arg(level)))<<int(Qt::Key_0+level)<<int(Qt::ControlModifier|Qt::AltModifier)<<(QByteArray(level,'#')+" Body word tail\n");
    QTest::newRow("ordered")<<int(Qt::Key_7)<<int(Qt::ControlModifier|Qt::ShiftModifier)<<QByteArray("1. Body word tail\n");
    QTest::newRow("bullet")<<int(Qt::Key_8)<<int(Qt::ControlModifier|Qt::ShiftModifier)<<QByteArray("- Body word tail\n");
    QTest::newRow("quote-not-bold")<<int(Qt::Key_B)<<int(Qt::ControlModifier|Qt::ShiftModifier)<<QByteArray("> Body word tail\n");
  }
  void blockShortcutSavesAndUndoes() {
    QFETCH(int,key); QFETCH(int,modifiers); QFETCH(QByteArray,expected);
    const QByteArray original("Body word tail\n"); const auto path=fixture(original); MainWindow w;show(w,path);
    QVERIFY(doc(w)->revealText("word"));doc(w)->setFocus();QTest::keyClick(doc(w),Qt::Key(key),Qt::KeyboardModifiers(modifiers));save(w);QCOMPARE(read(path),expected);
    QTest::keyClick(doc(w),Qt::Key_Z,Qt::ControlModifier);save(w);QCOMPARE(read(path),original);
  }
  void formatOnlyEditsSaveAndUndo_data() {
    QTest::addColumn<int>("key");QTest::addColumn<int>("modifiers");QTest::addColumn<QByteArray>("expected");
    QTest::newRow("inline-code")<<int(Qt::Key_E)<<int(Qt::ControlModifier)<<QByteArray("Body `word` tail\n");
      QTest::newRow("bold")<<int(Qt::Key_B)<<int(Qt::ControlModifier)<<QByteArray("Body **word** tail\n");
    QTest::newRow("italic")<<int(Qt::Key_I)<<int(Qt::ControlModifier)<<QByteArray("Body *word* tail\n");
    QTest::newRow("original-strike")<<int(Qt::Key_S)<<int(Qt::ControlModifier|Qt::ShiftModifier)<<QByteArray("Body ~~word~~ tail\n");
      QTest::newRow("strike")<<int(Qt::Key_X)<<int(Qt::ControlModifier|Qt::ShiftModifier)<<QByteArray("Body ~~word~~ tail\n");
  }
  void formatOnlyEditsSaveAndUndo() {
    QFETCH(int,key);QFETCH(int,modifiers);QFETCH(QByteArray,expected);const QByteArray original("Body word tail\n");const auto path=fixture(original);MainWindow w;show(w,path);QVERIFY(doc(w)->revealText("word"));doc(w)->setFocus();
    QTest::keyClick(doc(w),Qt::Key(key),Qt::KeyboardModifiers(modifiers));save(w);QCOMPARE(read(path),expected);
    QTest::keyClick(doc(w),Qt::Key_Z,Qt::ControlModifier);const int before=dialogs_;QVERIFY(!w.close());QVERIFY(dialogs_>before);save(w);QCOMPARE(read(path),original);
  }
  void imageDeleteTypeUndoAndInlineAppend() {
    QImage image(24,24,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(files_.filePath("image.png")));const auto path=fixture("![alt](image.png)\n\nTail\n");
    DocumentView view;view.resize(820,700);view.show();auto open=[&]{view.setPlan(bridge::planFor("![alt](image.png)\n\nTail\n").value("plan").toObject(),path);view.setFocus();};
    auto redPixels=[&]{const QImage shot=view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);int count=0;for(int y=0;y<shot.height();++y){const QRgb* row=reinterpret_cast<const QRgb*>(shot.constScanLine(y));for(int x=0;x<shot.width();++x)if(qRed(row[x])>200&&qGreen(row[x])<50&&qBlue(row[x])<50)++count;}return count;};
    open();QVERIFY(redPixels()>0);QTest::keyClick(&view,Qt::Key_Home,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Delete);QTest::qWait(1);QCOMPARE(redPixels(),0);
    QTest::keyClicks(&view,"typed");QCOMPARE(view.pendingEdits().size(),1);QCOMPARE(view.pendingEdits().first().second,QString("typed"));
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QTest::qWait(1);QVERIFY(view.pendingEdits().isEmpty());QVERIFY(redPixels()>0);
    open();QTest::keyClick(&view,Qt::Key_Home,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Right);QTest::keyClicks(&view,"after");QCOMPARE(view.pendingEdits().size(),1);QCOMPARE(view.pendingEdits().first().second,QString("![alt](image.png)after"));
    QCOMPARE(read(path),QByteArray("![alt](image.png)\n\nTail\n"));
  }
  void firstSourceModeUsesReadingAnchor_data() {QTest::addColumn<bool>("imageBlock");QTest::newRow("high-image")<<true;QTest::newRow("long-raw")<<false;}
  void firstSourceModeUsesReadingAnchor() {
    QFETCH(bool,imageBlock);QString prefix="# Top\n\n";
    if(imageBlock){QImage image(800,2400,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(files_.filePath("high.png")));prefix+="![high](high.png)\n\n";}
    else prefix+="<div>\n"+QString("<p>raw content</p>\n").repeated(80)+"</div>\n\n";
    const QString text=prefix+"ANCHOR_BODY\n\n"+QString("Following paragraph.\n\n").repeated(200);const auto path=fixture(text.toUtf8());MainWindow w;show(w,path);QVERIFY(doc(w)->revealText("ANCHOR_BODY"));
    const QJsonObject anchor=doc(w)->readingAnchor();QVERIFY(!anchor.value("source").toString().isEmpty());mode(w,1);
    const int expected=text.indexOf(anchor.value("source").toString());QVERIFY(expected>=0);
    const int actual=source(w)->textCursor().position();QVERIFY2(actual>=expected&&actual<=expected+anchor.value("source").toString().size(),qPrintable(QString("source offset %1 outside anchor range %2..%3").arg(actual).arg(expected).arg(expected+anchor.value("source").toString().size())));
    QCOMPARE(read(path),text.toUtf8());
  }
  void sourceReparseRestoresDocumentSelection() {
    const QString prefix="# Top\n\n"+QString("Middle paragraph.\n\n").repeated(80);const auto path=fixture((prefix+"SELECTED_WORD").toUtf8());MainWindow w;show(w,path);QVERIFY(doc(w)->revealText("SELECTED_WORD"));
    sourceAppend(w," NEW");mode(w,0);doc(w)->setFocus();QTest::keyClicks(doc(w),"REPLACED");save(w);QCOMPARE(read(path),(prefix+"REPLACED NEW").toUtf8());
  }
  void sourceRevealOffsetHandlesWrappedLines() {
    SourceView view;view.resize(820,600);view.show();const QString original=QString("line\n").repeated(120)+QString("wrapped ").repeated(500)+"\nTail\n";view.setMarkdown(original);QCoreApplication::processEvents();
    const int target=original.indexOf("wrapped")+2000;view.revealOffset(target);QCOMPARE(view.textCursor().position(),target);QVERIFY(!view.textCursor().hasSelection());
    QVERIFY(view.cursorRect().top()>=0);QVERIFY(view.cursorRect().bottom()<=view.viewport()->height());
    QCOMPARE(view.viewport()->mapTo(&view, view.cursorRect().topLeft()).y(), 24);
    view.revealOffset(-123);QCOMPARE(view.textCursor().position(),0);
    QCOMPARE(view.viewport()->mapTo(&view, view.cursorRect().topLeft()).y(), 24);
    QTest::keyClick(&view, Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(view.viewport()->geometry().top(), 32);
    view.revealOffset(original.size()+100);QCOMPARE(view.textCursor().position(),original.size());
    QVERIFY(view.cursorRect().bottom()<=view.viewport()->height());QCOMPARE(view.markdown(),original);QVERIFY(!view.document()->isUndoAvailable());
    view.setMarkdown(QString());view.revealOffset(50);QCOMPARE(view.textCursor().position(),0);
  }
  void sourceHistoryRetainsPixelInsetAfterDocumentEdit() {
    const QByteArray original("# Anchor\n\nBody\n\nTAIL\n");
    const auto path = fixture(original); MainWindow w; show(w, path); mode(w, 1);
    auto* editor = source(w); editor->revealOffset(0);
    QTextCursor selection(editor->document()); selection.setPosition(2);
    selection.setPosition(8, QTextCursor::KeepAnchor); editor->setTextCursor(selection);
    const int inset = editor->topInset(); QVERIFY(inset < 32);
    const int scroll = editor->verticalScrollBar()->value();
    const int y = editor->viewport()->mapTo(editor, editor->cursorRect().topLeft()).y();
    mode(w, 0); QVERIFY(documentAppend(w, "TAIL", "X")); mode(w, 1);
    QCOMPARE(editor->topInset(), inset); QCOMPARE(editor->verticalScrollBar()->value(), scroll);
    QCOMPARE(editor->textCursor().anchor(), 2); QCOMPARE(editor->textCursor().position(), 8);
    QCOMPARE(editor->viewport()->mapTo(editor, editor->cursorRect().topLeft()).y(), y);
    QCOMPARE(editor->markdown(), QString::fromUtf8(original).replace("TAIL", "TAILX"));
    QCOMPARE(read(path), original); save(w);
    QCOMPARE(read(path), QByteArray(original).replace("TAIL", "TAILX"));
    w.openPath(fixture("# Other\n\nDifferent file\n")); waitIdle(w);
    QCOMPARE(editor->topInset(), 32);
  }
  void referenceReparseRefreshDoesNotEdit() {
    DocumentView view;view.resize(1000,800);view.show();
    const QString before="[link][ref]\n\n[ref]: https://one.example/\n";
    const QString after="[link][ref]\n\n[ref]: https://two.example/\n";
    view.setPlan(bridge::planFor(before).value("plan").toObject(),QString());
    QCOMPARE(view.document()->find("link").charFormat().anchorHref(),QString("https://one.example/"));
    view.setPlan(bridge::planFor(after).value("plan").toObject(),QString());
    view.setPreviewContext(after);
    QCOMPARE(view.document()->find("link").charFormat().anchorHref(),QString("https://two.example/"));
    QVERIFY(view.pendingEdits().isEmpty());
    QVERIFY(view.document()->resource(QTextDocument::ImageResource,QUrl("https://example.invalid/private.png")).value<QImage>().isNull());
  }
  void fidelityModeRoundtrip_data() {
    QTest::addColumn<QByteArray>("bytes"); QTest::addColumn<QString>("needle"); QTest::addColumn<QByteArray>("expected");
    QTest::newRow("reference") << QByteArray("before [label][r] tail\n\n[r]: https://example.com/\n") << QString("tail") << QByteArray("before [label][r] tailMARK\n\n[r]: https://example.com/\n");
    QTest::newRow("image-alt") << QByteArray("before ![**important** alt](missing.png) tail\n") << QString("tail") << QByteArray("before ![**important** alt](missing.png) tailMARK\n");
    QTest::newRow("hidden-comment") << QByteArray("<!-- retained -->\n\nbody\n") << QString("body") << QByteArray("<!-- retained -->\n\nbodyMARK\n");
    QTest::newRow("empty-list") << QByteArray("1. alpha\n2.\n3. gamma\n") << QString("alpha") << QByteArray("1. alphaMARK\n2. \n3. gamma\n");
  }
  void fidelityModeRoundtrip() {
    QFETCH(QByteArray,bytes); QFETCH(QString,needle); QFETCH(QByteArray,expected);
    const auto path=fixture(bytes); MainWindow w;show(w,path);QVERIFY(documentAppend(w,needle,"MARK"));
    mode(w,1);QCOMPARE(source(w)->markdown().toUtf8(),expected);mode(w,0);save(w);QCOMPARE(read(path),expected);
    mode(w,1);mode(w,0);save(w);QCOMPARE(read(path),expected);
  }
  void sourceReferenceDefinitionRefreshesNativeLink() {
    const auto path=fixture("before [label][r] tail\n\n[r]: https://one.example/\n");MainWindow w;show(w,path);
    QCOMPARE(doc(w)->document()->find("label").charFormat().anchorHref(),QString("https://one.example/"));
    mode(w,1);auto cursor=source(w)->document()->find("https://one.example/");QVERIFY(!cursor.isNull());source(w)->setTextCursor(cursor);source(w)->setFocus();QTest::keyClicks(source(w),"https://two.example/");
    mode(w,0);QCOMPARE(doc(w)->document()->find("label").charFormat().anchorHref(),QString("https://two.example/"));save(w);
    QCOMPARE(read(path),QByteArray("before [label][r] tail\n\n[r]: https://two.example/\n"));
  }
  void syntaxHighlightAliasesAndBounds() {
    for(const QString& alias:QStringList{"ts","typescript","js","javascript","mjs","cjs","json","jsonc","bash","sh","zsh","css","markdown","md","mkd","mkdown","xml","html","xhtml","rss","atom","xjb","xsd","xsl","plist","wsf","svg","jsx","tsx","language-bash","language-CSS","language-html"}) QVERIFY2(codehighlight::supports(alias),qPrintable(alias));
    const QList<QPair<QString,QString>> samples={{"typescript","const x: string = 'text'; // note"},{"javascript","function f() { return true; } // note"},{"json","{\"title\": true, \"count\": 1}"},{"bash","# comment\nif test \"$HOME\"; then echo $USER; fi"},{"css","/* comment */ .a { color: #fff; width: 12px; }"},{"markdown","# Heading\n> quote\n- **bold** and [link](https://example.com)"},{"xml","<!-- comment --> <root id=\"x\">&amp;</root>"}};
    for(const auto& sample:samples){QVERIFY(!codehighlight::ranges(sample.second,sample.first).isEmpty());for(int length=0;length<=sample.second.size();++length)for(const auto& span:codehighlight::ranges(sample.second.left(length),sample.first)){QVERIFY(span.start>=0);QVERIFY(span.length>0);QVERIFY(span.start+span.length<=length);}}
    const QString unicode=QString::fromUtf8(u8"const emoji = '😀';")+QChar::LineSeparator+"// comment"+QChar::LineSeparator+"return 42;";bool foundReturn=false;
    for(const auto& span:codehighlight::ranges(unicode,"js")){QVERIFY(span.start+span.length<=unicode.size());foundReturn|=unicode.mid(span.start,span.length)=="return";}
    QVERIFY(foundReturn);QVERIFY(codehighlight::ranges(unicode,"unknown-language").isEmpty());QVERIFY(codehighlight::ranges(unicode,QString()).isEmpty());
  }
  void syntaxHighlightPreservesTextAndUndo() {
    class Highlight : public QSyntaxHighlighter {public:using QSyntaxHighlighter::QSyntaxHighlighter;void highlightBlock(const QString& text) override {for(const auto& span:codehighlight::ranges(text,"ts"))setFormat(span.start,span.length,span.format);}};
    const QString original="const x: string = 'text';\n// note\n";QTextDocument document;document.setPlainText(original);document.clearUndoRedoStacks();Highlight highlighter(&document);highlighter.rehighlight();
    QCOMPARE(document.toPlainText(),original);QVERIFY(!document.isUndoAvailable());QTextCursor cursor(&document);cursor.movePosition(QTextCursor::End);cursor.insertText("const y = 42;");highlighter.rehighlight();document.undo();QCOMPARE(document.toPlainText(),original);
  }
  void latestOpenQueuedDuringModal() {
    cancelDialogs_.stop();const auto a=fixture("# A\n");const auto b=fixture("# B\n");const auto c=fixture("# C\n");MainWindow w;show(w,a);sourceAppend(w,"UNSAVED");
    int phase=0;QTimer answer;connect(&answer,&QTimer::timeout,&w,[&]{
      for(auto* widget:QApplication::allWidgets())if(auto* dialog=qobject_cast<ModalDialog*>(widget))if(dialog->isVisible()){
        // Opens asked for while the close prompt is up wait for it; the latest wins.
        if(phase==0){phase=2;w.openPath(b);w.openPath(c,true);QTest::keyClick(dialog,Qt::Key_Escape);return;}
      }
    });answer.start(5);w.closeTab(0);QTRY_COMPARE_WITH_TIMEOUT(phase,2,2000);QTRY_COMPARE_WITH_TIMEOUT(source(w)->markdown(),QString("# C\n"),2000);
    QVERIFY(source(w)->isVisible());QCOMPARE(w.tabCount(),2);QVERIFY(w.tabDirty(0));QCOMPARE(read(a),QByteArray("# A\n"));QCOMPARE(read(b),QByteArray("# B\n"));QCOMPARE(read(c),QByteArray("# C\n"));
  }
  void imeSessionDoesNotCarryDeferredClose() {
    const auto a=fixture("# A\n");const auto b=fixture("# B\n");MainWindow w;show(w,a);doc(w)->setFocus();
    QInputMethodEvent preedit("pending",{});QApplication::sendEvent(doc(w),&preedit);QVERIFY(doc(w)->isComposing());
    w.openPath(b);QVERIFY(!w.close());QInputMethodEvent cancel;QApplication::sendEvent(doc(w),&cancel);
    QTRY_VERIFY_WITH_TIMEOUT(doc(w)->document()->toPlainText().contains("B"),2000);
    QCOMPARE(w.windowTitle(),QString("Vellora"));QVERIFY(w.isVisible());
    QInputMethodEvent second("pending",{});QApplication::sendEvent(doc(w),&second);QVERIFY(!w.close());
    QInputMethodEvent finish;QApplication::sendEvent(doc(w),&finish);QTRY_VERIFY_WITH_TIMEOUT(!w.isVisible(),2000);
    QCOMPARE(read(a),QByteArray("# A\n"));QCOMPARE(read(b),QByteArray("# B\n"));
  }
  void supersededImeOpenDoesNotSignalIdle() {
    const auto first = fixture("# First\n");
    const auto superseded = fixture("# Superseded\n");
    const auto latest = fixture("# Latest\n");
    MainWindow w; show(w, first); doc(w)->setFocus();
    QSignalSpy idle(&w, &MainWindow::asyncIdle);
    QInputMethodEvent preedit("pending", {});
    QApplication::sendEvent(doc(w), &preedit);
    QVERIFY(doc(w)->isComposing());
    w.openPath(superseded);
    w.openPath(latest, true);
    QCOMPARE(idle.count(), 0);
    QInputMethodEvent endComposition;
    QApplication::sendEvent(doc(w), &endComposition);
    QTRY_VERIFY_WITH_TIMEOUT(source(w)->isVisible() && !w.isAsyncBusy(), 2000);
    QCOMPARE(source(w)->markdown(), QString("# Latest\n"));
    QCOMPARE(idle.count(), 1);
    QCOMPARE(read(first), QByteArray("# First\n"));
    QCOMPARE(read(superseded), QByteArray("# Superseded\n"));
  }
  void outlineTargetsSourceTokens() {
    const QString markdown = QString::fromUtf8(u8"Repeat\r\n\r\n# **Repeat**\r\n\r\n😀 中文在前\r\n\r\n## 中文标题\r\n\r\n<div>\r\n<h3>Raw heading</h3>\r\n</div>\r\n\r\n> ### Nested\r\n");
    const auto path=fixture(markdown.toUtf8()); MainWindow w; show(w,path); mode(w,1);
    QString normalized=markdown; normalized.replace("\r\n","\n");
    const QStringList markers={"# **Repeat**",QString::fromUtf8(u8"## 中文标题"),"<h3>","### Nested"};
    auto* outline=w.findChild<OutlinePanel*>(); QVERIFY(outline);
    for(int i=0;i<markers.size();++i) {
      emit w.findChild<Toolbar*>()->sidebarRequested();
      emit outline->headingSelected(i);
      QCOMPARE(source(w)->textCursor().position(),normalized.indexOf(markers.at(i)));
    }
    QCOMPARE(read(path),markdown.toUtf8());
  }
  void listEditingKeys() {
    DocumentView view; view.resize(1000,800); view.show();
    auto open=[&](const QString& text){view.setPlan(bridge::planFor(text).value("plan").toObject(),QString());view.setFocus();};
    auto edited=[&](){QStringList parts;for(const auto& edit:view.pendingEdits())parts<<edit.second;return parts.join("\n");};
    open("- first\n- second\n"); QVERIFY(view.revealText("second")); QTest::keyClick(&view,Qt::Key_Right); QTest::keyClick(&view,Qt::Key_Tab);
    QCOMPARE(edited(),QString("- first\n  - second")); QTest::keyClick(&view,Qt::Key_Backtab); QVERIFY(view.pendingEdits().isEmpty());
    QTest::keyClick(&view,Qt::Key_Return); QTest::keyClick(&view,Qt::Key_Return); QTest::keyClicks(&view,"outside");
    QCOMPARE(edited(),QString("- first\n- second\n\noutside"));
    open("- first\n- second\n"); QVERIFY(view.revealText("second")); QTest::keyClick(&view,Qt::Key_Left); QTest::keyClick(&view,Qt::Key_Backspace);
    QCOMPARE(edited(),QString("- first\n\nsecond"));
  }
  void tableEditingKeys() {
    DocumentView view;view.resize(1000,800);view.show();
    view.setPlan(bridge::planFor("| a | b |\n| --- | --- |\n| c | d |\n").value("plan").toObject(),QString());view.setFocus();
    auto edited=[&](){QStringList parts;for(const auto& edit:view.pendingEdits())parts<<edit.second;return parts.join("\n");};
    QVERIFY(view.revealText("c"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClick(&view,Qt::Key_Tab);QTest::keyClicks(&view,"X");
    QVERIFY2(edited().contains("| c | Xd |"),qPrintable(edited()));QTest::keyClick(&view,Qt::Key_Return);QTest::keyClicks(&view,"Y");
    QVERIFY2(edited().contains("X<br>Yd"),qPrintable(edited()));QTest::keyClick(&view,Qt::Key_Tab);QTest::keyClicks(&view,"row");
    QVERIFY2(edited().contains("| row |  |"),qPrintable(edited()));
  }
  void imeReplacementRangeAndUndo() {
    DocumentView view;view.resize(1000,800);view.show();view.setPlan(bridge::planFor("bodyabc\n").value("plan").toObject(),QString());view.setFocus();
    QVERIFY(view.revealText("bodyabc"));QTest::keyClick(&view,Qt::Key_Right);QInputMethodEvent event;event.setCommitString("Z",-3,3);QApplication::sendEvent(&view,&event);
    const auto edits=view.pendingEdits();QCOMPARE(edits.size(),1);QCOMPARE(edits.first().second,QString("bodyZ"));
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(view.pendingEdits().isEmpty());
  }
  void replaceAcrossFormattingAndUndo() {
    DocumentView view;view.resize(1000,800);view.show();view.setPlan(bridge::planFor("**a**b and ab\n").value("plan").toObject(),QString());view.setFocus();
    view.setSearchQuery("ab",true);QCOMPARE(view.replaceAll("z"),2);const auto edits=view.pendingEdits();QCOMPARE(edits.size(),1);QCOMPARE(edits.first().second,QString("z and z"));
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(view.pendingEdits().isEmpty());view.setSearchQuery("",false);QVERIFY(view.pendingEdits().isEmpty());
  }
  void rawSearchRevealKeepsQueryFocusAndContent() {
    const QByteArray original("<div>needle</div>\n\nTail\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w);
    const auto content = view->document()->toPlainText();
    const auto raw = view->document()->find("<div>");
    QVERIFY(!raw.isNull()); QVERIFY(!raw.block().isVisible());
    QSignalSpy edits(view, &DocumentView::contentEdited);
    w.openSearchPanel(false);
    auto* query = qobject_cast<QLineEdit*>(QApplication::focusWidget());
    QVERIFY(query); QVERIFY(w.findChild<SearchPanel*>()->isAncestorOf(query));
    QTest::keyClicks(QApplication::focusWidget(), "need");
    QVERIFY(raw.block().isVisible());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(query));
    // Use the actual focus target so accidental editor focus cannot be masked.
    QTest::keyClicks(QApplication::focusWidget(), "le");
    QCOMPARE(query->text(), QString("needle"));
    QCOMPARE(view->searchMatchCount(), 1);
    QCoreApplication::processEvents();
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(query));
    QCOMPARE(view->document()->toPlainText(), content);
    QCOMPARE(edits.count(), 0); QVERIFY(!view->hasPendingEdits());
    QVERIFY(!view->document()->isUndoAvailable());
    save(w); QCOMPARE(read(path), original);

    // The requested removal of inline toggles does not remove the toolbar's
    // source mode, or let searching mutate the raw fragment.
    query->clear();
    QTest::keyClick(query, Qt::Key_Escape);
    const auto toggles = view->viewport()->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(toggles.isEmpty());
    mode(w, 1);
    QVERIFY(source(w)->hasFocus());
    QCOMPARE(source(w)->markdown(), QString::fromUtf8(original));
    mode(w, 0);
    QVERIFY(view->hasFocus());
    QCOMPARE(view->document()->toPlainText(), content);
    QCOMPARE(edits.count(), 0); QVERIFY(!view->hasPendingEdits());
    QVERIFY(!view->document()->isUndoAvailable());
  }
  void floatingOutlineUsesLegacyHeaderGeometry() {
    QWidget host; host.resize(820, 900);
    OutlinePanel panel(&host); panel.setFloating(true); panel.resize(248, 420);
    panel.setHeadings(QJsonArray{QJsonObject{{"level", 1}, {"text", "Heading"}}});
    host.show(); panel.show(); QCoreApplication::processEvents();
    auto* column = qobject_cast<QVBoxLayout*>(panel.layout()); QVERIFY(column);
    QWidget* header = column->itemAt(0)->widget(); QVERIFY(header);
    auto* scroll = panel.findChild<QScrollArea*>(); QVERIFY(scroll);
    auto* close = header->findChild<QToolButton*>(); QVERIFY(close);
    QCOMPARE(header->height(), 32);
    QCOMPARE(close->size(), QSize(theme::compactControlHeight(), theme::compactControlHeight()));
    QCOMPARE(scroll->y() - (header->y() + header->height()), 4);
    QCOMPARE(header->width() - (close->x() + close->width()), 12);
    const auto items = scroll->widget()->findChildren<QPushButton*>();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.first()->mapTo(&panel, QPoint()).y() - header->y(), 36);
  }
  void outlineLongLabelsKeepIdentityAndActivation() {
    QWidget host; host.resize(820, 600);
    OutlinePanel panel(&host); panel.setFloating(true); panel.resize(248, 400);
    const QString label = QStringLiteral("A&B ") + QString(100, QLatin1Char('W'));
    panel.setHeadings(QJsonArray{QJsonObject{{"level", 5}, {"text", label}}});
    host.show(); panel.show(); QCoreApplication::processEvents();
    auto* scroll = panel.findChild<QScrollArea*>(); QVERIFY(scroll);
    const auto buttons = scroll->widget()->findChildren<QPushButton*>(); QCOMPARE(buttons.size(), 1);
    auto* button = buttons.first(); QCOMPARE(button->text(), label); QCOMPARE(button->toolTip(), label);
    QVERIFY(button->fontMetrics().horizontalAdvance(label) > button->width());
    QVERIFY(button->fontMetrics().elidedText(label, Qt::ElideRight, button->width() - 64).endsWith(QChar(0x2026)));
    QVERIFY(!button->grab().isNull());
    QSignalSpy activated(&panel, &OutlinePanel::headingSelected);
    button->setFocus(); QTest::keyClick(button, Qt::Key_Space);
    QCOMPARE(activated.count(), 1); QCOMPARE(activated.first().first().toInt(), 0);
  }
  void listMarkerPaintingDoesNotChangeDocument() {
    const QByteArray original("- outer\n  - nested\n- next\n\n1. numbered\n2. second\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w); const QString plain = view->document()->toPlainText();
    QSignalSpy edits(view, &DocumentView::contentEdited);
    view->viewport()->grab(); view->resize(640, 600); view->viewport()->grab();
    view->resize(820, 900); view->viewport()->grab();
    QCOMPARE(view->document()->toPlainText(), plain);
    QCOMPARE(edits.count(), 0); QVERIFY(!view->hasPendingEdits());
    QVERIFY(!view->document()->isUndoAvailable()); save(w); QCOMPARE(read(path), original);
  }
  void headingToTableRetainsWrapperSpacing() {
    const QByteArray original("### Table heading\n\n| Head | Other |\n| --- | --- |\n| one | two |\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w); view->viewport()->grab();
    QTextTable* table = nullptr;
    for (auto* frame : view->document()->rootFrame()->childFrames())
      if (auto* candidate = qobject_cast<QTextTable*>(frame)) table = candidate;
    QVERIFY(table);
    const auto heading = view->document()->find("Table heading").block();
    QVERIFY(heading.isValid());
    auto* layout = view->document()->documentLayout();
    const qreal gap = layout->frameBoundingRect(table).top() - layout->blockBoundingRect(heading).bottom();
    QVERIFY2(qAbs(gap - 28) <= 2, qPrintable(QString("Heading bottom 12px + wrapped-table margin 16px; measured gap=%1").arg(gap)));
    QVERIFY(!view->hasPendingEdits()); QVERIFY(!view->document()->isUndoAvailable());
    save(w); QCOMPARE(read(path), original);
  }
  void codeAndTableGeometryPreserveDocument() {
    const QByteArray original("```text\nfirst\nsecond\nthird\n```\n\n| Head | Other |\n| --- | --- |\n| one | two |\n| three | four |\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w); view->viewport()->grab();
    QSignalSpy edits(view, &DocumentView::contentEdited);
    const auto code = view->document()->find("first").block();
    QVERIFY(code.isValid()); QCOMPARE(code.layout()->lineCount(), 3);
    for (int i = 1; i < code.layout()->lineCount(); ++i)
      QVERIFY(qAbs(code.layout()->lineAt(i).y() - code.layout()->lineAt(i - 1).y() - 25.6) < 0.2);
    QTextTable* table = nullptr;
    for (auto* frame : view->document()->rootFrame()->childFrames())
      if (auto* candidate = qobject_cast<QTextTable*>(frame)) table = candidate;
    QVERIFY(table); QCOMPARE(table->rows(), 3);
    auto* layout = view->document()->documentLayout();
    for (int row = 1; row < table->rows(); ++row) {
      const qreal previous = layout->blockBoundingRect(table->cellAt(row - 1, 0).firstCursorPosition().block()).top();
      const qreal current = layout->blockBoundingRect(table->cellAt(row, 0).firstCursorPosition().block()).top();
      QVERIFY2(qAbs(current - previous - 42) <= 1, "Single-line table rows must retain the legacy 42px rhythm");
    }
    QCOMPARE(edits.count(), 0); QVERIFY(!view->hasPendingEdits());
    QVERIFY(!view->document()->isUndoAvailable());
    save(w); QCOMPARE(read(path), original);
  }
  void containerBottomPaddingIsNotCollapsedOrDuplicated() {
    const QByteArray original("```text\ncode\n```\n\n### After code\n\n| H |\n| --- |\n| cell |\n\n### After table\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w); view->viewport()->grab();
    const auto afterCode = view->document()->find("After code").block();
    QCOMPARE(afterCode.blockFormat().topMargin(), qreal(48)); // 32 outer + 16 inner
    QTextTable* table = nullptr;
    for (auto* frame : view->document()->rootFrame()->childFrames())
      if (auto* candidate = qobject_cast<QTextTable*>(frame)) table = candidate;
    QVERIFY(table);
    const auto spacer = table->lastCursorPosition().block().next();
    QVERIFY(spacer.isValid()); QCOMPARE(spacer.blockFormat().lineHeight(), qreal(16));
    const auto afterTable = view->document()->find("After table").block();
    QCOMPARE(afterTable.blockFormat().topMargin(), qreal(32));
    QVERIFY(!view->hasPendingEdits()); QVERIFY(!view->document()->isUndoAvailable());
    save(w); QCOMPARE(read(path), original);
  }
  void adjacentImageAtomsPreserveMultiplicity_data() {
    QTest::addColumn<bool>("loaded"); QTest::addColumn<bool>("distinct");
    QTest::newRow("missing-identical") << false << false;
    QTest::newRow("loaded-identical") << true << false;
    QTest::newRow("missing-distinct") << false << true;
    QTest::newRow("loaded-distinct") << true << true;
  }
  void adjacentImageAtomsPreserveMultiplicity() {
    QFETCH(bool, loaded); QFETCH(bool, distinct);
    const QString name = loaded ? "adjacent-loaded.png" : "adjacent-missing.png";
    if (loaded) { QImage image(16,16,QImage::Format_RGB32); image.fill(Qt::red); QVERIFY(image.save(files_.filePath(name))); }
    const QString first = QString("![a](%1 \"first\")").arg(name);
    const QString second = distinct ? QString("![b](%1 \"second\")").arg(name) : first;
    const QByteArray original = ("Before " + first + second + " After\n").toUtf8();
    const auto path = fixture(original); MainWindow w; show(w, path); auto* view = doc(w);
    QCOMPARE(view->document()->toPlainText().count(QChar::ObjectReplacementCharacter), 2);
    const auto atom = view->document()->find(QString(QChar::ObjectReplacementCharacter)); QVERIFY(!atom.isNull());
    view->restoreSelectionState({atom.selectionStart(), atom.selectionStart() + 2});
    const auto mime = view->selectionMime(); QCOMPARE(mime.value("text").toString(), QString());
    QCOMPARE(mime.value("html").toString().count("<img"), 2);
    QCOMPARE(mime.value("html").toString().count("data-local-src="), 2);
    if (distinct) { QVERIFY(mime.value("html").toString().contains("alt=\"b\"")); QVERIFY(mime.value("html").toString().contains("title=\"second\"")); }
    view->setSearchQuery(name, true); QCOMPARE(view->searchMatchCount(), 0); view->setSearchQuery("", false);
    QVERIFY(documentAppend(w, "After", "X"));
    const QByteArray expected = ("Before " + first + second + " AfterX\n").toUtf8();
    save(w); QCOMPARE(read(path), expected);
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier); save(w); QCOMPARE(read(path), original);
    w.openPath(path); waitIdle(w); QCOMPARE(doc(w)->document()->toPlainText().count(QChar::ObjectReplacementCharacter), 2);
    QVERIFY(!doc(w)->hasPendingEdits()); QVERIFY(!doc(w)->document()->isUndoAvailable());
  }
  void missingImageAtomicReplacement() {
    const QString markdown = "Before ![alt](missing-atomic.png \"title\") After\n";
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), fixture(markdown.toUtf8()));
    auto atom = view.document()->find(QString(QChar::ObjectReplacementCharacter));
    if (atom.isNull()) {
      // Regression witness for the former multi-character UI-label model:
      // selecting one internal character must never duplicate the image.
      atom = view.document()->find("missing-atomic.png"); QVERIFY(!atom.isNull());
      atom.setPosition(atom.selectionStart() + 2);
      atom.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    }
    view.restoreSelectionState({atom.selectionStart(), atom.selectionEnd()}); view.setFocus();
    QTest::keyClicks(&view, "X");
    QCOMPARE(view.pendingEdits().size(), 1);
    QCOMPARE(view.pendingEdits().first().second, QString("Before X After"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QVERIFY(view.pendingEdits().isEmpty());
  }
  void missingImageLabelKeepsOriginalMarkdownAndUndo() {
    const QByteArray original("Before ![descriptive alt](missing-ui-review-image.png \"image title\") After\n");
    const auto path = fixture(original); MainWindow w; show(w, path);
    auto* view = doc(w);
    QCOMPARE(view->document()->toPlainText().count(QChar::ObjectReplacementCharacter), 1);
    QVERIFY(!view->document()->toPlainText().contains(QStringLiteral("图片缺失")));
    view->setSearchQuery("missing-ui-review-image", true); QCOMPARE(view->searchMatchCount(), 0);
    view->setSearchQuery("", false);
    const QImage painted = view->viewport()->grab().toImage(); int dangerPixels = 0;
    for (int y = 0; y < painted.height(); ++y) for (int x = 0; x < painted.width(); ++x)
      if (painted.pixelColor(x, y) == theme::danger()) ++dangerPixels;
    QVERIFY(dangerPixels > 10);
    QVERIFY(!view->hasPendingEdits()); QVERIFY(!view->document()->isUndoAvailable());
    save(w); QCOMPARE(read(path), original);
    QVERIFY(documentAppend(w, "After", "X"));
    save(w);
    QCOMPARE(read(path), QByteArray("Before ![descriptive alt](missing-ui-review-image.png \"image title\") AfterX\n"));
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier);
    QVERIFY(view->pendingEdits().isEmpty());
    save(w); QCOMPARE(read(path), original);
  }
  void missingImageAtomicDeletion_data() {
    QTest::addColumn<int>("action");
    QTest::newRow("selected-delete") << 0;
    QTest::newRow("backspace") << 1;
    QTest::newRow("delete") << 2;
    QTest::newRow("word-backspace") << 3;
    QTest::newRow("word-delete") << 4;
    QTest::newRow("ime-replacement") << 5;
  }
  void missingImageAtomicDeletion() {
    QFETCH(int, action);
    const QByteArray original("Before ![alt](missing-atomic.png \"title\") After\n");
    const auto path = fixture(original); MainWindow w; show(w, path); auto* view = doc(w);
    const auto atom = view->document()->find(QString(QChar::ObjectReplacementCharacter)); QVERIFY(!atom.isNull());
    const int start = atom.selectionStart(), end = atom.selectionEnd(); QCOMPARE(end - start, 1);
    const bool backward = action == 1 || action == 3;
    if (action == 0 || action == 5) view->restoreSelectionState({start, end});
    else view->restoreSelectionState({backward ? end : start, backward ? end : start});
    view->setFocus();
    if (action == 5) { QInputMethodEvent commit; commit.setCommitString("X"); QApplication::sendEvent(view, &commit); }
    else QTest::keyClick(view, backward ? Qt::Key_Backspace : Qt::Key_Delete,
                         action == 3 || action == 4 ? Qt::ControlModifier : Qt::NoModifier);
    QCOMPARE(view->document()->toPlainText().count(QChar::ObjectReplacementCharacter), 0);
    save(w); const auto changed = read(path); QVERIFY(!changed.contains("!["));
    QVERIFY(changed.contains("Before")); QVERIFY(changed.contains("After"));
    if (action == 5) QCOMPARE(changed, QByteArray("Before X After\n"));
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier); save(w); QCOMPARE(read(path), original);
    w.openPath(path); waitIdle(w); QCOMPARE(doc(w)->document()->toPlainText().count(QChar::ObjectReplacementCharacter), 1);
    QVERIFY(!doc(w)->hasPendingEdits());
  }
  void missingImageAdjacentInputAndSemanticCopy() {
    const QString markdown = "Before ![alt](missing-atomic.png \"title\") After\n";
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), fixture(markdown.toUtf8()));
    auto atom = view.document()->find(QString(QChar::ObjectReplacementCharacter)); QVERIFY(!atom.isNull());
    view.restoreSelectionState({atom.selectionStart(), atom.selectionEnd()});
    const auto mime = view.selectionMime();
    QCOMPARE(mime.value("text").toString(), QString());
    const QString html = mime.value("html").toString();
    QVERIFY(html.contains("<img")); QVERIFY(html.contains("data-local-src=\"missing-atomic.png\""));
    QVERIFY(!html.contains(" src="));
    QVERIFY(html.contains("alt=\"alt\"")); QVERIFY(html.contains("title=\"title\""));
    QVERIFY(!html.contains(QStringLiteral("图片缺失")));
    const QTextBlock paragraph = atom.block();
    view.restoreSelectionState({paragraph.position(), paragraph.position() + paragraph.length() - 1});
    QCOMPARE(view.selectionMime().value("text").toString(), QString("Before  After"));
    QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
    for (bool after : {false, true}) {
      atom = view.document()->find(QString(QChar::ObjectReplacementCharacter));
      const int position = after ? atom.selectionEnd() : atom.selectionStart();
      view.restoreSelectionState({position, position}); view.setFocus(); QTest::keyClicks(&view, "X");
      QCOMPARE(view.pendingEdits().size(), 1);
      QCOMPARE(view.pendingEdits().first().second, after ? QString("Before ![alt](missing-atomic.png \"title\")X After")
                                                      : QString("Before X![alt](missing-atomic.png \"title\") After"));
      QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier); QVERIFY(view.pendingEdits().isEmpty());
    }
  }
  void loadedImageCopyUsesSameLeafContract() {
    QImage pixel(16, 16, QImage::Format_RGB32); pixel.fill(Qt::red);
    QVERIFY(pixel.save(files_.filePath("copy-image.png")));
    const QString markdown = "Before ![loaded](copy-image.png \"title\") After\n";
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), fixture(markdown.toUtf8()));
    const auto atom = view.document()->find(QString(QChar::ObjectReplacementCharacter)); QVERIFY(!atom.isNull());
    view.restoreSelectionState({atom.selectionStart(), atom.selectionEnd()});
    const auto mime = view.selectionMime(); QCOMPARE(mime.value("text").toString(), QString());
    QVERIFY(mime.value("html").toString().contains("data-local-src=\"copy-image.png\""));
    QVERIFY(!mime.value("html").toString().contains(" src="));
    QVERIFY(mime.value("html").toString().contains("alt=\"loaded\""));
    QVERIFY(mime.value("html").toString().contains("title=\"title\""));
    QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
  }
  void missingImageRefreshKeepsOneAtomAndUndo() {
    const QString markdown = "Before ![alt](appearing-atomic.png) After\n";
    const auto path = fixture(markdown.toUtf8());
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), path);
    view.viewport()->grab(); QSignalSpy edits(&view, &DocumentView::contentEdited);
    QImage red(32, 32, QImage::Format_RGB32); red.fill(Qt::red);
    const auto imagePath = files_.filePath("appearing-atomic.png"); QVERIFY(red.save(imagePath));
    QFocusEvent focus(QEvent::FocusIn); QApplication::sendEvent(&view, &focus);
    auto redPixels = [&] { const QImage shot = view.viewport()->grab().toImage(); int count = 0;
      for (int y = 0; y < shot.height(); ++y) for (int x = 0; x < shot.width(); ++x)
        if (shot.pixelColor(x,y) == QColor(Qt::red)) ++count;
      return count;
    };
    QVERIFY(redPixels() >= 500);
    QVERIFY(QFile::remove(imagePath)); QApplication::sendEvent(&view, &focus);
    QCOMPARE(redPixels(), 0);
    QCOMPARE(view.document()->toPlainText().count(QChar::ObjectReplacementCharacter), 1);
    QCOMPARE(edits.count(), 0); QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
    QCOMPARE(read(path), markdown.toUtf8());
  }
  void rejectedImageCopyStaysInertAndEscaped() {
    const QString markdown = "![alt](javascript:alert%281%29 \"quoted & title\")\n";
    DocumentView view; view.resize(820, 700); view.show();
    view.setPlan(bridge::planFor(markdown).value("plan").toObject(), fixture(markdown.toUtf8()));
    const auto atom = view.document()->find(QString(QChar::ObjectReplacementCharacter)); QVERIFY(!atom.isNull());
    view.restoreSelectionState({atom.selectionStart(), atom.selectionEnd()});
    const auto mime = view.selectionMime(); const auto html = mime.value("html").toString();
    QCOMPARE(mime.value("text").toString(), QString());
    QVERIFY(html.contains("data-local-src=\"javascript:")); QVERIFY(!html.contains(" src="));
    QVERIFY(html.contains("quoted &amp; title"));
    QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
  }
  void rawHtmlTableSpanAndCodeNoWrap() {
    DocumentView view;view.resize(1000,800);view.show();
    view.setPlan(bridge::planFor("<table><tr><td colspan=\"2\">one</td></tr><tr><td>A</td><td>B</td></tr></table>\n\n# After\n").value("plan").toObject(),QString());
    bool foundSpan=false; const auto previews=view.findChildren<DocumentView*>(); QVERIFY(!previews.isEmpty());
    for(auto* preview:previews)for(auto* frame:preview->document()->rootFrame()->childFrames())if(auto* table=qobject_cast<QTextTable*>(frame))foundSpan|=table->cellAt(0,0).columnSpan()==2;
    QVERIFY(foundSpan);
    const QString code(200,'x');view.setPlan(bridge::planFor("```txt\n"+code+"\n```\n").value("plan").toObject(),QString());
    const QTextCursor found=view.document()->find(code);QVERIFY(!found.isNull());QVERIFY(found.block().layout()->lineCount()<=2);
  }
  void codeEditingShortcutsPreserveContent() {
    for(bool outdent:{false,true}){
      const QByteArray original=outdent?"```js\n  one\n  two\n```\n":"```js\none\ntwo\n```\n";const QByteArray expected=outdent?"```js\none\ntwo\n```\n":"```js\n  one\n  two\n```\n";const auto path=fixture(original);MainWindow w;show(w,path);auto* view=doc(w);
      const auto first=view->document()->find(outdent?"  one":"one"),last=view->document()->find(outdent?"  two":"two");QVERIFY(!first.isNull());QVERIFY(!last.isNull());view->restoreSelectionState({first.selectionStart(),last.selectionEnd()});view->setFocus();QTest::keyClick(view,Qt::Key_Tab,outdent?Qt::ShiftModifier:Qt::NoModifier);save(w);QCOMPARE(read(path),expected);QTest::keyClick(view,Qt::Key_Z,Qt::ControlModifier);save(w);QCOMPARE(read(path),original);
    }
    const QByteArray original("Body word tail\n");const auto path=fixture(original);MainWindow w;show(w,path);QVERIFY(doc(w)->revealText("word"));doc(w)->setFocus();QTest::keyClick(doc(w),Qt::Key_C,Qt::ControlModifier|Qt::AltModifier);save(w);QCOMPARE(read(path),QByteArray("```\nBody word tail\n```\n"));QTest::keyClick(doc(w),Qt::Key_Z,Qt::ControlModifier);save(w);QCOMPARE(read(path),original);QTest::keyClick(doc(w),Qt::Key_Z,Qt::ControlModifier|Qt::ShiftModifier);save(w);QCOMPARE(read(path),QByteArray("```\nBody word tail\n```\n"));
  }
  void codeBoundariesAndHardBreak_data(){QTest::addColumn<int>("operation");for(int i=0;i<6;++i)QTest::newRow(qPrintable(QString::number(i)))<<i;}
  void codeBoundariesAndHardBreak(){
    QFETCH(int,operation);const QByteArray original=operation==3?"Body word\n":operation==5?"```\n\n```\n":"```\ncode\n```\n";const auto path=fixture(original);MainWindow w;show(w,path);auto* view=doc(w);if(operation!=5)QVERIFY(view->revealText(operation==3?"word":"code"));view->setFocus();if(operation==5)QTest::keyClick(view,Qt::Key_Home,Qt::ControlModifier);else QTest::keyClick(view,operation<2?Qt::Key_Left:Qt::Key_Right);
    QByteArray expected;
    if(operation==0){QTest::keyClick(view,Qt::Key_Backspace);expected="code\n";}
    if(operation==1){QTest::keyClick(view,Qt::Key_Up);QTest::keyClicks(view,"before");expected="before\n\n```\ncode\n```\n";}
    if(operation==2){QTest::keyClick(view,Qt::Key_Down);QTest::keyClicks(view,"after");expected="```\ncode\n```\n\nafter\n";}
    if(operation==3){QTest::keyClick(view,Qt::Key_Return,Qt::ControlModifier);QTest::keyClicks(view,"tail");expected="Body word  \ntail\n";}
    if(operation==4){QTest::keyClick(view,Qt::Key_Return,Qt::ControlModifier);QTest::keyClicks(view,"after");expected="```\ncode\n```\n\nafter\n";}
    if(operation==5){QTest::keyClick(view,Qt::Key_Backspace);QTest::keyClicks(view,"body");expected="body\n";}
    save(w);QCOMPARE(read(path),expected);for(int i=0;i<6&&view->hasPendingEdits();++i)QTest::keyClick(view,Qt::Key_Z,Qt::ControlModifier);save(w);QCOMPARE(read(path),original);
  }
  void emptyActionMatchesLegacyWidthAndHitTarget_data() {
    QTest::addColumn<bool>("retry");
    QTest::newRow("open") << false;
    QTest::newRow("retry") << true;
  }
  void emptyActionMatchesLegacyWidthAndHitTarget() {
    QFETCH(bool, retry);
    DocumentView view; view.resize(820, 848); view.show();
    if (retry) view.setErrorState("Unable to open the document");
    else view.setEmptyState();
    view.clearFocus();
    const QPixmap capture = view.viewport()->grab();
    const QImage pixels = capture.toImage();
    const qreal dpr = capture.devicePixelRatio();
    int longest = 0, left = 0, row = 0;
    // The rounded button has the longest uninterrupted text-colour fill.
    // Measure that fill, not a whole-image snapshot or font-dependent constant.
    for (int y = 0; y < pixels.height(); ++y) {
      int run = 0;
      for (int x = 0; x < pixels.width(); ++x) {
        run = pixels.pixelColor(x, y) == theme::text() ? run + 1 : 0;
        if (run > longest) { longest = run; left = x - run + 1; row = y; }
      }
    }
    const QString label = retry ? QStringLiteral("重新选择") : QStringLiteral("打开");
    const qreal expected = QFontMetricsF(theme::uiFont(13)).horizontalAdvance(label) + 24;
    QVERIFY2(qAbs(longest / dpr - expected) <= 2, "Painted button width must equal 13px label plus 12px padding per side");
    const qreal expectedLeft = (view.viewport()->width() - expected) / 2;
    QVERIFY(qAbs(left / dpr - expectedLeft) <= 2);
    QSignalSpy requested(&view, &DocumentView::openRequested);
    const int y = qRound(row / dpr);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(qFloor(expectedLeft) - 3, y));
    QCOMPARE(requested.count(), 0);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(qCeil(expectedLeft) + 3, y));
    QCOMPARE(requested.count(), 1);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(qCeil(expectedLeft + expected) + 3, y));
    QCOMPARE(requested.count(), 1);
  }
  void emptyOpenActionSupportsKeyboardAndAccessibility(){
    DocumentView view;view.show();view.setEmptyState();QSignalSpy requested(&view,&DocumentView::openRequested);view.setFocus();QTest::keyClick(&view,Qt::Key_Return);QCOMPARE(requested.count(),1);QTest::keyClick(&view,Qt::Key_Space);QCOMPARE(requested.count(),2);QCOMPARE(view.accessibleName(),QString::fromUtf8("打开"));
    view.setErrorState("ISOLATED_ERROR");QVERIFY(view.accessibleDescription().contains("ISOLATED_ERROR"));QCOMPARE(view.accessibleName(),QString::fromUtf8("重新选择"));QTest::keyClick(&view,Qt::Key_Return);QCOMPARE(requested.count(),3);
  }
  void webpAuthorizedBytesDecodeAndRender() {
    const QByteArray bytes=QByteArray::fromBase64("UklGRhwAAABXRUJQVlA4TA8AAAAvF8AFAAcQ/Y/+ByKi/wEA");
    QVERIFY2(QImageReader::supportedImageFormats().contains("webp"),"Install the matching official Qt qtimageformats module; WebP must not silently become a missing image.");
    const QByteArray original=bytes;const QByteArray decodeView=imageDecode::inputBytes(bytes);QCOMPARE(bytes,original);QCOMPARE(decodeView.size(),40);QCOMPARE(decodeView.left(bytes.size()),bytes);
    QBuffer buffer;buffer.setData(decodeView);QVERIFY(buffer.open(QIODevice::ReadOnly));QImageReader reader(&buffer,"webp");const QImage decoded=reader.read();QVERIFY2(!decoded.isNull(),qPrintable(reader.errorString()));QCOMPARE(decoded.size(),QSize(24,24));QCOMPARE(decoded.pixelColor(12,12),QColor(Qt::red));
    QByteArray truncated=bytes.left(bytes.size()-8);QCOMPARE(imageDecode::inputBytes(truncated),truncated);
    QByteArray badSignature=bytes;badSignature[0]='X';QCOMPARE(imageDecode::inputBytes(badSignature),badSignature);
    QByteArray badPayload=bytes;badPayload[20]=0;
    for(const QByteArray& invalid:{truncated,badSignature,badPayload}) {QBuffer bad;bad.setData(imageDecode::inputBytes(invalid));QVERIFY(bad.open(QIODevice::ReadOnly));QImageReader badReader(&bad,"webp");QVERIFY(badReader.read().isNull());}
    QFile imageFile(files_.filePath("authorized.webp"));QVERIFY(imageFile.open(QIODevice::WriteOnly));QCOMPARE(imageFile.write(bytes),qint64(bytes.size()));imageFile.close();const auto path=fixture("![webp](authorized.webp)\n\nBody\n");
    const auto payload=bridge::readImage(path,"authorized.webp");QVERIFY(payload.ok());QCOMPARE(payload.status.value("mime").toString(),QString("image/webp"));QVERIFY(!payload.status.contains("path"));QCOMPARE(payload.rawView(),original);
    DocumentView view;view.resize(820,900);view.show();view.setPlan(bridge::planFor("![webp](authorized.webp)\n\nBody\n").value("plan").toObject(),path);QCoreApplication::processEvents();const QImage shot=view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);int red=0;for(int y=0;y<shot.height();++y){const QRgb* row=reinterpret_cast<const QRgb*>(shot.constScanLine(y));for(int x=0;x<shot.width();++x)if(qRed(row[x])>200&&qGreen(row[x])<50&&qBlue(row[x])<50)++red;}QVERIFY(red>=100);QVERIFY(!view.hasPendingEdits());QCOMPARE(read(imageFile.fileName()),original);QCOMPARE(read(path),QByteArray("![webp](authorized.webp)\n\nBody\n"));
  }
  void documentLifecycleDropsOldContentAndUndo() {
    const QString sourceFile=QDir(QString::fromUtf8(QT_TESTCASE_BUILDDIR)).absoluteFilePath(QString::fromUtf8(__FILE__));QFile input(QFileInfo(sourceFile).absoluteDir().absoluteFilePath("../../tests/fixtures/performance/large.md"));QVERIFY(input.open(QIODevice::ReadOnly));const QString large=QString::fromUtf8(input.readAll());
    DocumentView view;view.resize(820,900);view.show();const auto first=fixture("Small first\n"),second=fixture("Small second\n");
    view.setPlan(bridge::planFor(large).value("plan").toObject(),first);QVERIFY(view.document()->characterCount()>10000);
    view.setPlan(bridge::planFor("Small first\n").value("plan").toObject(),first);QVERIFY(!view.document()->toPlainText().contains("AUDIT_LARGE_BEGIN"));QVERIFY(!view.hasPendingEdits());
    view.setPlan(bridge::planFor("Small second\n").value("plan").toObject(),second);QVERIFY(view.revealText("second"));view.setFocus();QTest::keyClick(&view,Qt::Key_Right);QTest::keyClicks(&view,"edit");QVERIFY(view.hasPendingEdits());
    view.setEmptyState();QCOMPARE(view.document()->toPlainText(),QString());QVERIFY(!view.document()->isUndoAvailable());QVERIFY(!view.hasPendingEdits());
    view.setPlan(bridge::planFor("Small second\n").value("plan").toObject(),second);QVERIFY(view.revealText("second"));QTest::keyClick(&view,Qt::Key_Right);QTest::keyClicks(&view,"reopened");QVERIFY(view.hasPendingEdits());QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(!view.hasPendingEdits());QCOMPARE(read(second),QByteArray("Small second\n"));
  }
  void wholeAppLargeTypingLatency() {
    const QString sourceFile=QDir(QString::fromUtf8(QT_TESTCASE_BUILDDIR)).absoluteFilePath(QString::fromUtf8(__FILE__));QFile input(QFileInfo(sourceFile).absoluteDir().absoluteFilePath("../../tests/fixtures/performance/large.md"));QVERIFY(input.open(QIODevice::ReadOnly));const auto bytes=input.readAll();
    for(int stage=0;stage<4;++stage){
      const auto path=fixture(bytes);MainWindow w;show(w,path);auto* view=doc(w);QVector<int> positions;int tailTable=-1;QTextCursor match(view->document());while(!(match=view->document()->find("mixed text",match)).isNull()){if(match.currentTable())tailTable=match.selectionEnd();else positions.append(match.selectionEnd());}QVERIFY(positions.size()>3);QVERIFY(tailTable>=0);
      const int at=stage==3?tailTable:positions[stage==0?0:stage==1?positions.size()/2:positions.size()-1];view->restoreSelectionState({at,at});view->setFocus();QTest::keyClick(view,Qt::Key_Right);QTest::keyClick(view,Qt::Key_Left);w.grab();
      QVector<double> samples,eventPaint,idleActual;QElapsedTimer duration;duration.start();int keys=0;
      while(duration.elapsed()<1500){QElapsedTimer cycle;cycle.start();QTest::keyClick(view,Qt::Key_X);QCoreApplication::processEvents();w.grab();eventPaint.append(cycle.nsecsElapsed()/1000000.0);QElapsedTimer idle;idle.start();QTest::qWait(20);idleActual.append(idle.nsecsElapsed()/1000000.0);samples.append(cycle.nsecsElapsed()/1000000.0);++keys;}
      save(w);QVERIFY(read(path)!=bytes);for(int i=0;i<keys+3 && view->hasPendingEdits();++i)QTest::keyClick(view,Qt::Key_Z,Qt::ControlModifier);QVERIFY(!view->hasPendingEdits());save(w);QCOMPARE(read(path),bytes);
      std::sort(eventPaint.begin(),eventPaint.end());std::sort(idleActual.begin(),idleActual.end());auto percentile=[](const QVector<double>& values){return values[qMin(values.size()-1,qsizetype(std::ceil(values.size()*0.95))-1)];};
      qInfo().noquote()<<QString("WHOLE_APP_PROFILE stage=%1 event_plus_Qt_paint_p95_ms=%2 event_plus_Qt_paint_max_ms=%3 requested_idle_ms=20 actual_idle_p95_ms=%4 actual_idle_max_ms=%5").arg(stage).arg(percentile(eventPaint),0,'f',2).arg(eventPaint.last(),0,'f',2).arg(percentile(idleActual),0,'f',2).arg(idleActual.last(),0,'f',2);
      std::sort(samples.begin(),samples.end());const double p95=samples[qMin(samples.size()-1,int(std::ceil(samples.size()*0.95))-1)];
      qInfo().noquote()<<QString("WHOLE_APP_LATENCY stage=%1 (0=first-paragraph,1=middle-paragraph,2=last-paragraph,3=last-table) platform=%2 keys=%3 duration_ms=%4 cycle_p95_ms=%5 cycle_max_ms=%6 explicit_idle_ms=20 includes_MainWindow_timers=true includes_Qt_grab=true DWM=false").arg(stage).arg(QGuiApplication::platformName()).arg(keys).arg(duration.elapsed()).arg(p95,0,'f',2).arg(samples.last(),0,'f',2);
    }
  }
  void structuredLargeFixtureReturnsToEventLoop() {
    const QString sourceFile=QDir(QString::fromUtf8(QT_TESTCASE_BUILDDIR)).absoluteFilePath(QString::fromUtf8(__FILE__));
    const QString fixturePath=QFileInfo(sourceFile).absoluteDir().absoluteFilePath("../../tests/fixtures/performance/large.md");
    QFile input(fixturePath);QVERIFY2(input.open(QIODevice::ReadOnly),qPrintable(fixturePath));const QByteArray bytes=input.readAll();QCOMPARE(bytes.size(),2*1024*1024);const auto path=fixture(bytes);
    // One launch in a fresh process; returns its largest event-loop pause.
    // Hosted macOS runners swing by over a second between runs of the same
    // build (1892-3931ms seen for one commit), so an over-limit launch gets one
    // more try and the smaller pause counts: a real regression fails both.
    auto launch=[&](qint64& pauseMs){
      pauseMs=-1;
      const QString token=QUuid::createUuid().toString();const QString statePath=files_.filePath(token+".json");QProcessEnvironment env=QProcessEnvironment::systemEnvironment();
      env.insert("VELLORA_TEST_INSTANCE",token);env.insert("QT_QPA_PLATFORM","offscreen");env.insert("VELLORA_SCREENSHOT",files_.filePath(token+".png"));env.insert("VELLORA_TEST_STATE",statePath);
      env.remove("VELLORA_DIALOG");env.remove("VELLORA_SEARCH");env.remove("VELLORA_DEBUG_TREE");env.remove("VELLORA_TEST_OBSERVE");
      QProcess process;process.setProcessEnvironment(env);process.start(QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(testAppPath),{path});QVERIFY(process.waitForStarted(5000));
      QVERIFY2(process.waitForFinished(10000),"Structured 2MiB fixture test process did not finish within 10 seconds");QCOMPARE(process.exitStatus(),QProcess::NormalExit);QCOMPARE(process.exitCode(),0);
      const QJsonObject state=QJsonDocument::fromJson(read(statePath)).object();
      QCOMPARE(state.value("title").toString(),QString("Vellora"));
      QString expectedSource=QString::fromUtf8(bytes);expectedSource.replace("\r\n","\n");
      QCOMPARE(state.value("sourceText").toString(),expectedSource);
      QVERIFY(state.value("documentText").toString().size()>10000);QCOMPARE(read(path),bytes);
      QVERIFY(state.contains("maxEventLoopPauseMs"));
      pauseMs=state.value("maxEventLoopPauseMs").toInteger(-1);
      qInfo().noquote()<<QString("LARGE_FIXTURE_EVENT_LOOP launch_max_pause_ms=%1").arg(pauseMs);
    };
    // Hosted runners vary by a few hundred ms between days (Windows ~1750-2510ms,
    // macOS/Linux 2574-2727ms); one limit for every platform.
    const qint64 launchPauseLimitMs=3000;
    qint64 launchMaxPauseMs=-1;launch(launchMaxPauseMs);if(QTest::currentTestFailed())return;
    if(launchMaxPauseMs>launchPauseLimitMs){
      qint64 retryPauseMs=-1;launch(retryPauseMs);if(QTest::currentTestFailed())return;
      if(retryPauseMs>=0)launchMaxPauseMs=qMin(launchMaxPauseMs,retryPauseMs);
    }
    QVERIFY2(launchMaxPauseMs>=0 && launchMaxPauseMs<=launchPauseLimitMs,
             qPrintable(QString("Launch open event-loop pause %1ms exceeded %2ms limit").arg(launchMaxPauseMs).arg(launchPauseLimitMs)));

    // Measure event-loop max pause across async planFor mode switches on 2MiB document.
    MainWindow w; show(w, path);
    qint64 maxSwitchPauseMs=0; int heartbeatTicks=0;
    QElapsedTimer clock; QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer); heartbeat.setInterval(5);
    connect(&heartbeat,&QTimer::timeout,&w,[&]{
      maxSwitchPauseMs=qMax(maxSwitchPauseMs,clock.restart());
      ++heartbeatTicks;
    });
    clock.start(); heartbeat.start();
    mode(w,1);
    maxSwitchPauseMs=qMax(maxSwitchPauseMs,clock.restart());
    heartbeat.stop();
    qInfo().noquote()<<QString("LARGE_FIXTURE_EVENT_LOOP to_source_max_pause_ms=%1 heartbeat_ticks=%2")
                           .arg(maxSwitchPauseMs).arg(heartbeatTicks);
    QVERIFY2(heartbeatTicks>=1,"Event loop did not pump during 2MiB mode switch planFor");
    QVERIFY2(maxSwitchPauseMs<=500,
             qPrintable(QString("Mode-switch planFor event-loop pause %1ms exceeded 500ms limit").arg(maxSwitchPauseMs)));
  }
  void imeQueuedModeThenOpenPreservesLatestPath_data() {
    QTest::addColumn<bool>("sourceMode");
    QTest::addColumn<bool>("supersede");
    QTest::newRow("document") << false << false;
    QTest::newRow("source") << true << false;
    QTest::newRow("latest-source") << true << true;
  }
  void imeQueuedModeThenOpenPreservesLatestPath() {
    QFETCH(bool, sourceMode); QFETCH(bool, supersede);
    const auto first = fixture("# IME first\n\nBody\n");
    const auto replacement = fixture("# Replacement B\n\nBody\n");
    const auto latest = fixture("# Latest C\n\nBody\n");
    const auto expectedPath = supersede ? latest : replacement;
    const QString expectedTitle = supersede ? "Latest C" : "Replacement B";
    const QString firstSession = openSessionPath(first);
    const QString expectedSession = openSessionPath(expectedPath);
    MainWindow w; show(w, first);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(w.findChildren<QFutureWatcherBase*>().size(), 0);
    QSignalSpy idle(&w, &MainWindow::asyncIdle);
    ThreadPoolBarrier beforePlan;
    doc(w)->setFocus();
    QInputMethodEvent preedit("pending", {});
    QApplication::sendEvent(doc(w), &preedit);
    QVERIFY(doc(w)->isComposing());
    emit w.findChild<Toolbar*>()->modeChanged(1);
    QVERIFY(doc(w)->isComposing());
    w.openPath(replacement, sourceMode);
    if (supersede) w.openPath(latest, sourceMode);
    QVERIFY(doc(w)->isComposing());
    QCOMPARE(idle.count(), 0);
    QInputMethodEvent endComposition;
    QApplication::sendEvent(doc(w), &endComposition);
    QVERIFY(!doc(w)->isComposing());
    // Exactly one watcher proves the deferred mode plan was submitted before
    // any open. The blocked pool makes this boundary independent of file size.
    QTRY_COMPARE_WITH_TIMEOUT(w.findChildren<QFutureWatcherBase*>().size(), 1, 2000);
    QVERIFY(w.isAsyncBusy());
    QVERIFY(doc(w)->isVisible()); QVERIFY(!source(w)->isVisible());
    QVERIFY(bridge::sessionMatches(firstSession).value("matches").toBool());
    beforePlan.release();
    ThreadPoolBarrier afterPlan;
    QTRY_VERIFY_WITH_TIMEOUT(source(w)->isVisible(), 2000);
    QCOMPARE(source(w)->markdown(), QString("# IME first\n\nBody\n"));
    QVERIFY2(w.isAsyncBusy(), "The external open was lost after the IME-delayed mode plan");
    QCOMPARE(idle.count(), 0);
    QVERIFY(bridge::sessionMatches(firstSession).value("matches").toBool());
    QVERIFY(doc(w)->isReadOnly()); QVERIFY(source(w)->isReadOnly());
    afterPlan.release(); waitIdle(w);
    QVERIFY(!w.isAsyncBusy()); QCOMPARE(idle.count(), 1);
    QVERIFY(bridge::sessionMatches(expectedSession).value("matches").toBool());
    QVERIFY(!doc(w)->isReadOnly()); QVERIFY(!source(w)->isReadOnly());
    QCOMPARE(source(w)->isVisible(), sourceMode);
    if (sourceMode) {
      QVERIFY(source(w)->markdown().contains(expectedTitle));
      source(w)->moveCursor(QTextCursor::End); QTest::keyClicks(source(w), "SAVED");
    } else {
      QVERIFY(doc(w)->document()->toPlainText().contains(expectedTitle));
      QVERIFY(documentAppend(w, "Body", "SAVED"));
    }
    save(w); QVERIFY(read(expectedPath).contains("SAVED"));
    QCOMPARE(read(first), QByteArray("# IME first\n\nBody\n"));
    if (supersede) QCOMPARE(read(replacement), QByteArray("# Replacement B\n\nBody\n"));
  }
  void queuedOpenWaitsForModePlan() {
    const auto first = fixture("# First\n\nBody\n");
    const auto replacement = fixture("# Fresh replacement\n\nBody\n");
    const QString firstSession = openSessionPath(first);
    const QString replacementSession = openSessionPath(replacement);
    MainWindow w; show(w, first);
    QSignalSpy idle(&w, &MainWindow::asyncIdle);
    ThreadPoolBarrier beforePlan;
    emit w.findChild<Toolbar*>()->modeChanged(1);
    QVERIFY(w.isAsyncBusy());
    w.openPath(replacement);
    beforePlan.release();
    // This worker is queued after the plan. The replacement open can only be
    // submitted by its GUI completion callback, after this barrier is running.
    ThreadPoolBarrier afterPlan;
    QCoreApplication::processEvents();
    QVERIFY(w.isAsyncBusy());
    QCOMPARE(idle.count(), 0);
    QVERIFY(source(w)->isVisible());
    QVERIFY(source(w)->markdown().contains("First"));
    QVERIFY(bridge::sessionMatches(firstSession).value("matches").toBool());
    QVERIFY(doc(w)->isReadOnly());
    QVERIFY(source(w)->isReadOnly());
    afterPlan.release();
    waitIdle(w);
    QVERIFY(!w.isAsyncBusy());
    QCOMPARE(idle.count(), 1);
    QVERIFY(doc(w)->isVisible());
    QVERIFY(doc(w)->document()->toPlainText().contains("Fresh replacement"));
    QVERIFY(bridge::sessionMatches(replacementSession).value("matches").toBool());
    QVERIFY(documentAppend(w, "Body", "EDIT"));
    save(w); QVERIFY(read(replacement).contains("BodyEDIT"));
  }
  void successfulQueuedOpenSurvivesLaterFailure() {
    const auto first = fixture("# First\n\nBody\n");
    const auto middle = fixture("# Middle\n\nBody\n");
    const auto missing = files_.filePath("queued-missing.md");
    const QString middleSession = openSessionPath(middle);
    MainWindow w; show(w, first);
    QSignalSpy idle(&w, &MainWindow::asyncIdle);
    ThreadPoolBarrier barrier;
    w.openPath(middle, true);
    w.openPath(missing);
    QVERIFY(w.isAsyncBusy());
    QVERIFY(doc(w)->isReadOnly());
    QVERIFY(source(w)->isReadOnly());
    QCOMPARE(idle.count(), 0);
    barrier.release();
    waitIdle(w);
    QVERIFY(!w.isAsyncBusy());
    QCOMPARE(idle.count(), 1);
    QVERIFY(source(w)->isVisible());
    QCOMPARE(source(w)->markdown(), QString("# Middle\n\nBody\n"));
    QVERIFY(bridge::sessionMatches(middleSession).value("matches").toBool());
    QVERIFY(!doc(w)->isReadOnly());
    QVERIFY(!source(w)->isReadOnly());
    source(w)->moveCursor(QTextCursor::End);
    QTest::keyClicks(source(w), "SAVED");
    save(w);
    QVERIFY(read(middle).endsWith("SAVED"));
    QCOMPARE(read(first), QByteArray("# First\n\nBody\n"));
    QVERIFY(!QFileInfo::exists(missing));
  }
  void directSourceOpenReusesPlanAndSignalsIdleOnce() {
    const auto path = fixture("# Direct source\n\nBody\n");
    const auto next = fixture("# Opened from idle\n");
    MainWindow w; w.show();
    QSignalSpy idle(&w, &MainWindow::asyncIdle);
    bool requestedNext = false;
    connect(&w, &MainWindow::asyncIdle, &w, [&] {
      if (!requestedNext) { requestedNext = true; w.openPath(next); }
    });
    w.openPath(path, true);
    // The open finishes before this worker starts. Its GUI callback must use
    // the returned plan, since another asynchronous plan cannot run yet.
    ThreadPoolBarrier afterOpen;
    QTRY_COMPARE_WITH_TIMEOUT(idle.count(), 1, 2000);
    QVERIFY(source(w)->isVisible());
    QCOMPARE(source(w)->markdown(), QString("# Direct source\n\nBody\n"));
    // The idle observer started another open. The first callback must not
    // clear the new task's busy/read-only state or emit a second idle signal.
    QVERIFY(requestedNext); QVERIFY(w.isAsyncBusy());
    QVERIFY(doc(w)->isReadOnly()); QVERIFY(source(w)->isReadOnly());
    afterOpen.release(); waitIdle(w);
    QVERIFY(!w.isAsyncBusy()); QCOMPARE(idle.count(), 2);
    QVERIFY(doc(w)->document()->toPlainText().contains("Opened from idle"));
    QVERIFY(!doc(w)->isReadOnly()); QVERIFY(!source(w)->isReadOnly());
  }
  void asyncPlansFreezeEditsButAllowBrowsing_data() {
    QTest::addColumn<bool>("fromSource");
    QTest::newRow("document-to-source") << false;
    QTest::newRow("source-to-document") << true;
  }
  void asyncPlansFreezeEditsButAllowBrowsing() {
    QFETCH(bool, fromSource);
    const QByteArray original = "# Heading\n\nBody target\n\n" + QByteArray("Paragraph\n\n").repeated(100);
    const auto path = fixture(original);
    const auto linked = fixture("# Linked\n");
    const QString currentSession = openSessionPath(path);
    MainWindow w; show(w, path);
    if (fromSource) sourceAppend(w, "LOCAL");
    else QVERIFY(documentAppend(w, "Body", "LOCAL"));
    w.openSearchPanel(true);
    auto* search = w.findChild<SearchPanel*>();
    const auto fields = search->findChildren<QLineEdit*>();
    QCOMPARE(fields.size(), 2);
    fields[0]->setText("target"); fields[1]->setText("REPLACED");
    ThreadPoolBarrier barrier;
    emit w.findChild<Toolbar*>()->modeChanged(fromSource ? 0 : 1);
    QVERIFY(w.isAsyncBusy());
    QVERIFY(doc(w)->isReadOnly()); QVERIFY(source(w)->isReadOnly());
    const QString documentBefore = doc(w)->document()->toPlainText();
    const QString sourceBefore = source(w)->markdown();
    QWidget* editor = fromSource ? static_cast<QWidget*>(source(w)) : doc(w);
    editor->setFocus();
    QTest::keyClicks(editor, "LATE");
    QTest::keyClick(editor, Qt::Key_Z, Qt::ControlModifier);
    QTest::keyClick(editor, Qt::Key_Y, Qt::ControlModifier);
    QTest::keyClick(editor, Qt::Key_Delete);
    QInputMethodEvent preedit(QStringLiteral("composing"), {});
    QApplication::sendEvent(editor, &preedit);
    QInputMethodEvent commit; commit.setCommitString("IME_LATE");
    QApplication::sendEvent(editor, &commit);
    QVERIFY(!doc(w)->isComposing()); QVERIFY(!source(w)->isComposing());
    QTest::keyClick(editor, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(editor, Qt::Key_C, Qt::ControlModifier);
    QVERIFY(!QApplication::clipboard()->text().isEmpty());
    QTest::keyClick(editor, Qt::Key_X, Qt::ControlModifier);
    QTest::keyClick(editor, Qt::Key_V, Qt::ControlModifier);
    auto* scroll = fromSource ? source(w)->verticalScrollBar() : doc(w)->verticalScrollBar();
    scroll->setValue(scroll->maximum()); QVERIFY(scroll->value() > 0);
    emit search->replaceRequested(); emit search->replaceAllRequested();
    emit doc(w)->linkActivated(QFileInfo(linked).fileName());
    save(w);
    QVERIFY(!w.close()); QVERIFY(w.isVisible());
    emit w.findChild<Toolbar*>()->modeChanged(fromSource ? 1 : 0);
    QCOMPARE(doc(w)->document()->toPlainText(), documentBefore);
    QCOMPARE(source(w)->markdown(), sourceBefore);
    QCOMPARE(read(path), original);
    QVERIFY(bridge::sessionMatches(currentSession).value("matches").toBool());
    barrier.release(); waitIdle(w);
    QVERIFY(!w.isAsyncBusy());
    QVERIFY(!doc(w)->isReadOnly()); QVERIFY(!source(w)->isReadOnly());
    QVERIFY(fromSource ? doc(w)->isVisible() : source(w)->isVisible());
    QString current; QVERIFY(w.splicePendingEdits(&current));
    QVERIFY(current.contains("LOCAL")); QVERIFY(!current.contains("LATE"));
    save(w); QVERIFY(read(path).contains("LOCAL")); QVERIFY(!read(path).contains("LATE"));
  }
  void idleLocalLinkUsesOpenQueue() {
    const auto linked = fixture("# Linked destination\n\nBody\n");
    const auto first = fixture("# First\n\n[go](" + QFileInfo(linked).fileName().toUtf8() + ")\n");
    const QString linkedSession = openSessionPath(linked);
    MainWindow w; show(w, first);
    ThreadPoolBarrier barrier;
    emit doc(w)->linkActivated(QFileInfo(linked).fileName());
    QVERIFY(w.isAsyncBusy());
    QVERIFY(doc(w)->document()->toPlainText().contains("First"));
    barrier.release(); waitIdle(w);
    QVERIFY(doc(w)->document()->toPlainText().contains("Linked destination"));
    QVERIFY(bridge::sessionMatches(linkedSession).value("matches").toBool());
    QVERIFY(documentAppend(w, "Body", "EDIT"));
    save(w); QVERIFY(read(linked).contains("BodyEDIT"));
  }
  void singleInstanceForwardsDocument_data() {
    QTest::addColumn<QString>("sourceFlag");
    QTest::newRow("source-flag") << QString("--source");
    QTest::newRow("source-mode-alias") << QString("--source-mode");
  }
  void singleInstanceForwardsDocument() {
    QFETCH(QString, sourceFlag);
    const QString executable = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(testAppPath);
    QVERIFY2(QFileInfo::exists(executable), qPrintable(executable));
    const auto a = fixture("# FIRST_PROCESS\n"); const auto b = fixture("# FORWARDED_DOCUMENT\n");
    const QString token = QUuid::createUuid().toString();
    const QString statePath = files_.filePath(token + ".json");
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("VELLORA_TEST_INSTANCE", token); env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("VELLORA_SCREENSHOT", files_.filePath(token + ".png")); env.insert("VELLORA_TEST_STATE", statePath);
    env.remove("VELLORA_DIALOG"); env.remove("VELLORA_SEARCH"); env.remove("VELLORA_DEBUG_TREE");
    QProcess primary; primary.setProcessEnvironment(env); primary.start(executable, {a}); QVERIFY(primary.waitForStarted(5000));
    // Probe only this test's random endpoint. Never contact the user's instance.
    // The app puts its socket in a private per-user directory; resolve it the same way.
    const QString serverName = single_instance::endpointName("vellora.qt.preview." + QString::fromLatin1(QCryptographicHash::hash((QDir::homePath() + token).toUtf8(), QCryptographicHash::Sha256).toHex().left(24)));
    QVERIFY(!serverName.isEmpty());
    // Readiness covers the primary's cold start (DLL load, first window) and is not a
    // latency assertion: on Windows CI the first launch of a fresh build can exceed
    // 1.8 s before its event loop accepts the probe. The secondary launch is a cold
    // start too (Qt DLL load before it forwards and exits), so it gets the same room.
    QDeadlineTimer deadline(10000, Qt::PreciseTimer); bool ready = false;
    while (!deadline.hasExpired() && !ready) {
      QLocalSocket probe; probe.connectToServer(serverName);
      if (!probe.waitForConnected(qMin(100, int(deadline.remainingTime())))) {
        QTest::qWait(qMin(20, int(deadline.remainingTime())));
        continue;
      }
      // A processed empty request confirms the primary's event loop is ready.
      const QByteArray request("{\"path\":\"\",\"source\":false}\n");
      QCOMPARE(probe.write(request), qint64(request.size()));
      if (probe.bytesToWrite() > 0)
        QVERIFY2(probe.waitForBytesWritten(int(deadline.remainingTime())), qPrintable(probe.errorString()));
      QVERIFY2(probe.state() == QLocalSocket::UnconnectedState ||
                   probe.waitForDisconnected(int(deadline.remainingTime())), qPrintable(probe.errorString()));
      ready = true;
    }
    QVERIFY2(ready, primary.readAllStandardError().constData());
    QProcess secondary; secondary.setProcessEnvironment(env); secondary.start(executable, {b, sourceFlag});
    QVERIFY(secondary.waitForStarted(5000)); QVERIFY2(secondary.waitForFinished(10000), "secondary did not forward and exit"); QCOMPARE(secondary.exitStatus(), QProcess::NormalExit); QCOMPARE(secondary.exitCode(), 0);
    QVERIFY(primary.waitForFinished(6000)); QCOMPARE(primary.exitStatus(), QProcess::NormalExit); QCOMPARE(primary.exitCode(), 0);
    const QJsonObject state = QJsonDocument::fromJson(read(statePath)).object(); QVERIFY(!state.isEmpty());
    QVERIFY(state.value("sourceVisible").toBool()); QCOMPARE(state.value("sourceText").toString(), QString("# FORWARDED_DOCUMENT\n"));
    QCOMPARE(state.value("title").toString(),QString("Vellora"));
    QVERIFY(state.value("documentText").toString().contains("FORWARDED_DOCUMENT"));
    QVERIFY(!state.value("documentText").toString().contains("FIRST_PROCESS"));
    QCOMPARE(read(a), QByteArray("# FIRST_PROCESS\n")); QCOMPARE(read(b), QByteArray("# FORWARDED_DOCUMENT\n"));
  }
  void imeCommitSaves() {
    const auto path = fixture("Body\n"); MainWindow w; show(w, path); QVERIFY(doc(w)->revealText("Body")); doc(w)->setFocus(); QTest::keyClick(doc(w), Qt::Key_Right);
    const QString committed = QString::fromUtf8("\xe4\xb8\xad\xe6\x96\x87");
    QInputMethodEvent preview(committed, {}); QApplication::sendEvent(doc(w), &preview); QVERIFY(doc(w)->isComposing());
    save(w); QCOMPARE(read(path), QByteArray("Body\n"));
    QInputMethodEvent commit; commit.setCommitString(committed); QApplication::sendEvent(doc(w), &commit); QVERIFY(!doc(w)->isComposing()); save(w);
    QCOMPARE(read(path), QString("Body" + committed + "\n").toUtf8());
  }

  // ---------------------------------------------------------------- Export

  // Runs one export to the end and returns its error ("" on success).
  static QString runExport(exporting::Job* job, int timeout = 60000) {
    if (job == nullptr) return QStringLiteral("no job");
    QSignalSpy finished(job, &exporting::Job::finished);
    if (!job->isRunning()) job->start();
    if (finished.isEmpty() && !finished.wait(timeout)) return QStringLiteral("export did not finish");
    return finished.first().at(0).toBool() ? QString() : finished.first().at(1).toString();
  }
  // Every stream of a PDF, inflated (QPdfWriter compresses with zlib).
  static QByteArray pdfStreams(const QByteArray& pdf) {
    QByteArray all;
    for (qsizetype at = pdf.indexOf("stream"); at >= 0; at = pdf.indexOf("stream", at + 6)) {
      if (at >= 3 && pdf.mid(at - 3, 3) == "end") continue;
      qsizetype begin = at + 6;
      if (pdf.mid(begin, 2) == "\r\n") begin += 2; else if (pdf.at(begin) == '\n') ++begin;
      const qsizetype end = pdf.indexOf("endstream", begin);
      if (end < 0) break;
      const QByteArray raw = pdf.mid(begin, end - begin);
      QByteArray sized(4, '\0');
      const quint32 guess = quint32(qMin<qsizetype>(raw.size() * 40 + 4096, 64 * 1024 * 1024));
      sized[0] = char(guess >> 24); sized[1] = char(guess >> 16); sized[2] = char(guess >> 8); sized[3] = char(guess);
      const QByteArray inflated = qUncompress(sized + raw);
      all += inflated.isEmpty() ? raw : inflated;
      all += '\n';
      at = end;
    }
    return all;
  }
  static QByteArray pdfHex(const QString& text) {
    QByteArray hex("<FEFF");
    for (const QChar ch : text) hex += QByteArray::number(ch.unicode(), 16).rightJustified(4, '0').toUpper();
    return hex + '>';
  }
  static QStringList exportLeftovers(const QString& directory, const QStringList& expected) {
    QStringList extra = QDir(directory).entryList(QDir::Files | QDir::Hidden);
    for (const QString& name : expected) extra.removeAll(name);
    return extra;
  }

  void exportHtmlEmbedsMathSvgAndImages() {
    const QString dir = files_.filePath(QStringLiteral("export-html"));
    QVERIFY(QDir().mkpath(dir + "/out"));
    QImage picture(4, 3, QImage::Format_RGB32);
    picture.fill(QColor("#c03030"));
    QVERIFY(picture.save(dir + "/pic.png"));
    const QString path = dir + "/文档.md";
    QVERIFY(test_helpers::writeBytes(path, QString::fromUtf8(
        "---\ntitle: 不应出现\n---\n# 第一章 标题\n\n公式 $E=mc^2$ 与 **粗体**：\n\n$$\n\\frac{a}{b}\n$$\n\n"
        "![示意图](pic.png \"图片\") ![徽章](https://example.com/badge.svg)\n\n```js\nconst a = 1; // 注释\n```\n\n"
        "| 名称 | 值 |\n|---|---|\n| 甲 | 1 |\n\n- [x] 完成\n- [ ] 待办\n\n脚注[^1]。\n\n[^1]: 说明。\n\n"
        "<div class=\"raw\">原样 <b>HTML</b></div>\n\n[跳到标题](#heading-第一章-标题)\n").toUtf8()));
    MainWindow w; show(w, path);
    const QString target = dir + "/文档.html";
    QCOMPARE(exporting::defaultTarget(path, exporting::Format::Html), target);
    QCOMPARE(runExport(w.exportTo(0, target)), QString());
    const QString html = QString::fromUtf8(read(target));
    QVERIFY(html.startsWith(QStringLiteral("<!DOCTYPE html>")));
    QVERIFY(html.contains(QStringLiteral("<meta charset=\"utf-8\">")));
    QVERIFY(html.contains(QStringLiteral("<title>第一章 标题</title>")));
    QVERIFY(!html.contains(QStringLiteral("不应出现")));
    QVERIFY(html.contains(QStringLiteral("<h1 id=\"heading-第一章-标题\">")));
    // Both formulas as inline SVG, the inline one lowered to the baseline.
    // Plus one hidden <svg> at the end holding each glyph outline once.
    QCOMPARE(html.count(QStringLiteral("<svg")), 3);
    QCOMPARE(html.count(QStringLiteral("class=\"math-glyphs\"")), 1);
    QVERIFY(html.contains(QStringLiteral("<use href=\"#vg0\"")));
    QVERIFY(html.contains(QStringLiteral("class=\"math-inline\"><svg")));
    QVERIFY(html.contains(QStringLiteral("class=\"math-display\"><svg")));
    QVERIFY(html.contains(QStringLiteral("style=\"vertical-align: -")));
    QVERIFY(html.contains(QStringLiteral("<path")));
    // The local image travels inside the file; the network one stays a link.
    const QByteArray png = read(dir + "/pic.png");
    QVERIFY(html.contains(QStringLiteral("src=\"data:image/png;base64,") + QString::fromLatin1(png.toBase64()) + "\""));
    QVERIFY(html.contains(QStringLiteral("src=\"https://example.com/badge.svg\"")));
    QVERIFY(html.contains(QStringLiteral("alt=\"示意图\" title=\"图片\"")));
    // Code coloured like the reading view, tables, tasks, footnotes and raw HTML.
    QVERIFY(html.contains(QStringLiteral("<pre><code class=\"language-js\"><span style=\"")));
    QVERIFY(html.contains(QStringLiteral("<table>")));
    QVERIFY(html.contains(QStringLiteral("type=\"checkbox\" checked=\"\"")));
    QVERIFY(html.contains(QStringLiteral("footnote-definition")));
    QVERIFY(html.contains(QStringLiteral("<div class=\"raw\">原样 <b>HTML</b></div>")));
    QVERIFY(html.contains(QStringLiteral("href=\"#heading-%E7%AC%AC%E4%B8%80%E7%AB%A0-%E6%A0%87%E9%A2%98\"")) ||
            html.contains(QStringLiteral("href=\"#heading-第一章-标题\"")));
    // Self-contained: no style sheet, script or font is fetched.
    for (const char* external : {"<link", "<script", "@import", "url(", "@font-face"})
      QVERIFY2(!html.contains(QLatin1String(external)), external);
    QVERIFY(html.contains(QStringLiteral("color-scheme: ")));
    QVERIFY(exportLeftovers(dir, {"文档.md", "文档.html", "pic.png"}).isEmpty());

    // Embedding off: the image path, relative to where the HTML file is.
    app_settings::Preferences preferences = w.preferences();
    preferences.exportEmbedImages = false;
    w.setPreferences(preferences);
    QCOMPARE(runExport(w.exportTo(0, dir + "/out/linked.html")), QString());
    const QString linked = QString::fromUtf8(read(dir + "/out/linked.html"));
    QVERIFY(linked.contains(QStringLiteral("src=\"../pic.png\"")));
    QVERIFY(!linked.contains(QStringLiteral("data:image/png")));
  }

  void exportPdfHasPagesChineseTextLinksAndBookmarks() {
    const QString dir = files_.filePath(QStringLiteral("export-pdf"));
    QVERIFY(QDir().mkpath(dir));
    QByteArray markdown("# 第一章 导出\n\n");
    for (int section = 1; section <= 3; ++section) {
      markdown += "## 第 " + QByteArray::number(section) + " 节\n\n";
      for (int i = 0; i < 14; ++i)
        markdown += "中文段落用于检查分页、字体嵌入与复制。English text keeps flowing across the page as well. 第 " +
                    QByteArray::number(i) + " 段。\n\n";
      markdown += "```python\nfor i in range(3):\n    print(\"代码\", i)\n```\n\n| 列 | 值 |\n|---|---|\n| 甲 | 1 |\n| 乙 | 2 |\n\n";
    }
    markdown += "公式 $\\sqrt{x^2+1}$ 和 [链接](https://example.com/页面)。\n";
    const QString path = dir + "/长文.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    const QString target = exporting::defaultTarget(path, exporting::Format::Pdf);
    QCOMPARE(target, dir + "/长文.pdf");
    // A dark theme still prints light.
    theme::setMode(theme::Mode::Dark);
    exporting::Job job(exporting::Format::Pdf, QString::fromUtf8(markdown), path, target, {});
    QSignalSpy progress(&job, &exporting::Job::progressChanged);
    const QString error = runExport(&job);
    const int pages = job.pageCount();
    theme::setMode(theme::Mode::System);
    QCOMPARE(error, QString());
    QVERIFY(progress.count() >= 2);
    QCOMPARE(progress.last().at(0).toInt(), 100);
    const QByteArray pdf = read(target);
    QVERIFY(pdf.startsWith("%PDF-"));
    QVERIFY(pdf.trimmed().endsWith("%%EOF"));
    // A4 pages, as many as the text needs.
    static const QRegularExpression pageObject(QStringLiteral("/Type\\s*/Page[^s]"));
    const int pageObjects = int(QString::fromLatin1(pdf).count(pageObject));
    QCOMPARE(pageObjects, pages);
    QVERIFY2(pages >= 3 && pages <= 12, qPrintable(QString::number(pages)));
    QVERIFY(pdf.contains("/MediaBox [0 0 595"));
    // Bookmarks for every heading, opened with the file.
    QVERIFY(pdf.contains("/Outlines"));
    QVERIFY(pdf.contains("/PageMode /UseOutlines"));
    QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("第一章 导出"))));
    for (int section = 1; section <= 3; ++section)
      QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("第 %1 节").arg(section))));
    QCOMPARE(pdf.count("/Title <FEFF"), 4);
    // Text, not outlines: the fonts are embedded with a Unicode map that
    // includes Chinese characters, so the text can be found and copied.
    QVERIFY(pdf.contains("/FontFile2"));
    const QByteArray streams = pdfStreams(pdf);
    QVERIFY(streams.contains("beginbfchar") || streams.contains("beginbfrange"));
    static const QRegularExpression mapping(QStringLiteral("<[0-9A-Fa-f]{4}>\\s*<([0-9A-Fa-f]{4})>"));
    bool chinese = false;
    for (auto it = mapping.globalMatch(QString::fromLatin1(streams)); it.hasNext() && !chinese;) {
      const uint code = it.next().captured(1).toUInt(nullptr, 16);
      chinese = code >= 0x4E00 && code <= 0x9FFF;
    }
    QVERIFY(chinese);
    // 文 copies as U+6587, not as the Kangxi radical ⽂ (U+2F42) that fonts
    // such as DengXian draw with the same glyph.
    QVERIFY(pdf.contains("<6587>"));
    // The link stays clickable.
    QVERIFY(pdf.contains("/URI (https://example.com/%E9%A1%B5%E9%9D%A2)"));
    QVERIFY(exportLeftovers(dir, {"长文.md", "长文.pdf"}).isEmpty());

    // Letter paper.
    exporting::Options letter;
    letter.paper = exporting::Paper::Letter;
    exporting::Job letterJob(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/letter.pdf", letter);
    QCOMPARE(runExport(&letterJob), QString());
    QVERIFY(read(dir + "/letter.pdf").contains("/MediaBox [0 0 612"));
  }

  void exportFailureLeavesNoFile() {
    const QString dir = files_.filePath(QStringLiteral("export-fail"));
    QVERIFY(QDir().mkpath(dir));
    const QString path = dir + "/a.md";
    QVERIFY(test_helpers::writeBytes(path, "# A\n\ntext\n"));
    // A folder that does not exist cannot be written.
    const QString missing = dir + "/missing/a.pdf";
    exporting::Job job(exporting::Format::Pdf, QStringLiteral("# A\n\ntext\n"), path, missing, {});
    const QString error = runExport(&job);
    QVERIFY(!error.isEmpty());
    QVERIFY2(error.contains(QDir::toNativeSeparators(missing)), qPrintable(error));
    QVERIFY(!QFileInfo::exists(missing));
    // A cancelled export leaves the old file as it was and no temporary file.
    QVERIFY(test_helpers::writeBytes(dir + "/a.html", "old"));
    {
      exporting::Job cancelled(exporting::Format::Html, QStringLiteral("# A\n\ntext\n"), path, dir + "/a.html", {});
      QSignalSpy finished(&cancelled, &exporting::Job::finished);
      cancelled.start();
      cancelled.cancel();
      QTest::qWait(100);
      QCOMPARE(finished.count(), 0);
    }
    QCOMPARE(read(dir + "/a.html"), QByteArray("old"));
    QVERIFY(exportLeftovers(dir, {"a.md", "a.html"}).isEmpty());
  }

  // A PDF name-tree key as QPdfWriter writes it: UTF-16BE after a byte order mark.
  static QByteArray pdfName(const QString& id) {
    QByteArray name("(");
    name += char(0xFE);
    name += char(0xFF);
    for (const QChar ch : id) {
      name += char(ch.unicode() >> 8);
      name += char(ch.unicode() & 0xFF);
    }
    return name + ')';
  }

  void exportAnchorsAreTheOutlineIds() {
    const QString dir = files_.filePath(QStringLiteral("export-ids"));
    QVERIFY(QDir().mkpath(dir));
    const QByteArray markdown(
        "---\ntitle: 元数据\n---\n# A\n\n# A\n\n# A-2\n\n## Ｆｕｌｌ Ｗｉｄｔｈ\n\n## 公式 $x^2$ 标题\n\n"
        "## 图 ![替代](p.png) 尾\n\n<h2>Raw B</h2>\n\n## Raw B\n\n[第三个 A](#heading-a-2-2)\n");
    const QString path = dir + "/ids.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    // The outline's ids, which "#id" links in the app follow: one rule
    // (md/src/anchor.rs), and a repeat never takes an id already given.
    const QJsonObject plan = bridge::planFor(QString::fromUtf8(markdown)).value("plan").toObject();
    QStringList ids;
    for (const auto& heading : plan.value("outline").toArray()) ids << heading.toObject().value("id").toString();
    QCOMPARE(ids, (QStringList{"heading-a", "heading-a-2", "heading-a-2-2", "heading-full-width", "heading-公式-x2-标题",
                               "heading-图-替代-尾", "heading-raw-b", "heading-raw-b-2"}));
    MainWindow w; show(w, path);
    // HTML: the same ids, each once, the HTML block's heading included.
    QCOMPARE(runExport(w.exportTo(0, dir + "/ids.html")), QString());
    const QString html = QString::fromUtf8(read(dir + "/ids.html"));
    for (const QString& id : ids) QVERIFY2(html.count(QStringLiteral(" id=\"%1\"").arg(id)) == 1, qPrintable(id));
    // PDF: the same named destinations, and bookmarks titled as the outline
    // reads them, formula and image text included.
    QCOMPARE(runExport(w.exportTo(1, dir + "/ids.pdf")), QString());
    const QByteArray pdf = read(dir + "/ids.pdf");
    for (const char* id : {"heading-a", "heading-a-2", "heading-a-2-2", "heading-full-width", "heading-raw-b", "heading-raw-b-2"})
      QVERIFY2(pdf.contains(pdfName(QString::fromLatin1(id))), id);
    QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("公式 x^2 标题"))));
    QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("图 替代 尾"))));
    QCOMPARE(pdf.count("/Title <FEFF"), 8);
  }

  void exportHtmlCountsImagesItLeavesOut() {
    const QString dir = files_.filePath(QStringLiteral("export-skipped"));
    QVERIFY(QDir().mkpath(dir));
    QImage picture(2, 2, QImage::Format_RGB32);
    picture.fill(Qt::blue);
    QVERIFY(picture.save(dir + "/ok.png"));
    const QString path = dir + "/doc.md";
    // A drive path and a bad scheme are dropped by the cleaner, a missing file
    // cannot be embedded, a raw HTML drive path loses its src; ok.png and the
    // network image are fine.
    const QByteArray markdown = QByteArrayLiteral(
        "![ok](ok.png) ![web](https://example.com/a.png) ![drive](C:/pics/a.png)\n\n"
        "![bad](javascript:x) ![gone](missing.png)\n\n<img src=\"C:\\pics\\b.png\">\n");
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Job embedded(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/embedded.html", {});
    QCOMPARE(runExport(&embedded), QString());
    QCOMPARE(embedded.skippedImages(), 4);
    // Linked, not embedded: a missing file is not read, so it is not counted.
    exporting::Options linked;
    linked.embedImages = false;
    exporting::Job plain(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/linked.html", linked);
    QCOMPARE(runExport(&plain), QString());
    QCOMPARE(plain.skippedImages(), 3);
    // A dropped source is no src at all, not src="" (the page itself).
    const QString embeddedHtml = QString::fromUtf8(read(dir + "/embedded.html"));
    QVERIFY(!embeddedHtml.contains(QStringLiteral("src=\"\"")));
    QVERIFY(embeddedHtml.contains(QStringLiteral("<img alt=\"drive\"")));
    exporting::Job clean(exporting::Format::Html, QStringLiteral("![ok](ok.png)\n"), path, dir + "/clean.html", {});
    QCOMPARE(runExport(&clean), QString());
    QCOMPARE(clean.skippedImages(), 0);
  }

  // The status line counts what was left out in a short summary (plural by
  // %n), and its tooltip gives the reasons, ../ included; a clean export
  // leaves no tooltip behind.
  void exportStatusSummarisesSkippedImagesWithReasonsInTooltip() {
    const QString dir = files_.filePath(QStringLiteral("export-status"));
    QVERIFY(QDir().mkpath(dir));
    const QString path = dir + "/doc.md";
    QVERIFY(test_helpers::writeBytes(path, QByteArrayLiteral("# T\n\n![a](../far/a.png) ![b](missing.png)\n")));
    MainWindow w; show(w, path);
    const auto statusLabel = [&w]() -> QLabel* {
      for (QLabel* label : w.findChildren<QLabel*>())
        if (label->toolTip().contains(QStringLiteral("../"))) return label;
      return nullptr;
    };
    exporting::Job* job = w.exportTo(0, dir + "/out.html");
    QVERIFY(job);
    QCOMPARE(runExport(job), QString());
    QTRY_VERIFY_WITH_TIMEOUT(statusLabel() != nullptr, 3000);
    QLabel* label = statusLabel();
    const QString summary = ui::tr("已导出到 %1（%n 张图片未导出）", 2).arg(QStringLiteral("out.html"));
    QVERIFY2(summary.contains(QLatin1Char('2')) && !summary.contains(QStringLiteral("%n")), qPrintable(summary));
    QCOMPARE(label->toolTip(), ui::tr("有 %n 张图片未导出：只有文档所在文件夹内能找到的本地图片和安全的网络图片会写入导出文件；"
                                      "../ 等文档目录之外的路径、绝对路径、不安全的来源和找不到的文件都会被跳过。",
                                      2));
    QVERIFY(label->toolTip().contains(QStringLiteral("../")));
    // Shown whole when it fits, elided otherwise; either way it is that summary.
    QVERIFY(summary.startsWith(label->text().chopped(label->text().endsWith(QChar(0x2026)) ? 1 : 0)));
    // Another document's status takes the reasons away with the export's.
    const QString clean = dir + "/clean.md";
    QVERIFY(test_helpers::writeBytes(clean, QByteArrayLiteral("# Clean\n")));
    w.openPath(clean);
    QTRY_VERIFY_WITH_TIMEOUT(!label->toolTip().contains(QStringLiteral("../")), 5000);
  }

  void exportHtmlNamesImageTypesAsBrowsersDo() {
    const QString dir = files_.filePath(QStringLiteral("export-mime"));
    QVERIFY(QDir().mkpath(dir));
    QImage picture(3, 3, QImage::Format_RGB32);
    picture.fill(Qt::darkGreen);
    QVERIFY(picture.save(dir + "/photo.jpg", "JPG"));
    const QString path = dir + "/doc.md";
    const QByteArray markdown("![j](photo.jpg) ![j2](photo.JPG)\n");
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Job job(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/doc.html", {});
    QCOMPARE(runExport(&job), QString());
    const QString html = QString::fromUtf8(read(dir + "/doc.html"));
    QVERIFY(html.contains(QStringLiteral("src=\"data:image/jpeg;base64,")));
    QVERIFY(!html.contains(QStringLiteral("data:image/jpg;")));
  }

  void darkHtmlExportPrintsLight() {
    const QString dir = files_.filePath(QStringLiteral("export-dark"));
    QVERIFY(QDir().mkpath(dir));
    const QString path = dir + "/dark.md";
    const QByteArray markdown("# Dark\n\nText $x^2 + \\boxed{y}$\n\n```js\nconst a = 1; // note\n```\n");
    QVERIFY(test_helpers::writeBytes(path, markdown));
    QString lightText;
    {
      theme::LightScope light;
      lightText = theme::rgbaCss(theme::text());
    }
    theme::setMode(theme::Mode::Dark);
    const QString darkText = theme::rgbaCss(theme::text());
    exporting::Job job(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/dark.html", {});
    const QString error = runExport(&job);
    theme::setMode(theme::Mode::System);
    QCOMPARE(error, QString());
    const QString html = QString::fromUtf8(read(dir + "/dark.html"));
    // On screen the dark theme; on paper the light one.
    QVERIFY(html.contains(QStringLiteral("color-scheme: dark")));
    const qsizetype print = html.indexOf(QStringLiteral("@media print {\n"));
    QVERIFY(print > 0);
    const QString paper = html.mid(print, html.indexOf(QStringLiteral("</style>")) - print);
    QVERIFY(paper.contains(QStringLiteral("color-scheme: light")));
    QVERIFY(!paper.mid(13).contains(QStringLiteral("@media print")));
    QVERIFY2(paper.contains(QStringLiteral("color: %1;").arg(lightText)), qPrintable(lightText));
    QVERIFY(lightText != darkText);
    // Formulas take the text colour (both fills and strokes such as \boxed); code tokens carry their light colour.
    QVERIFY(html.contains(QStringLiteral("fill=\"currentColor\"")));
    QVERIFY(html.contains(QStringLiteral("stroke=\"currentColor\"")));
    QVERIFY(html.contains(QStringLiteral("--print: ")));
    QVERIFY(paper.contains(QStringLiteral("var(--print, inherit) !important")));
    // Print light off: the page prints dark, backgrounds kept.
    exporting::Options keepDark;
    keepDark.printLight = false;
    theme::setMode(theme::Mode::Dark);
    exporting::Job dark(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/dark-kept.html", keepDark);
    const QString keptError = runExport(&dark);
    theme::setMode(theme::Mode::System);
    QCOMPARE(keptError, QString());
    const QString kept = QString::fromUtf8(read(dir + "/dark-kept.html"));
    QVERIFY(!kept.contains(QStringLiteral("color-scheme: light")));
    QVERIFY(!kept.contains(QStringLiteral("var(--print")));
    QVERIFY(!kept.contains(QStringLiteral("--print:")));
    QVERIFY(kept.contains(QStringLiteral("print-color-adjust: exact")));
  }

  void listHomeKeepsTaskMarkerFirst() {
    const QString path = fixture("- [ ] First\n- [ ] Second\n");
    MainWindow w; show(w, path);
    auto* v = doc(w);
    QVERIFY(v->revealText("First"));
    QTest::keyClick(v, Qt::Key_Right);
    QTest::keyClick(v, Qt::Key_Home);
    QTest::keyClicks(v, "XYZ");
    auto block = v->document()->find("First").block();
    QVERIFY(block.text().endsWith("XYZFirst"));
    QVERIFY(!block.text().startsWith("XYZ"));
    QTest::keyClick(v, Qt::Key_Home);
    QTest::keyClick(v, Qt::Key_Return);
    QTest::keyClicks(v, "New");
    QVERIFY(v->document()->find("First").block().text().endsWith("NewXYZFirst"));
    QTest::keyClick(v, Qt::Key_S, Qt::ControlModifier);
    waitIdle(w);
    QVERIFY(read(path).contains("- [ ] NewXYZFirst"));
  }

  void exportWaitsForDelayedNetworkImages() {
    const bool before = remote_images::enabled();
    const auto proxy = QNetworkProxy::applicationProxy();
    const auto reset = qScopeGuard([&] {
      remote_images::setEnabled(before);
      remote_images::Store::instance().reset();
      remote_images::Store::instance().setAllowedLocalAddressesForTest({});
      QNetworkProxy::setApplicationProxy(proxy);
    });
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    remote_images::setEnabled(true);
    // This test's own server; documents may not reach local addresses.
    remote_images::Store::instance().setAllowedLocalAddressesForTest({QHostAddress(QHostAddress::LocalHost)});
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QImage image(80, 80, QImage::Format_RGB32);
    image.fill(QColor("#ef107c"));
    QByteArray png;
    QBuffer buffer(&png);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&buffer, "PNG"));
    int replies = 0;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
      auto* socket = server.nextPendingConnection();
      QTimer::singleShot(150, socket, [&, socket] {
        socket->readAll();
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: " +
                      QByteArray::number(png.size()) + "\r\n\r\n" + png);
        socket->disconnectFromHost();
        ++replies;
      });
    });
    for (auto format : {exporting::Format::Pdf, exporting::Format::Png}) {
      const QString md = QString("![test](http://127.0.0.1:%1/%2.png)\n").arg(server.serverPort()).arg(int(format));
      const QString path = fixture(md.toUtf8());
      const QString target = exporting::defaultTarget(path, format);
      exporting::Job job(format, md, path, target, {});
      QCOMPARE(runExport(&job), QString());
      QCOMPARE(job.skippedImages(), 0);
      if (format == exporting::Format::Pdf) QVERIFY(read(target).contains("/Subtype /Image"));
      else {
        const QImage result(target);
        QVERIFY(!result.isNull());
        bool pink = false;
        for (int y = 0; y < result.height() && !pink; y += 5)
          for (int x = 0; x < result.width() && !pink; x += 5)
            pink = result.pixelColor(x, y) == image.pixelColor(0, 0);
        QVERIFY(pink);
      }
    }
    QCOMPARE(replies, 2);
  }

  // Turning the option off drops what was downloaded.
  void networkImagesOffForgetsDownloads() {
    const bool before = remote_images::enabled();
    const auto reset = qScopeGuard([before] { remote_images::setEnabled(before); remote_images::Store::instance().reset(); });
    auto& store = remote_images::Store::instance();
    const QString url = "https://example.invalid/off.png";
    remote_images::setEnabled(true);
    store.setBytesForTest(url, QByteArray("bytes"));
    QCOMPARE(store.bytes(url), QByteArray("bytes"));
    remote_images::setEnabled(false);
    QVERIFY(store.bytes(url).isEmpty());
    QVERIFY(!store.cachedForTest(url));
  }

  // A full cache drops the images used longest ago; a new image is never
  // refused (and marked failed for the rest of the run) because of it.
  void networkImageCacheEvictsLeastRecentlyUsed() {
    const bool before = remote_images::enabled();
    const auto proxy = QNetworkProxy::applicationProxy();
    auto& store = remote_images::Store::instance();
    const auto reset = qScopeGuard([&] {
      remote_images::setEnabled(before);
      store.reset();
      store.setCacheLimitForTest(0);
      store.setAllowedLocalAddressesForTest({});
      QNetworkProxy::setApplicationProxy(proxy);
    });
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    remote_images::setEnabled(true);
    store.setAllowedLocalAddressesForTest({QHostAddress(QHostAddress::LocalHost)});
    const QByteArray body(1000, 'x');
    store.setCacheLimitForTest(2 * body.size() + 100);
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&] {
      auto* socket = server.nextPendingConnection();
      connect(socket, &QTcpSocket::readyRead, socket, [socket, body] {
        socket->readAll();
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\n\r\n" + body);
        socket->disconnectFromHost();
      });
    });
    auto url = [&](int n) { return QString("http://127.0.0.1:%1/%2.png").arg(server.serverPort()).arg(n); };
    auto fetch = [&](int n) {
      QSignalSpy settled(&store, &remote_images::Store::settled);
      if (!store.bytes(url(n)).isEmpty()) return true;
      return settled.wait(5000) && !store.bytes(url(n)).isEmpty();
    };
    QVERIFY(fetch(1));
    QVERIFY(fetch(2));
    QVERIFY(!store.bytes(url(1)).isEmpty());  // 1 used again: 2 is now the oldest
    QVERIFY(fetch(3));
    QVERIFY(store.cachedForTest(url(1)));
    QVERIFY(!store.cachedForTest(url(2)));
    QVERIFY(store.cachedForTest(url(3)));
    for (int n = 1; n <= 3; ++n) QVERIFY(!store.failedForTest(url(n)));
    // Dropped, not failed: asked for again, it downloads again.
    QVERIFY(fetch(2));
  }

  // Documents cannot make Vellora request this machine or the local network,
  // directly or through a redirect.
  void networkImagesRefuseLocalAddresses() {
    using remote_images::isLocalAddress;
    for (const char* local : {"127.0.0.1", "127.8.9.10", "::1", "0.0.0.0", "::", "10.1.2.3", "172.16.0.1",
                              "172.31.255.255", "192.168.1.1", "169.254.169.254", "100.64.0.1", "192.0.0.1",
                              "198.18.0.1", "240.0.0.1", "fe80::1", "fc00::1", "fd12:3456::1",
                              "::ffff:127.0.0.1", "::ffff:192.168.0.1", "::127.0.0.1", "::ffff:0:127.0.0.1",
                              "64:ff9b::127.0.0.1", "64:ff9b:1::1", "2001::1", "2002:7f00:1::1",
                              "224.0.0.1", "255.255.255.255"})
      QVERIFY2(isLocalAddress(QHostAddress(QString::fromLatin1(local))), local);
    for (const char* global : {"8.8.8.8", "1.1.1.1", "172.32.0.1", "100.128.0.1", "2001:4860:4860::8888",
                               "2606:4700::1111", "::ffff:8.8.8.8"})
      QVERIFY2(!isLocalAddress(QHostAddress(QString::fromLatin1(global))), global);

    const bool before = remote_images::enabled();
    const auto proxy = QNetworkProxy::applicationProxy();
    auto& store = remote_images::Store::instance();
    const auto reset = qScopeGuard([&] {
      remote_images::setEnabled(before);
      store.reset();
      store.setAllowedLocalAddressesForTest({});
      QNetworkProxy::setApplicationProxy(proxy);
    });
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    remote_images::setEnabled(true);
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::AnyIPv4));
    int connections = 0;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
      auto* socket = server.nextPendingConnection();
      ++connections;
      connect(socket, &QTcpSocket::readyRead, socket, [socket, &server] {
        socket->readAll();
        // Every request is sent on to another loopback address.
        socket->write("HTTP/1.1 302 Found\r\nConnection: close\r\nContent-Length: 0\r\nLocation: http://127.0.0.2:" +
                      QByteArray::number(server.serverPort()) + "/next.png\r\n\r\n");
        socket->disconnectFromHost();
      });
    });
    const QString port = QString::number(server.serverPort());
    for (const QString& url : QStringList{"http://127.0.0.1:" + port + "/a.png", "http://localhost:" + port + "/a.png",
                               "http://LOCALHOST.:" + port + "/a.png", "http://x.localhost:" + port + "/a.png",
                               "http://[::1]:" + port + "/a.png", "http://[::ffff:127.0.0.1]:" + port + "/a.png",
                               "http://192.168.0.1/a.png", "http://169.254.169.254/latest"}) {
      QVERIFY(store.bytes(url).isEmpty());
      QVERIFY2(!store.pending(url), qPrintable(url));
    }
    QTest::qWait(300);
    QCOMPARE(connections, 0);

    // Allowed first hop, refused redirect target.
    store.setAllowedLocalAddressesForTest({QHostAddress(QHostAddress::LocalHost)});
    const QString first = "http://127.0.0.1:" + port + "/b.png";
    QSignalSpy settled(&store, &remote_images::Store::settled);
    QVERIFY(store.bytes(first).isEmpty());
    QVERIFY(settled.wait(5000));
    QVERIFY(store.bytes(first).isEmpty());
    QVERIFY(store.failedForTest(first));
    QTest::qWait(200);
    QCOMPARE(connections, 1);
  }

  void exportCountsUnloadedNetworkImages() {
    const bool before = remote_images::enabled();
    const auto reset = qScopeGuard([before] { remote_images::setEnabled(before); remote_images::Store::instance().reset(); });
    remote_images::setEnabled(true);
    const QString url = "https://example.invalid/pink.png";
    // A cached empty result exercises the unavailable branch without a network request.
    remote_images::Store::instance().setBytesForTest(url, {});
    const QString md = "![direct](" + url + ")\n";
    const QString path = fixture(md.toUtf8());
    for (auto format : {exporting::Format::Pdf, exporting::Format::Png}) {
      exporting::Job job(format, md, path, exporting::defaultTarget(path, format), {});
      QCOMPARE(runExport(&job), QString());
      QCOMPARE(job.skippedImages(), 1);
    }
  }

  void exportHtmlRelativeImagesStayPortableAndContained() {
    const QString base = files_.filePath(QStringLiteral("export-rel"));
    const QString dir = base + "/docdir";
    const QString sub = dir + "/sub";
    QVERIFY(QDir().mkpath(sub));
    QImage picture(2, 2, QImage::Format_RGB32);
    picture.fill(Qt::darkCyan);
    QVERIFY(picture.save(dir + "/ok.png"));
    QVERIFY(picture.save(base + "/outside.png"));
    const QString path = dir + "/doc.md";
    const QByteArray markdown("![ok](ok.png) ![esc](../outside.png) ![missing](missing.png)\n");
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Options linked;
    linked.embedImages = false;
    exporting::Job out(exporting::Format::Html, QString::fromUtf8(markdown), path, sub + "/out.html", linked);
    QCOMPARE(runExport(&out), QString());
    QCOMPARE(out.skippedImages(), 1);
    const QString html = QString::fromUtf8(read(sub + "/out.html"));
    QVERIFY2(html.contains(QStringLiteral("src=\"../ok.png\"")), qPrintable(html));
    QVERIFY(!html.contains(QStringLiteral("//%3F/")));
    QVERIFY(!html.contains(QStringLiteral("outside.png")));
    QVERIFY(html.contains(QStringLiteral("<img alt=\"esc\" />")));
    // Embedded mode: missing image is counted and leaves no stale src.
    exporting::Job emb(exporting::Format::Html, QString::fromUtf8(markdown), path, sub + "/emb.html", {});
    QCOMPARE(runExport(&emb), QString());
    QCOMPARE(emb.skippedImages(), 2);
    const QString embHtml = QString::fromUtf8(read(sub + "/emb.html"));
    QVERIFY(!embHtml.contains(QStringLiteral("missing.png")));
    QVERIFY(embHtml.contains(QStringLiteral("<img alt=\"missing\" />")));
    const QString raw = "<div><img width=\"32\" src=\"ok.png\"><img src=\"../outside.png\"></div>";
    exporting::Job rawLinked(exporting::Format::Html, raw, path, sub + "/raw.html", linked);
    QCOMPARE(runExport(&rawLinked), QString());
    QCOMPARE(rawLinked.skippedImages(), 1);
    QVERIFY(read(sub + "/raw.html").contains("width=\"32\" src=\"../ok.png\""));
    exporting::Job rawEmbedded(exporting::Format::Html, raw, path, sub + "/raw-emb.html", {});
    QCOMPARE(runExport(&rawEmbedded), QString());
    QCOMPARE(rawEmbedded.skippedImages(), 1);
    QVERIFY(read(sub + "/raw-emb.html").contains("width=\"32\" src=\"data:image/png;base64,"));
  }

  void exportHtmlResponsiveImages() {
    const QString dir = files_.filePath("responsive/doc");
    const QString sub = dir + "/out";
    QVERIFY(QDir().mkpath(sub));
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::black);
    QVERIFY(image.save(dir + "/dark.png"));
    QVERIFY(image.save(dir + "/../outside.png"));
    image.fill(Qt::white);
    QVERIFY(image.save(dir + "/light.png"));
    const QString path = dir + "/doc.md";
    const QString md = "<picture><source media=\"(prefers-color-scheme: dark)\" srcset=\"dark.png\">"
                       "<img src=\"light.png\" srcset=\"light.png 480w, ../outside.png 640w, dark.png 960w\" "
                       "sizes=\"100vw\"></picture>\n\n<img srcset=\"missing.png 1x, dark.png 2x\">";
    QVERIFY(test_helpers::writeBytes(path, md.toUtf8()));
    exporting::Options linked;
    linked.embedImages = false;
    exporting::Job links(exporting::Format::Html, md, path, sub + "/linked.html", linked);
    QCOMPARE(runExport(&links), QString());
    QCOMPARE(links.skippedImages(), 1);
    const auto html = read(sub + "/linked.html");
    QVERIFY(html.contains("media=\"(prefers-color-scheme: dark)\" srcset=\"../dark.png\""));
    QVERIFY(html.contains("srcset=\"../light.png 480w, ../dark.png 960w\" sizes=\"100vw\""));
    QVERIFY(html.contains("srcset=\"../missing.png 1x, ../dark.png 2x\""));
    QVERIFY(!html.contains("outside.png"));
    exporting::Job embed(exporting::Format::Html, md, path, sub + "/embed.html", {});
    QCOMPARE(runExport(&embed), QString());
    QCOMPARE(embed.skippedImages(), 2);
    const auto embedded = read(sub + "/embed.html");
    const auto dark = QByteArray("data:image/png;base64,") + read(dir + "/dark.png").toBase64();
    const auto light = QByteArray("data:image/png;base64,") + read(dir + "/light.png").toBase64();
    QVERIFY(embedded.contains("srcset=\"" + dark + "\""));
    QVERIFY(embedded.contains("srcset=\"" + light + " 480w, " + dark + " 960w\""));
    QVERIFY(embedded.contains("srcset=\"" + dark + " 2x\""));
    QVERIFY(!embedded.contains(".png"));
  }

  void pdfHeadingKeepsOnlyTheFirstLineWithIt() {
    // A heading holds on to the first line after it, not the whole block:
    // a long paragraph may still break across pages after its first line.
    QByteArray body;
    for (int i = 0; i < 40; ++i) body += "A sentence long enough to wrap the paragraph over many lines. ";
    const auto path = fixture("# Heading\n\n" + body + "\n");
    MainWindow w; show(w, path);
    const auto spans = doc(w)->exportKeepTogether();
    QVERIFY(spans.size() > 5);
    const qreal headingTop = spans.first().first;
    qreal together = 0, lastLineTop = 0;
    for (const auto& span : spans) {
      if (qAbs(span.first - headingTop) < 0.01) together = qMax(together, span.second);
      lastLineTop = qMax(lastLineTop, span.first);
    }
    QVERIFY2(together < lastLineTop, qPrintable(QStringLiteral("%1 >= %2").arg(together).arg(lastLineTop)));
  }

  void exportRefusesItsOwnDocumentAndOtherExtensions() {
    const QString dir = files_.filePath(QStringLiteral("export-self"));
    QVERIFY(QDir().mkpath(dir));
    const QByteArray markdown("# 源文件\n\n正文\n");
    const QString path = dir + "/文档.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    // "文档.md" typed into the save dialog keeps its suffix: refused, the
    // document untouched.
    exporting::Job onSource(exporting::Format::Html, QString::fromUtf8(markdown), path, path, {});
    const QString wrong = runExport(&onSource);
    QVERIFY2(wrong.contains(QStringLiteral(".html")), qPrintable(wrong));
    QCOMPARE(read(path), markdown);
    exporting::Job text(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/文档.txt", {});
    QVERIFY(runExport(&text).contains(QStringLiteral(".pdf")));
    QVERIFY(!QFileInfo::exists(dir + "/文档.txt"));
    // A document with an exported file's name is not its own target either.
    const QString page = dir + "/page.html";
    QVERIFY(test_helpers::writeBytes(page, markdown));
    exporting::Job self(exporting::Format::Html, QString::fromUtf8(markdown), page, dir + "/./page.html", {});
    const QString error = runExport(&self);
    QVERIFY(!error.isEmpty());
    QVERIFY2(!error.contains(QStringLiteral(".html")), qPrintable(error));
    QCOMPARE(read(page), markdown);
    QVERIFY(exportLeftovers(dir, {"文档.md", "page.html"}).isEmpty());
  }

  void exportTargetRefusalForChecksExtensionAndSource() {
    const QString dir = files_.filePath(QStringLiteral("export-refusal"));
    QVERIFY(QDir().mkpath(dir));
    const QString path = dir + "/笔记.md";
    QVERIFY(test_helpers::writeBytes(path, "# 笔记\n"));
    using exporting::Format;
    // The wrong extension names the one expected.
    QVERIFY(exporting::targetRefusalFor(Format::Pdf, path, dir + "/a.txt").contains(QStringLiteral(".pdf")));
    QVERIFY(exporting::targetRefusalFor(Format::Png, path, dir + "/a.jpg").contains(QStringLiteral(".png")));
    QVERIFY(exporting::targetRefusalFor(Format::Html, path, dir + "/a.pdf").contains(QStringLiteral(".html")));
    QVERIFY(exporting::targetRefusalFor(Format::Html, path, path).contains(QStringLiteral(".html")));
    // The right one, in any case, passes.
    QCOMPARE(exporting::targetRefusalFor(Format::Html, path, dir + "/a.html"), QString());
    QCOMPARE(exporting::targetRefusalFor(Format::Html, path, dir + "/a.htm"), QString());
    QCOMPARE(exporting::targetRefusalFor(Format::Pdf, path, dir + "/A.PDF"), QString());
    QCOMPARE(exporting::targetRefusalFor(Format::Png, path, dir + "/a.png"), QString());
    // The open document itself is refused, however its path is written.
    const QString page = dir + "/page.html";
    QVERIFY(test_helpers::writeBytes(page, "# 页\n"));
    const QString self = exporting::targetRefusalFor(Format::Html, page, dir + "/./page.html");
    QVERIFY(!self.isEmpty());
    QVERIFY2(!self.contains(QStringLiteral(".html")), qPrintable(self));
    // `sub` exists: on Linux a path through a missing folder names no file.
    QVERIFY(QDir().mkpath(dir + "/sub"));
    QVERIFY(!exporting::targetRefusalFor(Format::Html, page, dir + "/sub/../page.html").isEmpty());
  }

  void exportBlanksCalloutMarkersAndKeepsTheirDecoration() {
    // A callout with neither links nor headings: blanking its marker is the
    // only change prepareExport makes, and its decoration must stay drawn.
    const QString path = files_.filePath(QStringLiteral("callout-only.md"));
    const QJsonObject reply = bridge::exportPlan(QStringLiteral("> [!NOTE]\n> 只有正文的提示块。\n"));
    QVERIFY(reply.value(QStringLiteral("ok")).toBool());
    theme::LightScope light;
    DocumentView view;
    view.setAttribute(Qt::WA_DontShowOnScreen, true);
    view.setExportWidth(600);
    view.setPlan(reply.value(QStringLiteral("plan")).toObject(), path);
    const auto tinted = [&view] {
      const qreal height = view.exportHeight();
      QImage image(600, int(std::ceil(height)) + 2, QImage::Format_ARGB32);
      image.fill(Qt::white);
      QPainter painter(&image);
      view.paintExport(&painter, QRectF(0, 0, 600, height));
      painter.end();
      const QColor accent = theme::callout(1);
      int count = 0;
      for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
          const QColor c = image.pixelColor(x, y);
          if (qAbs(c.red() - accent.red()) + qAbs(c.green() - accent.green()) + qAbs(c.blue() - accent.blue()) < 60) ++count;
        }
      return count;
    };
    const int before = tinted();
    QVERIFY2(before > 0, "the callout is not drawn in its colour");
    view.prepareExport([](int) { return DocumentView::ExportAnchor{}; }, [](const QString&) { return true; });
    const QString text = view.document()->toPlainText();
    QVERIFY2(!text.contains(QStringLiteral("[!NOTE]")) && !text.contains(QStringLiteral("[!")), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("只有正文的提示块")));
    const int after = tinted();
    QVERIFY2(after >= before * 8 / 10, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(after)));
  }

  void exportPdfRepeatsTableHeaderOnEveryPage() {
    const QString dir = files_.filePath(QStringLiteral("export-table"));
    QVERIFY(QDir().mkpath(dir));
    // Only the header row links, so each page the header is drawn on gets one
    // link annotation.
    QByteArray markdown("| [表头](https://example.com/header) | 值 |\n|---|---|\n");
    for (int i = 0; i < 160; ++i) markdown += "| 第 " + QByteArray::number(i) + " 行 | " + QByteArray::number(i * 7) + " |\n";
    const QString path = dir + "/表格.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Job job(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/表格.pdf", {});
    QCOMPARE(runExport(&job), QString());
    const int pages = job.pageCount();
    QVERIFY2(pages >= 2, qPrintable(QString::number(pages)));
    const QByteArray pdf = read(dir + "/表格.pdf");
    static const QRegularExpression pageObject(QStringLiteral("/Type\\s*/Page[^s]"));
    QCOMPARE(int(QString::fromLatin1(pdf).count(pageObject)), pages);
    const int headers = int(pdf.count("/URI (https://example.com/header)"));
    QVERIFY2(headers >= pages, qPrintable(QStringLiteral("%1 headers on %2 pages").arg(headers).arg(pages)));
  }

  void exportedFilesRunNothing() {
    const QString dir = files_.filePath(QStringLiteral("export-safe"));
    QVERIFY(QDir().mkpath(dir));
    const QByteArray markdown(
        "# 安全\n\n<script>alert(1)</script>\n\n<div onclick=\"x()\">点 <a href=\"javascript:alert(2)\">原始</a>"
        " <img src=\"p.png\" onerror=\"y()\"></div>\n\n"
        "[js](javascript:alert(3)) [JS](JaVaScRiPt:alert(4)) [vb](vbscript:x) [data](data:text/html;base64,PHNjcmlwdD4=) "
        "[rel](other.md) [ok](https://example.com/ok) [mail](mailto:a@example.com) [top](#heading-安全) [none]()\n");
    const QString path = dir + "/safe.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Job htmlJob(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/safe.html", {});
    QCOMPARE(runExport(&htmlJob), QString());
    const QString html = QString::fromUtf8(read(dir + "/safe.html"));
    const QString lower = html.toLower();
    for (const char* bad : {"<script", " onclick=", " onerror=", "href=\"javascript", "href=\"vbscript", "href=\"data:"})
      QVERIFY2(!lower.contains(QLatin1String(bad)), bad);
    QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert(1)&lt;/script&gt;")));
    QVERIFY(html.contains(QStringLiteral("<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none';")));
    QVERIFY(html.contains(QStringLiteral("href=\"https://example.com/ok\"")));
    QVERIFY(html.contains(QStringLiteral("href=\"other.md\"")));
    QVERIFY(html.contains(QStringLiteral("href=\"mailto:a@example.com\"")));
    // The PDF links only to the web, mail and its own headings.
    exporting::Job pdfJob(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/safe.pdf", {});
    QCOMPARE(runExport(&pdfJob), QString());
    const QByteArray pdf = read(dir + "/safe.pdf").toLower();
    for (const char* bad : {"/uri (javascript", "/uri (vbscript", "/uri (data:", "/uri (other.md"})
      QVERIFY2(!pdf.contains(bad), bad);
    QVERIFY(pdf.contains("/uri (https://example.com/ok)"));
    QVERIFY(pdf.contains("/uri (mailto:a@example.com)"));
    // A link it leaves out is only text: no empty link over it either.
    QVERIFY(!pdf.contains("/uri ()"));
    QCOMPARE(pdf.count("/uri ("), 2);
  }

  void exportPdfFootnotesKeepTheirTextAndLinks() {
    const QString dir = files_.filePath(QStringLiteral("export-footnotes"));
    QVERIFY(QDir().mkpath(dir));
    // Adjacent definitions (once read as link reference definitions: the text
    // of both lost, the body showing ^n1), a repeated reference, a Unicode
    // label and one in a table.
    const QByteArray markdown(
        "# 脚注\n\n正文[^n1] 和[^n2]，再次[^n1]。\n\n| 列 |\n|---|\n| 格[^注] |\n\n"
        "[^n1]: 甲条。\n[^n2]: 乙条。\n[^注]: 丙条。\n");
    const QString path = dir + "/notes.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    exporting::Job job(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/notes.pdf", {});
    QCOMPARE(runExport(&job), QString());
    const QByteArray pdf = read(dir + "/notes.pdf");
    const QByteArray streams = pdfStreams(pdf);
    // Every definition's text is in the PDF (甲, 乙, 丙 appear nowhere else),
    // and no ^ of the authored labels.
    for (const char* code : {"<7532>", "<4E59>", "<4E19>"}) QVERIFY2(streams.contains(code), code);
    QVERIFY(!streams.contains("<005E>"));
    // Each definition is a named place, each reference a link to it.
    for (const QString& label : {QStringLiteral("n1"), QStringLiteral("n2"), QStringLiteral("注")})
      QVERIFY2(pdf.contains(pdfName(label)), qPrintable(label));
    QCOMPARE(pdf.count("/Dest " + pdfName(QStringLiteral("n1"))), 2);
    QCOMPARE(pdf.count("/Dest " + pdfName(QStringLiteral("n2"))), 1);
    QCOMPARE(pdf.count("/Dest " + pdfName(QStringLiteral("注"))), 1);
    QVERIFY(!pdf.contains("/URI ("));
  }

  void exportLeavesOutOnlyAYamlHeader() {
    const QString dir = files_.filePath(QStringLiteral("export-front-matter"));
    QVERIFY(QDir().mkpath(dir));
    struct Case {
      const char* name;
      QByteArray markdown;
      bool header;
    };
    const Case cases[] = {
        {"fm1", "---\ntitle: FM_A\n---\n# 正文一\n\nPARA_A\n", true},
        {"fm2", "---\n\ntitle: FM_B\n---\n# T\n", false},
        {"fm3", "---\n# 不是元数据\n\n正文 PARA_C\n\n---\n\n后文\n", false},
    };
    for (const Case& c : cases) {
      const QString path = dir + "/" + c.name + ".md";
      QVERIFY(test_helpers::writeBytes(path, c.markdown));
      // One rule for both formats (md/src/parse.rs yaml_header_end_line).
      QCOMPARE(bridge::exportPlan(QString::fromUtf8(c.markdown)).value("frontMatter").toBool(), c.header);
      exporting::Job htmlJob(exporting::Format::Html, QString::fromUtf8(c.markdown), path, dir + "/" + c.name + ".html", {});
      QCOMPARE(runExport(&htmlJob), QString());
      const QString html = QString::fromUtf8(read(dir + "/" + c.name + ".html"));
      exporting::Job pdfJob(exporting::Format::Pdf, QString::fromUtf8(c.markdown), path, dir + "/" + c.name + ".pdf", {});
      QCOMPARE(runExport(&pdfJob), QString());
      const QByteArray pdf = read(dir + "/" + c.name + ".pdf");
      if (c.header) {
        QVERIFY(!html.contains(QStringLiteral("FM_A")));
        QVERIFY(html.contains(QStringLiteral("PARA_A")));
        QCOMPARE(pdf.count("/Title <FEFF"), 1);
        QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("正文一"))));
      } else if (QByteArray(c.name) == "fm2") {
        QVERIFY(html.contains(QStringLiteral("FM_B")));
      } else {
        // Not metadata: the text is kept, as the reading view shows it.
        QVERIFY(html.contains(QStringLiteral("不是元数据")));
        QVERIFY(html.contains(QStringLiteral("PARA_C")));
        QVERIFY(html.contains(QStringLiteral("后文")));
        QVERIFY(pdf.contains("/Title " + pdfHex(QStringLiteral("不是元数据"))));
      }
    }
  }

  void pdfLigaturesCopyAsTheirLetters() {
    // A ToUnicode map as Qt writes it for a font that ligates (Noto Sans,
    // DejaVu): fi, ff and ffi glyphs mapped to U+FB01, U+FB00, U+FB03.
    const QByteArray cmap =
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "2 beginbfchar\n<0003> <FB01>\n<0004> <0041>\nendbfchar\n"
        "1 beginbfrange\n<0005> <0006> <FB00>\nendbfrange\n"
        "1 beginbfrange\n<0007> <0007> [<FB03>]\nendbfrange\nendcmap\n";
    QByteArray pdf = "%PDF-1.4\n1 0 obj\n<< /Type /Font /ToUnicode 2 0 R >>\nendobj\n2 0 obj\n<<\n/Length " +
                     QByteArray::number(cmap.size()) + "\n>>\nstream\n" + cmap + "\nendstream\nendobj\n";
    const qsizetype xref = pdf.size();
    pdf += "xref\n0 3\n0000000000 65535 f \n0000000009 00000 n \n0000000062 00000 n \ntrailer\n<<\n/Size 3\n/Root 1 0 R\n>>\n"
           "startxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    const QByteArray fixed = exporting::withUnifiedIdeographs(pdf);
    QVERIFY(fixed.startsWith(pdf));
    const QByteArray update = fixed.mid(pdf.size());
    QVERIFY2(update.contains("<0003> <00660069>"), update.constData());
    QVERIFY(update.contains("<0004> <0041>"));
    QVERIFY2(update.contains("<0005> <0006> [<00660066> <00660069> ]"), update.constData());
    QVERIFY(update.contains("<006600660069>"));
    QVERIFY(!update.contains("<FB0"));
    QVERIFY(update.contains("/Prev " + QByteArray::number(xref)));
  }

  void largeExportKeepsTheEventLoopRunning_data() {
    QTest::addColumn<int>("format");
    QTest::newRow("html") << 0;
    QTest::newRow("pdf") << 1;
  }
  void largeExportKeepsTheEventLoopRunning() {
    QFETCH(int, format);
    const QString dir = files_.filePath(QStringLiteral("export-large-%1").arg(format));
    QVERIFY(QDir().mkpath(dir));
    QByteArray block("## 小节标题\n\n这是一段用于导出性能测试的中文正文，包含 **粗体**、`代码` 和 [链接](https://example.com)。"
                     "Some English words follow to fill the line.\n\n- 列表项一\n- 列表项二\n\n"
                     "```cpp\nint main() { return 0; }\n```\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n");
    QByteArray markdown;
    while (markdown.size() < 2 * 1024 * 1024) markdown += block;
    const QString path = dir + "/large.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));
    const QString target = dir + (format == 1 ? "/large.pdf" : "/large.html");
    exporting::Job job(format == 1 ? exporting::Format::Pdf : exporting::Format::Html, QString::fromUtf8(markdown), path,
                       target, {});
    // A timer that should fire every 10 ms: the longest gap is the longest
    // time the window could not react.
    QElapsedTimer clock;
    qint64 last = 0, longest = 0;
    int ticks = 0;
    QTimer heartbeat;
    heartbeat.setInterval(10);
    connect(&heartbeat, &QTimer::timeout, this, [&] {
      const qint64 now = clock.elapsed();
      longest = qMax(longest, now - last);
      last = now;
      ++ticks;
    });
    clock.start();
    heartbeat.start();
    const QString error = runExport(&job, 300000);
    heartbeat.stop();
    QCOMPARE(error, QString());
    QVERIFY(QFileInfo(target).size() > 100 * 1024);
    qInfo("large %s export: %lld ms, %d ticks, longest gap %lld ms, %d pages", format == 1 ? "PDF" : "HTML",
          clock.elapsed(), ticks, longest, job.pageCount());
    // HTML can finish in a few timer intervals; what matters is the longest gap.
    QVERIFY(ticks > 0);
    QVERIFY2(longest < 750, qPrintable(QStringLiteral("event loop blocked for %1 ms").arg(longest)));
  }

  void styledMenuLeavesItsParentAlien() {
    // Asking a menu for its native handle while styling it once made the
    // floating sidebar paint as an empty card and lose its hover cursors.
    QWidget host;
    auto* child = new QWidget(&host);
    QMenu menu(child);
    styleMenu(&menu);
    QVERIFY(!menu.internalWinId());
    QVERIFY(!child->internalWinId());
    QVERIFY(!child->testAttribute(Qt::WA_NativeWindow));
    // See-through only round its rounded corners (where a compositor runs),
    // and without the system's drop shadow on every platform.
    QCOMPARE(menu.testAttribute(Qt::WA_TranslucentBackground), translucentPopupsSupported());
    QVERIFY(menu.windowFlags().testFlag(Qt::NoDropShadowWindowHint));
  }

  void everyMenuReportsTheUniformRadius() {
    QCOMPARE(theme::menuRadius(), theme::radiusControl());
    QCOMPARE(theme::menuRadius(), 8);
    QMenu menu;
    styleMenu(&menu);
    QCOMPARE(menu.property("velloraMenuRadius").toInt(), theme::menuRadius());
    // Qt's own menus (a text field's) get the same card through the app style.
    QStyle* previous = QApplication::style();
    const bool ours = dynamic_cast<AppStyle*>(previous) != nullptr;
    if (!ours) QApplication::setStyle(new AppStyle);
    {
      QLineEdit edit;
      std::unique_ptr<QMenu> standard(edit.createStandardContextMenu());
      standard->ensurePolished();
      QCOMPARE(standard->property("velloraMenuRadius").toInt(), theme::menuRadius());
      QCOMPARE(standard->styleSheet(), theme::menuCss());
      QVERIFY(standard->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
      QVERIFY(!edit.internalWinId());
    }
    if (!ours) QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
  }

  void menuCardHasRoundCleanCorners() {
    // The card fills the menu: rounded by menuRadius(), only the corners
    // clear, a continuous hairline and no dark fringe, light and dark.
    if (!translucentPopupsSupported()) QSKIP("no compositor: menus are masked instead");
    const QVariant mode = qApp->property("velloraThemeMode");
    for (const int scheme : {1, 2}) {
      qApp->setProperty("velloraThemeMode", scheme);
      QMenu menu;
      styleMenu(&menu);
      menu.addAction(QStringLiteral("A"));
      menu.addAction(QStringLiteral("B"));
      menu.ensurePolished();
      menu.resize(menu.sizeHint());
      const QImage image = menu.grab().toImage().convertToFormat(QImage::Format_ARGB32);
      const qreal dpr = image.devicePixelRatio();
      const int w = image.width(), h = image.height();
      QVERIFY(w > 40 && h > 20);
      for (const QPoint corner : {QPoint(0, 0), QPoint(w - 1, 0), QPoint(0, h - 1), QPoint(w - 1, h - 1)})
        QVERIFY2(qAlpha(image.pixel(corner)) == 0, qPrintable(QStringLiteral("corner %1,%2").arg(corner.x()).arg(corner.y())));
      // Fully opaque along the straight edges and inside.
      for (const QPoint edge : {QPoint(w / 2, 0), QPoint(w / 2, h - 1), QPoint(0, h / 2), QPoint(w - 1, h / 2), QPoint(w / 2, h / 2)})
        QVERIFY2(qAlpha(image.pixel(edge)) == 255, qPrintable(QStringLiteral("edge %1,%2").arg(edge.x()).arg(edge.y())));
      // The straight edge is the hairline over the card, not the bare card.
      const QRgb card = image.pixel(w / 2, qCeil(3 * dpr));
      QVERIFY(image.pixel(w / 2, 0) != card);
      // Round the corner, nothing darker than the hairline or the card.
      const int edgeGray = qMin(qGray(image.pixel(w / 2, 0)), qGray(card));
      const int reach = qCeil(theme::menuRadius() * dpr);
      for (int y = 0; y < reach; ++y)
        for (int x = 0; x < reach; ++x) {
          const QRgb pixel = image.pixel(x, y);
          if (qAlpha(pixel) < 64) continue;
          const QColor colour = QColor::fromRgba(pixel);
          QVERIFY2(qGray(colour.rgb()) >= edgeGray - 24,
                   qPrintable(QStringLiteral("dark pixel at %1,%2 (scheme %3)").arg(x).arg(y).arg(scheme)));
        }
    }
    qApp->setProperty("velloraThemeMode", mode);
  }

  void rightClickMenusShareTheAppMenuStyle() {
    const QString path = fixture("# Title\n\nBody\n");
    MainWindow w; show(w, path);
    auto* document = w.findChild<DocumentView*>();
    auto* source = w.findChild<SourceView*>();
    QVERIFY(document && source);
    for (QWidget* view : {static_cast<QWidget*>(document), static_cast<QWidget*>(source)}) {
      QStringList seen;
      QString style;
      QTimer::singleShot(200, this, [&] {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
          seen << menu->objectName();
          style = menu->styleSheet();
          for (QAction* action : menu->actions())
            if (!action->isSeparator()) seen << action->text() + QLatin1Char('|') + action->shortcut().toString();
          menu->close();
        }
      });
      const QPoint at(40, 40);
      // A mouse right-click reaches a scroll area through its viewport.
      auto* area = qobject_cast<QAbstractScrollArea*>(view);
      QWidget* target = area ? area->viewport() : view;
      QContextMenuEvent event(QContextMenuEvent::Mouse, at, target->mapToGlobal(at));
      QApplication::sendEvent(target, &event);
      QTRY_VERIFY_WITH_TIMEOUT(!seen.isEmpty(), 3000);
      QCOMPARE(seen.value(0), view == document ? QStringLiteral("documentMenu") : QStringLiteral("sourceMenu"));
      // The app's menu card exactly: no shadow margin round it.
      QCOMPARE(style, theme::menuCss());
      // Same Chinese labels with their shortcuts in both views, not Qt's own menu.
      QVERIFY2(seen.contains(ui::tr("复制") + QStringLiteral("|Ctrl+C")), qPrintable(seen.join(", ")));
      QVERIFY2(seen.contains(ui::tr("全选") + QStringLiteral("|Ctrl+A")), qPrintable(seen.join(", ")));
    }
  }

  void exportShortcutOpensTheExportDialog() {
    const QString path = fixture("# Title\n\nBody\n");
    MainWindow w; show(w, path);
    QString dialogName;
    bool hasHtml = false, hasPdf = false, hasPng = false;
    bool sawPopupMenu = false;
    QTimer poll;
    poll.setInterval(20);
    QElapsedTimer elapsed;
    elapsed.start();
    connect(&poll, &QTimer::timeout, this, [&] {
      if (qobject_cast<QMenu*>(QApplication::activePopupWidget())) sawPopupMenu = true;
      for (QWidget* top : QApplication::topLevelWidgets()) {
        auto* dlg = qobject_cast<QDialog*>(top);
        if (!dlg || dlg->objectName() != QStringLiteral("exportDialog") || !dlg->isVisible()) continue;
        dialogName = dlg->objectName();
        hasHtml = dlg->findChild<QPushButton*>(QStringLiteral("exportFormatHtml")) != nullptr;
        hasPdf = dlg->findChild<QPushButton*>(QStringLiteral("exportFormatPdf")) != nullptr;
        hasPng = dlg->findChild<QPushButton*>(QStringLiteral("exportFormatPng")) != nullptr;
        poll.stop();
        dlg->reject();
        return;
      }
      if (elapsed.elapsed() > 5000) poll.stop();
    });
    poll.start();
    QTest::keyClick(&w, Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY_WITH_TIMEOUT(!dialogName.isEmpty(), 3000);
    poll.stop();
    QCOMPARE(dialogName, QStringLiteral("exportDialog"));
    QVERIFY(!sawPopupMenu);
    QVERIFY(hasHtml && hasPdf && hasPng);
    // Closed with nothing chosen: the document has the keyboard again, so the
    // next shortcut works without a click first.
    QTRY_VERIFY_WITH_TIMEOUT(!QApplication::activeModalWidget(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(w.isAncestorOf(QApplication::focusWidget()), 3000);
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(w.findChild<DocumentView*>()));
    QCOMPARE(shortcuts::sequence(shortcuts::Action::Export), QKeySequence(QStringLiteral("Ctrl+Shift+E")));
    // Export settings are stored like every other choice.
    QTemporaryDir store;
    QSettings settings(store.filePath(QStringLiteral("s.ini")), QSettings::IniFormat);
    app_settings::Preferences chosen;
    chosen.exportPaper = app_settings::ExportPaper::Letter;
    chosen.exportMargin = app_settings::ExportMargin::Wide;
    chosen.exportEmbedImages = false;
    chosen.exportPrintLight = false;
    app_settings::savePreferences(settings, chosen);
    QCOMPARE(app_settings::loadPreferences(settings), chosen);
    app_settings::savePreferences(settings, app_settings::Preferences());
    QVERIFY(!settings.contains(QStringLiteral("export/paper")));
    QCOMPARE(app_settings::exportMarginMillimeters(app_settings::ExportMargin::Wide), 25.4);
  }

  void readingMenuUndoAndRedoWork() {
    const auto path = fixture("# Heading\n\nBody\n"); MainWindow w; show(w, path);
    QVERIFY(documentAppend(w, "Body", "X"));
    auto* document = doc(w);
    // Opens the reading view's menu and clicks the item with this label.
    QKeySequence redoKeys;
    auto pick = [&](const QString& label) {
      bool clicked = false;
      QTimer::singleShot(200, this, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (QAction* action : menu->actions()) {
          if (action->text() != label) continue;
          // The platform's own key: Ctrl+Y on Windows, Shift+Ctrl+Z elsewhere.
          if (label == ui::tr("重做")) redoKeys = action->shortcut();
          if (action->isEnabled()) { action->trigger(); clicked = true; }
        }
        menu->close();
      });
      const QPoint at(40, 40);
      auto* area = qobject_cast<QAbstractScrollArea*>(document);
      QWidget* target = area ? area->viewport() : static_cast<QWidget*>(document);
      QContextMenuEvent event(QContextMenuEvent::Mouse, at, target->mapToGlobal(at));
      QApplication::sendEvent(target, &event);
      return clicked;
    };
    QVERIFY(pick(ui::tr("撤销")));
    QVERIFY(!document->document()->toPlainText().contains("BodyX"));
    QVERIFY(pick(ui::tr("重做")));
    QCOMPARE(redoKeys, QKeySequence(QKeySequence::Redo));
    QVERIFY(document->document()->toPlainText().contains("BodyX"));
  }

  void exportSupportsV051Features() {
    const QString dir = files_.filePath(QStringLiteral("export-v051"));
    QVERIFY(QDir().mkpath(dir));
    const QByteArray markdown(
        "# 总览\n\n"
        "> [!NOTE]\n"
        "> 普通提示正文。\n"
        ">\n"
        "> ```java\n"
        "> String block = \"\"\"\n"
        ">     hello // inside text block\n"
        ">     \"\"\";\n"
        "> ```\n\n"
        "> [!WARNING] 关键警告\n"
        "> 指向 [[#总览|回到总览]] 与 [[其他笔记|外部别名]]。\n\n"
        "- [x] 已完成任务\n"
        "- [ ] 待办任务\n\n"
        "$$\n"
        "\\sum_{i=1}^{n} x_i + \\sum_{j=1}^{n} y_j + \\sum_{k=1}^{n} z_k + "
        "\\sum_{m=1}^{n} w_m + \\sum_{p=1}^{n} u_p + \\sum_{q=1}^{n} v_q + "
        "\\sum_{r=1}^{n} a_r + \\sum_{s=1}^{n} b_s + \\sum_{t=1}^{n} c_t + "
        "\\sum_{i=1}^{n} d_i + \\sum_{j=1}^{n} e_j + \\sum_{k=1}^{n} f_k = 0\n"
        "$$\n");
    const QString path = dir + "/features.md";
    QVERIFY(test_helpers::writeBytes(path, markdown));

    // HTML export: callouts (dark screen + light print), wiki links, and Java text block highlighting.
    theme::setMode(theme::Mode::Dark);
    exporting::Job htmlJob(exporting::Format::Html, QString::fromUtf8(markdown), path, dir + "/features.html", {});
    const QString htmlError = runExport(&htmlJob);
    theme::setMode(theme::Mode::System);
    QCOMPARE(htmlError, QString());
    const QString html = QString::fromUtf8(read(dir + "/features.html"));
    QVERIFY2(html.contains(QStringLiteral("<div class=\"callout callout-note\">")), qPrintable(html));
    QVERIFY(html.contains(QStringLiteral("<span>Note</span></div>")));
    QVERIFY(html.contains(QStringLiteral("<div class=\"callout callout-warning\">")));
    QVERIFY(html.contains(QStringLiteral("<span>关键警告</span></div>")));
    QVERIFY(html.contains(QStringLiteral("<svg class=\"callout-icon\"")));
    QVERIFY(html.contains(QStringLiteral(".callout-note { background:")));
    QVERIFY(html.contains(QStringLiteral(".callout-warning > .callout-title { color:")));
    QVERIFY(html.contains(QStringLiteral("<a class=\"wiki-link\" href=\"#heading-总览\">回到总览</a>")));
    QVERIFY(html.contains(QStringLiteral("<span class=\"wiki-link\">外部别名</span>")));
    QVERIFY(!html.contains(QStringLiteral("[[#总览")));
    QVERIFY(!html.contains(QStringLiteral("[[其他笔记")));
    // Java triple-quote text block highlighted with theme span & print variable.
    QVERIFY(html.contains(QStringLiteral("<code class=\"language-java\">")));
    QVERIFY(html.contains(QStringLiteral("--print:")));
    QVERIFY(html.contains(QStringLiteral("hello // inside text block")));

    // PDF export: callouts, vector task checkboxes, same-doc wiki link anchor, no dead cross-note links,
    // and wide display math scaled down to fit the page width instead of clipping horizontally.
    exporting::Job pdfJob(exporting::Format::Pdf, QString::fromUtf8(markdown), path, dir + "/features.pdf", {});
    QCOMPARE(runExport(&pdfJob), QString());
    QVERIFY(pdfJob.pageCount() >= 1);
    const QByteArray pdf = read(dir + "/features.pdf");
    QVERIFY(pdf.startsWith("%PDF-"));
    QVERIFY(!pdf.contains("vellora-wikilink:"));
    QVERIFY(!pdf.contains("/URI ("));
    // Same-document `[[#总览|回到总览]]` becomes a clickable internal PDF link to heading-总览.
    QVERIFY2(pdf.contains("/Dest " + pdfName(QStringLiteral("heading-总览"))), "missing PDF wiki heading dest");

    // Verify DocumentView in export mode disables horizontal scrolling for wide display math so it fits the page.
    const QJsonObject exportReply = bridge::exportPlan(QString::fromUtf8(markdown));
    QVERIFY(exportReply.value(QStringLiteral("ok")).toBool());
    theme::LightScope light;
    auto measureMathWidth = [&](qreal exportWidth) {
      DocumentView view;
      view.setAttribute(Qt::WA_DontShowOnScreen, true);
      if (exportWidth > 0) view.setExportWidth(exportWidth);
      else view.resize(460, 400);
      view.setPlan(exportReply.value(QStringLiteral("plan")).toObject(), path);
      for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
          const QTextFragment f = it.fragment();
          if (!f.isValid() || f.charFormat().objectType() != QTextFormat::UserObject + 4) continue;
          if (block.layout() && block.layout()->lineCount() > 0)
            return block.layout()->lineAt(0).naturalTextWidth();
        }
      }
      return -1.0;
    };
    const qreal screenWidth = measureMathWidth(0);
    const qreal pdfWidth = measureMathWidth(420);
    QVERIFY2(screenWidth > 421.0, qPrintable(QStringLiteral("test formula not wide enough: %1").arg(screenWidth)));
    QVERIFY2(pdfWidth > 100.0 && pdfWidth <= 421.0,
             qPrintable(QStringLiteral("wide math layout width out of PDF bounds: %1").arg(pdfWidth)));
  }

  void exportPngRendersCrispLightAndDarkAndGuardsLimits() {
    // A failed check returns early: the theme goes back to System either way.
    struct ThemeModeReset {
      ~ThemeModeReset() { theme::setMode(theme::Mode::System); }
    } themeModeReset;
    const QString dir = files_.filePath(QStringLiteral("export-png"));
    QVERIFY(QDir().mkpath(dir));
    const QByteArray body(
        "# PNG 导出测试\n\n"
        "> [!NOTE]\n"
        "> 提示卡片与 [[#PNG 导出测试|双链]]。\n\n"
        "- [x] 矢量勾选框\n"
        "- [ ] 未勾选任务\n\n"
        "```rust\nfn main() { println!(\"ok\"); }\n```\n\n"
        "$$\nE = mc^2\n$$\n");
    const QByteArray withFrontMatter = "---\ntitle: 不应导出\n---\n" + body;
    const QString path = dir + "/sample.md";
    QVERIFY(test_helpers::writeBytes(path, withFrontMatter));

    // Light theme PNG (with YAML front matter omitted).
    QColor lightSurface, darkSurface;
    {
      theme::LightScope light;
      lightSurface = theme::surface();
    }
    theme::setMode(theme::Mode::Light);
    exporting::Job lightJob(exporting::Format::Png, QString::fromUtf8(withFrontMatter), path, dir + "/light.png", {});
    QCOMPARE(runExport(&lightJob), QString());
    QImage lightImg(dir + "/light.png");
    QVERIFY(!lightImg.isNull());
    QCOMPARE(lightImg.width(), theme::documentMaxWidth() * 2);
    QVERIFY(lightImg.height() > 200);
    QCOMPARE(lightImg.pixelColor(2, 2), lightSurface);
    // Non-blank content rendered inside the reading column.
    bool lightHasInk = false;
    for (int y = 0; y < lightImg.height() && !lightHasInk; y += 8)
      for (int x = 0; x < lightImg.width(); x += 8)
        if (lightImg.pixelColor(x, y) != lightSurface) { lightHasInk = true; break; }
    QVERIFY(lightHasInk);

    // Same body without YAML front matter produces the exact same image height.
    exporting::Job plainJob(exporting::Format::Png, QString::fromUtf8(body), path, dir + "/plain.png", {});
    QCOMPARE(runExport(&plainJob), QString());
    QImage plainImg(dir + "/plain.png");
    QCOMPARE(plainImg.size(), lightImg.size());

    // Dark theme PNG uses dark surface background.
    theme::setMode(theme::Mode::Dark);
    darkSurface = theme::surface();
    exporting::Job darkJob(exporting::Format::Png, QString::fromUtf8(body), path, dir + "/dark.png", {});
    const QString darkError = runExport(&darkJob);
    theme::setMode(theme::Mode::System);
    QCOMPARE(darkError, QString());
    QImage darkImg(dir + "/dark.png");
    QVERIFY(!darkImg.isNull());
    QCOMPARE(darkImg.size(), lightImg.size());
    QCOMPARE(darkImg.pixelColor(2, 2), darkSurface);
    QVERIFY(darkSurface != lightSurface);

    // Extension & self-overwrite guards.
    exporting::Job badExt(exporting::Format::Png, QString::fromUtf8(body), path, dir + "/bad.jpg", {});
    QVERIFY(runExport(&badExt).contains(QStringLiteral(".png")));
    QVERIFY(!QFileInfo::exists(dir + "/bad.jpg"));
    QCOMPARE(exporting::defaultTarget(path, exporting::Format::Png), QDir(dir).filePath(QStringLiteral("sample.png")));

    // Oversized document fails gracefully before allocating an unbounded PNG and leaves no file behind.
    const QString huge = QStringLiteral("一段测试正文行，用于验证超长文档导出 PNG 的高度上限保护。\n\n").repeated(600);
    exporting::Job hugeJob(exporting::Format::Png, huge, path, dir + "/huge.png", {});
    const QString hugeError = runExport(&hugeJob);
    QVERIFY2(!hugeError.isEmpty(), "expected height-limit refusal for oversized PNG");
    QVERIFY(!QFileInfo::exists(dir + "/huge.png"));

    // The PNG is laid out as the export lays it out: slices of the plan, each
    // as tall as the reading view makes it, 32 px above, 40 px below, 2x.
    theme::setMode(theme::Mode::Light);
    const qreal padX = theme::documentPaddingInline();
    const qreal contentWidth = qMax<qreal>(160, theme::documentMaxWidth() - padX * 2);
    const auto planBlocks = [](const QString& markdown) {
      return bridge::exportPlan(markdown)
          .value(QStringLiteral("plan"))
          .toObject()
          .value(QStringLiteral("blocks"))
          .toArray();
    };
    const auto sliceHeight = [&](const QJsonArray& blocks, qsizetype from, qsizetype to) {
      QJsonArray slice;
      for (qsizetype index = from; index < to; ++index) slice.append(blocks.at(index));
      DocumentView view;
      view.setAttribute(Qt::WA_DontShowOnScreen, true);
      view.setExportWidth(contentWidth);
      view.setPlan(QJsonObject{{QStringLiteral("blocks"), slice}}, path);
      return view.exportHeight();
    };
    const auto pngHeight = [](qreal content) { return qCeil((32.0 + content + 40.0) * 2.0); };
    const auto physY = [](qreal logical) { return int(std::floor((32.0 + logical) * 2.0)); };
    const int midX = int((padX + contentWidth / 2) * 2.0);
    const auto hasInk = [&](const QImage& image, int fromY, int toY) {
      for (int y = fromY; y < toY; y += 4)
        for (int x = 0; x < image.width(); x += 4)
          if (image.pixelColor(x, y) != lightSurface) return true;
      return false;
    };

    // A callout that ends the document keeps its bottom edge and corners: its
    // box ends 12.4 px below the last line, past the old 8 px bleed.
    const QString tailMarkdown = QStringLiteral("# 末尾卡片\n\n正文。\n\n> [!NOTE]\n> 以提示卡片结尾。\n");
    const QJsonArray tailBlocks = planBlocks(tailMarkdown);
    QVERIFY(!tailBlocks.isEmpty());
    const qreal tailHeight = sliceHeight(tailBlocks, 0, tailBlocks.size());
    exporting::Job tailJob(exporting::Format::Png, tailMarkdown, path, dir + "/tail.png", {});
    QCOMPARE(runExport(&tailJob), QString());
    QImage tailImg(dir + "/tail.png");
    QVERIFY(!tailImg.isNull());
    QCOMPARE(tailImg.height(), pngHeight(tailHeight));
    for (const qreal below : {9.0, 11.0}) {
      QVERIFY2(tailImg.pixelColor(midX, physY(tailHeight + below)) != lightSurface,
               qPrintable(QStringLiteral("callout cut off %1 px below the last line").arg(below)));
    }
    QCOMPARE(tailImg.pixelColor(midX, physY(tailHeight + 15.0)), lightSurface);

    // More than one slice (160 blocks each), with a callout closing the first
    // slice and another closing the document: the next slice's band must not
    // cover the first callout's bottom edge.
    QString chunked;
    for (int index = 1; index <= 159; ++index) chunked += QStringLiteral("第 %1 段。\n\n").arg(index);
    chunked += QStringLiteral("> [!TIP]\n> 分片边界的提示卡片。\n\n");
    for (int index = 1; index <= 20; ++index) chunked += QStringLiteral("尾部第 %1 段。\n\n").arg(index);
    chunked += QStringLiteral("> [!NOTE]\n> 文档末尾的提示卡片。\n");
    const QJsonArray chunkBlocks = planBlocks(chunked);
    QCOMPARE(chunkBlocks.size(), qsizetype(181));
    QVERIFY(chunkBlocks.at(159).toObject().value(QStringLiteral("source")).toString().startsWith(QStringLiteral("> [!TIP]")));
    const qreal firstHeight = sliceHeight(chunkBlocks, 0, 160);
    const qreal total = firstHeight + 16.0 + sliceHeight(chunkBlocks, 160, chunkBlocks.size());
    QVERIFY(pngHeight(total) <= 32768);
    exporting::Job chunkJob(exporting::Format::Png, chunked, path, dir + "/chunks.png", {});
    QCOMPARE(runExport(&chunkJob), QString());
    QImage chunkImg(dir + "/chunks.png");
    QVERIFY(!chunkImg.isNull());
    QCOMPARE(chunkImg.width(), theme::documentMaxWidth() * 2);
    QCOMPARE(chunkImg.height(), pngHeight(total));
    QVERIFY(!chunkImg.hasAlphaChannel());
    QCOMPARE(chunkImg.pixelColor(2, 2), lightSurface);
    QVERIFY(hasInk(chunkImg, 0, chunkImg.height() / 4));
    QVERIFY(hasInk(chunkImg, chunkImg.height() * 3 / 4, chunkImg.height()));
    QVERIFY2(chunkImg.pixelColor(midX, physY(firstHeight + 10.0)) != lightSurface,
             "the first slice's closing callout was covered by the next slice");
    QVERIFY2(chunkImg.pixelColor(midX, physY(total + 10.0)) != lightSurface,
             "the document's closing callout was cut off");
  }

  void mathEditorEscCancelsWithoutClosingSearchAndActionsFlushEdits() {
    const QString path = fixture("公式 $x^2$ 结尾\n");
    MainWindow w;
    show(w, path);
    auto* view = doc(w);
    auto* search = w.findChild<SearchPanel*>();
    QVERIFY(view && search);
    const auto mathPos = [view] { return view->document()->toPlainText().indexOf(QChar::ObjectReplacementCharacter); };
    QVERIFY(mathPos() >= 0);

    // Esc inside the inline math editor cancels the formula edit and leaves Search open.
    w.openSearchPanel(false);
    QTRY_VERIFY(search->isVisible());
    QVERIFY(view->editMathAt(mathPos()));
    QVERIFY(view->mathEditorOpen());
    view->setMathEditorText(QStringLiteral("y^3"));
    auto* mathInput = view->findChild<QPlainTextEdit*>();
    QVERIFY(mathInput);
    QTest::keyClick(mathInput, Qt::Key_Escape);
    QTRY_VERIFY(!view->mathEditorOpen());
    QVERIFY(search->isVisible());
    QCOMPARE(QString::fromUtf8(read(path)), QStringLiteral("公式 $x^2$ 结尾\n"));
    // Switching to Source confirms the cancelled edit was not committed.
    QTest::keyClick(&w, Qt::Key_F6);
    waitIdle(w);
    auto* source = w.findChild<SourceView*>();
    QVERIFY(source);
    QCOMPARE(source->toPlainText(), QStringLiteral("公式 $x^2$ 结尾\n"));

    // Back in Document mode: switching mode while the math editor is still open flushes it.
    QTest::keyClick(&w, Qt::Key_F6);
    waitIdle(w);
    QVERIFY(view->editMathAt(mathPos()));
    QVERIFY(view->mathEditorOpen());
    view->setMathEditorText(QStringLiteral("a+b"));
    QTest::keyClick(view->findChild<QPlainTextEdit*>(), Qt::Key_F6);
    waitIdle(w);
    QVERIFY(!view->mathEditorOpen());
    QCOMPARE(source->toPlainText(), QStringLiteral("公式 $a+b$ 结尾\n"));

    // Saving while the math editor is open flushes the new formula to disk.
    QTest::keyClick(&w, Qt::Key_F6);
    waitIdle(w);
    QVERIFY(view->editMathAt(mathPos()));
    QVERIFY(view->mathEditorOpen());
    view->setMathEditorText(QStringLiteral("c^2"));
    QTest::keyClick(view->findChild<QPlainTextEdit*>(), Qt::Key_S, Qt::ControlModifier);
    QTRY_COMPARE(QString::fromUtf8(read(path)), QStringLiteral("公式 $c^2$ 结尾\n"));
    QVERIFY(!view->mathEditorOpen());
  }

  void previousAfterReplacingLastMatch() {
    for (bool inSource : {false, true}) {
      MainWindow w;
      show(w, fixture("apple apple apple\n"));
      if (inSource) { w.showSourceMode(); waitIdle(w); }
      w.openSearchPanel(true);
      auto* panel = w.findChild<SearchPanel*>();
      const auto fields = panel->findChildren<QLineEdit*>();
      fields.at(0)->setText("apple");
      fields.at(1)->setText("orange");
      QTest::keyClick(fields.at(0), Qt::Key_F3, Qt::ShiftModifier);
      emit panel->replaceRequested();
      QTest::keyClick(fields.at(0), Qt::Key_F3, Qt::ShiftModifier);
      if (inSource) QCOMPARE(source(w)->textCursor().selectionStart(), 6);
      else QCOMPARE(doc(w)->searchActiveIndex(), 1);
    }
  }

  void findNextAndPreviousWithF3RespectCustomShortcutsAndIme() {
    const auto restoreShortcuts = qScopeGuard([] { shortcuts::setOverrides({}); });
    const QByteArray original("alpha one\n\nalpha two\n\nalpha three\n");
    const QString path = fixture(original);
    MainWindow w;
    show(w, path);
    auto* search = w.findChild<SearchPanel*>();
    QVERIFY(search);
    const auto fields = search->findChildren<QLineEdit*>();
    QCOMPARE(fields.size(), 2);
    QLineEdit* query = fields[0];
    QLineEdit* replace = fields[1];
    const auto counterText = [search]() -> QString {
      for (QLabel* label : search->findChildren<QLabel*>())
        if (label->text().contains(QStringLiteral(" / "))) return label->text();
      return QString();
    };

    // Document mode: F3 / Shift+F3 work from search input, replace input, and document view.
    w.openSearchPanel(false);
    QTRY_VERIFY(search->isVisible());
    query->setText(QStringLiteral("alpha"));
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    query->setFocus();
    QTest::keyClick(query, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(query, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    w.openSearchPanel(true);
    replace->setFocus();
    QTest::keyClick(replace, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));

    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    // Closed search bar with a retained query reopens cleanly on F3 / Shift+F3.
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    // Source mode: F3 / Shift+F3 cycle matches from search input and source editor.
    mode(w, 1);
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    query->setFocus();
    QTest::keyClick(query, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QCOMPARE(source(w)->textCursor().selectedText(), QStringLiteral("alpha"));
    source(w)->setFocus();
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));
    QTest::keyClick(source(w), Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    // Active IME composition suppresses F3 in both source editor and search input.
    // Qt replaces an active selection when a preedit begins.
    auto caret = source(w)->textCursor();
    caret.clearSelection();
    source(w)->setTextCursor(caret);
    test_helpers::sendPreedit(source(w), QStringLiteral("ni"), {}, true);
    QVERIFY(source(w)->isComposing());
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));
    test_helpers::cancelIme(source(w), true);
    QVERIFY(!source(w)->isComposing());
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    query->setFocus();
    test_helpers::sendPreedit(query, QStringLiteral("ni"), {}, true);
    QVERIFY(search->isComposing());
    QTest::keyClick(query, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));
    test_helpers::cancelIme(query, true);
    QVERIFY(!search->isComposing());
    QTest::keyClick(query, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));

    // Custom shortcuts (both non-window format actions and window actions) win over F3 / Shift+F3.
    mode(w, 0);
    // The document view retains its last active match across a mode switch.
    QTRY_COMPARE(counterText(), QStringLiteral("3 / 3"));
    shortcuts::setOverrides({{shortcuts::id(shortcuts::Action::Bold), QStringLiteral("F3")}});
    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    shortcuts::setOverrides({{shortcuts::id(shortcuts::Action::ToggleMode), QStringLiteral("Shift+F3")}});
    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    waitIdle(w);
    QVERIFY(source(w)->isVisible());
    shortcuts::setOverrides({});
    QCOMPARE(read(path), original);
  }

  void findResumeAfterCloseInDocumentAndSourceModes() {
    const auto restoreShortcuts = qScopeGuard([] { shortcuts::setOverrides({}); });
    const QByteArray original("alpha one\n\nalpha two\n\nalpha three\n");
    const QString path = fixture(original);
    const QString otherPath = fixture(QByteArrayLiteral("alpha a\n\nalpha b\n"));
    MainWindow w;
    show(w, path);
    auto* search = w.findChild<SearchPanel*>();
    QVERIFY(search);
    const auto fields = search->findChildren<QLineEdit*>();
    QCOMPARE(fields.size(), 2);
    QLineEdit* query = fields[0];
    QLineEdit* replace = fields[1];
    const auto counterText = [search]() -> QString {
      for (QLabel* label : search->findChildren<QLabel*>())
        if (label->text().contains(QStringLiteral(" / "))) return label->text();
      return QString();
    };

    // Document mode: 2/3 -> Esc (editor / search box / replace box / closed signal) -> F3 / Shift+F3.
    w.openSearchPanel(false);
    QTRY_VERIFY(search->isVisible());
    query->setText(QStringLiteral("alpha"));
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));

    // Esc in editor, then F3 -> 3/3, Esc -> F3 -> 1/3 (wrap), Esc -> Shift+F3 -> 3/3, Esc -> Shift+F3 -> 2/3.
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));

    // Esc inside SearchPanel query input (emits SearchPanel::closed()).
    query->setFocus();
    QTest::keyClick(query, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    // Esc inside replace input and direct SearchPanel::closed().
    // Expanding replace keeps the active match. Wrap to the first match.
    QTest::keyClick(doc(w), Qt::Key_F3);
    w.openSearchPanel(true);
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    replace->setFocus();
    QTest::keyClick(replace, Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(replace, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    emit search->closed();
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    // No-result query closes and reopens cleanly without crashing.
    query->setText(QStringLiteral("missing-token"));
    QTRY_COMPARE(counterText(), QStringLiteral("0 / 0"));
    QTest::keyClick(query, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("0 / 0"));
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(doc(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("0 / 0"));

    // Query change while closed invalidates the saved index (even if restored).
    query->setText(QStringLiteral("alpha"));
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    query->setText(QStringLiteral("beta"));
    query->setText(QStringLiteral("alpha"));
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    // Mode switch while closed must not reuse the previous mode's index.
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    mode(w, 1);
    source(w)->setFocus();
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    // Source mode: 2/3 -> Esc (editor / search box / closed signal) -> F3 / Shift+F3.
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(source(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));
    QCOMPARE(source(w)->textCursor().selectedText(), QStringLiteral("alpha"));

    QTest::keyClick(source(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    QTest::keyClick(source(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("3 / 3"));

    query->setFocus();
    QTest::keyClick(query, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(query, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    // Source mode round-trip mode switch while closed also resets instead of reusing old index.
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QTest::keyClick(source(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    mode(w, 0);
    mode(w, 1);
    source(w)->setFocus();
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 3"));

    // Source mode no-result query closes and reopens cleanly without crashing.
    query->setText(QStringLiteral("missing-source-token"));
    QTRY_COMPARE(counterText(), QStringLiteral("0 / 0"));
    QTest::keyClick(query, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("0 / 0"));
    QTest::keyClick(source(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClick(source(w), Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("0 / 0"));

    // Source mode document edit while closed prevents using stale index.
    query->setText(QStringLiteral("alpha"));
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 3"));
    QTest::keyClick(source(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 3"));
    QCOMPARE(source(w)->textCursor().selectedText(), QStringLiteral("alpha"));
    emit search->closed();
    QTRY_VERIFY(!search->isVisible());
    QTest::keyClicks(source(w), QStringLiteral("X"));
    QTest::keyClick(source(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QCOMPARE(counterText(), QStringLiteral("1 / 2"));

    // Opening another document clears any saved search resume state.
    QTest::keyClick(source(w), Qt::Key_Z, Qt::ControlModifier);
    QTRY_COMPARE(source(w)->markdown(), QString::fromUtf8(original));
    mode(w, 0);
    w.openPath(otherPath);
    waitIdle(w);
    QTest::keyClick(doc(w), Qt::Key_F3);
    QVERIFY(!search->isVisible());
    w.openSearchPanel(false);
    QTRY_VERIFY(search->isVisible());
    query->setText(QStringLiteral("alpha"));
    QTRY_COMPARE(counterText(), QStringLiteral("1 / 2"));
    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), QStringLiteral("2 / 2"));
    QTest::keyClick(doc(w), Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    // Document mode edit while closed prevents using stale index.
    QTest::keyClicks(doc(w), QStringLiteral("X"));
    QTest::keyClick(doc(w), Qt::Key_F3);
    QTRY_VERIFY(search->isVisible());
    QVERIFY(counterText().startsWith(QStringLiteral("1 / ")));

    // Verify custom shortcut and IME remain respected after reopening.
    shortcuts::setOverrides({{shortcuts::id(shortcuts::Action::Bold), QStringLiteral("F3")}});
    const QString beforeShortcut = counterText();
    doc(w)->setFocus();
    QTest::keyClick(doc(w), Qt::Key_F3);
    QCOMPARE(counterText(), beforeShortcut);
    shortcuts::setOverrides({});

    query->setFocus();
    test_helpers::sendPreedit(query, QStringLiteral("ni"), {}, true);
    QVERIFY(search->isComposing());
    QTest::keyClick(query, Qt::Key_Escape);
    QVERIFY(search->isVisible());
    test_helpers::cancelIme(query, true);
    QVERIFY(!search->isComposing());

    QCOMPARE(read(path), original);
  }

  void exportStatusClickOpensExportFolderOnlyWhileActive() {
    QList<QUrl> opened;
    setUrlOpenerForTesting([&opened](const QUrl& url) { opened << url; return true; });
    const auto restore = qScopeGuard([] { setUrlOpenerForTesting({}); });

    const QString dir = files_.filePath(QStringLiteral("export-click"));
    const QString outDir = dir + QStringLiteral("/exports");
    QVERIFY(QDir().mkpath(outDir));
    const QString notePath = dir + QStringLiteral("/note.md");
    const QString otherPath = dir + QStringLiteral("/other.md");
    const QString warnPath = dir + QStringLiteral("/warn.md");
    QVERIFY(test_helpers::writeBytes(notePath, QByteArrayLiteral("# Note\n\nBody\n")));
    QVERIFY(test_helpers::writeBytes(otherPath, QByteArrayLiteral("# Other\n\n[[note]]\n")));
    QVERIFY(test_helpers::writeBytes(warnPath, QByteArrayLiteral("# Warn\n\n![missing](missing.png)\n")));

    MainWindow w;
    w.resize(960, 700);
    w.openFolder(dir);
    show(w, notePath);
    auto* toolbar = w.findChild<Toolbar*>();
    QVERIFY(toolbar);
    auto* statusLabel = toolbar->findChild<QLabel*>(QStringLiteral("documentStatusLabel"));
    QVERIFY(statusLabel);
    QLabel* nameLabel = nullptr;
    for (QLabel* label : statusLabel->parentWidget()->findChildren<QLabel*>()) {
      if (label != statusLabel) { nameLabel = label; break; }
    }
    QVERIFY(nameLabel);
    QTRY_VERIFY_WITH_TIMEOUT(toolbar->backlinksButton()->isVisible(), 3000);
    const QString initialName = nameLabel->text();
    const QString initialBacklinks = toolbar->backlinksButton()->text();

    // Not clickable before export.
    QCOMPARE(statusLabel->cursor().shape(), Qt::ArrowCursor);
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QVERIFY(opened.isEmpty());

    // Clean export: clickable, hover underlined, hint tooltip, preserves name and backlinks.
    exporting::Job* cleanJob = w.exportTo(0, outDir + QStringLiteral("/note.html"));
    QVERIFY(cleanJob);
    QCOMPARE(runExport(cleanJob), QString());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::PointingHandCursor, 3000);
    QCOMPARE(nameLabel->text(), initialName);
    QVERIFY(toolbar->backlinksButton()->isVisible());
    QCOMPARE(toolbar->backlinksButton()->text(), initialBacklinks);
    QVERIFY(statusLabel->toolTip().contains(ui::tr("点击打开所在文件夹")));
    QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
    QCoreApplication::sendEvent(statusLabel, &enter);
    QVERIFY(statusLabel->font().underline());
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(statusLabel, &leave);
    QVERIFY(!statusLabel->font().underline());
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(opened.first(), QUrl::fromLocalFile(QFileInfo(outDir).absoluteFilePath()));

    // Skipped-image export keeps the exact reasons tooltip while staying clickable.
    w.openPath(warnPath);
    waitIdle(w);
    exporting::Job* warnJob = w.exportTo(0, outDir + QStringLiteral("/warn.html"));
    QVERIFY(warnJob);
    QCOMPARE(runExport(warnJob), QString());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::PointingHandCursor, 3000);
    QVERIFY(statusLabel->toolTip().contains(QStringLiteral("../")));
    opened.clear();
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(opened.first(), QUrl::fromLocalFile(QFileInfo(outDir).absoluteFilePath()));

    // Failed export clears clickability and does not open any stale folder.
    exporting::Job* badJob = w.exportTo(0, notePath + QStringLiteral("/bad.html"));
    QVERIFY(badJob);
    QVERIFY(!runExport(badJob).isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::ArrowCursor, 3000);
    opened.clear();
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QVERIFY(opened.isEmpty());

    // Switching tabs clears an active export confirmation and its click target.
    exporting::Job* switchJob = w.exportTo(0, outDir + QStringLiteral("/switch.html"));
    QVERIFY(switchJob);
    QCOMPARE(runExport(switchJob), QString());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::PointingHandCursor, 3000);
    w.openPathInNewTab(otherPath);
    waitIdle(w);
    QCOMPARE(statusLabel->cursor().shape(), Qt::ArrowCursor);
    opened.clear();
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QVERIFY(opened.isEmpty());

    // Deleted export folder shows an error instead of launching the opener.
    const QString goneDir = dir + QStringLiteral("/gone-exports");
    QVERIFY(QDir().mkpath(goneDir));
    exporting::Job* goneJob = w.exportTo(0, goneDir + QStringLiteral("/gone.html"));
    QVERIFY(goneJob);
    QCOMPARE(runExport(goneJob), QString());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::PointingHandCursor, 3000);
    QVERIFY(QDir(goneDir).removeRecursively());
    const int dialogsBefore = dialogs_;
    opened.clear();
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QVERIFY(opened.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(dialogs_ > dialogsBefore, 2000);

    // Expiration clears clickability, tooltip, and opener action.
    exporting::Job* expireJob = w.exportTo(0, outDir + QStringLiteral("/expire.html"));
    QVERIFY(expireJob);
    QCOMPARE(runExport(expireJob), QString());
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::PointingHandCursor, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(statusLabel->cursor().shape(), Qt::ArrowCursor, 6000);
    QVERIFY(statusLabel->toolTip().isEmpty());
    opened.clear();
    QTest::mouseClick(statusLabel, Qt::LeftButton);
    QVERIFY(opened.isEmpty());
  }
};
QTEST_MAIN(NativeRegressions)
#include "regressions.moc"
