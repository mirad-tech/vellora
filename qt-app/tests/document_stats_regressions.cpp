#include <QtTest>
#include <QtWidgets>
#include <QScopeGuard>
#include <memory>

#include "chrome.h"
#include "document_stats.h"
#include "document_view.h"
#include "main_window.h"
#include "source_view.h"
#include "test_helpers.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"

class DocumentStatsRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  std::unique_ptr<test_helpers::ScopedIsolatedSettings> settings_;
  int fileIndex_ = 0;

  QString writeFixture(const QString& name, const QByteArray& bytes) {
    const QString path = files_.filePath(QStringLiteral("doc_%1_%2").arg(++fileIndex_).arg(name));
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write failed");
    return path;
  }

  static Toolbar* toolbar(MainWindow& w) { return w.findChild<Toolbar*>(); }

  static bool waitForStats(MainWindow& w) {
    return QTest::qWaitFor([&] { return w.statsPopup() && w.statsPopup()->isVisible(); }, 2000);
  }

  static QLabel* statusLabel(MainWindow& w) {
    Toolbar* bar = toolbar(w);
    if (!bar) return nullptr;
    for (QLabel* label : bar->findChildren<QLabel*>()) {
      if (label != bar->nameLabel()) return label;
    }
    return nullptr;
  }

  static bool triggerContextStats(QWidget* target, const QPoint& pos) {
    bool triggered = false;
    QTimer::singleShot(50, target, [&] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      if (!menu) return;
      for (QAction* action : menu->actions()) {
        if (action->text() == ui::tr("文档统计")) {
          action->trigger();
          triggered = true;
          break;
        }
      }
      if (menu->isVisible()) menu->close();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, target->mapToGlobal(pos));
    QCoreApplication::sendEvent(target, &event);
    QCoreApplication::processEvents();
    return triggered;
  }

  static QLabel* labelByName(QWidget* root, const char* objectName) {
    return root ? root->findChild<QLabel*>(QLatin1String(objectName)) : nullptr;
  }

 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid());
    settings_ = std::make_unique<test_helpers::ScopedIsolatedSettings>();
    QVERIFY(settings_->isValid());
    QApplication::setQuitOnLastWindowClosed(false);
    test_helpers::installAppUiStyle();
    qApp->setProperty("velloraTestSurfaceMotion", false);
  }

  void cleanupTestCase() {
    ui_language::apply(*qApp, ui_language::Language::Chinese);
    test_helpers::resetTestColorScheme();
    qApp->setProperty("velloraTestSurfaceMotion", QVariant());
  }

  void countsExcludeFrontMatterCodeMathHtmlAndSyntax() {
    const QString md = QStringLiteral(
        "---\n"
        "title: Fake Heading\n"
        "tags: [one, two]\n"
        "---\n"
        "\n"
        "# 主标题\n"
        "\n"
        "副标题\n"
        "===\n"
        "\n"
        "你好 **he**llo don't well-known Qt6 2026 `inline - [x] # fake`.\n"
        "\n"
        "```markdown\n"
        "# fake heading in fence\n"
        "- [x] fake done task\n"
        "- [ ] fake open task\n"
        "fake English words\n"
        "```\n"
        "\n"
        "    # indented fake heading\n"
        "    - [x] indented fake task\n"
        "\n"
        "$$\n"
        "# tex not heading\n"
        "x = 1\n"
        "$$\n"
        "\n"
        "<!-- <h2>hidden html</h2> - [x] hidden task -->\n"
        "\n"
        "<div><script>var ignored = 1;</script><h3>HTML标题</h3></div>\n"
        "\n"
        "> ## 引用标题\n"
        ">\n"
        "> - [x] 已完成任务\n"
        "> - [ ] 未完成任务\n"
        ">   - [x] 嵌套完成\n"
        "\n"
        "- 普通列表\n");

    const doc_stats::DocumentStats stats = doc_stats::calculateDocumentStats(md);
    QVERIFY(stats.parsedWithPlan);
    QCOMPARE(stats.fileBytes, md.toUtf8().size());

    // Headings: 主标题, 副标题, HTML标题, 引用标题 (4 real headings).
    QCOMPARE(stats.headingCount, 4);

    // Tasks: 已完成任务 (done), 未完成任务 (open), 嵌套完成 (done) => 2 / 3.
    QCOMPARE(stats.tasksDone, 2);
    QCOMPARE(stats.tasksTotal, 3);

    // CJK ideographs:
    // 主标题(3) + 副标题(3) + 你好(2) + 标题(2) + 引用标题(4) +
    // 已完成任务(5) + 未完成任务(5) + 嵌套完成(4) + 普通列表(4) = 32.
    QCOMPARE(stats.cjkChars, 32);

    // English words (Latin letter required, inline code/code/math/HTML script excluded):
    // hello, don't, well-known, Qt6, HTML => 5. (2026 excluded.)
    QCOMPARE(stats.englishWords, 5);
    QVERIFY(!stats.hasSelection);
  }

  void readingTimeThresholdsAndFormatting() {
    QCOMPARE(doc_stats::formatReadingTime(0.0, 0, 0), ui::tr("0 分钟"));
    QCOMPARE(doc_stats::formatReadingTime(0.2, 10, 5), ui::tr("不足 1 分钟"));
    const double mixed = doc_stats::estimateReadingMinutes(300, 200);
    QVERIFY(qFuzzyCompare(mixed, 2.0));
    QCOMPARE(doc_stats::formatReadingTime(mixed, 300, 200), ui::tr("约 %n 分钟", 2));
    // One byte-size formatter for the statistics, history and image tools:
    // the statistics keep two decimals below 10 KB.
    QCOMPARE(ui::formatByteSize(512, true), QStringLiteral("512 B"));
    QCOMPARE(ui::formatByteSize(1536, true), QStringLiteral("1.50 KB"));
    QCOMPARE(ui::formatByteSize(20 * 1024 + 512, true), QStringLiteral("20.5 KB"));
    QCOMPARE(ui::formatByteSize(0), QStringLiteral("0 B"));
    QCOMPARE(ui::formatByteSize(1536), QStringLiteral("1.5 KB"));
    QCOMPARE(ui::formatByteSize(3 * 1024 * 1024 + 256 * 1024), QStringLiteral("3.25 MB"));
    QCOMPARE(ui::formatByteSize(-1536), QStringLiteral("-1.5 KB"));
  }

  void filenameClickOpensTogglesAndIgnoresStatusOrDrag() {
    MainWindow w;
    w.resize(820, 720);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    Toolbar* bar = toolbar(w);
    QVERIFY(bar);
    QLabel* name = bar->nameLabel();
    QVERIFY(name);

    // No open document: clicking the filename does not open stats.
    QTest::mouseClick(name, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(!w.statsPopup());

    const QString path = writeFixture(QStringLiteral("entry.md"), "# 标题\n\n你好 world\n");
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);

    // Clicking the status label does not open stats.
    QLabel* status = statusLabel(w);
    QVERIFY(status);
    QTest::mouseClick(status, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(!w.statsPopup());

    // A drag gesture exceeding startDragDistance does not open stats.
    const QPoint start(qMin(4, name->width() / 2), name->height() / 2);
    const QPoint draggedGlobal = name->mapToGlobal(start) + QPoint(QApplication::startDragDistance() + 12, 0);
    QMouseEvent press(QEvent::MouseButtonPress, start, name->mapToGlobal(start),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, name->mapFromGlobal(draggedGlobal), draggedGlobal,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, start, name->mapToGlobal(start),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(name, &press);
    QCoreApplication::sendEvent(name, &move);
    QCoreApplication::sendEvent(name, &release);
    QCoreApplication::processEvents();
    QVERIFY(!w.statsPopup());

    // Clicking the filename opens the popup.
    QTest::mouseClick(name, Qt::LeftButton);
    QVERIFY(waitForStats(w));
    QCOMPARE(w.statsPopup()->stats().headingCount, 1);
    QCOMPARE(w.statsPopup()->stats().cjkChars, 4);
    QCOMPARE(w.statsPopup()->stats().englishWords, 1);
    QVERIFY(!w.statsPopup()->stats().hasSelection);
    QVERIFY(labelByName(w.statsPopup(), "statsSizeValue")->isVisible());
    QVERIFY(!labelByName(w.statsPopup(), "statsSelectionCharsValue")->isVisible());
    QVERIFY(!labelByName(w.statsPopup(), "statsMethodologyLabel"));

    // Clicking the filename again closes it without immediately reopening.
    QTest::mouseClick(name, Qt::LeftButton);
    QVERIFY(QTest::qWaitFor([&] { return !w.statsPopup()->isVisible(); }, 2000));
    QTest::qWait(50);
    QVERIFY(!w.statsPopup()->isVisible());
  }

  void contextMenuDocumentModePreservesSelectionAndShowsSelectionStats() {
    const QString path = writeFixture(
        QStringLiteral("doc-sel.md"), "# 文档\n\n第一段包含你好世界 hello world。\n\n- [x] 完成\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    DocumentView* doc = w.currentDocumentView();
    QVERIFY(doc);
    QVERIFY(doc->revealText(QStringLiteral("你好世界 hello")));
    const auto beforeSelection = doc->selectionState();
    const QString beforeText = doc->selectedText();
    QVERIFY(!beforeText.isEmpty());

    QVERIFY(triggerContextStats(doc->viewport(), doc->viewport()->rect().center()));
    QVERIFY(waitForStats(w));

    // Selection is preserved verbatim.
    QCOMPARE(doc->selectionState(), beforeSelection);
    QCOMPARE(doc->selectedText(), beforeText);

    // Selection statistics are visible and accurate.
    QVERIFY(w.statsPopup()->stats().hasSelection);
    QCOMPARE(w.statsPopup()->stats().selection.cjkChars, 4);
    QCOMPARE(w.statsPopup()->stats().selection.englishWords, 1);
    QVERIFY(w.statsPopup()->findChild<QWidget*>(QStringLiteral("statsSelectionSection"))->isVisible());
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionCjkValue")->text(), QStringLiteral("4"));
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionWordsValue")->text(), QStringLiteral("1"));
    w.statsPopup()->dismiss();
  }

  void documentModeSelectAllTwoParagraphsAndPartialCrossParagraph() {
    const QString path = writeFixture(
        QStringLiteral("doc-multi-para.md"), "第一段你好 hello\n\n第二段世界 world\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    DocumentView* doc = w.currentDocumentView();
    QVERIFY(doc);
    doc->setFocus();
    QCoreApplication::processEvents();

    // Ctrl+A across two plain paragraphs: search-oriented selectedText() stays empty,
    // while document statistics count both paragraphs without mutating state.
    QTest::keyClick(doc, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QVERIFY(doc->selectedText().isEmpty());
    QCOMPARE(doc->selectedStatsText(), QStringLiteral("第一段你好 hello\n第二段世界 world"));

    const auto selectAllState = doc->selectionState();
    const auto selectAllPending = doc->pendingEdits();
    const bool selectAllUndo = doc->document()->isUndoAvailable();
    const bool selectAllRedo = doc->document()->isRedoAvailable();

    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    QCOMPARE(doc->selectionState(), selectAllState);
    QCOMPARE(doc->pendingEdits(), selectAllPending);
    QCOMPARE(doc->document()->isUndoAvailable(), selectAllUndo);
    QCOMPARE(doc->document()->isRedoAvailable(), selectAllRedo);

    const auto& allStats = w.statsPopup()->stats();
    QVERIFY(allStats.hasSelection);
    QCOMPARE(allStats.selection.cjkChars, 10);
    QCOMPARE(allStats.selection.englishWords, 2);
    QCOMPARE(allStats.selection.chars, 22);
    QCOMPARE(labelByName(w.statsPopup(), "statsTitleLabel")->text(), ui::tr("选区统计"));
    QVERIFY(!labelByName(w.statsPopup(), "statsSizeValue")->isVisible());
    QVERIFY(!labelByName(w.statsPopup(), "statsCjkValue")->isVisible());
    QVERIFY(w.statsPopup()->findChild<QWidget*>(QStringLiteral("statsSelectionSection"))->isVisible());
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionCjkValue")->text(), QStringLiteral("10"));
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionWordsValue")->text(), QStringLiteral("2"));
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionCharsValue")->text(), QStringLiteral("22"));
    w.statsPopup()->dismiss();

    // Partial cross-paragraph selection containing both Chinese and English.
    const QString plain = doc->document()->toPlainText();
    const int partialStart = int(plain.indexOf(QStringLiteral("你好 hello")));
    const int partialEnd = int(plain.indexOf(QStringLiteral("第二段")) + QStringLiteral("第二段").size());
    QVERIFY(partialStart >= 0);
    QVERIFY(partialEnd > partialStart);
    doc->restoreSelectionState({partialStart, partialEnd});
    QCoreApplication::processEvents();
    QVERIFY(doc->selectedText().isEmpty());
    QCOMPARE(doc->selectedStatsText(), QStringLiteral("你好 hello\n第二段"));

    const auto partialState = doc->selectionState();
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    QCOMPARE(doc->selectionState(), partialState);
    QCOMPARE(doc->pendingEdits(), selectAllPending);
    QCOMPARE(doc->document()->isUndoAvailable(), selectAllUndo);
    QCOMPARE(doc->document()->isRedoAvailable(), selectAllRedo);

    const auto& partialStats = w.statsPopup()->stats();
    QVERIFY(partialStats.hasSelection);
    QCOMPARE(partialStats.selection.cjkChars, 5);
    QCOMPARE(partialStats.selection.englishWords, 1);
    QCOMPARE(partialStats.selection.chars, 11);
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionCjkValue")->text(), QStringLiteral("5"));
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionWordsValue")->text(), QStringLiteral("1"));
    QCOMPARE(labelByName(w.statsPopup(), "statsSelectionCharsValue")->text(), QStringLiteral("11"));
    w.statsPopup()->dismiss();

    // Existing single-paragraph behavior stays intact for both selectedText() and stats.
    QVERIFY(doc->revealText(QStringLiteral("你好 hello")));
    QCOMPARE(doc->selectedText(), QStringLiteral("你好 hello"));
    QCOMPARE(doc->selectedStatsText(), QStringLiteral("你好 hello"));
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    QVERIFY(w.statsPopup()->stats().hasSelection);
    QCOMPARE(w.statsPopup()->stats().selection.cjkChars, 2);
    QCOMPARE(w.statsPopup()->stats().selection.englishWords, 1);
    QCOMPARE(w.statsPopup()->stats().selection.chars, 8);
    w.statsPopup()->dismiss();
  }

  void documentModeCrossLineBreakAndMixedObjectsExcludedFromStatsSelection() {
    const QString path = writeFixture(
        QStringLiteral("doc-mixed-sel.md"),
        "---\n"
        "title: Ignore\n"
        "---\n"
        "\n"
        "前缀 `skip` **he**llo $x+1$ 后缀\n"
        "第二行 world\n"
        "\n"
        "```txt\n"
        "ignored code\n"
        "```\n"
        "\n"
        "---\n"
        "\n"
        "- [x] 任务完成\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    DocumentView* doc = w.currentDocumentView();
    QVERIFY(doc);
    doc->setFocus();
    QCoreApplication::processEvents();

    QTest::keyClick(doc, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QVERIFY(doc->selectedText().isEmpty());
    const QString extracted = doc->selectedStatsText();
    QVERIFY(!extracted.isEmpty());
    QVERIFY(!extracted.contains(QChar::ObjectReplacementCharacter));
    QVERIFY(!extracted.contains(QChar(0x200B)));
    QVERIFY(!extracted.contains(QStringLiteral("Ignore")));
    QVERIFY(!extracted.contains(QStringLiteral("skip")));
    QVERIFY(!extracted.contains(QStringLiteral("ignored")));

    const auto beforeSelection = doc->selectionState();
    const auto beforePending = doc->pendingEdits();
    const bool beforeUndo = doc->document()->isUndoAvailable();
    const bool beforeRedo = doc->document()->isRedoAvailable();

    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    QCOMPARE(doc->selectionState(), beforeSelection);
    QCOMPARE(doc->pendingEdits(), beforePending);
    QCOMPARE(doc->document()->isUndoAvailable(), beforeUndo);
    QCOMPARE(doc->document()->isRedoAvailable(), beforeRedo);

    const auto& stats = w.statsPopup()->stats();
    QVERIFY(stats.hasSelection);
    QCOMPARE(stats.selection.cjkChars, 11);
    QCOMPARE(stats.selection.englishWords, 2);
    QCOMPARE(stats.selection.chars, 26);
    w.statsPopup()->dismiss();

    const QTextCursor code = doc->document()->find(QStringLiteral("ignored code"));
    QVERIFY(!code.isNull());
    doc->restoreSelectionState({code.selectionStart(), code.selectionEnd()});
    w.openDocumentStats();
    QVERIFY(w.statsPopup()->stats().hasSelection);
    QCOMPARE(w.statsPopup()->stats().selection.englishWords, 2);
    QVERIFY(!labelByName(w.statsPopup(), "statsTasksValue")->isVisible());
    w.statsPopup()->dismiss();
  }

  void codeSelectionIsLiteralInBothModes() {
    const QString code = QStringLiteral("sample example `literal` 代码");
    const QString fenced = QStringLiteral("```txt\n") + code + QStringLiteral("\n```");
    const QString path = writeFixture(QStringLiteral("stats-code.md"), ("Introduction\n\n" + fenced + "\n").toUtf8());
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    auto verify = [&] {
      w.openDocumentStats();
      QVERIFY(w.statsPopup() && w.statsPopup()->isVisible());
      const auto& stats = w.statsPopup()->stats();
      QVERIFY(stats.hasSelection);
      QCOMPARE(stats.selection.cjkChars, 2);
      QCOMPARE(stats.selection.englishWords, 3);
      QCOMPARE(stats.selection.chars, code.size());
      QVERIFY(!labelByName(w.statsPopup(), "statsSizeValue")->isVisible());
      w.statsPopup()->dismiss();
    };
    auto* doc = w.currentDocumentView();
    const auto range = doc->document()->find(code);
    QVERIFY(!range.isNull());
    doc->restoreSelectionState({range.selectionStart(), range.selectionEnd()});
    verify();
    w.showSourceMode();
    test_helpers::waitIdle(w, 50);
    auto* src = w.currentSourceView();
    for (const auto& text : {code, fenced}) {
      const int start = int(src->toPlainText().indexOf(text));
      QVERIFY(start >= 0);
      QTextCursor cursor(src->document());
      cursor.setPosition(start);
      cursor.setPosition(start + int(text.size()), QTextCursor::KeepAnchor);
      src->setTextCursor(cursor);
      verify();
      QCOMPARE(src->selectedText(), text);
    }
    QVERIFY(!w.tabDirty(0));
  }

  void sourceListContinuationIsProse() {
    const QString path = writeFixture("continuation.md",
        "1. First\n\n    prose `skip` $x$ end\n\n       code `literal` end\n\n"
        "```inline code```\n\nlast `skip` $x$ end\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    w.showSourceMode();
    test_helpers::waitIdle(w, 50);
    auto* src = w.currentSourceView();
    for (const QString& line : QStringList{"prose `skip` $x$ end", "    prose `skip` $x$ end",
                                            "code `literal` end", "last `skip` $x$ end"}) {
      auto cursor = src->document()->find(line);
      QVERIFY(!cursor.isNull());
      src->setTextCursor(cursor);
      const bool code = line.startsWith("code");
      QCOMPARE(src->insideCodeBlock(), code);
      w.openDocumentStats();
      QVERIFY(waitForStats(w));
      QCOMPARE(w.statsPopup()->stats().selection.englishWords, code ? 3 : 2);
      w.statsPopup()->dismiss();
    }
  }

  void codeSelectionWithContainers_data() {
    QTest::addColumn<QString>("prefix");
    QTest::addColumn<QString>("fence");
    QTest::newRow("four-spaces") << QStringLiteral("    ") << QString();
    QTest::newRow("quoted") << QStringLiteral("> ") << QStringLiteral("```");
    QTest::newRow("nested-quote") << QStringLiteral("> > ") << QStringLiteral("~~~~");
    QTest::newRow("plain-fence") << QString() << QStringLiteral("````");
  }

  void codeSelectionWithContainers() {
    QFETCH(QString, prefix);
    QFETCH(QString, fence);
    const QString first = QStringLiteral("alpha `beta` 中文 gamma $delta$ omega");
    const QString second = QStringLiteral("# literal > value");
    QString block = prefix + first + "\n" + prefix + second;
    if (!fence.isEmpty()) block = prefix + fence + "md\n" + block + "\n" + prefix + fence;
    const QString markdown = "Introduction\n\n" + block + "\n\n> normal `skip` $math$ end\n";
    const QString path = writeFixture(QStringLiteral("code-context.md"), markdown.toUtf8());
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    auto verify = [&](int words, int chars) {
      w.openDocumentStats();
      QVERIFY(w.statsPopup() && w.statsPopup()->isVisible());
      const auto& stats = w.statsPopup()->stats();
      QVERIFY(stats.hasSelection);
      QCOMPARE(stats.selection.cjkChars, 2);
      QCOMPARE(stats.selection.englishWords, words);
      QCOMPARE(stats.selection.chars, chars);
      QVERIFY(!labelByName(w.statsPopup(), "statsSizeValue")->isVisible());
      w.statsPopup()->dismiss();
    };
    auto* doc = w.currentDocumentView();
    const auto begin = doc->document()->find(first);
    const auto end = doc->document()->find(second);
    QVERIFY(!begin.isNull() && !end.isNull());
    doc->restoreSelectionState({begin.selectionStart(), begin.selectionEnd()});
    verify(5, first.size());
    doc->restoreSelectionState({begin.selectionStart(), end.selectionEnd()});
    verify(7, first.size() + second.size());

    w.showSourceMode();
    test_helpers::waitIdle(w, 50);
    auto* src = w.currentSourceView();
    auto select = [&](const QString& text) {
      const int start = int(src->toPlainText().indexOf(text));
      QVERIFY(start >= 0);
      QTextCursor cursor(src->document());
      cursor.setPosition(start);
      cursor.setPosition(start + int(text.size()), QTextCursor::KeepAnchor);
      src->setTextCursor(cursor);
    };
    select(first);
    verify(5, first.size());
    select(first + "\n" + prefix + second);
    verify(7, first.size() + second.size());
    select(block);
    verify(7, first.size() + second.size());
    QCOMPARE(src->selectedText(), block);
    select(QStringLiteral("normal `skip` $math$ end"));
    w.openDocumentStats();
    QCOMPARE(w.statsPopup()->stats().selection.englishWords, 2);
    w.statsPopup()->dismiss();
    QVERIFY(!w.tabDirty(0));
  }

  void contextMenuSourceModeReflectsUnsavedEditsAndPreservesSelection() {
    const QString path = writeFixture(QStringLiteral("src-sel.md"), "# 初始\n\n旧内容\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), true, 30, true);
    SourceView* src = w.currentSourceView();
    QVERIFY(src);

    const QString unsaved = QStringLiteral("# 标题\n\n新增中文 testCase\n\n```txt\n# fake\n- [x] fake\n```\n\n- [ ] 待办\n");
    src->setPlainText(unsaved);
    QCoreApplication::processEvents();

    const int selStart = int(unsaved.indexOf(QStringLiteral("新增中文 testCase")));
    const int selEnd = selStart + int(QStringLiteral("新增中文 testCase").size());
    QTextCursor cursor = src->textCursor();
    cursor.setPosition(selStart);
    cursor.setPosition(selEnd, QTextCursor::KeepAnchor);
    src->setTextCursor(cursor);

    const QString beforeSelected = src->selectedText();
    QVERIFY(triggerContextStats(src->viewport(), src->viewport()->rect().center()));
    QVERIFY(waitForStats(w));

    // Selection is preserved.
    QCOMPARE(src->textCursor().selectionStart(), selStart);
    QCOMPARE(src->textCursor().selectionEnd(), selEnd);
    QCOMPARE(src->selectedText(), beforeSelected);

    QVERIFY(w.statsPopup()->stats().hasSelection);
    QCOMPARE(w.statsPopup()->stats().selection.cjkChars, 4);
    QCOMPARE(w.statsPopup()->stats().selection.englishWords, 1);
    QVERIFY(!labelByName(w.statsPopup(), "statsHeadingsValue")->isVisible());
    QVERIFY(labelByName(w.statsPopup(), "statsSelectionCharsValue")->isVisible());
    const int selectedHeight = w.statsPopup()->height();
    w.statsPopup()->dismiss();
    cursor.clearSelection();
    src->setTextCursor(cursor);
    w.openDocumentStats();
    QVERIFY(labelByName(w.statsPopup(), "statsHeadingsValue")->isVisible());
    QVERIFY(!labelByName(w.statsPopup(), "statsSelectionCharsValue")->isVisible());
    QVERIFY(w.statsPopup()->height() > selectedHeight);
    QCOMPARE(labelByName(w.statsPopup(), "statsTitleLabel")->text(), ui::tr("文档统计"));
    // Live unsaved markdown stats (fake heading/task inside fence ignored).
    const auto& stats = w.statsPopup()->stats();
    QCOMPARE(stats.headingCount, 1);
    QCOMPARE(stats.tasksDone, 0);
    QCOMPARE(stats.tasksTotal, 1);
    QCOMPARE(stats.cjkChars, 8);  // 标题(2) + 新增中文(4) + 待办(2)
    QCOMPARE(stats.englishWords, 1);  // testCase
    QCOMPARE(stats.fileBytes, unsaved.toUtf8().size());
    QVERIFY(!stats.hasSelection);
    w.statsPopup()->dismiss();
  }

  void documentModeUnsavedEditsReflectedOnDemand() {
    const QString path = writeFixture(QStringLiteral("doc-unsaved.md"), "开始\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(820, 720), false, 30, true);
    DocumentView* doc = w.currentDocumentView();
    QVERIFY(doc);
    QVERIFY(doc->revealText(QStringLiteral("开始")));
    QTest::keyClick(doc, Qt::Key_End);
    QTest::keyClicks(doc, " more");
    QCoreApplication::processEvents();

    // Open stats immediately without waiting for save or debounce timer.
    QTest::mouseClick(toolbar(w)->nameLabel(), Qt::LeftButton);
    QVERIFY(waitForStats(w));
    QCOMPARE(w.statsPopup()->stats().cjkChars, 2);
    QCOMPARE(w.statsPopup()->stats().englishWords, 1);
    QVERIFY(w.statsPopup()->stats().fileBytes > QByteArray("开始\n").size());
    w.statsPopup()->dismiss();
  }

  void escapeOutsideClickTabSwitchAndSettingsDismissPopup() {
    const QString path1 = writeFixture(QStringLiteral("one.md"), "# 一\n\n内容\n");
    const QString path2 = writeFixture(QStringLiteral("two.md"), "# 二\n\n内容\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path1, QSize(820, 720), false, 30, true);

    // Esc closes the popup.
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    QTest::keyClick(w.statsPopup(), Qt::Key_Escape);
    QVERIFY(QTest::qWaitFor([&] { return !w.statsPopup()->isVisible(); }, 2000));

    // Clicking outside the popup closes it.
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    const QPoint outside = w.currentDocumentView()->viewport()->rect().bottomRight() - QPoint(24, 24);
    QMouseEvent press(QEvent::MouseButtonPress, outside,
                      w.currentDocumentView()->viewport()->mapToGlobal(outside),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(w.currentDocumentView()->viewport(), &press);
    QVERIFY(QTest::qWaitFor([&] { return !w.statsPopup()->isVisible(); }, 2000));

    // Opening settings dismisses the popup.
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    w.openSettings();
    QVERIFY(QTest::qWaitFor([&] { return !w.statsPopup()->isVisible(); }, 2000));
    w.closeSettings();

    // Switching tabs dismisses the popup.
    w.openPathInNewTab(path2);
    test_helpers::waitIdle(w, 20);
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    w.activateTab(0);
    QVERIFY(QTest::qWaitFor([&] { return !w.statsPopup()->isVisible(); }, 2000));
  }

  void themeSmallWindowAndEnglishTranslation() {
    const QString path = writeFixture(QStringLiteral("ui.md"), "# 标题\n\n你好 world\n\n- [x] 完成\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, path, QSize(640, 400), false, 30, true);

    test_helpers::setTestColorScheme(Qt::ColorScheme::Dark);
    w.openDocumentStats();
    QVERIFY(waitForStats(w));
    const QRect windowBounds(w.mapToGlobal(QPoint(0, 0)), w.size());
    const QRect cardBounds = w.statsPopup()->cardGeometry();
    QVERIFY(windowBounds.contains(cardBounds));

    test_helpers::setTestColorScheme(Qt::ColorScheme::Light);
    QCoreApplication::processEvents();
    QVERIFY(w.statsPopup()->isVisible());
    w.statsPopup()->dismiss();

    // English catalogue loads and translates popup labels.
    QVERIFY(ui_language::apply(*qApp, ui_language::Language::English));
    const auto restoreLang = qScopeGuard([] { ui_language::apply(*qApp, ui_language::Language::Chinese); });
    DocumentStatsPopup englishPopup(&w);
    QCOMPARE(englishPopup.accessibleName(), QStringLiteral("Document Statistics"));
    QCOMPARE(labelByName(&englishPopup, "statsTitleLabel")->text(), QStringLiteral("Document Statistics"));
    doc_stats::DocumentStats selection;
    selection.hasSelection = true;
    englishPopup.setStats(selection);
    QCOMPARE(englishPopup.accessibleName(), QStringLiteral("Selection Statistics"));
    QCOMPARE(labelByName(&englishPopup, "statsTitleLabel")->text(), QStringLiteral("Selection Statistics"));
  }
};

QTEST_MAIN(DocumentStatsRegressions)
#include "document_stats_regressions.moc"
