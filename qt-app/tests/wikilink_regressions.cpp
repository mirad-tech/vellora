#include <QtWidgets>
#include <QtTest>

#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "source_view.h"
#include "test_helpers.h"
#include "wiki_index.h"
#include "wiki_ui.h"

using test_helpers::waitIdle;

// Wiki links ([[note]], [[note|alias]], [[note#heading]]): parsing in the
// reading view, saving without rewriting, resolving names in the open folder,
// completion, backlinks and updating links when a note is renamed.
class WikilinkRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  int folders_ = 0;

  QString folder() { return files_.filePath(QStringLiteral("f%1").arg(++folders_)); }
  static QString write(const QString& path, const QByteArray& bytes) {
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write");
    return path;
  }
  static QString read(const QString& path) { return test_helpers::readUtf8(path); }
  static QString norm(const QString& path) { return WikiIndex::normalizedPath(path); }
  static bool same(const QString& a, const QString& b) { return norm(a).compare(norm(b), Qt::CaseInsensitive) == 0; }

  // Answers the dialogs that come up while `action` runs, in order: each entry
  // is the text of the button to press. The dialogs' texts are collected.
  static QStringList answering(QWidget& host, const QStringList& answers, const std::function<void()>& action) {
    QStringList seen;
    QSet<ModalDialog*> handled;
    int next = 0;
    QTimer timer;
    timer.setInterval(20);
    QObject::connect(&timer, &QTimer::timeout, &host, [&] {
      for (ModalDialog* dialog : host.findChildren<ModalDialog*>()) {
        if (!dialog->isVisible() || handled.contains(dialog) || next >= answers.size()) continue;
        QStringList texts;
        for (QLabel* label : dialog->findChildren<QLabel*>()) texts << label->text().remove(QChar(0x2060));
        seen << texts.join(QLatin1Char('\n'));
        handled.insert(dialog);
        if (QPushButton* button = test_helpers::findButtonByText(dialog, answers.at(next++))) button->click();
      }
    });
    timer.start();
    action();
    QTest::qWait(60);
    return seen;
  }

  static bool waitIndex(MainWindow& w) {
    return QTest::qWaitFor([&] { return w.wikiIndex()->ready() && !w.wikiIndex()->building(); }, 10000);
  }

  static QVector<QTextCharFormat> wikiFormats(DocumentView& view) {
    QVector<QTextCharFormat> found;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      for (auto it = block.begin(); !it.atEnd(); ++it)
        if (it.fragment().charFormat().anchorHref().startsWith(QStringLiteral("vellora-wikilink:")))
          found << it.fragment().charFormat();
    return found;
  }

 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid());
    QApplication::setQuitOnLastWindowClosed(false);
  }

  void linksRenderAsLinksAndUnchangedDocumentsSaveAsWritten() {
    const QString source = QStringLiteral(
        "# Notes\n\nSee [[笔记]], [[笔记|别名]], [[笔记#标题]] and [[笔记#标题|别名]].\n\n"
        "`[[code]]`\n\n```\n[[fenced]]\n```\n\n| a | b |\n|---|---|\n| [[t\\|T]] | x |\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    const auto formats = wikiFormats(view);
    QCOMPARE(formats.size(), 5);
    QCOMPARE(formats.first().anchorHref(), QStringLiteral("vellora-wikilink:笔记"));
    QVERIFY(view.revealText(QStringLiteral("别名")));
    QVERIFY(!view.revealText(QStringLiteral("[[笔记")));
    QVERIFY(view.revealText(QStringLiteral("[[code]]")));
    QVERIFY(view.revealText(QStringLiteral("[[fenced]]")));
    QVERIFY(view.pendingEdits().isEmpty());
    QCOMPARE(test_helpers::spliceDraft(view, source), source);
  }

  void editingAroundLinksKeepsTheirSpelling() {
    const QString source = QStringLiteral("Intro [[a]] and **[[b|B]]** then [[c#H]] end\n\n| [[t\\|T]] | x |\n|---|---|\n| y | z |\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("end")));
    QTest::keyClick(&view, Qt::Key_End);
    QTest::keyClicks(&view, " more");
    QVERIFY(view.revealText(QStringLiteral("z")));
    QTest::keyClick(&view, Qt::Key_End);
    QTest::keyClicks(&view, "!");
    const QString draft = test_helpers::spliceDraft(view, source);
    QVERIFY2(draft.contains(QStringLiteral("Intro [[a]] and **[[b|B]]** then [[c#H]] end more")), qPrintable(draft));
    QVERIFY2(draft.contains(QStringLiteral("[[t\\|T]]")), qPrintable(draft));
    QVERIFY2(draft.contains(QStringLiteral("z!")), qPrintable(draft));
  }

  void typingAfterALinkDoesNotExtendIt() {
    const QString source = QStringLiteral("Go [[a]]\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("a")));
    QTest::keyClick(&view, Qt::Key_End);
    QTest::keyClicks(&view, "x");
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("Go [[a]]x\n"));
  }

  void editedLinkTextBecomesTheAlias() {
    const QString source = QStringLiteral("Go [[note#H]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("note#H")));
    QTest::keyClick(&view, Qt::Key_End);
    // Inside the link: step back over " now" and into its text.
    for (int i = 0; i < 5; ++i) QTest::keyClick(&view, Qt::Key_Left);
    QTest::keyClicks(&view, "X");
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("Go [[note#H|note#XH]] now\n"));
  }

  void typedLinksBecomeLinksNotEscapedBrackets() {
    const QString source = QStringLiteral("Start\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("Start")));
    QTest::keyClick(&view, Qt::Key_End);
    QTest::keyClicks(&view, " [[New note|N]] and `x`");
    QCOMPARE(wikiFormats(view).size(), 1);
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("Start [[New note|N]] and \\`x\\`\n"));
  }

  void missingNotesAreDrawnDashed() {
    const QString source = QStringLiteral("[[here]] and [[missing]]\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    view.setWikiLinkResolver([](const QString& label) { return label != QStringLiteral("missing"); });
    QTextCharFormat::UnderlineStyle here = QTextCharFormat::NoUnderline, missing = QTextCharFormat::NoUnderline;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next()) {
      for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
        const QString text = block.text().mid(range.start, range.length);
        if (text == QStringLiteral("here")) here = range.format.underlineStyle();
        if (text == QStringLiteral("missing")) missing = range.format.underlineStyle();
      }
    }
    QCOMPARE(missing, QTextCharFormat::DashUnderline);
    QVERIFY(here != QTextCharFormat::DashUnderline);
    // Redrawing links is not an edit.
    QVERIFY(view.pendingEdits().isEmpty());
    QCOMPARE(test_helpers::spliceDraft(view, source), source);
  }

  void retargetingKeepsHeadingsAndAliases() {
    const QString source = QStringLiteral("[[old]] [[old#H|alias]] [[other]] [[ old ]]\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    const int changed = view.retargetWikiLinks([](const QString& label) {
      return WikiIndex::splitLabel(label).first == QStringLiteral("old") ? QStringLiteral("新名") : QString();
    });
    QCOMPARE(changed, 3);
    QCOMPARE(test_helpers::spliceDraft(view, source),
             QStringLiteral("[[新名]] [[新名#H|alias]] [[other]] [[ 新名 ]]\n"));
    QVERIFY(view.revealText(QStringLiteral("新名#H")) == false);
    QVERIFY(view.revealText(QStringLiteral("alias")));
  }

  void namesResolveByFolderThenShortestPath() {
    const QString root = folder();
    write(root + QStringLiteral("/a.md"), "[[B]] [[sub/b]] [[deep/x/b]] [[none]]\n");
    write(root + QStringLiteral("/b.md"), "# Top\n\n## Second\n");
    write(root + QStringLiteral("/sub/b.md"), "x\n");
    write(root + QStringLiteral("/sub/c.md"), "[[b]]\n");
    write(root + QStringLiteral("/deep/x/b.markdown"), "x\n");
    write(root + QStringLiteral("/other/y.md"), "[[b]]\n");
    write(root + QStringLiteral("/.hidden/b.md"), "x\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());
    QCOMPARE(index.noteCount(), 6);
    QVERIFY(same(index.resolve(QStringLiteral("B"), root + QStringLiteral("/a.md")), root + QStringLiteral("/b.md")));
    // Same folder first.
    QVERIFY(same(index.resolve(QStringLiteral("b"), root + QStringLiteral("/sub/c.md")), root + QStringLiteral("/sub/b.md")));
    // Otherwise the shortest path.
    QVERIFY(same(index.resolve(QStringLiteral("b"), root + QStringLiteral("/other/y.md")), root + QStringLiteral("/b.md")));
    // Folders in the link narrow the choice; the extension is optional.
    QVERIFY(same(index.resolve(QStringLiteral("sub/b"), root + QStringLiteral("/a.md")), root + QStringLiteral("/sub/b.md")));
    QVERIFY(same(index.resolve(QStringLiteral("x/B.markdown"), root + QStringLiteral("/a.md")),
                 root + QStringLiteral("/deep/x/b.markdown")));
    QVERIFY(index.resolve(QStringLiteral("none"), root + QStringLiteral("/a.md")).isEmpty());
    QCOMPARE(index.headings(root + QStringLiteral("/b.md")), QStringList({QStringLiteral("Top"), QStringLiteral("Second")}));
    // The text that names a note from somewhere: its name, or its path.
    QCOMPARE(index.targetFor(root + QStringLiteral("/sub/b.md"), root + QStringLiteral("/a.md")), QStringLiteral("sub/b"));
    QCOMPARE(index.targetFor(root + QStringLiteral("/b.md"), root + QStringLiteral("/a.md")), QStringLiteral("b"));
    const auto completions = index.completions(QStringLiteral("b"), root + QStringLiteral("/sub/c.md"));
    QVERIFY(completions.size() >= 3);
    QVERIFY(same(completions.first().path, root + QStringLiteral("/sub/b.md")));
    QCOMPARE(completions.first().target, QStringLiteral("b"));
  }

  void backlinksListEveryReferenceWithItsLine() {
    const QString root = folder();
    write(root + QStringLiteral("/target.md"), "# Target\n");
    write(root + QStringLiteral("/one.md"), "First line\n\nThis points at [[target]] here.\n\n`[[target]]`\n");
    write(root + QStringLiteral("/two.md"), "[[Target#Target|see]] and [[TARGET]]\n");
    write(root + QStringLiteral("/sub/target.md"), "[[target]]\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());
    const auto links = index.backlinks(root + QStringLiteral("/target.md"));
    QCOMPARE(links.size(), 3);
    QCOMPARE(links.at(0).name, QStringLiteral("one"));
    QCOMPARE(links.at(0).link.line, 2);
    QCOMPARE(links.at(0).link.context, QStringLiteral("This points at [[target]] here."));
    QCOMPARE(links.at(0).link.context.mid(links.at(0).link.contextStart, links.at(0).link.contextLength),
             QStringLiteral("[[target]]"));
    QCOMPARE(links.at(1).name, QStringLiteral("two"));
    QCOMPARE(links.at(1).link.heading, QStringLiteral("Target"));
    // sub/target.md links to itself (its own folder wins), not to target.md.
    QCOMPARE(index.backlinks(root + QStringLiteral("/sub/target.md")).size(), 0);
    // A new file is found by refresh(), a deleted one dropped.
    write(root + QStringLiteral("/three.md"), "[[target]]\n");
    QFile::remove(root + QStringLiteral("/one.md"));
    index.refresh();
    QVERIFY(index.waitForIdle());
    const auto after = index.backlinks(root + QStringLiteral("/target.md"));
    QCOMPARE(after.size(), 3);
    QCOMPARE(after.at(0).name, QStringLiteral("three"));
  }

  void renamingUpdatesLinksSkipsCodeAndReportsFilesThatCannotBeWritten() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# Target\n\n## H\n");
    const QString x = write(root + QStringLiteral("/x.md"),
                            "See [[target]] and [[Target#H|T]].\r\n\r\n`[[target]]`\r\n\r\n```\r\n[[target]]\r\n```\r\n");
    const QString locked = write(root + QStringLiteral("/locked.md"), "[[target]]\n");
    const QString open = write(root + QStringLiteral("/open.md"), "Open\n\nbody [[target|go]]\n");
    QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ReadUser);
    MainWindow w;
    test_helpers::openWindowDoc(w, open);
    QVERIFY(waitIndex(w));
    // An unsaved edit in the open document, with one more link in it.
    auto* view = w.findChild<DocumentView*>();
    QVERIFY(view->revealText(QStringLiteral("Open")));
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " [[target]]");
    QJsonObject result;
    const QStringList dialogs = answering(w, {QStringLiteral("更新链接"), QStringLiteral("知道了")}, [&] {
      result = w.renameWithLinks(target, QStringLiteral("renamed.md"));
    });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QCOMPARE(dialogs.size(), 2);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("3 个文件中的 5 处引用")), qPrintable(dialogs.at(0)));
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("x.md")) && dialogs.at(0).contains(QStringLiteral("locked.md")),
             qPrintable(dialogs.at(0)));
    QVERIFY2(dialogs.at(1).contains(QStringLiteral("locked.md")), qPrintable(dialogs.at(1)));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/renamed.md")));
    QCOMPARE(read(x), QStringLiteral("See [[renamed]] and [[renamed#H|T]].\r\n\r\n`[[target]]`\r\n\r\n```\r\n[[target]]\r\n```\r\n"));
    QCOMPARE(read(locked), QStringLiteral("[[target]]\n"));
    // The open document: changed in the editor, its edits kept, not saved.
    QCOMPARE(read(open), QStringLiteral("Open\n\nbody [[target|go]]\n"));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("Open [[renamed]]\n\nbody [[renamed|go]]\n"));
    QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser);
  }

  void renameOnlyAndCancelLeaveLinksAlone() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, linker);
    QVERIFY(waitIndex(w));
    QJsonObject result;
    answering(w, {QStringLiteral("取消")}, [&] { result = w.renameWithLinks(target, QStringLiteral("b.md")); });
    QCOMPARE(result.value("code").toString(), QStringLiteral("CANCELLED"));
    QVERIFY(QFileInfo::exists(target));
    answering(w, {QStringLiteral("仅重命名")}, [&] { result = w.renameWithLinks(target, QStringLiteral("b.md")); });
    QVERIFY(result.value("ok").toBool());
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/b.md")));
    QCOMPARE(read(linker), QStringLiteral("[[target]]\n"));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("[[target]]\n"));
  }

  void renamingTheOpenCleanDocumentsTargetSavesItWithoutAConflict() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), "a [[target]] b\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, linker);
    QVERIFY(waitIndex(w));
    QJsonObject result;
    const QStringList dialogs =
        answering(w, {QStringLiteral("更新链接")}, [&] { result = w.renameWithLinks(target, QStringLiteral("t2.md")); });
    QVERIFY(result.value("ok").toBool());
    QCOMPARE(dialogs.size(), 1);
    waitIdle(w, 50);
    QCOMPARE(read(linker), QStringLiteral("a [[t2]] b\n"));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("a [[t2]] b\n"));
  }

  void sourceModeRenameRewritesTheEditorText() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), "a [[target#h]] b\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, linker, {}, true);
    QVERIFY(waitIndex(w));
    auto* source = w.findChild<SourceView*>();
    QTextCursor cursor = source->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("draft"));
    source->setTextCursor(cursor);
    answering(w, {QStringLiteral("更新链接")}, [&] { w.renameWithLinks(target, QStringLiteral("t3.md")); });
    QCOMPARE(source->toPlainText(), QStringLiteral("a [[t3#h]] b\ndraft"));
    QCOMPARE(read(linker), QStringLiteral("a [[target#h]] b\n"));
  }

  void completionWritesTheChosenNote() {
    const QString root = folder();
    write(root + QStringLiteral("/target note.md"), "# Heading One\n\n## Two\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "Start\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    w.activateWindow();
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    QVERIFY(view->revealText(QStringLiteral("Start")));
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " [[tar");
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QVERIFY(popup);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("target note"));
    QTest::keyClick(view, Qt::Key_Return);
    QVERIFY(!popup->isVisible());
    QTest::keyClicks(view, " [[target note#tw");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("Two"));
    QTest::keyClick(view, Qt::Key_Tab);
    QTest::keyClicks(view, " end");
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("Start [[target note]] [[target note#Two]] end\n"));
    // Esc closes the list and keeps the text.
    QTest::keyClicks(view, " [[t");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(view, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
  }

  void sourceCompletionWritesTheClosingBrackets() {
    const QString root = folder();
    write(root + QStringLiteral("/alpha.md"), "x\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "Start\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc, {}, true);
    QVERIFY(waitIndex(w));
    w.activateWindow();
    auto* source = w.findChild<SourceView*>();
    source->setFocus();
    QTextCursor cursor = source->textCursor();
    cursor.movePosition(QTextCursor::End);
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "[[al");
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(source, Qt::Key_Return);
    QCOMPARE(source->toPlainText(), QStringLiteral("Start\n[[alpha]]"));
  }

  void followingLinksOpensNotesJumpsToHeadingsAndCreatesMissingOnes() {
    const QString root = folder();
    write(root + QStringLiteral("/dest.md"), "# One\n\n" + QByteArray("para\n\n").repeated(80) + "## Two\n\n" +
                                              QByteArray("more\n\n").repeated(80));
    const QString doc = write(root + QStringLiteral("/doc.md"), "[[dest#Two]] and [[fresh]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    emit view->linkActivated(QStringLiteral("vellora-wikilink:dest#Two"));
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/dest.md")), qPrintable(w.documentPath()));
    QTRY_COMPARE(view->currentHeadingIndex(), 1);
    // Back, then a note that does not exist yet.
    w.openPath(doc);
    waitIdle(w);
    answering(w, {QStringLiteral("新建")}, [&] { emit view->linkActivated(QStringLiteral("vellora-wikilink:fresh")); });
    waitIdle(w, 50);
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/fresh.md")));
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/fresh.md")), qPrintable(w.documentPath()));
    QVERIFY(w.wikiIndex()->contains(root + QStringLiteral("/fresh.md")));
  }

  void backlinksPanelListsAndOpensReferences() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "one\n\ntwo [[target]] three\n");
    const QString lonely = write(root + QStringLiteral("/lonely.md"), "x\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    auto* side = w.findChild<SidePanel*>();
    w.toggleSidebar();
    side->setCurrentTab(SidePanel::Backlinks);
    QTRY_VERIFY(side->backlinks()->isVisible());
    QTRY_COMPARE(side->backlinks()->rowCount(), 1);
    QCOMPARE(side->backlinks()->row(0)->backlink().name, QStringLiteral("a"));
    side->backlinks()->row(0)->click();
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/a.md")), qPrintable(w.documentPath()));
    w.openPath(lonely);
    waitIdle(w, 50);
    QTRY_COMPARE(side->backlinks()->rowCount(), 0);
    QCOMPARE(side->backlinks()->emptyText(), QStringLiteral("还没有其他笔记链接到这里。"));
  }
};

QTEST_MAIN(WikilinkRegressions)
#include "wikilink_regressions.moc"
