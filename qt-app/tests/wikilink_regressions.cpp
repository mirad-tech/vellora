#include <QtWidgets>
#include <QtTest>
#include <QFileInfo>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <QProcess>
#include <qt_windows.h>
#endif

#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "source_view.h"
#include "test_helpers.h"
#include "theme.h"
#include "wiki_index.h"
#include "wiki_ui.h"

using test_helpers::waitIdle;

namespace {
// A directory link: an NTFS junction on Windows (no privilege needed), a
// symbolic link elsewhere. Returns an error message on failure.
QString makeDirLink(const QString& link, const QString& target) {
#ifdef Q_OS_WIN
  auto literal = [](QString value) { return "'" + value.replace("'", "''") + "'"; };
  const QString command = "$ErrorActionPreference='Stop'; New-Item -ItemType Junction -Path "
      + literal(QDir::toNativeSeparators(link)) + " -Target " + literal(QDir::toNativeSeparators(target))
      + " | Out-Null";
  const QByteArray encoded(reinterpret_cast<const char*>(command.utf16()), command.size() * 2);
  QProcess process;
  process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
    args->flags |= CREATE_NO_WINDOW;
  });
  const QString powershell = QDir(qEnvironmentVariable("SystemRoot"))
      .filePath(QStringLiteral("System32/WindowsPowerShell/v1.0/powershell.exe"));
  process.start(powershell,
                {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-EncodedCommand"),
                 QString::fromLatin1(encoded.toBase64())});
  if (!process.waitForStarted(5000)) return process.errorString();
  if (!process.waitForFinished(10000)) {
    process.kill();
    process.waitForFinished(5000);
    return QStringLiteral("Junction creation timed out");
  }
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    return QStringLiteral("Junction creation failed: ") + QString::fromLocal8Bit(process.readAllStandardError());
  const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()));
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    return QStringLiteral("Fixture directory is not a reparse point");
  return {};
#else
  if (!QFile::link(target, link)) return QStringLiteral("Cannot create the fixture symlink");
  if (!QFileInfo(link).isSymLink()) return QStringLiteral("Fixture directory is not a symlink");
  return {};
#endif
}

bool removeDirLink(const QString& link) {
#ifdef Q_OS_WIN
  return RemoveDirectoryW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16())) != 0;
#else
  return QFile::remove(link);
#endif
}
}  // namespace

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
  static QStringList answering(QWidget& host, const QStringList& answers, const std::function<void()>& action,
                               const std::function<void(int)>& beforeAnswer = {}) {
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
        // Something to do while the dialog is up, before it is answered.
        if (beforeAnswer) beforeAnswer(next);
        QPushButton* button = test_helpers::findButtonByText(dialog, answers.at(next++));
        // A dialog without the expected button must not hang the run: it is
        // closed with its last button, and the texts tell what it was.
        if (!button && !dialog->findChildren<QPushButton*>().isEmpty()) {
          seen.last() += QStringLiteral(" [unexpected]");
          button = dialog->findChildren<QPushButton*>().last();
        }
        if (button) button->click();
      }
    });
    timer.start();
    action();
    // An open runs in the background and its error dialog comes when it is
    // done: keep answering until the window is idle, or that dialog waits forever.
    if (auto* window = qobject_cast<MainWindow*>(&host)) {
      if (!QTest::qWaitFor([window] { return !window->isAsyncBusy(); }, 10000)) {
        // Still busy: its dialog may come after this helper and its timer are
        // gone. Fail now, and leave a guard on the window that closes any later
        // dialog with its last button, so the run cannot wait on it forever.
        seen << QStringLiteral("[timeout: window still busy after 10 s]");
        QTest::qFail("window still busy after 10 s", __FILE__, __LINE__);
        auto* guard = new QTimer(window);
        guard->setInterval(20);
        QObject::connect(guard, &QTimer::timeout, window, [window] {
          for (ModalDialog* dialog : window->findChildren<ModalDialog*>()) {
            const QList<QPushButton*> buttons = dialog->findChildren<QPushButton*>();
            if (dialog->isVisible() && !buttons.isEmpty()) buttons.last()->click();
          }
        });
        guard->start();
      }
    }
    QTest::qWait(60);
    return seen;
  }

  // Only the link questions: asking before every move is tested with the file panel.
  static void noMoveConfirmation(MainWindow& w) {
    app_settings::Preferences preferences = w.preferences();
    preferences.confirmMove = false;
    w.setPreferences(preferences);
  }

  static bool waitIndex(MainWindow& w) {
    return QTest::qWaitFor([&] { return w.wikiIndex()->ready() && !w.wikiIndex()->building(); }, 10000);
  }

  // Where the first character of `text` is drawn in the reading view, in its
  // viewport's coordinates (where the mouse goes).
  static QPoint pointOf(DocumentView& view, const QString& text) {
    if (!view.revealText(text)) return QPoint(-1, -1);
    QTest::keyClick(&view, Qt::Key_Left);  // the caret at the start of the match
    const QRect caret = static_cast<QWidget&>(view).inputMethodQuery(Qt::ImCursorRectangle).toRect();
    return view.viewport()->mapFrom(&view, caret.center() + QPoint(3, 0));
  }

  // How the link text `text` is underlined in the reading view (dashed when
  // its note is missing).
  static QTextCharFormat::UnderlineStyle underlineOf(DocumentView& view, const QString& text) {
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      for (const QTextLayout::FormatRange& range : block.layout()->formats())
        if (block.text().mid(range.start, range.length) == text) return range.format.underlineStyle();
    return QTextCharFormat::NoUnderline;
  }

  // Triggers "复制链接" in the reading view's context menu at `at`; false
  // when the menu had no such entry.
  static bool copyLinkAt(DocumentView& view, const QPoint& at) {
    bool triggered = false;
    QTimer::singleShot(50, &view, [&] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      if (!menu) return;
      for (QAction* action : menu->actions())
        if (action->text() == QStringLiteral("复制链接")) {
          action->trigger();
          triggered = true;
        }
      menu->close();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, at, view.viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(view.viewport(), &event);
    return triggered;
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

  // [[note#heading]], the export's PDF bookmarks and the heading picker slug a
  // heading with WikiIndex::headingSlug; the outline, #id links and the HTML
  // export take the id from the core (vellora_md::anchor::base_id). Both must
  // name every heading alike.
  void headingSlugAgreesWithTheCoreAnchorRule() {
    const QStringList corpus = {
        QStringLiteral("Hello World"),
        QStringLiteral("  Leading and trailing  "),
        QStringLiteral("Mixed CASE Title"),
        QStringLiteral("中文标题"),
        QStringLiteral("中文 与 English 混排"),
        QStringLiteral("Ünïcödé Café"),
        QStringLiteral("e\u0301tude decomposed"),
        QStringLiteral("\uFB01 ligature \uFF26\uFF35\uFF2C\uFF2C \uFF11\uFF12\uFF13"),
        QStringLiteral("x\u00B2\u00B3 \u00BD"),
        QStringLiteral("snake_case_name"),
        QStringLiteral("dash-separated--words"),
        QStringLiteral("a - b \u2014 c \u2013 d"),
        QStringLiteral("Punctuation!? (yes) {maybe}"),
        QStringLiteral("C++ & Rust: 2027"),
        QStringLiteral("emoji \U0001F389 party"),
        QStringLiteral("Ελληνικά ΣΟΦΙΑΣ"),
        QStringLiteral("Кириллица Заголовок"),
        QStringLiteral("日本語のタイトル"),
        QStringLiteral("한국어 제목"),
        QStringLiteral("Straße"),
        QStringLiteral("全角\u3000空格\u00A0不换行"),
        QStringLiteral("__init__"),
        QStringLiteral("--a--"),
        QStringLiteral("1. 第一章"),
        QStringLiteral("!!!"),
        QStringLiteral("v0.6.7 更新"),
    };
    for (const QString& heading : corpus) {
      const QJsonObject result = bridge::planFor(QStringLiteral("# ") + heading + QLatin1Char('\n'));
      QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(heading));
      const QJsonArray outline = result.value(QStringLiteral("plan")).toObject().value(QStringLiteral("outline")).toArray();
      QCOMPARE(outline.size(), 1);
      const QJsonObject item = outline.first().toObject();
      const QString text = item.value(QStringLiteral("text")).toString();
      QCOMPARE(QStringLiteral("heading-") + WikiIndex::headingSlug(text), item.value(QStringLiteral("id")).toString());
    }
  }

  // The index matches a link's note name trimmed, with `\` read as `/`, and
  // case-folded by QString::toCaseFolded; the core's rewrite checks an edit's
  // note against the link with its own note_key. Both must call the same
  // spellings one note.
  void noteNameMatchingAgreesWithTheCore() {
    const QList<QPair<QString, QString>> corpus = {
        {QStringLiteral("Note"), QStringLiteral("note")},
        {QStringLiteral("  Spaced Note "), QStringLiteral("spaced note")},
        {QStringLiteral("dir\\Sub\\Note"), QStringLiteral("dir/sub/note")},
        {QStringLiteral("ΟΔΟΣ"), QStringLiteral("οδος")},
        {QStringLiteral("ΟΔΟΣ"), QStringLiteral("οδοσ")},
        {QStringLiteral("Кириллица"), QStringLiteral("кириллица")},
        {QStringLiteral("ÉCOLE"), QStringLiteral("école")},
        {QStringLiteral("ＦＵＬＬ"), QStringLiteral("ｆｕｌｌ")},
        {QStringLiteral("中文笔记"), QStringLiteral("中文笔记")},
        {QStringLiteral("Straße"), QStringLiteral("STRASSE")},
        {QStringLiteral("Note"), QStringLiteral("Notes")},
        {QStringLiteral("a/b"), QStringLiteral("a-b")},
    };
    const auto foldedKey = [](const QString& note) {
      QString key = note.trimmed();
      key.replace(QLatin1Char('\\'), QLatin1Char('/'));
      return key.toCaseFolded();
    };
    for (const auto& [written, edited] : corpus) {
      const QString text = QStringLiteral("[[") + written + QStringLiteral("]]\n");
      const auto links = WikiIndex::linksFrom(bridge::wikiScan(text));
      QCOMPARE(links.size(), 1);
      const QJsonArray edits{QJsonObject{{QStringLiteral("id"), links.first().id},
                                         {QStringLiteral("note"), edited},
                                         {QStringLiteral("target"), QStringLiteral("target")}}};
      const QJsonObject result = bridge::wikiRewrite(text, edits);
      QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(written));
      const bool coreSame = result.value(QStringLiteral("changed")).toInt() == 1;
      QVERIFY2(coreSame == (foldedKey(written) == foldedKey(edited)), qPrintable(written + QStringLiteral(" / ") + edited));
    }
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
    // Writable again whatever happens below, so the temporary folder can go.
    const auto restore = qScopeGuard([&] {
      QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser);
    });
    // Some processes (root on Linux) write read-only files anyway: then there
    // is no failure to report, and that part is skipped below.
    bool lockedWritable = false;
    {
      QFile probe(locked);
      lockedWritable = probe.open(QIODevice::ReadWrite);
    }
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
    QVERIFY(!dialogs.isEmpty());
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("3 个文件中的 5 处引用")), qPrintable(dialogs.at(0)));
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("x.md")) && dialogs.at(0).contains(QStringLiteral("locked.md")),
             qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/renamed.md")));
    QCOMPARE(read(x), QStringLiteral("See [[renamed]] and [[renamed#H|T]].\r\n\r\n`[[target]]`\r\n\r\n```\r\n[[target]]\r\n```\r\n"));
    // The open document: changed in the editor, its edits kept, not saved.
    QCOMPARE(read(open), QStringLiteral("Open\n\nbody [[target|go]]\n"));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("Open [[renamed]]\n\nbody [[renamed|go]]\n"));
    if (lockedWritable) QSKIP("this process writes read-only files; no write failure to report");
    QCOMPARE(dialogs.size(), 2);
    QVERIFY2(dialogs.at(1).contains(QStringLiteral("locked.md")), qPrintable(dialogs.at(1)));
    QCOMPARE(read(locked), QStringLiteral("[[target]]\n"));
  }

  void cancelLeavesTheNoteAndLinksAlone() {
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
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/b.md")));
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

  void unsafeMarkdownRenameKeepsBothEditorsAndDiskIntact() {
    for (bool source : {false, true}) {
      const QString root = folder();
      const QString target = write(root + "/target.md", "x\n");
      const QString linker = write(root + "/linker.md", "see [[target]]\n");
      MainWindow w;
      test_helpers::openWindowDoc(w, linker, {}, source);
      QVERIFY(waitIndex(w));
      QJsonObject result;
      const auto dialogs = answering(w, {"更新链接", "知道了"}, [&] { result = w.renameWithLinks(target, "$x$.md"); });
      QVERIFY(result.value("ok").toBool());
      QCOMPARE(dialogs.size(), 2);
      QCOMPARE(read(linker), QString("see [[target]]\n"));
      QCOMPARE(source ? w.currentSourceView()->toPlainText() : test_helpers::windowDraft(w), read(linker));
    }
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

  // A note whose name a link cannot spell (# reads as a heading, | as an
  // alias; | cannot be in a Windows file name, so # is tried) is not offered, so choosing never writes a link to another note.
  void completionSkipsNotesALinkCannotName() {
    const QString root = folder();
    write(root + QStringLiteral("/C# notes.md"), "x\n");
    write(root + QStringLiteral("/Cplain.md"), "x\n");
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
    QTest::keyClicks(source, "[[C");
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QTRY_VERIFY(popup->isVisible());
    for (const auto& item : popup->items()) {
      QVERIFY2(!item.title.contains(QLatin1Char('#')), qPrintable(item.title));
      QVERIFY2(!item.title.contains(QLatin1Char('|')), qPrintable(item.title));
    }
    bool plain = false;
    for (const auto& item : popup->items()) plain = plain || item.title == QStringLiteral("Cplain");
    QVERIFY(plain);
  }

  // Completing inside a link already written ([[Pro|alias]]) replaces the
  // note's name and keeps the alias and the closing brackets.
  void sourceCompletionInsideALinkKeepsItsAlias() {
    const QString root = folder();
    write(root + QStringLiteral("/Project X.md"), "x\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "[[Pr|alias]] and [[Pr#h]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc, {}, true);
    QVERIFY(waitIndex(w));
    w.activateWindow();
    auto* source = w.findChild<SourceView*>();
    source->setFocus();
    QTextCursor cursor = source->textCursor();
    cursor.setPosition(4);  // after "[[Pr"
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "o");
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("Project X"));
    QTest::keyClick(source, Qt::Key_Return);
    QCOMPARE(source->toPlainText(), QStringLiteral("[[Project X|alias]] and [[Pr#h]]\n"));
    // A heading after the name stays too.
    const int at = source->toPlainText().indexOf(QStringLiteral("[[Pr#")) + 4;
    cursor = source->textCursor();
    cursor.setPosition(at);
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "o");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(source, Qt::Key_Return);
    QCOMPARE(source->toPlainText(), QStringLiteral("[[Project X|alias]] and [[Project X#h]]\n"));
    // Table cells escape the alias bar (\|): completion keeps the backslash so
    // the table cell is never split, and a stray ] before ]] is not eaten.
    source->setPlainText(QStringLiteral("| [[Pr\\|alias]] |\n[[Pr text] more]]\n"));
    cursor = source->textCursor();
    cursor.setPosition(6);  // after "| [[Pr"
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "o");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(source, Qt::Key_Return);
    QVERIFY2(source->toPlainText().startsWith(QStringLiteral("| [[Project X\\|alias]] |\n")),
             qPrintable(source->toPlainText()));
    const int stray = source->toPlainText().indexOf(QStringLiteral("[[Pr text]")) + 4;
    cursor = source->textCursor();
    cursor.setPosition(stray);
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "o");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(source, Qt::Key_Return);
    QVERIFY2(source->toPlainText().endsWith(QStringLiteral("[[Project X]] text] more]]\n")),
             qPrintable(source->toPlainText()));
  }

  // A rename while the index is still being built cannot update every link:
  // the user is told first, and the rename goes ahead only if they agree.
  void renameBeforeTheIndexIsReadyWarnsFirst() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), "[[target]]\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "x\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    // Start the folder's index over: it is not ready until its scan lands.
    w.wikiIndex()->setRoot(QString());
    w.wikiIndex()->setRoot(root);
    QVERIFY(!w.wikiIndex()->ready());
    QJsonObject result;
    QStringList dialogs =
        answering(w, {QStringLiteral("取消")}, [&] { result = w.renameWithLinks(target, QStringLiteral("t2.md")); });
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("链接索引还在建立中")), qPrintable(dialogs.at(0)));
    QCOMPARE(result.value("code").toString(), QStringLiteral("CANCELLED"));
    QVERIFY(QFileInfo::exists(target));
    QCOMPARE(read(linker), QStringLiteral("[[target]]\n"));
  }

  // Triggered from the tree's inline rename editor while the index is still
  // building: the confirmation waits until the input event returns rather than
  // nesting a modal event loop inside the editor's key/focus handler. Also
  // checks that finishing an empty-folder scan advances revision().
  void treeRenameBeforeIndexIsReadyDefersDialogUntilInputEnds() {
    const QString empty = folder();
    WikiIndex emptyIndex;
    emptyIndex.setRoot(empty);
    const quint64 beforeRev = emptyIndex.revision();
    QTRY_VERIFY(emptyIndex.ready());
    QVERIFY(emptyIndex.revision() != beforeRev);

    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "x\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    auto* tree = w.findChild<FileTreePanel*>();
    QVERIFY(tree);
    // Hold every worker of the global pool so the index scan cannot finish
    // before the deferred confirmation runs; a two-note folder otherwise
    // scans faster than the deferral and the plan is made again on a ready
    // index, which asks nothing.
    QThreadPool* pool = QThreadPool::globalInstance();
    const int workers = pool->maxThreadCount();
    QSemaphore hold;
    QAtomicInt held;
    for (int i = 0; i < workers; ++i)
      pool->start([&] {
        held.ref();
        hold.acquire();
      });
    bool released = false;
    const auto release = qScopeGuard([&] {
      if (!released) hold.release(workers);
      pool->waitForDone();
    });
    QTRY_COMPARE(held.loadRelaxed(), workers);
    w.wikiIndex()->setRoot(QString());
    w.wikiIndex()->setRoot(root);
    QVERIFY(!w.wikiIndex()->ready());
    bool returnedBeforeModal = false;
    const QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit tree->renameRequested(target, QStringLiteral("t2.md"));
      returnedBeforeModal = !w.findChild<ModalDialog*>();
      QCoreApplication::processEvents();
      QTRY_VERIFY(!w.findChild<ModalDialog*>());
    });
    hold.release(workers);
    released = true;
    QTRY_VERIFY(w.wikiIndex()->ready());
    QVERIFY(returnedBeforeModal);
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("链接索引还在建立中")), qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(target));
  }

  // Typing [[ inside an existing link in document mode must not open a
  // completion popup that refuses to insert on selection.
  void documentCompletionDoesNotOpenInsideAnExistingLink() {
    const QString root = folder();
    write(root + QStringLiteral("/dest.md"), "x\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "See [[dest]] here\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    QVERIFY(view);
    view->setFocus();
    QVERIFY(view->revealText(QStringLiteral("dest")));
    // Collapse the selection to the start of "dest", then step inside the link.
    QTest::keyClick(view, Qt::Key_Left);
    QTest::keyClick(view, Qt::Key_Right);
    QTest::keyClick(view, Qt::Key_Right);
    QTest::keyClicks(view, "[[de");
    QTest::qWait(80);
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QVERIFY(!popup || !popup->isVisible());
  }

  // A UTF-8 BOM on line 0 stays in SourceView's first block: backlink jump and
  // link-by-link retargeting must account for it instead of shifting left by 1.
  void sourceModeBomFirstLineRevealAndRetargetKeepExactPosition() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "body\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), QByteArray("\xEF\xBB\xBF") + "[[target]] end\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800), true);
    QVERIFY(waitIndex(w));
    QCOMPARE(w.wikiIndex()->backlinks(target).size(), 1);
    QTRY_VERIFY(countShown(w));
    // Jump from target's backlinks popup to the BOM-prefixed first line.
    QToolButton* count = toolbar(w)->backlinksButton();
    QTest::mouseClick(count, Qt::LeftButton);
    BacklinksPopup* card = w.backlinksPopup();
    QTRY_VERIFY(card && card->isVisible());
    QCOMPARE(card->rowCount(), 1);
    QTest::mouseClick(card->row(0), Qt::LeftButton);
    QTRY_VERIFY(same(w.documentPath(), linker));
    auto* source = w.findChild<SourceView*>();
    QVERIFY(source && source->isVisible());
    QTRY_COMPARE(source->textCursor().selectedText(), QStringLiteral("[[target]]"));
    // Retargeting while open in source mode updates in place and keeps the BOM.
    QJsonObject result;
    const QStringList dialogs = answering(w, {QStringLiteral("更新链接")}, [&] {
      result = w.renameWithLinks(target, QStringLiteral("renamed.md"));
    });
    QVERIFY(result.value("ok").toBool());
    QCOMPARE(dialogs.size(), 1);
    QCOMPARE(source->toPlainText(), QString(QChar(0xFEFF)) + QStringLiteral("[[renamed]] end\n"));
  }

  // The open document is not in the opened folder: a rename there leaves it
  // alone, since the confirmation never listed it.
  void renameLeavesADocumentOutsideTheFolderAlone() {
    const QString root = folder();
    QDir().mkpath(root + QStringLiteral("/notes"));
    QDir().mkpath(root + QStringLiteral("/elsewhere"));
    const QString target = write(root + QStringLiteral("/notes/target.md"), "x\n");
    const QString linker = write(root + QStringLiteral("/notes/linker.md"), "[[target]]\n");
    const QString outside = write(root + QStringLiteral("/elsewhere/doc.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, outside);
    w.openFolder(root + QStringLiteral("/notes"));
    waitIdle(w, 50);
    QVERIFY(waitIndex(w));
    // The note's own sidebar folder: its index is the one the rename uses.
    QTRY_VERIFY(w.wikiIndexFor(target)->ready());
    QVERIFY(same(w.wikiIndexFor(target)->root(), root + QStringLiteral("/notes")));
    QVERIFY(same(w.documentPath(), outside));
    QJsonObject result;
    const QStringList dialogs =
        answering(w, {QStringLiteral("更新链接")}, [&] { result = w.renameWithLinks(target, QStringLiteral("t2.md")); });
    QVERIFY(result.value("ok").toBool());
    QCOMPARE(dialogs.size(), 1);
    waitIdle(w, 50);
    QCOMPARE(read(linker), QStringLiteral("[[t2]]\n"));
    QCOMPARE(read(outside), QStringLiteral("[[target]]\n"));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("[[target]]\n"));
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

  // The backlinks live in the top bar now: "Markdown 文档 · N 处引用" under the
  // file name, and a card listing them under the count.
  static Toolbar* toolbar(MainWindow& w) { return w.findChild<Toolbar*>(); }
  static bool countShown(MainWindow& w) {
    QToolButton* count = toolbar(w)->backlinksButton();
    return toolbar(w)->backlinkCount() > 0 && count->isVisibleTo(toolbar(w));
  }

  void backlinkCountShowsUnderTheNameAndHidesAtZero() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "one [[target]] and [[target#T]]\n");
    write(root + QStringLiteral("/b.md"), "two [[target|alias]]\n");
    const QString lonely = write(root + QStringLiteral("/lonely.md"), "x\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_COMPARE(toolbar(w)->backlinkCount(), 3);
    QVERIFY(countShown(w));
    QToolButton* count = toolbar(w)->backlinksButton();
    QCOMPARE(count->text(), QStringLiteral("3 处引用"));
    QCOMPARE(count->cursor().shape(), Qt::PointingHandCursor);
    QVERIFY2(count->toolTip().startsWith(QStringLiteral("查看反向链接 (")), qPrintable(count->toolTip()));
    // It follows the status text on the same line, which ends in the separator.
    QLabel* status = nullptr;
    for (QLabel* label : toolbar(w)->findChildren<QLabel*>())
      if (label->text().startsWith(QStringLiteral("Markdown 文档"))) status = label;
    QVERIFY(status);
    QCOMPARE(status->text(), QStringLiteral("Markdown 文档 ·"));
    QVERIFY(qAbs(count->geometry().center().y() - status->geometry().center().y()) <= 2);
    QVERIFY(count->x() >= status->x() + status->fontMetrics().horizontalAdvance(status->text()) - 2);
    // The sidebar keeps two tabs: files and outline.
    QStringList tabs;
    for (QToolButton* tab : w.findChild<SidePanel*>()->findChildren<QToolButton*>(QStringLiteral("sideTab")))
      tabs << tab->text();
    QCOMPARE(tabs, (QStringList{QStringLiteral("文件"), QStringLiteral("大纲")}));
    // Nothing links to this one: no count, and the status line as before.
    w.openPath(lonely);
    waitIdle(w, 50);
    QTRY_COMPARE(toolbar(w)->backlinkCount(), 0);
    QVERIFY(!count->isVisibleTo(toolbar(w)));
    QVERIFY(status->text() == QStringLiteral("Markdown 文档"));
    // Nor without a document.
    MainWindow empty;
    empty.resize(1000, 700);
    empty.show();
    QTest::qWait(20);
    QCOMPARE(toolbar(empty)->backlinkCount(), 0);
    QVERIFY(!toolbar(empty)->backlinksButton()->isVisibleTo(toolbar(empty)));
    w.toggleBacklinks();
    QVERIFY(!w.backlinksPopup()->isVisible());
    // A new link elsewhere shows up without reopening the note.
    write(root + QStringLiteral("/c.md"), "[[lonely]]\n");
    w.wikiIndex()->refresh();
    QTRY_COMPARE_WITH_TIMEOUT(toolbar(w)->backlinkCount(), 1, 5000);
    QTRY_VERIFY(countShown(w));
    QCOMPARE(count->text(), QStringLiteral("1 处引用"));
  }

  void clickingTheCountOpensTheCardAndARowOpensItsNote() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "one\n\ntwo [[target]] three\n");
    write(root + QStringLiteral("/b.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    BacklinksPopup* card = w.backlinksPopup();
    QToolButton* count = toolbar(w)->backlinksButton();
    QTest::mouseClick(count, Qt::LeftButton);
    QTRY_VERIFY(card->isVisible());
    // Opened by click: nothing is preselected until the user hovers or uses keys.
    QCOMPARE(card->current(), -1);
    QVERIFY(!card->row(0)->property("current").toBool());
    QVERIFY(!card->row(1)->property("current").toBool());
    // No heading: the list starts at the card's top.
    QVERIFY(card->card()->findChildren<QLabel*>().size() == 1);  // the truncation note, hidden
    QVERIFY(card->row(0)->mapTo(card->card(), QPoint(0, 0)).y() <= 10);
    QCOMPARE(card->rowCount(), 2);
    QCOMPARE(card->row(0)->backlink().name, QStringLiteral("a"));
    QCOMPARE(card->row(0)->backlink().link.context, QStringLiteral("two [[target]] three"));
    QCOMPARE(QApplication::activePopupWidget(), card);
    QVERIFY(card->isWindow());
    QVERIFY(card->windowFlags() & Qt::FramelessWindowHint);
    QVERIFY(card->testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(count->property("open").toBool());
    // Under the count and left-aligned with it, inside the window.
    QTRY_VERIFY(card->windowOpacity() > 0.99);
    // The entrance moves the window, never the card inside it (a card moved
    // under its shadow effect left a stale strip along its top edge): the card
    // keeps room for its shadow on every side of the window.
    const QRect inWindow = card->card()->geometry();
    QVERIFY(inWindow.left() > 0 && inWindow.top() > 0);
    QVERIFY(inWindow.right() < card->width() - 1 && inWindow.bottom() < card->height() - 1);
    const QRect cardRect = card->cardGeometry();
    const QPoint below = count->mapToGlobal(QPoint(0, count->height()));
    QVERIFY(cardRect.top() >= below.y());
    QVERIFY(cardRect.top() - below.y() < 16);
    QCOMPARE(cardRect.left(), below.x());
    // Narrower than the window and never wider than its design width.
    QVERIFY(cardRect.width() > 180 && cardRect.width() <= 340);
    QVERIFY(QRect(w.mapToGlobal(QPoint(0, 0)), w.size()).contains(cardRect));
    // Each row fits inside the card, one under the other.
    for (int i = 0; i < card->rowCount(); ++i) {
      const QRect row(card->row(i)->mapTo(card->card(), QPoint(0, 0)), card->row(i)->size());
      QVERIFY(card->card()->rect().contains(row));
      if (i > 0) QVERIFY(row.top() >= card->row(i - 1)->mapTo(card->card(), QPoint(0, card->row(i - 1)->height())).y());
    }
    // The rows use the interface font, never the platform dialog font.
    QVERIFY(!card->row(0)->font().family().contains(QStringLiteral("MS Shell Dlg")));
    // A second click on the count closes it again.
    QTest::mouseClick(count, Qt::LeftButton);
    QTRY_VERIFY(!card->isVisible());
    QVERIFY(!count->property("open").toBool());
    QTest::mouseClick(count, Qt::LeftButton);
    QTRY_VERIFY(card->isVisible());
    card->row(1)->click();
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/b.md")), qPrintable(w.documentPath()));
    QVERIFY(!card->isVisible());
  }

  void escAndClicksElsewhereCloseTheCard() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n\nbody\n");
    write(root + QStringLiteral("/a.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    BacklinksPopup* card = w.backlinksPopup();
    w.toggleBacklinks();
    QVERIFY(card->isVisible());
    QTest::keyClick(card, Qt::Key_Escape);
    QTRY_VERIFY(!card->isVisible());
    QVERIFY(same(w.documentPath(), target));
    // Esc closes the card before an open search bar.
    w.findChild<DocumentView*>()->setFocus();
    QTest::keyClick(w.findChild<DocumentView*>(), Qt::Key_F, Qt::ControlModifier);
    QWidget* search = w.findChild<SearchPanel*>();
    QTRY_VERIFY(search && search->isVisible());
    w.toggleBacklinks();
    QVERIFY(card->isVisible());
    QTest::keyClick(card, Qt::Key_Escape);
    QTRY_VERIFY(!card->isVisible());
    QVERIFY(search->isVisible());
    // A press in the document closes it and leaves the document as it was.
    w.toggleBacklinks();
    QVERIFY(card->isVisible());
    auto* view = w.findChild<DocumentView*>();
    QTest::mousePress(view->viewport(), Qt::LeftButton, {}, QPoint(40, 60));
    QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, QPoint(40, 60));
    QTRY_VERIFY(!card->isVisible());
    QVERIFY(same(w.documentPath(), target));
  }

  void keysChooseARowAndReturnOpensIt() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "[[target]]\n");
    write(root + QStringLiteral("/b.md"), "[[target]]\n");
    write(root + QStringLiteral("/c.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    BacklinksPopup* card = w.backlinksPopup();
    // Opened from the count button: nothing is selected until a key moves in.
    QTest::mouseClick(toolbar(w)->backlinksButton(), Qt::LeftButton);
    QTRY_VERIFY(card->isVisible());
    QCOMPARE(card->current(), -1);
    QTest::keyClick(card, Qt::Key_Return);
    QVERIFY(card->isVisible());
    QVERIFY(same(w.documentPath(), target));
    QTest::keyClick(card, Qt::Key_Down);
    QCOMPARE(card->current(), 0);
    card->dismiss();
    QTRY_VERIFY(!card->isVisible());
    // Up from no selection lands on the last row.
    QTest::mouseClick(toolbar(w)->backlinksButton(), Qt::LeftButton);
    QTRY_VERIFY(card->isVisible());
    QCOMPARE(card->current(), -1);
    QTest::keyClick(card, Qt::Key_Up);
    QCOMPARE(card->current(), 2);
    card->dismiss();
    QTRY_VERIFY(!card->isVisible());
    // Opened by shortcut: the first row starts selected so Return opens it at once.
    w.toggleBacklinks(true);
    QVERIFY(card->isVisible());
    QCOMPARE(card->current(), 0);
    QTest::keyClick(card, Qt::Key_Down);
    QCOMPARE(card->current(), 1);
    QVERIFY(card->row(1)->property("current").toBool());
    QVERIFY(!card->row(0)->property("current").toBool());
    QTest::keyClick(card, Qt::Key_Up);
    QTest::keyClick(card, Qt::Key_Up);  // wraps to the last
    QCOMPARE(card->current(), 2);
    QTest::keyClick(card, Qt::Key_Return);
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/c.md")), qPrintable(w.documentPath()));
    QVERIFY(!card->isVisible());
  }

  void backlinksCardHighlightsOnlyOneRowAcrossHoverAndKeys() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "[[target]]\n");
    write(root + QStringLiteral("/b.md"), "[[target]]\n");
    write(root + QStringLiteral("/c.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    BacklinksPopup* card = w.backlinksPopup();
    auto countHighlighted = [card] {
      int lit = 0;
      for (int i = 0; i < card->rowCount(); ++i)
        if (card->row(i)->property("current").toBool()) ++lit;
      return lit;
    };
    auto movePointerTo = [](QWidget* widget, const QPoint& local) {
      QMouseEvent move(QEvent::MouseMove, QPointF(local), QPointF(widget->mapToGlobal(local)),
                       Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(widget, &move);
    };

    // Opened by shortcut: row 0 is highlighted, and a stationary synthetic Enter
    // at the current cursor position does not steal it to another row.
    w.toggleBacklinks(true);
    QTRY_VERIFY(card->isVisible());
    QTRY_VERIFY(card->windowOpacity() > 0.99);
    QCOMPARE(card->current(), 0);
    QCOMPARE(countHighlighted(), 1);
    {
      const QPoint cursorGlobal = QCursor::pos();
      const QPointF local(card->row(2)->mapFromGlobal(cursorGlobal));
      QEnterEvent synthetic(local, local, QPointF(cursorGlobal));
      QApplication::sendEvent(card->row(2), &synthetic);
      QCOMPARE(card->current(), 0);
      QCOMPARE(countHighlighted(), 1);
    }

    // Moving the mouse onto row 1 transfers the single highlight there (row 0 clears).
    const QPoint r1Center = card->row(1)->rect().center();
    const QPoint r1Pos = card->row(1)->mapToGlobal(r1Center) == QCursor::pos() ? r1Center + QPoint(3, 0) : r1Center;
    movePointerTo(card->row(1), r1Pos);
    QCOMPARE(card->current(), 1);
    QCOMPARE(countHighlighted(), 1);
    QVERIFY(!card->row(0)->property("current").toBool());
    QVERIFY(card->row(1)->property("current").toBool());

    // Keyboard navigation takes over from hover and leaves only the new row lit.
    QTest::keyClick(card, Qt::Key_Down);
    QCOMPARE(card->current(), 2);
    QCOMPARE(countHighlighted(), 1);
    QVERIFY(!card->row(1)->property("current").toBool());
    QVERIFY(card->row(2)->property("current").toBool());

    // Moving the mouse again on row 1 takes back the single highlight, and leaving clears it.
    const QPoint r1Pos2 = r1Pos == r1Center ? r1Center + QPoint(3, 0) : r1Center;
    movePointerTo(card->row(1), r1Pos2);
    QCOMPARE(card->current(), 1);
    QCOMPARE(countHighlighted(), 1);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(card->row(1), &leave);
    QCOMPARE(card->current(), -1);
    QCOMPARE(countHighlighted(), 0);
    card->dismiss();
  }

  void shortcutTogglesTheCardInSourceModeToo() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "x\n[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800), true);
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    auto* source = w.findChild<SourceView*>();
    QVERIFY(source->isVisible());
    source->setFocus();
    BacklinksPopup* card = w.backlinksPopup();
    QTest::keyClick(source, Qt::Key_L, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(card->isVisible());
    QCOMPARE(QApplication::activePopupWidget(), card);
    QTest::keyClick(card, Qt::Key_L, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(!card->isVisible());
    // Closing gives the editor its focus back, its text untouched.
    QTRY_VERIFY(source->hasFocus());
    QCOMPARE(source->toPlainText(), QStringLiteral("# T\n"));
    QTest::keyClick(source, Qt::Key_L, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(card->isVisible());
    QTest::keyClick(card, Qt::Key_Return);
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/a.md")), qPrintable(w.documentPath()));
    // The source view selects the link the note was opened from.
    QTRY_COMPARE(source->textCursor().selectedText(), QStringLiteral("[[target]]"));
  }

  void longListsScrollInsideASmallWindow_data() {
    QTest::addColumn<bool>("motion");
    QTest::newRow("animated") << true;
    // Windows with animations turned off (CI runners) opens the card at once.
    QTest::newRow("still") << false;
  }

  void longListsScrollInsideASmallWindow() {
    QFETCH(bool, motion);
    qApp->setProperty("velloraTestSurfaceMotion", motion);
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    for (int i = 0; i < 30; ++i)
      write(root + QStringLiteral("/n%1.md").arg(i, 2, 10, QLatin1Char('0')), "see [[target]] here\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_COMPARE(toolbar(w)->backlinkCount(), 30);
    BacklinksPopup* card = w.backlinksPopup();
    w.toggleBacklinks();
    QVERIFY(card->isVisible());
    QTRY_VERIFY(card->windowOpacity() > 0.99);
    QVERIFY(card->card()->height() <= 420);
    const auto inside = [&] { return QRect(w.mapToGlobal(QPoint(0, 0)), w.size()).adjusted(8, 8, -8, -8).contains(card->cardGeometry()); };
    QVERIFY(inside());
    auto* scroll = card->findChild<QScrollArea*>();
    QVERIFY(scroll->verticalScrollBar()->maximum() > 0);
    // The scroll bar is the app's own, along the card's right edge (just
    // inside its 1 px border) and clear of the 10 px corners; the rows keep
    // their right inset beside it.
    QScrollBar* bar = scroll->verticalScrollBar();
    // The scroll area shows its bar from a queued call once the range is set:
    // without the entrance animation nothing else has run the event loop yet.
    QTRY_VERIFY(bar->isVisible());
    QVERIFY(bar->width() > 0);
    const QRect barRect(bar->mapTo(card->card(), QPoint(0, 0)), bar->size());
    // Along the right edge, inside the card's border.
    QVERIFY2(barRect.right() < card->card()->width() && barRect.right() >= card->card()->width() - 3,
             qPrintable(QString::number(barRect.right())));
    const int corner = theme::radiusCard() - 1;
    const auto slider = [bar] {
      QStyleOptionSlider opt;
      opt.initFrom(bar);
      opt.subControls = QStyle::SC_All;
      opt.orientation = Qt::Vertical;
      opt.minimum = bar->minimum();
      opt.maximum = bar->maximum();
      opt.sliderPosition = bar->sliderPosition();
      opt.sliderValue = bar->value();
      opt.singleStep = bar->singleStep();
      opt.pageStep = bar->pageStep();
      return bar->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, bar);
    };
    QCOMPARE(bar->value(), 0);
    QVERIFY2(barRect.top() + slider().top() >= corner, qPrintable(QString::number(barRect.top() + slider().top())));
    // The rows stop short of the bar.
    const int rowRight = card->row(0)->mapTo(card->card(), QPoint(card->row(0)->width(), 0)).x();
    QVERIFY2(rowRight <= barRect.left(), qPrintable(QString::number(rowRight)));
    // The chosen row is scrolled into view.
    QTest::keyClick(card, Qt::Key_End);
    QCOMPARE(card->current(), 29);
    QTRY_VERIFY(scroll->verticalScrollBar()->value() > 0);
    QCOMPARE(bar->value(), bar->maximum());
    QVERIFY2(barRect.top() + slider().bottom() <= card->card()->height() - corner,
             qPrintable(QString::number(barRect.top() + slider().bottom())));
    // A smaller window keeps the card inside it.
    w.resize(520, 380);
    QTRY_VERIFY(card->isVisible());
    QTRY_VERIFY(inside());
  }

  // ---- Review fixes (wikilinks branch) ----

  // Every wiki link, existing or not, follows Ctrl+click; a plain click only
  // places the caret, so link text can be edited without a dialog.
  void ctrlClickFollowsAndCreatesWhileAPlainClickOnlyPlacesTheCaret() {
    const QString root = folder();
    write(root + QStringLiteral("/dest.md"), "# Dest\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "Go [[dest]] or [[fresh]] now\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc, QSize(1100, 800));
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    QPoint dest = pointOf(*view, QStringLiteral("dest"));
    QVERIFY(dest.x() >= 0);
    QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, dest);
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), doc), qPrintable(w.documentPath()));
    dest = pointOf(*view, QStringLiteral("dest"));
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::ControlModifier, dest);
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/dest.md")), qPrintable(w.documentPath()));
    // Back; a note that does not exist yet.
    w.openPath(doc);
    waitIdle(w, 50);
    QPoint fresh = pointOf(*view, QStringLiteral("fresh"));
    QVERIFY(fresh.x() >= 0);
    QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, fresh);
      QTest::qWait(100);
    });
    QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(QLatin1Char('|'))));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/fresh.md")));
    fresh = pointOf(*view, QStringLiteral("fresh"));
    dialogs = answering(w, {QStringLiteral("新建")}, [&] {
      QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::ControlModifier, fresh);
      QTest::qWait(100);
    });
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 1);
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/fresh.md")));
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/fresh.md")), qPrintable(w.documentPath()));
  }

  // [[../x]], absolute or drive paths and missing folders never create a note
  // outside the open folder, or quietly somewhere else; the dialog names the
  // folder the note really goes to.
  void newNotesStayInsideTheOpenFolder() {
    const QString root = folder();
    QDir().mkpath(root + QStringLiteral("/sub/inner"));
    const QString doc = write(root + QStringLiteral("/sub/doc.md"), "x\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    // Opening the document opened its folder (sub): links are read from there.
    QVERIFY(same(w.wikiIndex()->root(), root + QStringLiteral("/sub")));
    auto* view = w.findChild<DocumentView*>();
    const auto follow = [&](const QString& label, const QStringList& answers) {
      return answering(w, answers, [&] { emit view->linkActivated(QStringLiteral("vellora-wikilink:") + label); });
    };
    QStringList dialogs = follow(QStringLiteral("../../escaped"), {QStringLiteral("知道了")});
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("不在打开的文件夹内")), qPrintable(dialogs.at(0)));
    QVERIFY(!QFileInfo::exists(files_.filePath(QStringLiteral("escaped.md"))));
    QVERIFY(!QFileInfo::exists(QFileInfo(root).absolutePath() + QStringLiteral("/escaped.md")));
    dialogs = follow(QStringLiteral("sub/../../escaped"), {QStringLiteral("知道了")});
    QCOMPARE(dialogs.size(), 1);
    dialogs = follow(QStringLiteral("C:/Windows/escaped"), {QStringLiteral("知道了")});
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("不在打开的文件夹内")), qPrintable(dialogs.at(0)));
    // A folder that does not exist: refused, nothing created anywhere.
    dialogs = follow(QStringLiteral("newdir/note"), {QStringLiteral("知道了")});
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("newdir")) && dialogs.at(0).contains(QStringLiteral("不存在")),
             qPrintable(dialogs.at(0)));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/newdir")));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/sub/newdir")));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/sub/note.md")));
    // An existing folder: the question names it, and the note lands there.
    dialogs = follow(QStringLiteral("inner/made"), {QStringLiteral("新建")});
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("“inner”")), qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/sub/inner/made.md")));
  }

  // A rename that makes the same words name another note (a note of that name
  // now beside the linking one) rewrites the link to keep its note.
  void renamingANoteBesideALinkKeepsTheLinkOnItsNote() {
    const QString root = folder();
    const QString wanted = write(root + QStringLiteral("/x/b.md"), "x\n");
    const QString other = write(root + QStringLiteral("/a/c.md"), "c\n");
    const QString doc = write(root + QStringLiteral("/a/doc.md"), "see [[b]]\n");
    const QString open = write(root + QStringLiteral("/open.md"), "o\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, open);
    QVERIFY(waitIndex(w));
    QVERIFY(same(w.wikiIndex()->resolve(QStringLiteral("b"), doc), wanted));
    QJsonObject result;
    const QStringList dialogs =
        answering(w, {QStringLiteral("更新链接")}, [&] { result = w.renameWithLinks(other, QStringLiteral("b.md")); });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QCOMPARE(dialogs.size(), 1);
    QCOMPARE(read(doc), QStringLiteral("see [[x/b]]\n"));
    QVERIFY(w.wikiIndex()->waitForIdle());
    QVERIFY(same(w.wikiIndex()->resolve(QStringLiteral("x/b"), doc), wanted));
  }

  // Checked before anything is asked: a taken name fails without a dialog
  // about links; a name links cannot spell warns before renaming.
  void renameChecksTheNameFirstAndWarnsAboutNamesLinksCannotSpell() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    write(root + QStringLiteral("/taken.md"), "t\n");
    const QString linker = write(root + QStringLiteral("/linker.md"), "[[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, linker);
    QVERIFY(waitIndex(w));
    QJsonObject result;
    QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] { result = w.renameWithLinks(target, QStringLiteral("taken.md")); });
    QVERIFY(!result.value("ok").toBool());
    QCOMPARE(result.value("code").toString(), QStringLiteral("TARGET_EXISTS"));
    QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(QLatin1Char('|'))));
    dialogs = answering(w, {QStringLiteral("取消")}, [&] { result = w.renameWithLinks(target, QStringLiteral("a#b.md")); });
    QCOMPARE(result.value("code").toString(), QStringLiteral("CANCELLED"));
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("1 处引用无法自动更新")), qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(target));
    QCOMPARE(read(linker), QStringLiteral("[[target]]\n"));
  }

  // A file changed between the plan and the rewrite keeps its text, and the
  // user hears that its links were not updated.
  void aFileChangedSinceThePlanIsReportedNotSilentlySkipped() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "x\n");
    const QString changed = write(root + QStringLiteral("/changed.md"), "[[target]] here\n");
    const QString open = write(root + QStringLiteral("/open.md"), "o\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, open);
    QVERIFY(waitIndex(w));
    QJsonObject result;
    const QByteArray edited = "[[other]] first, then [[target]]\n";
    const QStringList dialogs = answering(
        w, {QStringLiteral("更新链接"), QStringLiteral("知道了")},
        [&] { result = w.renameWithLinks(target, QStringLiteral("moved.md")); },
        [&](int index) { if (index == 0) write(changed, edited); });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QCOMPARE(dialogs.size(), 2);
    QVERIFY2(dialogs.at(1).contains(QStringLiteral("changed.md")) && dialogs.at(1).contains(QStringLiteral("没有更新")),
             qPrintable(dialogs.at(1)));
    QCOMPARE(read(changed), QString::fromUtf8(edited));
  }

  // Paths are told apart by the file system's own rule, everywhere.
  void pathsFollowTheFileSystemsCaseRule() {
    const QString root = folder();
    QDir().mkpath(root);
    const bool sensitive = WikiIndex::caseSensitiveAt(root);
#if defined(Q_OS_WIN)
    QVERIFY(!sensitive);
#elif defined(Q_OS_LINUX)
    QVERIFY(sensitive);
#endif
    QCOMPARE(WikiIndex::samePath(root + QStringLiteral("/Note.md"), root + QStringLiteral("/note.md")), !sensitive);
    QCOMPARE(WikiIndex::isWithin(root.toUpper() + QStringLiteral("/a.md"), root), !sensitive || root.toUpper() == root);
    const QVector<QPair<QString, QString>> moves{{root + QStringLiteral("/Note.md"), root + QStringLiteral("/Renamed.md")}};
    QCOMPARE(WikiIndex::movedPath(root + QStringLiteral("/note.md"), moves) == norm(root + QStringLiteral("/Renamed.md")),
             !sensitive);
    // a.md beside a.markdown: a link with an extension picks that file, and the
    // text that names one of them keeps its extension.
    write(root + QStringLiteral("/a.md"), "x\n");
    write(root + QStringLiteral("/a.markdown"), "y\n");
    const QString from = write(root + QStringLiteral("/from.md"), "z\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());
    QVERIFY(same(index.resolve(QStringLiteral("a.markdown"), from), root + QStringLiteral("/a.markdown")));
    QVERIFY(same(index.resolve(QStringLiteral("a.md"), from), root + QStringLiteral("/a.md")));
    // Without an extension: one of the two, the same one every time.
    const QString picked = index.resolve(QStringLiteral("a"), from);
    QVERIFY2(same(picked, root + QStringLiteral("/a.md")) || same(picked, root + QStringLiteral("/a.markdown")),
             qPrintable(picked));
    QCOMPARE(index.resolve(QStringLiteral("a"), from), picked);
    const QString other = same(picked, root + QStringLiteral("/a.md"))
        ? root + QStringLiteral("/a.markdown") : root + QStringLiteral("/a.md");
    const QString spelled = index.targetFor(other, from);
    QVERIFY2(same(index.resolve(spelled, from), other), qPrintable(spelled));
  }

  // Code made from link text is code: renaming the note never turns it back
  // into a link, and it saves as code.
  void inlineCodeMadeFromALinkStaysCodeAfterARename() {
    const QString source = QStringLiteral("see [[old]] end\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("old")));
    QTest::keyClick(&view, Qt::Key_E, Qt::ControlModifier);
    QVERIFY(wikiFormats(view).isEmpty());
    const int changed = view.retargetWikiLinks([](const QString&) { return QStringLiteral("new"); });
    QCOMPARE(changed, 0);
    const QString draft = test_helpers::spliceDraft(view, source);
    QVERIFY2(draft.contains(QStringLiteral("`old`")) && !draft.contains(QStringLiteral("[[")), qPrintable(draft));
  }

  // Brackets typed into a link's text never break it, and a blank text falls
  // back to the link's own target.
  void editedLinkTextWithBracketsStaysOneValidLink() {
    const QString source = QStringLiteral("Go [[note]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("note")));
    QTest::keyClick(&view, Qt::Key_Left);
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClicks(&view, "[x]");
    const QString draft = test_helpers::spliceDraft(view, source);
    QCOMPARE(draft, QStringLiteral("Go [[note|no x te]] now\n"));
    DocumentView again;
    test_helpers::loadDocument(again, draft);
    QCOMPARE(wikiFormats(again).size(), 1);
    // All of its text replaced by a space: back to [[note]].
    DocumentView blank;
    test_helpers::loadDocument(blank, source);
    QVERIFY(blank.revealText(QStringLiteral("note")));
    QTest::keyClicks(&blank, " ");
    const QString cleared = test_helpers::spliceDraft(blank, source);
    QCOMPARE(cleared, QStringLiteral("Go [[note]] now\n"));
  }

  // Text committed or pasted at once becomes every link it holds; `[[a]]]`
  // is not one.
  void pastedTextConvertsEveryLinkItHolds() {
    const QString source = QStringLiteral("Start\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("Start")));
    QTest::keyClick(&view, Qt::Key_End);
    test_helpers::commitIme(&view, QStringLiteral(" [[a]] and [[b|B]]"), 0, 0, true);
    QCOMPARE(wikiFormats(view).size(), 2);
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("Start [[a]] and [[b|B]]\n"));
    test_helpers::commitIme(&view, QStringLiteral(" [[c]]]"), 0, 0, true);
    QCOMPARE(wikiFormats(view).size(), 2);
    // Closing brackets pasted after a link begun before them.
    QTest::keyClicks(&view, " [[d");
    test_helpers::commitIme(&view, QStringLiteral("]] end"), 0, 0, true);
    QCOMPARE(wikiFormats(view).size(), 3);
  }

  // Enter in the middle of a link leaves one link, not two with one identity.
  void enterInsideALinkSplitsOffPlainText() {
    const QString source = QStringLiteral("Go [[note]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("note")));
    QTest::keyClick(&view, Qt::Key_Left);
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClick(&view, Qt::Key_Return);
    QTest::keyClicks(&view, "x");
    QCOMPARE(wikiFormats(view).size(), 1);
    const QString draft = test_helpers::spliceDraft(view, source);
    QCOMPARE(draft.count(QStringLiteral("[[")), 1);
    QVERIFY2(draft.contains(QStringLiteral("[[note|no]]")) && draft.contains(QStringLiteral("xte now")), qPrintable(draft));
  }

  // "Copy link" on a wiki link copies it as written, never the internal address.
  void copyLinkCopiesTheWikiLinkAsWritten() {
    const QString source = QStringLiteral("Go [[note#H|alias]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard) QSKIP("no clipboard on this platform");
    clipboard->setText(QStringLiteral("before"));
    if (clipboard->text() != QStringLiteral("before")) QSKIP("the clipboard does not keep text here");
    const QPoint at = pointOf(view, QStringLiteral("alias"));
    QVERIFY(at.x() >= 0);
    bool triggered = false;
    QTimer::singleShot(50, &view, [&] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      if (!menu) return;
      for (QAction* action : menu->actions())
        if (action->text() == QStringLiteral("复制链接")) {
          action->trigger();
          triggered = true;
        }
      menu->close();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, at, view.viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(view.viewport(), &event);
    QVERIFY(triggered);
    QCOMPARE(clipboard->text(), QStringLiteral("[[note#H|alias]]"));
  }

  // A switch the user declines, or an open that fails, leaves nothing waiting
  // to be revealed in whatever opens next.
  void declinedOrFailedSwitchesLeaveNoRevealBehind() {
    const QString root = folder();
    const QString dest = write(root + QStringLiteral("/dest.md"), "# H\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "[[dest#H]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    // A failed open: the note is in the index but gone from the disk.
    QVERIFY(QFile::remove(dest));
    answering(w, {QStringLiteral("知道了")}, [&] { emit view->linkActivated(QStringLiteral("vellora-wikilink:dest#H")); });
    waitIdle(w, 50);
    QVERIFY(!w.hasPendingWikiReveal());
    write(dest, "# H\n");
    // Unsaved edits in a document gone from the disk: nothing to decline, the
    // link opens in a new tab and the edited document keeps its own.
    view->setFocus();
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " edit");
    QVERIFY(QFile::remove(doc));
    const QStringList dialogs = answering(w, {QStringLiteral("继续编辑")}, [&] {
      emit view->linkActivated(QStringLiteral("vellora-wikilink:dest#H"));
    });
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 0);
    QTRY_VERIFY(!w.hasPendingWikiReveal());
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(same(w.documentPath(), dest));
    QVERIFY(same(w.tabPath(0), doc));
    QVERIFY(w.tabDirty(0));
  }

  // Input methods: [[ then a composed word completes in both views; the list
  // closes while composing and comes back with what was committed.
  void composedTextAfterBracketsCompletesInBothViews() {
    const QString root = folder();
    write(root + QStringLiteral("/笔记本.md"), "x\n");
    const QString doc = write(root + QStringLiteral("/doc.md"), "Start\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    w.activateWindow();
    auto* view = w.findChild<DocumentView*>();
    auto* popup = w.findChild<WikiCompletionPopup*>();
    view->setFocus();
    QVERIFY(view->revealText(QStringLiteral("Start")));
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " [[");
    QTRY_VERIFY(popup->isVisible());
    test_helpers::sendPreedit(view, QStringLiteral("biji"), {}, true);
    QVERIFY(!popup->isVisible());
    test_helpers::commitIme(view, QStringLiteral("笔记"), 0, 0, true);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("笔记本"));
    QTest::keyClick(view, Qt::Key_Return);
    QVERIFY2(test_helpers::windowDraft(w).contains(QStringLiteral("[[笔记本]]")), qPrintable(test_helpers::windowDraft(w)));
    // The source view.
    w.showSourceMode();
    waitIdle(w, 50);
    auto* source = w.findChild<SourceView*>();
    source->setFocus();
    QTextCursor cursor = source->textCursor();
    cursor.movePosition(QTextCursor::End);
    source->setTextCursor(cursor);
    QTest::keyClicks(source, "[[");
    QTRY_VERIFY(popup->isVisible());
    test_helpers::sendPreedit(source, QStringLiteral("biji"), {}, true);
    QVERIFY(!popup->isVisible());
    test_helpers::commitIme(source, QStringLiteral("笔记"), 0, 0, true);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("笔记本"));
    QTest::keyClick(source, Qt::Key_Return);
    QVERIFY2(source->toPlainText().endsWith(QStringLiteral("[[笔记本]]")), qPrintable(source->toPlainText()));
  }

  // ---- Review fixes, round 2 ----

  // Moving the open note (no link to change) keeps its count in the top bar;
  // a rename that gives a dangling link its note redraws that link.
  void movingOrRenamingKeepsTheCountAndRedrawsLinks() {
    const QString root = folder();
    QDir().mkpath(root + QStringLiteral("/sub"));
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    write(root + QStringLiteral("/a.md"), "see [[target]]\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    noMoveConfirmation(w);
    QVERIFY(waitIndex(w));
    QTRY_COMPARE(toolbar(w)->backlinkCount(), 1);
    auto* tree = w.findChild<FileTreePanel*>();
    QVERIFY(tree);
    const QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit tree->moveRequested(target, root + QStringLiteral("/sub"));
      QTest::qWait(200);
    });
    waitIdle(w, 100);
    QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(QLatin1Char('|'))));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/sub/target.md")));
    QVERIFY2(same(w.documentPath(), root + QStringLiteral("/sub/target.md")), qPrintable(w.documentPath()));
    QCOMPARE(toolbar(w)->backlinkCount(), 1);
    QTest::qWait(400);  // the index's own refresh after the move
    QCOMPARE(toolbar(w)->backlinkCount(), 1);
    // A dangling link whose note appears through a rename.
    const QString doc = write(root + QStringLiteral("/doc.md"), "go [[fresh]] now\n");
    const QString other = write(root + QStringLiteral("/other.md"), "o\n");
    w.openPath(doc);
    waitIdle(w, 50);
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    QTRY_COMPARE(underlineOf(*view, QStringLiteral("fresh")), QTextCharFormat::DashUnderline);
    QJsonObject result;
    answering(w, {QStringLiteral("取消")}, [&] { result = w.renameWithLinks(other, QStringLiteral("fresh.md")); });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QTRY_VERIFY(underlineOf(*view, QStringLiteral("fresh")) != QTextCharFormat::DashUnderline);
  }

  // Ctrl+E on an ordinary Markdown link makes plain code: no address, title,
  // underline or colour left, also once the code is turned off again.
  void inlineCodeFromAMarkdownLinkLeavesNoLinkBehind() {
    const QString source = QStringLiteral("see [text](https://example.com \"T\") end\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QVERIFY(view.revealText(QStringLiteral("text")));
    QTest::keyClick(&view, Qt::Key_E, Qt::ControlModifier);
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("see `text` end\n"));
    QVERIFY(view.revealText(QStringLiteral("text")));
    QTest::keyClick(&view, Qt::Key_E, Qt::ControlModifier);
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("see text end\n"));
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextCharFormat format = it.fragment().charFormat();
        if (!it.fragment().text().contains(QStringLiteral("text"))) continue;
        QVERIFY(!format.isAnchor());
        QVERIFY(format.anchorHref().isEmpty());
        QVERIFY(!format.fontUnderline());
        QVERIFY(!format.hasProperty(QTextFormat::ForegroundBrush));
      }
  }

  // A closing backslash never ends up inside [[ ]]: typed, as edited link
  // text, or from a heading completion (the heading's id is written instead).
  void closingBackslashesNeverBreakALink() {
    {
      const QString source = QStringLiteral("Start\n");
      DocumentView view;
      test_helpers::loadDocument(view, source);
      QVERIFY(view.revealText(QStringLiteral("Start")));
      QTest::keyClick(&view, Qt::Key_End);
      QTest::keyClicks(&view, " [[note\\]]");
      QVERIFY(wikiFormats(view).isEmpty());
      const QString draft = test_helpers::spliceDraft(view, source);
      DocumentView again;
      test_helpers::loadDocument(again, draft);
      QVERIFY2(wikiFormats(again).isEmpty(), qPrintable(draft));
      QVERIFY2(draft.contains(QStringLiteral("note")), qPrintable(draft));
    }
    {
      const QString source = QStringLiteral("Go [[note]] now\n");
      DocumentView view;
      test_helpers::loadDocument(view, source);
      // The link's text edited to end in a backslash: "no|te" -> "no\".
      QVERIFY(view.revealText(QStringLiteral("note")));
      QTest::keyClick(&view, Qt::Key_Left);
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClicks(&view, "\\");
      QTest::keyClick(&view, Qt::Key_Delete);
      QTest::keyClick(&view, Qt::Key_Delete);
      const QString draft = test_helpers::spliceDraft(view, source);
      QCOMPARE(draft, QStringLiteral("Go [[note|no]] now\n"));
    }
    const QString root = folder();
    write(root + QStringLiteral("/dest.md"), "# Top\n\n" + QByteArray("para\n\n").repeated(60) + "## C:\\\n\n" +
                                              QByteArray("more\n\n").repeated(60) + "## Straße Eins\n\n" +
                                              QByteArray("end\n\n").repeated(60));
    const QString doc = write(root + QStringLiteral("/doc.md"), "Start\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, doc);
    QVERIFY(waitIndex(w));
    w.activateWindow();
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    QVERIFY(view->revealText(QStringLiteral("Start")));
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " [[dest#C");
    auto* popup = w.findChild<WikiCompletionPopup*>();
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->items().value(0).title, QStringLiteral("C:\\"));
    QTest::keyClick(view, Qt::Key_Return);
    QVERIFY2(test_helpers::windowDraft(w).contains(QStringLiteral("[[dest#c]]")), qPrintable(test_helpers::windowDraft(w)));
    // What it wrote leads to that heading.
    const QString saved = write(root + QStringLiteral("/saved.md"), "[[dest#c]]\n");
    MainWindow other;
    test_helpers::openWindowDoc(other, saved);
    QVERIFY(waitIndex(other));
    auto* otherView = other.findChild<DocumentView*>();
    emit otherView->linkActivated(QStringLiteral("vellora-wikilink:dest#c"));
    waitIdle(other, 100);
    QVERIFY2(same(other.documentPath(), root + QStringLiteral("/dest.md")), qPrintable(other.documentPath()));
    QTRY_COMPARE(otherView->currentHeadingIndex(), 1);
    // An outline id spelled as written (ß stays ß, as the outline makes it).
    emit otherView->linkActivated(QStringLiteral("vellora-wikilink:dest#heading-Straße-Eins"));
    QTRY_COMPARE(otherView->currentHeadingIndex(), 2);
  }

  // "Copy link" copies the link as it would be saved now, edited text included.
  void copyLinkCopiesTheEditedAlias() {
    const QString source = QStringLiteral("Go [[note|alias]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard) QSKIP("no clipboard on this platform");
    clipboard->setText(QStringLiteral("before"));
    if (clipboard->text() != QStringLiteral("before")) QSKIP("the clipboard does not keep text here");
    // Typed inside the link's text: "a|lias" -> "aNewlias".
    QVERIFY(view.revealText(QStringLiteral("alias")));
    QTest::keyClick(&view, Qt::Key_Left);
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClicks(&view, "New");
    QCOMPARE(test_helpers::spliceDraft(view, source), QStringLiteral("Go [[note|aNewlias]] now\n"));
    const QPoint at = pointOf(view, QStringLiteral("aNewlias"));
    QVERIFY(at.x() >= 0);
    QVERIFY(copyLinkAt(view, at));
    QCOMPARE(clipboard->text(), QStringLiteral("[[note|aNewlias]]"));
  }

  // A backlink whose switch the user declines leaves nothing to reveal later.
  void declinedBacklinkSwitchLeavesNoRevealBehind() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n");
    const QString linker = write(root + QStringLiteral("/a.md"), "one\n\ntwo [[target]] three\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " edit");
    // Unsaved edits in a document gone from the disk: the backlink opens in a
    // new tab, the edited document stays in its own.
    QVERIFY(QFile::remove(target));
    BacklinksPopup* card = w.backlinksPopup();
    w.toggleBacklinks(true);
    QTRY_VERIFY(card->isVisible());
    const QStringList dialogs = answering(w, {QStringLiteral("继续编辑")}, [&] {
      QTest::keyClick(card, Qt::Key_Return);
      QTest::qWait(100);
    });
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 0);
    QTRY_VERIFY(!w.hasPendingWikiReveal());
    QCOMPARE(w.tabCount(), 2);
    QVERIFY2(same(w.documentPath(), linker), qPrintable(w.documentPath()));
    QVERIFY(same(w.tabPath(0), target));
  }

  // Backlinks follow the shared OpenTarget setting and open in a new tab on
  // Ctrl+click or Ctrl+Return, while existing tabs and self-links stay put.
  void backlinksRespectOpenTargetAndCtrlClickOpensNewTab() {
    const QString root = folder();
    const QString target = write(root + QStringLiteral("/target.md"), "# T\n\nself [[target]] here\n");
    const QString a = write(root + QStringLiteral("/a.md"), "alpha [[target]] one\n");
    const QString b = write(root + QStringLiteral("/b.md"), "beta [[target]] two\n");
    const QString c = write(root + QStringLiteral("/c.md"), "gamma [[target]] three\n");
    const QString d = write(root + QStringLiteral("/d.md"), "delta [[target]] four\n");
    const QString e = write(root + QStringLiteral("/e.md"), "epsilon [[target]] five\n");
    auto rowIndexFor = [](BacklinksPopup* card, const QString& name) {
      for (int i = 0; i < card->rowCount(); ++i)
        if (card->row(i)->backlink().name == name) return i;
      return -1;
    };

    MainWindow w;
    test_helpers::openWindowDoc(w, target, QSize(1200, 800));
    QVERIFY(waitIndex(w));
    QTRY_VERIFY(countShown(w));
    BacklinksPopup* card = w.backlinksPopup();
    auto preferences = w.preferences();
    preferences.openTarget = app_settings::OpenTarget::CurrentTab;
    w.setPreferences(preferences);

    // 1. Plain left-click with CurrentTab replaces the clean unpinned tab and keeps history.
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    const int rowA = rowIndexFor(card, QStringLiteral("a"));
    QVERIFY(rowA >= 0);
    QTest::mouseClick(card->row(rowA), Qt::LeftButton);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 1);
    QVERIFY2(same(w.documentPath(), a), qPrintable(w.documentPath()));
    w.goBack();
    waitIdle(w, 100);
    QVERIFY2(same(w.documentPath(), target), qPrintable(w.documentPath()));

    // 2. Ctrl+left-click opens in a new tab, keeps the original tab, and reveals the link.
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    const int rowB = rowIndexFor(card, QStringLiteral("b"));
    QVERIFY(rowB >= 0);
    QTest::mouseClick(card->row(rowB), Qt::LeftButton, Qt::ControlModifier);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 2);
    QVERIFY(same(w.tabPath(0), target));
    QVERIFY2(same(w.documentPath(), b), qPrintable(w.documentPath()));
    QTRY_COMPARE(w.currentDocumentView()->selectedText(), QStringLiteral("target"));

    // 3. Ctrl+left-click on a note already open in another tab activates it without duplicating.
    w.activateTab(0);
    waitIdle(w, 100);
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    const int rowBExisting = rowIndexFor(card, QStringLiteral("b"));
    QVERIFY(rowBExisting >= 0);
    QTest::mouseClick(card->row(rowBExisting), Qt::LeftButton, Qt::ControlModifier);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 1);
    QVERIFY2(same(w.documentPath(), b), qPrintable(w.documentPath()));
    QTRY_COMPARE(w.currentDocumentView()->selectedText(), QStringLiteral("target"));

    // 4. Self-backlinks are excluded from WikiIndex::backlinks; activating one
    // directly with newTab=true still stays in the current tab and reveals it.
    w.activateTab(0);
    waitIdle(w, 100);
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    QCOMPARE(rowIndexFor(card, QStringLiteral("target")), -1);
    card->dismiss();
    const WikiNote* selfNote = w.wikiIndex()->note(target);
    QVERIFY(selfNote && !selfNote->links.isEmpty());
    emit card->backlinkActivated({target, QStringLiteral("target"), selfNote->links.first()}, true);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.currentTab(), 0);
    QVERIFY2(same(w.documentPath(), target), qPrintable(w.documentPath()));
    QTRY_COMPARE(w.currentDocumentView()->selectedText(), QStringLiteral("target"));

    // 5. Keyboard Ctrl+Return opens in a new tab.
    w.toggleBacklinks(true);
    QTRY_VERIFY(card->isVisible());
    const int rowC = rowIndexFor(card, QStringLiteral("c"));
    QVERIFY(rowC >= 0);
    card->setCurrent(rowC);
    QTest::keyClick(card, Qt::Key_Return, Qt::ControlModifier);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 3);
    QVERIFY2(same(w.documentPath(), c), qPrintable(w.documentPath()));

    // 6. Source mode Ctrl+left-click opens in a new tab in source mode and selects [[target]].
    w.activateTab(0);
    waitIdle(w, 100);
    w.showSourceMode();
    waitIdle(w, 100);
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    const int rowD = rowIndexFor(card, QStringLiteral("d"));
    QVERIFY(rowD >= 0);
    QTest::mouseClick(card->row(rowD), Qt::LeftButton, Qt::ControlModifier);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 4);
    QVERIFY2(same(w.documentPath(), d), qPrintable(w.documentPath()));
    QVERIFY(w.currentSourceView()->isVisible());
    QTRY_COMPARE(w.currentSourceView()->textCursor().selectedText(), QStringLiteral("[[target]]"));

    // 7. Plain left-click with OpenTarget::NewTab follows the shared setting and opens a new tab.
    w.activateTab(0);
    waitIdle(w, 100);
    preferences.openTarget = app_settings::OpenTarget::NewTab;
    w.setPreferences(preferences);
    w.toggleBacklinks();
    QTRY_VERIFY(card->isVisible());
    const int rowE = rowIndexFor(card, QStringLiteral("e"));
    QVERIFY(rowE >= 0);
    QTest::mouseClick(card->row(rowE), Qt::LeftButton);
    waitIdle(w, 100);
    QCOMPARE(w.tabCount(), 5);
    QVERIFY2(same(w.documentPath(), e), qPrintable(w.documentPath()));
  }

  // Too narrow for the count: no count and no lone " ·" after the status,
  // which keeps the room the count would have taken. The status is never cut
  // short to make room for the count, whatever the fonts measure.
  void aHiddenCountLeavesNoSeparatorBehind() {
    Toolbar bar;
    const QString name = QStringLiteral("A rather long document name.md");
    bar.setDocumentName(name, QStringLiteral("Markdown 文档"), false);
    bar.setBacklinkCount(3);
    bar.resize(150, 80);
    bar.show();
    QTest::qWait(20);
    QVERIFY(!bar.backlinksButton()->isVisibleTo(&bar));
    QLabel* status = nullptr;
    for (QLabel* label : bar.backlinksButton()->parentWidget()->findChildren<QLabel*>(Qt::FindDirectChildrenOnly))
      if (label->toolTip() != name) status = label;
    QVERIFY(status);
    QVERIFY2(!status->text().contains(QStringLiteral("·")), qPrintable(status->text()));
    QVERIFY(status->width() > 0);
    // Room for the count, but not for the whole status before it: still no
    // count, and the status is not elided to fit one in.
    const QString longStatus = QStringLiteral("Markdown 文档 ").repeated(12).trimmed();
    bar.setDocumentName(name, longStatus, false);
    bar.resize(700, 80);
    QTest::qWait(20);
    QVERIFY(status->fontMetrics().horizontalAdvance(longStatus) > status->width());
    QVERIFY(!bar.backlinksButton()->isVisibleTo(&bar));
    QVERIFY2(!status->text().contains(QStringLiteral("·")), qPrintable(status->text()));
    // Wide enough again: the count and its separator are back.
    bar.setDocumentName(name, QStringLiteral("Markdown 文档"), false);
    bar.resize(1200, 52);
    QTest::qWait(20);
    QVERIFY(bar.backlinksButton()->isVisibleTo(&bar));
    QCOMPARE(status->text(), QStringLiteral("Markdown 文档 ·"));
  }

  // An open folder whose name changes length when case-folded (ß, İ): paths
  // inside it are cut at the real folder's end.
  void foldedRootNamesKeepRelativePathsWhole() {
    const QString root = folder() + QStringLiteral("/Straße İ");
    write(root + QStringLiteral("/a.md"), "[[n]]\n");
    write(root + QStringLiteral("/x/n.md"), "x\n");
    write(root + QStringLiteral("/y/n.md"), "y\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());
    QCOMPARE(index.noteCount(), 3);
    const QString from = root + QStringLiteral("/a.md");
    // x/n.md wins a bare [[n]]; y/n.md needs its folder.
    QCOMPARE(index.targetFor(root + QStringLiteral("/y/n.md"), from), QStringLiteral("y/n"));
    const QString x = index.targetFor(root + QStringLiteral("/x/n.md"), from);
    QVERIFY2(x == QStringLiteral("n") || x == QStringLiteral("x/n"), qPrintable(x));
    QVERIFY(same(index.resolve(x, from), root + QStringLiteral("/x/n.md")));
    QVERIFY(same(index.resolve(QStringLiteral("y/n"), from), root + QStringLiteral("/y/n.md")));
    const auto completions = index.completions(QStringLiteral("n"), from);
    QVERIFY(completions.size() >= 2);
    for (const auto& completion : completions)
      QVERIFY2(same(index.resolve(completion.target, from), completion.path), qPrintable(completion.target));
  }

  // Decomposed (é as e + U+0301, İ as I + U+0307) and composed spellings of a
  // name: one path on macOS, whose file systems open either and give back the
  // stored, decomposed one; two different names on Windows and Linux.
  void composedAndDecomposedSpellingsAreOnePathOnlyOnMac() {
    const QString decomposed = QStringLiteral("/notes/Cafe\u0301 I\u0307/n\u0303.md");
    const QString composed = decomposed.normalized(QString::NormalizationForm_C);
    QVERIFY(decomposed != composed);
    const QString composedFolder = composed.left(composed.lastIndexOf(QLatin1Char('/')));
#if defined(Q_OS_MACOS)
    QCOMPARE(WikiIndex::normalizedPath(decomposed), composed);
    QCOMPARE(FileTreePanel::normalizedPath(decomposed), composed);
    QCOMPARE(WikiIndex::noteName(decomposed), QStringLiteral("\u00f1"));
    QVERIFY(WikiIndex::samePath(decomposed, composed));
    QVERIFY(WikiIndex::isWithin(decomposed, composedFolder));
    QVERIFY(FileTreePanel::samePath(decomposed, composed));
    QVERIFY(FileTreePanel::isInside(decomposed, composedFolder));
    QCOMPARE(WikiIndex::movedPath(decomposed, {{composedFolder, QStringLiteral("/notes/b")}}),
             QStringLiteral("/notes/b/\u00f1.md"));
#else
    QCOMPARE(WikiIndex::normalizedPath(decomposed), decomposed);
    QCOMPARE(FileTreePanel::normalizedPath(decomposed), decomposed);
    QCOMPARE(WikiIndex::noteName(decomposed), QStringLiteral("n\u0303"));
    QVERIFY(!WikiIndex::samePath(decomposed, composed));
    QVERIFY(!WikiIndex::isWithin(decomposed, composedFolder));
    QVERIFY(!FileTreePanel::samePath(decomposed, composed));
    QVERIFY(!FileTreePanel::isInside(decomposed, composedFolder));
    QCOMPARE(WikiIndex::movedPath(decomposed, {{composedFolder, QStringLiteral("/notes/b")}}), decomposed);
#endif
  }

  // A folder and notes stored with decomposed names, as macOS writes them,
  // asked for in the composed spelling dialogs and typing give: the same notes
  // on macOS (the index keeps one form); other names elsewhere.
  void decomposedFolderNamesMatchComposedOnMac() {
    const QString base = folder();
    const QString root = base + QStringLiteral("/Cafe\u0301 I\u0307");
    const QString composed = base + QStringLiteral("/Caf\u00e9 \u0130");
    write(root + QStringLiteral("/a.md"), "[[n]] [[Caf\xc3\xa9]] [[Cafe\xcc\x81]]\n");
    write(root + QStringLiteral("/x/n.md"), "x\n");
    write(root + QStringLiteral("/y/n.md"), "y\n");
    write(root + QStringLiteral("/Cafe\u0301.md"), "c\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());
    QCOMPARE(index.noteCount(), 4);
    const QString from = root + QStringLiteral("/a.md");
    // The spelling the folder was written with works everywhere.
    QVERIFY(index.note(root + QStringLiteral("/y/n.md")));
    QCOMPARE(index.targetFor(root + QStringLiteral("/y/n.md"), from), QStringLiteral("y/n"));
    QVERIFY(same(index.resolve(QStringLiteral("Cafe\u0301"), from), root + QStringLiteral("/Cafe\u0301.md")));
#if defined(Q_OS_MACOS)
    const QString composedFrom = composed + QStringLiteral("/a.md");
    QCOMPARE(index.root(), WikiIndex::normalizedPath(QFileInfo(composed).canonicalFilePath()));
    for (const QString& path : index.paths()) QCOMPARE(path, path.normalized(QString::NormalizationForm_C));
    QVERIFY(index.isInside(composedFrom));
    QVERIFY(index.note(composed + QStringLiteral("/y/n.md")));
    QCOMPARE(index.targetFor(composed + QStringLiteral("/y/n.md"), composedFrom), QStringLiteral("y/n"));
    QVERIFY(same(index.resolve(QStringLiteral("y/n"), composedFrom), composed + QStringLiteral("/y/n.md")));
    // A link written in either spelling names the note.
    QVERIFY(same(index.resolve(QStringLiteral("Caf\u00e9"), from), composed + QStringLiteral("/Caf\u00e9.md")));
    QCOMPARE(index.backlinks(composed + QStringLiteral("/Caf\u00e9.md")).size(), 2);
    QCOMPARE(index.completions(QStringLiteral("Cafe\u0301"), composedFrom).size(), 1);
#else
    QVERIFY(!index.isInside(composed + QStringLiteral("/a.md")));
    QVERIFY(!index.note(composed + QStringLiteral("/y/n.md")));
    QVERIFY(index.resolve(QStringLiteral("Caf\u00e9"), from).isEmpty());
    // Only the link written in the stored spelling names the note.
    const auto links = index.backlinks(root + QStringLiteral("/Cafe\u0301.md"));
    QCOMPARE(links.size(), 1);
    QCOMPARE(links.first().link.note, QStringLiteral("Cafe\u0301"));
#endif
  }

  // An input method that never ends its composition: the fallback that drops
  // it redraws the links skipped meanwhile.
  void droppedCompositionRedrawsSkippedLinks() {
    const QString source = QStringLiteral("Go [[note]] now\n");
    DocumentView view;
    test_helpers::loadDocument(view, source);
    bool resolves = true;
    view.setWikiLinkResolver([&](const QString&) { return resolves; });
    view.show();
    QVERIFY(underlineOf(view, QStringLiteral("note")) != QTextCharFormat::DashUnderline);
    QVERIFY(view.revealText(QStringLiteral("now")));
    QTest::keyClick(&view, Qt::Key_End);
    test_helpers::sendPreedit(&view, QStringLiteral("ni"), {}, true);
    QVERIFY(view.isComposing());
    resolves = false;
    view.refreshWikiLinks();
    QFocusEvent out(QEvent::FocusOut, Qt::OtherFocusReason);
    QCoreApplication::sendEvent(&view, &out);
    QVERIFY(!view.isComposing());
    QCOMPARE(underlineOf(view, QStringLiteral("note")), QTextCharFormat::DashUnderline);
  }

  // A note at the folder's top and one of the same name in a subfolder: a
  // link moved into the subfolder cannot keep naming the top one, and the
  // move says so before anything happens.
  void linksNoSpellingCanKeepAreAnnouncedBeforeAMove() {
    const QString root = folder();
    write(root + QStringLiteral("/a.md"), "top\n");
    write(root + QStringLiteral("/sub/a.md"), "sub\n");
    const QString linker = write(root + QStringLiteral("/l.md"), "see [[a]]\n");
    const QString open = write(root + QStringLiteral("/open.md"), "o\n");
    MainWindow w;
    test_helpers::openWindowDoc(w, open);
    noMoveConfirmation(w);
    QVERIFY(waitIndex(w));
    auto* tree = w.findChild<FileTreePanel*>();
    const QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit tree->moveRequested(linker, root + QStringLiteral("/sub"));
      QTest::qWait(200);
    });
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("1 处引用无法自动更新")) && dialogs.at(0).contains(QStringLiteral("同名")),
             qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(linker));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/sub/l.md")));
    QCOMPARE(read(linker), QStringLiteral("see [[a]]\n"));
  }

  // A note moved into another sidebar folder leaves its old folder's index at
  // once (it never names a path outside that folder); the new folder's index
  // lists it after looking again.
  void aNoteMovedToAnotherFolderChangesIndexes() {
    const QString a = folder();
    const QString b = folder();
    const QString open = write(a + QStringLiteral("/open.md"), "o\n");
    const QString note = write(a + QStringLiteral("/note.md"), "# N\n");
    write(b + QStringLiteral("/other.md"), "x\n");
    MainWindow w;
    noMoveConfirmation(w);
    test_helpers::openWindowDoc(w, open);
    w.openFolder(b);
    waitIdle(w, 50);
    const QPointer<WikiIndex> source = w.wikiIndexFor(note);
    const QPointer<WikiIndex> target = w.wikiIndexFor(b + QStringLiteral("/other.md"));
    QVERIFY(source && target && source != target);
    QTRY_VERIFY(source->ready() && !source->building() && target->ready() && !target->building());
    QVERIFY(source->contains(note));
    const QString moved = b + QStringLiteral("/note.md");
    QVERIFY(!target->contains(moved));
    const QStringList dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit w.findChild<SidePanel*>()->roots()->moveRequested(note, b);
      QTRY_VERIFY(QFileInfo::exists(moved));
      // Checked as soon as the move is done, before any refresh.
      QVERIFY(!source->contains(note));
      QVERIFY(!source->contains(moved));
      for (const QString& path : source->paths()) QVERIFY2(source->isInside(path), qPrintable(path));
    });
    QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(QLatin1Char('|'))));
    QTRY_VERIFY(target->contains(moved));
    QTest::qWait(300);  // the source folder's own refresh after the move
    QVERIFY(source && !source->contains(moved));
    QVERIFY(same(w.documentPath(), open));
  }

  // The open document is in folder A; a note in folder B is renamed or moved.
  // The prompts name B's files by their path inside B, and A is untouched.
  void renamingInAnotherFolderNamesPathsInThatFolder() {
    const QString a = folder();
    const QString b = folder();
    write(a + QStringLiteral("/x.md"), "ax\n");
    const QString doc = write(a + QStringLiteral("/doc.md"), "[[x]]\n");
    const QString target = write(b + QStringLiteral("/sub/target.md"), "t\n");
    const QString plain = write(b + QStringLiteral("/deep/linker.md"), "see [[target]]\n");
    const QString odd = write(b + QStringLiteral("/we#ird [x]/linker.md"), "see [[target]]\n");
    MainWindow w;
    noMoveConfirmation(w);
    test_helpers::openWindowDoc(w, doc);
    w.openFolder(b);
    waitIdle(w, 50);
    QTRY_VERIFY(w.wikiIndexFor(target)->ready() && !w.wikiIndexFor(target)->building());
    QVERIFY(same(w.wikiIndexFor(target)->root(), b));
    QVERIFY(waitIndex(w));
    QVERIFY(same(w.wikiIndex()->root(), a));
    QJsonObject result;
    QStringList dialogs = answering(w, {QStringLiteral("更新链接")}, [&] {
      result = w.renameWithLinks(target, QStringLiteral("renamed.md"));
    });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("· deep/linker.md")), qPrintable(dialogs.at(0)));
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("· we#ird [x]/linker.md")), qPrintable(dialogs.at(0)));
    waitIdle(w, 50);
    QCOMPARE(read(plain), QStringLiteral("see [[renamed]]\n"));
    QCOMPARE(read(odd), QStringLiteral("see [[renamed]]\n"));
    // A's document and its links are as they were.
    QVERIFY(same(w.documentPath(), doc));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("[[x]]\n"));
    QVERIFY(same(w.wikiIndex()->root(), a));
    QVERIFY(same(w.wikiIndex()->resolve(QStringLiteral("x"), doc), a + QStringLiteral("/x.md")));

    // Moving one into a folder links cannot spell names it by its path in B.
    const QString nested = write(b + QStringLiteral("/n/a.md"), "nested\n");
    write(b + QStringLiteral("/a.md"), "top\n");
    write(b + QStringLiteral("/l.md"), "see [[n/a]]\n");
    QDir().mkpath(b + QStringLiteral("/w#x"));
    w.wikiIndexFor(nested)->refresh();
    QTRY_VERIFY(w.wikiIndexFor(nested)->contains(nested) && !w.wikiIndexFor(nested)->building());
    dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit w.findChild<SidePanel*>()->roots()->moveRequested(nested, b + QStringLiteral("/w#x"));
      QTest::qWait(200);
    });
    waitIdle(w, 50);
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("“w#x/a.md”")), qPrintable(dialogs.at(0)));
    QVERIFY(QFileInfo::exists(nested));
    QVERIFY(same(w.documentPath(), doc));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("[[x]]\n"));
  }

  // On-demand heading reads: a transient failure is never cached as empty,
  // and updating a note clears its cached headings even when size matches.
  void headingsCacheRecoversAfterFailureAndClearsOnUpdate() {
    const QString root = folder();
    const QString path = write(root + QStringLiteral("/a.md"), "# One\n");
    WikiIndex index;
    index.setRoot(root);
    QVERIFY(index.waitForIdle());

    // Temporarily missing on disk while still indexed: returns empty, not cached.
    QVERIFY(QFile::remove(path));
    QVERIFY(index.headings(path).isEmpty());
    write(path, "# One\n");
    QCOMPARE(index.headings(path), QStringList{QStringLiteral("One")});

    // Same-length rewrite + updateFile: cached headings are invalidated.
    write(path, "# Two\n");
    index.updateFile(path);
    QCOMPARE(index.headings(path), QStringList{QStringLiteral("Two")});
  }

  // A sidebar folder opened through a symbolic link / NTFS junction keeps that
  // link prefix in FileTreePanel while WikiIndex normalizes its root to the
  // canonical target: wikiIndexFor() still finds that folder's index for
  // renames, cross-root moves, deletes and paths whose target no longer exists.
  void symlinkRootOperationsMatchTheirOwnIndex() {
    const QString a = folder();
    const QString realB = folder();
    const QString linkB = folder();
    const QString aliasB = folder();
    QVERIFY(QDir().mkpath(realB));
    const QString linkError = makeDirLink(linkB, realB);
    if (!linkError.isEmpty()) QSKIP(qPrintable(linkError));
    bool linked = true;
    const auto unlinkGuard = qScopeGuard([&] {
      if (linked) removeDirLink(linkB);
    });
    const QString aliasError = makeDirLink(aliasB, realB);
    if (!aliasError.isEmpty()) QSKIP(qPrintable(aliasError));
    const auto aliasGuard = qScopeGuard([&] { removeDirLink(aliasB); });
    const auto deleterGuard = qScopeGuard([] { bridge::setDiskDeleterForTesting({}); });
    bridge::setDiskDeleterForTesting([](const QString& path, bool) {
      const bool removed = QFileInfo(path).isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
      return removed ? 0 : static_cast<int>(0x80004005u);
    });

    const QString doc = write(a + QStringLiteral("/doc.md"), "[[x]]\n");
    write(a + QStringLiteral("/x.md"), "ax\n");
    const QString carry = write(a + QStringLiteral("/carry.md"), "carry\n");
    const QString targetReal = write(realB + QStringLiteral("/sub/target.md"), "t\n");
    const QString linkerReal = write(realB + QStringLiteral("/deep/linker.md"), "see [[target]]\n");
    const QString goneReal = write(realB + QStringLiteral("/gone.md"), "g\n");
    const QString canonicalA = WikiIndex::normalizedPath(QFileInfo(a).canonicalFilePath());
    const QString canonicalB = WikiIndex::normalizedPath(QFileInfo(realB).canonicalFilePath());
    const QString linkTarget = linkB + QStringLiteral("/sub/target.md");
    const QString linkGone = linkB + QStringLiteral("/gone.md");

    MainWindow w;
    noMoveConfirmation(w);
    test_helpers::openWindowDoc(w, doc);
    w.openFolder(linkB);
    waitIdle(w, 50);

    QVERIFY(waitIndex(w));
    WikiIndex* indexA = w.wikiIndex();
    QVERIFY(same(indexA->root(), canonicalA));
    WikiIndex* indexB = w.wikiIndexFor(linkTarget);
    QVERIFY(indexB && indexB != indexA);
    QVERIFY2(!same(linkB, canonicalB), qPrintable(linkB));
    QVERIFY2(same(indexB->root(), canonicalB), qPrintable(indexB->root()));
    QTRY_VERIFY(indexB->ready() && !indexB->building());
    QCOMPARE(w.wikiIndexFor(linkB), indexB);
    // Missing leaf under the symlink root: resolves existing ancestor + tail.
    QCOMPARE(w.wikiIndexFor(linkB + QStringLiteral("/missing/future.md")), indexB);
    // Another link to the same real folder (not registered as a root key):
    // verifies canonical & ancestor resolution independently of key lookup.
    QCOMPARE(w.wikiIndexFor(aliasB + QStringLiteral("/sub/target.md")), indexB);
    QCOMPARE(w.wikiIndexFor(aliasB + QStringLiteral("/missing/future.md")), indexB);
    QVERIFY(indexB->contains(targetReal));
    QVERIFY(indexB->contains(goneReal));

    // Rename through the symlink path while folder A is active: B's links update.
    QJsonObject result;
    QStringList dialogs = answering(w, {QStringLiteral("更新链接")}, [&] {
      result = w.renameWithLinks(linkTarget, QStringLiteral("renamed.md"));
    });
    QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("message").toString()));
    QCOMPARE(dialogs.size(), 1);
    QVERIFY2(dialogs.at(0).contains(QStringLiteral("· deep/linker.md")), qPrintable(dialogs.at(0)));
    waitIdle(w, 50);
    QCOMPARE(read(linkerReal), QStringLiteral("see [[renamed]]\n"));
    QVERIFY(indexB->contains(realB + QStringLiteral("/sub/renamed.md")));
    QVERIFY(!indexB->contains(targetReal));
    QVERIFY(same(w.documentPath(), doc));
    QCOMPARE(test_helpers::windowDraft(w), QStringLiteral("[[x]]\n"));

    // Cross-root move from A into the symlink root: B's index refreshes and lists it.
    const QString movedReal = realB + QStringLiteral("/carry.md");
    QVERIFY(!indexB->contains(movedReal));
    dialogs = answering(w, {QStringLiteral("取消")}, [&] {
      emit w.findChild<SidePanel*>()->roots()->moveRequested(carry, linkB);
      QTRY_VERIFY(QFileInfo::exists(movedReal));
    });
    QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(QLatin1Char('|'))));
    QVERIFY(!indexA->contains(carry));
    QTRY_VERIFY(indexB->contains(movedReal));

    // Delete via the symlink path: post-deletion lookup still hits B's index.
    dialogs = answering(w, {QStringLiteral("删除")}, [&] {
      emit w.findChild<SidePanel*>()->roots()->deleteRequested(linkGone);
      QTRY_VERIFY(!QFileInfo::exists(goneReal));
    });
    QCOMPARE(dialogs.size(), 1);
    QTRY_VERIFY(!indexB->contains(goneReal));

    // Even if the symlink itself is gone, the root-key prefix fallback finds B.
    QVERIFY(removeDirLink(linkB));
    linked = false;
    QCOMPARE(w.wikiIndexFor(linkB + QStringLiteral("/sub/renamed.md")), indexB);
  }

  void newWikiNoteDuringExportLeavesNoFileBehind() {
    const QString root = folder();
    QByteArray content("# Doc\n\nSee [[missing]].\n\n");
    for (int i = 0; i < 80; ++i) content += QByteArray("Line ") + QByteArray::number(i) + "\n\n";
    const QString doc = write(root + QStringLiteral("/doc.md"), content);
    MainWindow w;
    test_helpers::openWindowDoc(w, doc, QSize(1100, 760));
    QVERIFY(waitIndex(w));
    auto* view = w.findChild<DocumentView*>();
    QVERIFY(view);
    view->setFocus();
    QTest::keyClick(view, Qt::Key_End);
    QTest::keyClicks(view, " edit");
    QTRY_VERIFY(w.tabDirty(0));

    const QString missing = root + QStringLiteral("/missing.md");
    QVERIFY(w.exportTo(0, root + QStringLiteral("/out.html")) != nullptr);
    QVERIFY(w.exportJob() != nullptr);
    const QStringList blocked = answering(w, {QStringLiteral("新建")}, [&] {
      emit view->linkActivated(QStringLiteral("vellora-wikilink:missing"));
    });
    QCOMPARE(blocked, QStringList());
    QVERIFY(!QFileInfo::exists(missing));
    QVERIFY(!w.wikiIndex()->contains(missing));
    QVERIFY(same(w.documentPath(), doc));
    QCOMPARE(w.tabCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(w.exportJob() == nullptr, 10000);

    // After export finishes, confirming the wiki link creates and opens the note normally.
    const QStringList created = answering(w, {QStringLiteral("新建")}, [&] {
      emit view->linkActivated(QStringLiteral("vellora-wikilink:missing"));
    });
    QCOMPARE(created.size(), 1);
    waitIdle(w, 50);
    QVERIFY(QFileInfo::exists(missing));
    QVERIFY(same(w.documentPath(), missing));
    QCOMPARE(w.tabCount(), 2);
  }
};

QTEST_MAIN(WikilinkRegressions)
#include "wikilink_regressions.moc"
