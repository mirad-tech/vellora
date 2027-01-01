#include <QtWidgets>
#include <QtTest>
#include <QTextLayout>
#include <QInputMethodEvent>
#include "bridge.h"
#include "document_view.h"
#include "remote_images.h"
#include "theme.h"
#include "source_view.h"
#include "ui_text.h"
#include "test_helpers.h"
#include <QtGui/private/qdnd_p.h>

// QDropEvent::source() reports the drag Qt is running. The offscreen platform
// cannot run a real QDrag, so a move inside a view registers a QDrag started
// from that view as the running one, as QDrag::exec does; Qt's text control
// then takes its own "move within this widget" path (remove, then insert).
namespace {
using DragObjectMember = QPointer<QDrag> QDragManager::*;
DragObjectMember dragObjectMember();
template <DragObjectMember Member>
struct DragObjectAccess {
  friend DragObjectMember dragObjectMember() { return Member; }
};
template struct DragObjectAccess<&QDragManager::m_object>;
}  // namespace

class CapturingPreview : public DocumentView {
 public:
  explicit CapturingPreview(QWidget* parent):DocumentView(parent) {}
  QString written;
  int writes=0;
 protected:
  bool writeCodeClipboard(const QString& text) override {written=text;++writes;return true;}
};

class ImeRawRegressions : public QObject {
  Q_OBJECT
  static void load(DocumentView& view, const QString& text, int width = 820) {
    test_helpers::loadDocument(view, text, {}, QSize(width, 800));
    view.relayout();
  }
  static QString draft(DocumentView& view, const QString& source) { return test_helpers::spliceDraft(view, source); }
  static void composing(DocumentView& view,const QString& text,int cursor) {
    QList<QInputMethodEvent::Attribute> attrs;
    attrs.append(QInputMethodEvent::Attribute(QInputMethodEvent::Cursor,cursor,1,QVariant()));
    QTextCharFormat underline;underline.setUnderlineStyle(QTextCharFormat::DashUnderline);
    attrs.append(QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat,0,text.size(),underline));
    QInputMethodEvent event(text,attrs);QApplication::sendEvent(&view,&event);QApplication::processEvents();
    (void)view.document()->size();
  }
  static QPoint textPoint(DocumentView& view,const QString& text) {
    const auto found=view.document()->find(text);if(found.isNull())return {};
    const auto block=found.block();const int offset=found.selectionStart()-block.position();
    const auto line=block.layout()->lineForTextPosition(offset);
    const auto rect=view.document()->documentLayout()->blockBoundingRect(block);
    return QPoint(qRound(rect.left()+line.cursorToX(offset)+view.contentLeft()+2),
      qRound(rect.top()+line.y()+line.height()/2+view.topPadding()-view.scrollValue()));
  }
  static QString tasks() {
    QString result;for(int i=0;i<9;++i)result+=QString("- [ ] task %1\n").arg(i);
    return result+"\nFollowing paragraph\n";
  }
  // Cross-block selections must not join text into a rule, code block, table
  // spacer or HTML preview placeholder (Qt keeps the first block's format).
  // Shift+Left at the start of the following paragraph selects only that
  // boundary; every edit path must keep the paragraph in the saved Markdown.
  static bool outsideFence(const QString& markdown,const QString& needle) {
    const int at=markdown.indexOf(needle);if(at<0)return false;
    return markdown.left(at).count(QStringLiteral("```"))%2==0;
  }
  static void selectRange(DocumentView& view,int anchor,int position) {
    view.cursor_.setPosition(anchor);view.cursor_.setPosition(position,QTextCursor::KeepAnchor);
  }
  static int positionOf(DocumentView& view,const QString& text,int offset=0) {
    const auto found=view.document()->find(text);return found.isNull()?-1:found.selectionStart()+offset;
  }
  static QTextBlock blockWith(DocumentView& view,const QString& text) {
    const auto found=view.document()->find(text);return found.isNull()?QTextBlock():found.block();
  }
  // A viewport point that the source view resolves to `position`.
  static bool pointAt(SourceView& view, int position, QPoint* out) {
    if (position < 0 || position >= view.document()->characterCount()) return false;
    QTextCursor at(view.document());
    at.setPosition(position);
    const QPoint base = view.cursorRect(at).center();
    for (int dx = 0; dx <= 12; dx = dx > 0 ? -dx : -dx + 1) {
      const QPoint point = base + QPoint(dx, 0);
      if (view.cursorForPosition(point).position() == position) {
        *out = point;
        return true;
      }
    }
    return false;
  }
  struct DropResult {
    bool located = false;
    bool moveAccepted = false;
    bool dropAccepted = false;
  };
  static DropResult dispatchDropAt(SourceView& view, int position, const QMimeData* mime,
                                   bool internalSource, Qt::DropAction action) {
    DropResult result;
    QPoint point;
    if (!pointAt(view, position, &point)) {
      qWarning() << "no viewport point for position" << position;
      return result;
    }
    result.located = true;
    QDrag* drag = internalSource ? new QDrag(view.viewport()) : nullptr;
    QDragManager* manager = QDragManager::self();
    if (drag) manager->*dragObjectMember() = drag;
    QDragEnterEvent enter(QPointF(point), action, mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &enter);
    QDragMoveEvent move(QPointF(point), action, mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &move);
    result.moveAccepted = move.isAccepted();
    QDropEvent drop(QPointF(point), action, mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &drop);
    result.dropAccepted = drop.isAccepted();
    if (drag) {
      manager->*dragObjectMember() = nullptr;
      delete drag;
    }
    QApplication::processEvents();
    return result;
  }
  // Drags `view`'s selection to `position`, as a move started in the view
  // itself (internal) or as a copy coming from elsewhere (external).
  static DropResult dropAt(SourceView& view, int position, const QString& text, bool internal,
                           Qt::DropAction action = Qt::MoveAction) {
    QMimeData mime;
    mime.setText(text);
    const Qt::DropAction effectiveAction = internal ? action : Qt::CopyAction;
    return dispatchDropAt(view, position, &mime, internal, effectiveAction);
  }
  static void selectSource(SourceView& view, int from, int to) {
    QTextCursor cursor(view.document());
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
  }
 private slots:
  void boundarySelectionKeepsFollowingParagraph_data() {
    QTest::addColumn<QString>("source");QTest::addColumn<QString>("kept");QTest::addColumn<QString>("action");
    const QList<QPair<QString,QPair<QString,QString>>> fixtures{
      {"rule",{"Intro\n\n---\n\nTail paragraph here.\n","---"}},
      {"code",{"```text\ncode line\n```\n\nTail paragraph here.\n","code line"}},
      {"table",{"| a | b |\n| --- | --- |\n| c | d |\n\nTail paragraph here.\n","| c | d |"}},
      {"html",{"<p align=\"center\">Banner text</p>\n\nTail paragraph here.\n","Banner text"}}};
    for(const auto& fixture:fixtures)
      for(const QString action:{"backspace","delete","type","paste","ime","enter","shift-enter"})
        QTest::newRow(qPrintable(fixture.first+"-"+action))<<fixture.second.first<<fixture.second.second<<action;
  }
  void boundarySelectionKeepsFollowingParagraph() {
    QFETCH(QString,source);QFETCH(QString,kept);QFETCH(QString,action);
    DocumentView view;load(view,source);
    const int start=positionOf(view,"Tail paragraph");QVERIFY(start>0);
    view.cursor_.setPosition(start);
    QTest::keyClick(&view,Qt::Key_Left,Qt::ShiftModifier);
    QVERIFY(view.cursor_.hasSelection());
    QVERIFY(view.document()->findBlock(view.cursor_.selectionStart())!=view.document()->findBlock(view.cursor_.selectionEnd()));
    QString inserted;
    if(action=="backspace")QTest::keyClick(&view,Qt::Key_Backspace);
    else if(action=="delete")QTest::keyClick(&view,Qt::Key_Delete);
    else if(action=="type"){QTest::keyClicks(&view,"X");inserted="X";}
    else if(action=="paste"){
      auto* clipboard=QApplication::clipboard();const QString saved=clipboard->text();
      clipboard->setText("PASTED ");QTest::keyClick(&view,Qt::Key_V,Qt::ControlModifier);clipboard->setText(saved);inserted="PASTED ";
    } else if(action=="ime"){
      QInputMethodEvent commit;commit.setCommitString(QStringLiteral("中"));QApplication::sendEvent(&view,&commit);inserted=QStringLiteral("中");
    } else if(action=="enter")QTest::keyClick(&view,Qt::Key_Return);
    else if(action=="shift-enter")QTest::keyClick(&view,Qt::Key_Return,Qt::ShiftModifier);
    QApplication::processEvents();
    const QString saved=draft(view,source);
    QVERIFY2(outsideFence(saved,inserted+"Tail paragraph here."),qPrintable(saved));
    if(action!="backspace"&&action!="delete")QVERIFY2(saved.contains(kept),qPrintable(saved));
    if(action=="backspace"&&kept!="---")QVERIFY2(saved.contains(kept),qPrintable(saved));
    // What the screen shows is what is saved: the paragraph sits in a block
    // that serializes its own text, not in a rule, code or placeholder block.
    const QTextBlock shown=blockWith(view,"Tail paragraph here.");
    QVERIFY(shown.isValid());QVERIFY(view.mergesSafely(shown));
    QVERIFY(view.document()->toPlainText().contains(inserted+"Tail paragraph here."));
  }
  void crossBlockSelectionKeepsBothSides_data() {
    QTest::addColumn<QString>("from");QTest::addColumn<int>("fromOffset");
    QTest::addColumn<QString>("to");QTest::addColumn<int>("toOffset");
    QTest::addColumn<QStringList>("outside");QTest::addColumn<QStringList>("inside");QTest::addColumn<QStringList>("gone");
    QTest::newRow("code-into-paragraph")<<"code line"<<5<<"Tail paragraph"<<5
      <<QStringList{"paragraph here.","Intro text"}<<QStringList{"code X"}<<QStringList{"line","Tail","---"};
    QTest::newRow("paragraph-into-code")<<"Intro text"<<6<<"code line"<<5
      <<QStringList{"Intro X","Tail paragraph here."}<<QStringList{"line"}<<QStringList{"Intro text","code line"};
    QTest::newRow("whole-code-into-paragraph")<<"code line"<<0<<"Tail paragraph"<<5
      <<QStringList{"Xparagraph here.","Intro text"}<<QStringList{}<<QStringList{"code line","Tail","```"};
    QTest::newRow("rule-into-paragraph")<<"Rule"<<-1<<"Tail paragraph"<<5
      <<QStringList{"Xparagraph here.","Intro text"}<<QStringList{"code line"}<<QStringList{"Tail","---"};
  }
  void crossBlockSelectionKeepsBothSides() {
    QFETCH(QString,from);QFETCH(int,fromOffset);QFETCH(QString,to);QFETCH(int,toOffset);
    QFETCH(QStringList,outside);QFETCH(QStringList,inside);QFETCH(QStringList,gone);
    const QString source="Intro text\n\n```text\ncode line\n```\n\n---\n\nTail paragraph here.\n";
    DocumentView view;load(view,source);
    int anchor=-1;
    if(from=="Rule"){ // start of the rule block, right after the code block
      const QTextBlock code=blockWith(view,"code line");QVERIFY(code.isValid());anchor=code.next().position();
    } else anchor=positionOf(view,from,fromOffset);
    const int position=positionOf(view,to,toOffset);QVERIFY(anchor>=0);QVERIFY(position>anchor);
    selectRange(view,anchor,position);QTest::keyClicks(&view,"X");QApplication::processEvents();
    const QString saved=draft(view,source);
    for(const auto& text:outside)QVERIFY2(outsideFence(saved,text),qPrintable(saved));
    for(const auto& text:inside)QVERIFY2(saved.contains(text)&&!outsideFence(saved,text),qPrintable(saved));
    for(const auto& text:gone)QVERIFY2(!saved.contains(text),qPrintable(saved));
    // Undo restores the original Markdown in one step.
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QApplication::processEvents();
    QCOMPARE(draft(view,source),source);
  }
  void codeTabAcrossBlocksIsRefused() {
    const QString source="Intro text\n\n```text\ncode line\n```\n\nTail paragraph here.\n";
    DocumentView view;load(view,source);
    selectRange(view,positionOf(view,"Intro text",2),positionOf(view,"code line",4));
    QTest::keyClick(&view,Qt::Key_Tab);QApplication::processEvents();
    QCOMPARE(draft(view,source),source);
    selectRange(view,positionOf(view,"Tail paragraph",3),positionOf(view,"code line",4));
    QTest::keyClick(&view,Qt::Key_Backtab,Qt::ShiftModifier);QApplication::processEvents();
    QCOMPARE(draft(view,source),source);
  }
  void temporaryReadOnlyBlocksWritesAndPreservesReading() {
    const QString source = "Body text\n\n- [ ] task\n\n" + QString("Long paragraph.\n\n").repeated(35);
    DocumentView view; load(view, source);
    QVERIFY(view.revealText("Body"));
    QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClicks(&view, "!");
    QApplication::processEvents();
    view.setSearchQuery("Body", true);
    const auto before = view.document()->toPlainText();
    const auto edits = view.pendingEdits();
    const auto selected = view.selectionState();
    const auto copied = view.selectionMime();
    QVERIFY(view.document()->isUndoAvailable());
    QSignalSpy edited(&view, &DocumentView::contentEdited);
    view.setReadOnly(true);
    QVERIFY(view.isReadOnly());
    QCOMPARE(view.selectionState(), selected);
    QVERIFY(!view.inputMethodQuery(Qt::ImEnabled).toBool());
    QTest::keyClicks(&view, "replacement");
    QKeyEvent altText(QEvent::KeyPress, Qt::Key_E, Qt::AltModifier, "e");
    QApplication::sendEvent(&view, &altText);
    for (int key : {Qt::Key_Backspace, Qt::Key_Delete, Qt::Key_Return, Qt::Key_Tab})
      QTest::keyClick(&view, Qt::Key(key));
    for (int key : {Qt::Key_X, Qt::Key_V, Qt::Key_Z, Qt::Key_Y, Qt::Key_B})
      QTest::keyClick(&view, Qt::Key(key), Qt::ControlModifier);
    QTest::keyClick(&view, Qt::Key_2, Qt::ControlModifier | Qt::AltModifier);
    QVERIFY(!view.replaceCurrent("changed"));
    QCOMPARE(view.replaceAll("changed"), 0);
    QInputMethodEvent preedit("composition", {});
    QApplication::sendEvent(&view, &preedit);
    QInputMethodEvent commit; commit.setCommitString("changed", 0, 4);
    QApplication::sendEvent(&view, &commit);
    QVERIFY(!view.isComposing());
    QCOMPARE(view.document()->toPlainText(), before);
    QCOMPARE(view.selectionState(), selected);
    QCOMPARE(view.selectionMime(), copied);
    QCOMPARE(view.pendingEdits(), edits);
    QVERIFY(view.document()->isUndoAvailable());
    QVERIFY(!view.document()->isRedoAvailable());
    QCOMPARE(edited.count(), 0);
    const auto task = view.document()->find("task").block();
    const auto taskBounds = view.document()->documentLayout()->blockBoundingRect(task);
    const auto line = task.layout()->lineAt(0);
    const QPoint marker(qRound(taskBounds.left() + line.cursorToX(0) + view.contentLeft() + 2),
                        qRound(taskBounds.top() + line.y() + line.height() / 2 + view.topPadding() - view.scrollValue()));
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, marker);
    QCOMPARE(view.document()->toPlainText(), before);
    QTest::keyClick(&view, Qt::Key_A, Qt::ControlModifier);
    QVERIFY(!view.selectionMime().value("text").toString().isEmpty());
    QTest::keyClick(&view, Qt::Key_End, Qt::ControlModifier);
    QVERIFY(view.scrollValue() > 0);
    QCOMPARE(view.document()->toPlainText(), before);
    view.restoreSelectionState(selected);
    view.setReadOnly(false);
    QVERIFY(!view.isReadOnly());
    QVERIFY(view.inputMethodQuery(Qt::ImEnabled).toBool());
    QTest::keyClicks(&view, "X");
    QVERIFY(view.document()->toPlainText() != before);
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(view.document()->toPlainText(), before);
  }
  void temporaryReadOnlySeparatesTypingUndo() {
    DocumentView view; load(view, "Body\n");
    QVERIFY(view.revealText("Body")); QTest::keyClick(&view, Qt::Key_Right);
    QTest::keyClicks(&view, "before");
    const auto beforeLock = view.document()->toPlainText();
    QVERIFY(view.typingContinuation_);
    const auto selection = view.selectionState();
    view.setReadOnly(true); view.setReadOnly(false);
    QCOMPARE(view.selectionState(), selection);
    QTest::keyClicks(&view, "after");
    QVERIFY(view.document()->toPlainText().contains("beforeafter"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(view.document()->toPlainText(), beforeLock);
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QVERIFY(!view.hasPendingEdits());
  }
  void sourceReadOnlyRejectsCompositionAndRecovers() {
    SourceView view; view.setMarkdown("Body text\n"); view.show(); view.setFocus();
    QTextCursor selection = view.textCursor(); selection.setPosition(0);
    selection.setPosition(4, QTextCursor::KeepAnchor); view.setTextCursor(selection);
    QSignalSpy composition(&view, &SourceView::compositionStateChanged);
    view.setReadOnly(true);
    QInputMethodEvent preedit("composition", {}); QApplication::sendEvent(&view, &preedit);
    QInputMethodEvent commit; commit.setCommitString("changed", 0, 4);
    QApplication::sendEvent(&view, &commit);
    QVERIFY(!view.isComposing()); QCOMPARE(composition.count(), 0);
    QCOMPARE(view.toPlainText(), QString("Body text\n"));
    QCOMPARE(view.selectedText(), QString("Body"));
    QVERIFY(!view.document()->isUndoAvailable());
    view.setReadOnly(false);
    QInputMethodEvent accepted; accepted.setCommitString("New");
    QApplication::sendEvent(&view, &accepted);
    QCOMPARE(view.toPlainText(), QString("New text\n"));
    QVERIFY(view.document()->isUndoAvailable());
  }
  void rawImageResizeOnFocusUpdatesParentHeight_data() {
    QTest::addColumn<bool>("childFocus");
    QTest::newRow("root-focus") << false;
    QTest::newRow("child-focus") << true;
  }
  void rawImageResizeOnFocusUpdatesParentHeight() {
    QFETCH(bool, childFocus);
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString imagePath = dir.filePath("a.png");
    QImage image(48, 48, QImage::Format_RGB32); image.fill(Qt::red); QVERIFY(image.save(imagePath));
    const QString source = "<div><img src=\"a.png\"></div>\n\nTail\n";
    QFile file(dir.filePath("sample.md")); QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(source.toUtf8()), source.toUtf8().size()); file.close();
    DocumentView view; view.resize(820, 800); view.show();
    view.setPlan(bridge::planFor(source).value("plan").toObject(), file.fileName());
    view.setPreviewContext(source); QApplication::processEvents();
    QCOMPARE(view.rawSurfaces_.size(), 1);
    auto* child = view.rawSurfaces_.begin()->preview.data(); QVERIFY(child);
    view.viewport()->grab(); child->viewport()->grab();
    if (childFocus) {
      child->setFocus(); QApplication::processEvents(); QVERIFY(child->hasFocus());
    }
    auto placeholder = [&] {
      for (auto block = view.document()->begin(); block.isValid(); block = block.next())
        if (block.blockFormat().hasProperty(QTextFormat::UserProperty + 28)) return block;
      return QTextBlock();
    };
    const auto raw = placeholder(); QVERIFY(raw.isValid());
    auto geometry = [&] {
      const auto rawBounds = view.document()->documentLayout()->blockBoundingRect(raw);
      const auto tail = view.document()->find("Tail").block();
      const auto tailBounds = view.document()->documentLayout()->blockBoundingRect(tail);
      return QVector<qreal>{child->document()->size().height(), rawBounds.height(), tailBounds.top()};
    };
    auto previous = geometry();
    QSignalSpy edited(&view, &DocumentView::contentEdited);
    QSignalSpy childEdited(child, &DocumentView::contentEdited);
    const QDateTime stamp = QDateTime::currentDateTimeUtc().addSecs(10);
    int generation = 0;
    for (int height : {300, 24}) {
      image = QImage(48, height, QImage::Format_RGB32); image.fill(Qt::blue);
      QVERIFY(image.save(imagePath));
      QFile touched(imagePath); QVERIFY(touched.open(QIODevice::ReadWrite));
      QVERIFY(touched.setFileTime(stamp.addSecs(++generation), QFileDevice::FileModificationTime));
      touched.close();
      QFocusEvent focus(QEvent::FocusIn);
      QApplication::sendEvent(childFocus ? child : &view, &focus);
      QApplication::processEvents();
      const auto current = geometry();
      for (int component = 0; component < current.size(); ++component) {
        if (height == 300) QVERIFY(current[component] > previous[component]);
        else QVERIFY(current[component] < previous[component]);
      }
      QVERIFY(qAbs((current[2] - previous[2]) - (current[1] - previous[1])) <= 1);
      QVERIFY(child->height() + 1 >= qCeil(current[0]));
      if (childFocus) {
        QFocusEvent rootFocus(QEvent::FocusIn); QApplication::sendEvent(&view, &rootFocus);
        QApplication::processEvents(); QCOMPARE(geometry(), current);
      }
      QVERIFY(!view.hasPendingEdits()); QVERIFY(!child->hasPendingEdits());
      QVERIFY(!view.document()->isUndoAvailable()); QVERIFY(!child->document()->isUndoAvailable());
      QCOMPARE(edited.count(), 0); QCOMPARE(childEdited.count(), 0);
      QCOMPARE(draft(view, source), source);
      previous = current;
    }
    QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), source.toUtf8());
  }
  void structuralImageFormatsReserveHeight_data() {
    QTest::addColumn<int>("key");QTest::addColumn<int>("mods");
    QTest::newRow("heading")<<int(Qt::Key_2)<<int(Qt::ControlModifier|Qt::AltModifier);
    QTest::newRow("body")<<int(Qt::Key_0)<<int(Qt::ControlModifier|Qt::AltModifier);
    QTest::newRow("list")<<int(Qt::Key_8)<<int(Qt::ControlModifier|Qt::ShiftModifier);
    QTest::newRow("quote")<<int(Qt::Key_B)<<int(Qt::ControlModifier|Qt::ShiftModifier);
  }
  void structuralImageFormatsReserveHeight() {
    QFETCH(int,key);QFETCH(int,mods);QTemporaryDir dir;QImage png(300,300,QImage::Format_ARGB32);png.fill(Qt::blue);QVERIFY(png.save(dir.filePath("sample.png")));
    const QString source="above\n\nprefix ![image](sample.png \"title\") suffix\n\nfollowing\n";
    DocumentView v;v.resize(822,932);v.show();v.setPlan(bridge::planFor(source).value("plan").toObject(),dir.filePath("sample.md"));v.setPreviewContext(source);QApplication::processEvents();
    auto b=v.document()->find("prefix").block();v.restoreSelectionState({b.position(),b.position()});
    QTest::keyClick(&v,Qt::Key(key),Qt::KeyboardModifiers(mods));QApplication::processEvents();
    QCOMPARE(b.blockFormat().lineHeightType(),int(QTextBlockFormat::MinimumHeight));QVERIFY(b.layout()->lineAt(0).y()>=-1);
    QVERIFY(draft(v,source).contains("![image](sample.png \"title\")"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(v,source),source);
  }
  void htmlImagePreviewShowsTheWholeImage() {
    // A large image in an HTML block is measured at the column width, so the
    // preview grows to the whole picture instead of a small scrolling box.
    QTemporaryDir dir;QImage png(2400,3200,QImage::Format_RGB32);png.fill(Qt::red);QVERIFY(png.save(dir.filePath("big.png")));
    const QString source="<p align=\"center\">\n  <img src=\"big.png\">\n</p>\n\nTail\n";
    DocumentView v;v.resize(1300,800);v.show();v.setPlan(bridge::planFor(source).value("plan").toObject(),dir.filePath("sample.md"));
    v.setPreviewContext(source);QApplication::processEvents();
    QCOMPARE(v.rawSurfaces_.size(),1);auto* child=v.rawSurfaces_.begin().value().preview.data();QVERIFY(child);
    const qreal expected=v.contentWidth()*3200.0/2400.0;
    QVERIFY2(child->document()->size().height()>=expected,qPrintable(QString::number(child->document()->size().height())));
    QTRY_VERIFY(child->height()>=qFloor(child->document()->size().height()));
    v.relayout();QTRY_VERIFY(child->isVisible());QTRY_COMPARE(child->verticalScrollBar()->maximum(),0);
    // A new reading width, set while the settings page hides the document,
    // repaints the picture at the new column width.
    const int before=theme::documentMaxWidth();v.hide();theme::setDocumentMaxWidth(before+200);v.applyReadingWidth();
    v.show();QVERIFY(QTest::qWaitForWindowExposed(&v));QApplication::processEvents();
    QCOMPARE(child->imageBoxes_.size(),1);QCOMPARE(qRound(child->imageBoxes_.first().rect.width()),v.contentWidth());
    theme::setDocumentMaxWidth(before);
  }
  void imageParagraphToCodeKeepsMarkdownLiteral_data() {
    QTest::addColumn<QString>("source");
    QTest::newRow("single") << QString("prefix ![image](sample.png \"title\") suffix\n");
    QTest::newRow("adjacent") << QString("prefix ![image](sample.png \"title\")![image](sample.png \"title\") suffix\n");
    QTest::newRow("soft-break") << QString("prefix ![image](sample.png \"title\")\nnext line\n");
    QTest::newRow("linked") << QString("prefix [![image](sample.png \"title\")](https://example.com) suffix\n");
  }
  void imageParagraphToCodeKeepsMarkdownLiteral() {
    QTemporaryDir dir;QImage png(20,20,QImage::Format_ARGB32);png.fill(Qt::blue);QVERIFY(png.save(dir.filePath("sample.png")));
    QFETCH(QString,source);
    DocumentView v;v.resize(822,932);v.show();v.setPlan(bridge::planFor(source).value("plan").toObject(),dir.filePath("sample.md"));v.setPreviewContext(source);QApplication::processEvents();
    auto b=v.document()->find("prefix").block();v.restoreSelectionState({b.position(),b.position()});QTest::keyClick(&v,Qt::Key_C,Qt::ControlModifier|Qt::AltModifier);
    const QString saved=draft(v,source);QVERIFY2(saved.contains("![image](sample.png \"title\")"),qPrintable(saved));QVERIFY(!saved.contains(QChar::ObjectReplacementCharacter));QVERIFY2(saved.contains(source.trimmed()),qPrintable(saved));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(v,source),source);
  }
  void nestedTaskQuoteRoundTripKeepsDepth() {
    const QString source="- [ ] parent\n  - [x] child\n";DocumentView v;load(v,source);auto b=v.document()->find("child").block();v.restoreSelectionState({b.position()+3,b.position()+3});const qreal margin=b.blockFormat().leftMargin();
    QTest::keyClick(&v,Qt::Key_B,Qt::ControlModifier|Qt::ShiftModifier);QTest::keyClick(&v,Qt::Key_B,Qt::ControlModifier|Qt::ShiftModifier);
    QCOMPARE(b.blockFormat().leftMargin(),margin);QCOMPARE(draft(v,source),source);
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(v,source),source);
  }
  void shiftedListKeyCodes_data() {
    QTest::addColumn<int>("key");QTest::addColumn<bool>("ordered");
    QTest::newRow("digit7")<<int(Qt::Key_7)<<true;QTest::newRow("ampersand")<<int(Qt::Key_Ampersand)<<true;
    QTest::newRow("digit8")<<int(Qt::Key_8)<<false;QTest::newRow("asterisk")<<int(Qt::Key_Asterisk)<<false;
  }
  void shiftedListKeyCodes() {
    QFETCH(int,key);QFETCH(bool,ordered);const QString source="plain item\n";DocumentView v;load(v,source);auto b=v.document()->find("plain").block();v.restoreSelectionState({b.position(),b.position()});
    QTest::keyClick(&v,Qt::Key(key),Qt::ControlModifier|Qt::ShiftModifier);QVERIFY(draft(v,source).startsWith(ordered?"1. plain":"- plain"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(v,source),source);
  }
  void searchOriginSelectionUsesCurrentHitColour() {
    const QString source="TOKEN TOKEN\n";DocumentView v;load(v,source);v.setSearchQuery("TOKEN",true);v.focusSearchResult(0);QApplication::processEvents();
    auto countColour=[&](QColor c){const QImage im=v.viewport()->grab().toImage();int n=0;for(int y=0;y<im.height();++y)for(int x=0;x<im.width();++x)if(im.pixelColor(x,y)==c)++n;return n;};
    QVERIFY(countColour(theme::searchCurrentBg())>20);const auto selection=v.selectionState();v.restoreSelectionState(selection);QApplication::processEvents();QVERIFY(countColour(theme::selectionBg())>20);
    v.focusSearchResult(0);v.setSearchQuery(QString(),false);QApplication::processEvents();QVERIFY(countColour(theme::selectionBg())>20);QCOMPARE(draft(v,source),source);
  }

  void fixtureInlineImagesReserveRealLineHeight() {
    const QString root=QFINDTESTDATA("../../tests/fixtures/full-document/document.md");QVERIFY(!root.isEmpty());
    // Dedicated fixture independent of user documents and removed root assets.
    QFile original(root);QVERIFY(original.open(QIODevice::ReadOnly));const QByteArray bytes=original.readAll();
    QTemporaryDir dir;QVERIFY(dir.isValid());QVERIFY(QDir(dir.path()).mkpath("assets/icons"));
    QImage png(300,300,QImage::Format_ARGB32);png.fill(Qt::blue);QVERIFY(png.save(dir.filePath("assets/icons/icon-source.png")));
    QFile copy(dir.filePath("fixture.md"));QVERIFY(copy.open(QIODevice::WriteOnly));QCOMPARE(copy.write(bytes),qint64(bytes.size()));copy.close();
    const QString source=QString::fromUtf8(bytes);DocumentView view;view.resize(822,932);view.show();
    view.setPlan(bridge::planFor(source).value("plan").toObject(),copy.fileName());view.setPreviewContext(source);QApplication::processEvents();view.relayout();
    int originalImageCount=-1;
    auto verifyGeometry=[&]() {
    int imageCount=0;bool contained=true;
    for(auto block=view.document()->begin();block.isValid();block=block.next()) {
      int count=0;for(auto it=block.begin();!it.atEnd();++it){const auto f=it.fragment();if(f.isValid()&&f.text().contains(QChar::ObjectReplacementCharacter)&&f.charFormat().hasProperty(QTextFormat::UserProperty+4))count+=f.text().count(QChar::ObjectReplacementCharacter);}
      if(!count)continue;imageCount+=count;const auto rect=view.document()->documentLayout()->blockBoundingRect(block);
      qInfo()<<"image block"<<block.blockNumber()<<"count"<<count<<"bounds"<<rect<<"lineheight/type"<<block.blockFormat().lineHeight()<<block.blockFormat().lineHeightType()<<"indent"<<block.blockFormat().textIndent();
      qreal previousBottom=0;
      // QTextLayout line bounds can extend below blockBoundingRect (font
      // leading); compare the actual ink allocation with the next block,
      // rather than requiring those two different Qt rectangles to coincide.
      auto* layout=block.layout();for(int n=0;n<layout->lineCount();++n){const auto line=layout->lineAt(n);qInfo()<<"image line"<<n<<"y/h/ascent"<<line.y()<<line.height()<<line.ascent();if(line.y() < previousBottom-1)contained=false;previousBottom=line.y()+line.height();}
      if(block.next().isValid()&&block.next().isVisible())contained=contained&&view.document()->documentLayout()->blockBoundingRect(block.next()).top()>=rect.top()+previousBottom-1;
    }
    QVERIFY(imageCount>=2);if(originalImageCount<0)originalImageCount=imageCount;else QCOMPARE(imageCount,originalImageCount);
    QVERIFY2(contained,"Inline image line protrudes outside allocated paragraph, overlapping neighboring text");
    };
    verifyGeometry();QCOMPARE(draft(view,source).toUtf8(),bytes);
    for(int width:{420,1000,822}){view.resize(width,932);QApplication::processEvents();verifyGeometry();QCOMPARE(draft(view,source).toUtf8(),bytes);}
    QTextBlock imageBlock;
    for(auto block=view.document()->begin();block.isValid();block=block.next())if(block.blockFormat().intProperty(QTextFormat::UserProperty+1)==6){imageBlock=block;break;}
    QVERIFY(imageBlock.isValid());view.restoreSelectionState({imageBlock.position()+imageBlock.length()-1,imageBlock.position()+imageBlock.length()-1});
    QTest::keyClicks(&view,"X");QApplication::processEvents();verifyGeometry();
    QVERIFY(draft(view,source).contains("X"));QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QApplication::processEvents();
    verifyGeometry();QCOMPARE(draft(view,source).toUtf8(),bytes);
  }
  void preeditUsesLayoutWithoutChangingSourceAndReflows() {
    const QString source="prefix suffix\n";DocumentView view;load(view,source,640);
    auto found=view.document()->find("suffix");QVERIFY(!found.isNull());
    view.restoreSelectionState({found.selectionStart(),found.selectionStart()});
    const auto block=view.cursor_.block();auto* layout=block.layout();const int at=view.cursor_.positionInBlock();
    const qreal before=layout->lineForTextPosition(at).cursorToX(at);const auto original=view.document()->toPlainText();
    composing(view,QStringLiteral("中文"),1);
    QCOMPARE(layout->preeditAreaText(),QStringLiteral("中文"));QCOMPARE(layout->preeditAreaPosition(),at);
    const qreal after=layout->lineForTextPosition(at+2).cursorToX(at+2);
    QVERIFY2(after>before+8,"Following text must make room for composition, not be covered by an overlay");
    QCOMPARE(view.document()->toPlainText(),original);QCOMPARE(draft(view,source),source);QVERIFY(!view.document()->isUndoAvailable());
    const int shortLines=layout->lineCount();composing(view,QStringLiteral("中文").repeated(90),10);
    QVERIFY2(layout->lineCount()>shortLines,"Long preedit must participate in line wrapping");
    QCOMPARE(view.document()->toPlainText(),original);
    composing(view,{},0);QVERIFY(layout->preeditAreaText().isEmpty());QVERIFY(!view.isComposing());
    QCOMPARE(layout->lineCount(),shortLines);QCOMPARE(draft(view,source),source);
  }
  void candidateRectangleTracksInternalCursorAndQueries() {
    const QString source="prefix suffix\n";DocumentView view;load(view,source);
    const auto found=view.document()->find("suffix");view.restoreSelectionState({found.selectionStart(),found.selectionStart()});
    const auto block=view.cursor_.block();const int at=view.cursor_.positionInBlock();
    composing(view,QStringLiteral("候选文本"),0);
    const QRectF first=view.inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    composing(view,QStringLiteral("候选文本"),3);
    const QRectF current=view.inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    const auto line=block.layout()->lineForTextPosition(at+3);const auto rect=view.document()->documentLayout()->blockBoundingRect(block);
    const qreal expected=rect.left()+line.cursorToX(at+3)+view.contentLeft();
    QVERIFY(current.left()>first.left()+8);QVERIFY(qAbs(current.left()-expected)<=2);
    QVERIFY(qAbs(current.top()-(rect.top()+line.y()+view.topPadding()-view.scrollValue()))<=2);
    QCOMPARE(view.inputMethodQuery(Qt::ImSurroundingText).toString(),block.text());
    QCOMPARE(view.inputMethodQuery(Qt::ImCursorPosition).toInt(),at);
    QCOMPARE(view.inputMethodQuery(Qt::ImAnchorPosition).toInt(),at);
    QVERIFY(view.inputMethodQuery(Qt::ImCurrentSelection).isValid());
    QVERIFY(view.inputMethodQuery(Qt::ImCurrentSelection).toString().isEmpty());
    QVERIFY(view.inputMethodQuery(Qt::ImFont).canConvert<QFont>());
    QVERIFY(view.inputMethodQuery(Qt::ImAnchorRectangle).toRectF().isValid());
    composing(view,{},0);
  }
  void selectionCompositionCommitsOnceAndUndoRestores() {
    const QString source="before SELECT after\n";DocumentView view;load(view,source);
    const auto selected=view.document()->find("SELECT");view.restoreSelectionState({selected.selectionStart(),selected.selectionEnd()});
    const auto original=view.document()->toPlainText();
    QCOMPARE(view.inputMethodQuery(Qt::ImCurrentSelection).toString(),QString("SELECT"));
    composing(view,QStringLiteral("替换"),1);
    QCOMPARE(view.document()->toPlainText(),original);QCOMPARE(draft(view,source),source);
    QCOMPARE(view.inputMethodQuery(Qt::ImCurrentSelection).toString(),QString("SELECT"));
    QInputMethodEvent commit;commit.setCommitString(QStringLiteral("替换"));QApplication::sendEvent(&view,&commit);
    QVERIFY(!view.isComposing());QVERIFY(view.cursor_.block().layout()->preeditAreaText().isEmpty());
    QCOMPARE(draft(view,source),QStringLiteral("before 替换 after\n"));
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(view,source),source);
  }
  void entireMixedDocumentCompositionFlattensOnceAndUndoRestores() {
    const QString source="# Heading\n\n- first\n- second\n\n```text\ncode\n```\n";
    DocumentView view;load(view,source);
    const QString original=view.document()->toPlainText();
    QTest::keyClick(&view,Qt::Key_A,Qt::ControlModifier);QVERIFY(view.cursor_.hasSelection());
    composing(view,QStringLiteral("整篇替换"),2);
    QCOMPARE(view.document()->toPlainText(),original);QCOMPARE(draft(view,source),source);
    QInputMethodEvent commit;commit.setCommitString(QStringLiteral("整篇替换"));QApplication::sendEvent(&view,&commit);
    const QString replaced=draft(view,source);
    QCOMPARE(replaced.trimmed(),QStringLiteral("整篇替换"));
    const auto blocks=bridge::planFor(replaced).value("plan").toObject().value("blocks").toArray();
    QCOMPARE(blocks.size(),1);QCOMPARE(blocks.first().toObject().value("type").toString(),QString("paragraph"));
    QVERIFY(!view.isComposing());QVERIFY(view.cursor_.block().layout()->preeditAreaText().isEmpty());
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);
    QCOMPARE(draft(view,source),source);QCOMPARE(view.document()->toPlainText(),original);
  }
  void anchorRectangleUsesAnchorAcrossLinesNotCursor() {
    const QString source="first paragraph anchor\n\nsecond paragraph cursor\n";
    DocumentView view;load(view,source);
    const auto start=view.document()->find("anchor"),end=view.document()->find("cursor");QVERIFY(!start.isNull());QVERIFY(!end.isNull());
    const int anchor=start.selectionStart(),cursor=end.selectionEnd();view.restoreSelectionState({anchor,cursor});
    const QTextBlock block=view.document()->findBlock(anchor);const auto line=block.layout()->lineForTextPosition(anchor-block.position());
    const auto bounds=view.document()->documentLayout()->blockBoundingRect(block);
    const QRectF actual=view.inputMethodQuery(Qt::ImAnchorRectangle).toRectF();
    const QRectF caret=view.inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    const qreal x=bounds.left()+line.cursorToX(anchor-block.position())+view.contentLeft()+view.viewport()->x();
    const qreal y=bounds.top()+line.y()+view.topPadding()-view.scrollValue()+view.viewport()->y();
    qInfo()<<"anchor"<<actual<<"cursor"<<caret<<"expected"<<QPointF(x,y);
    QVERIFY(qAbs(actual.left()-x)<=2);QVERIFY(qAbs(actual.top()-y)<=2);
    QVERIFY(actual.top()+actual.height()<caret.top());
    QCOMPARE(view.inputMethodQuery(Qt::ImCurrentSelection).toString(),view.cursor_.selectedText());
    QCOMPARE(draft(view,source),source);
  }
  void nonPopupFocusLossEndsTransientCompositionWithoutWritingSource() {
    const QString source="before after\n";DocumentView view;load(view,source);
    const auto found=view.document()->find("after");view.restoreSelectionState({found.selectionStart(),found.selectionStart()});
    const auto block=view.cursor_.block();const QString original=view.document()->toPlainText();
    composing(view,QStringLiteral("未提交"),2);QVERIFY(view.isComposing());
    // Synthetic preedit has no platform-owned commit; the fallback must discard
    // only transient layout state, never turn uncommitted text into authored text.
    QFocusEvent focus(QEvent::FocusOut,Qt::OtherFocusReason);QApplication::sendEvent(&view,&focus);QApplication::processEvents();
    QVERIFY(!view.isComposing());QVERIFY(block.layout()->preeditAreaText().isEmpty());
    QCOMPARE(view.document()->toPlainText(),original);QCOMPARE(draft(view,source),source);
    QVERIFY(!view.document()->isUndoAvailable());
  }
  void nineTaskItemsAreCompactAndDoNotCoverFollowingText() {
    const QString source=tasks();DocumentView view;load(view,source);QVERIFY(view.rawSurfaces_.isEmpty());
    qreal previous=-1,lastBottom=0;int count=0;
    for(auto block=view.document()->begin();block.isValid();block=block.next())if(block.text().contains("task ")) {
      QVERIFY(block.blockFormat().hasProperty(QTextFormat::UserProperty+36));
      const auto rect=view.document()->documentLayout()->blockBoundingRect(block);
      if(previous>=0){QCOMPARE(block.blockFormat().topMargin(),qreal(4));QVERIFY(qAbs(rect.top()-previous-32)<=2);}
      previous=rect.top();lastBottom=rect.bottom();++count;
    }
    QCOMPARE(count,9);
    const auto following=view.document()->find("Following paragraph").block();
    QVERIFY(lastBottom<=view.document()->documentLayout()->blockBoundingRect(following).top());
    QCOMPARE(draft(view,source),source);
  }
  void renderedTasksToggleSaveUndoAndReopen() {
    const QString source=tasks();QTemporaryDir dir;QVERIFY(dir.isValid());QFile file(dir.filePath("tasks.md"));
    QVERIFY(file.open(QIODevice::WriteOnly));file.write(source.toUtf8());file.close();
    const auto opened=bridge::openDocument(file.fileName());QVERIFY(opened.value("ok").toBool());
    const auto info=opened.value("document").toObject();DocumentView view;load(view,source);
    const auto block=view.document()->find("task 0").block();
    const QPoint marker=textPoint(view,block.text().left(1));QTest::mouseClick(view.viewport(),Qt::LeftButton,Qt::NoModifier,marker);
    QVERIFY(block.blockFormat().boolProperty(QTextFormat::UserProperty+36));
    QString expected=source;expected.replace(0,5,"- [x]");QCOMPARE(draft(view,source),expected);
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(view,source),source);
    QTest::mouseClick(view.viewport(),Qt::LeftButton,Qt::NoModifier,marker);QCOMPARE(draft(view,source),expected);
    const auto saved=bridge::saveDocument(info.value("path").toString(),expected,info.value("sessionId").toString());QVERIFY(saved.value("ok").toBool());
    QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(QString::fromUtf8(file.readAll()),expected);file.close();
    const auto reopened=bridge::openDocument(file.fileName());QVERIFY(reopened.value("ok").toBool());
    DocumentView again;load(again,expected);QVERIFY(again.rawSurfaces_.isEmpty());QCOMPARE(draft(again,expected),expected);
  }
  void fixtureChecklistEditsRenderedTextWithoutRawActivation() {
    const QString fixture=QFINDTESTDATA("../../tests/fixtures/full-document/document.md");QVERIFY(!fixture.isEmpty());
    // Never discover or modify an arbitrary document in the workspace root.
    QFile file(fixture);QVERIFY(file.open(QIODevice::ReadOnly));const QByteArray bytes=file.readAll();const QString source=QString::fromUtf8(bytes);
    DocumentView view;load(view,source);QCOMPARE(draft(view,source).toUtf8(),bytes);
    QTextBlock task;for(auto b=view.document()->begin();b.isValid();b=b.next())if(b.blockFormat().hasProperty(QTextFormat::UserProperty+36)){task=b;break;}
    QVERIFY(task.isValid());const QString text=task.text().mid(3).trimmed();QVERIFY(!text.isEmpty());
    QTest::mouseClick(view.viewport(),Qt::LeftButton,Qt::NoModifier,textPoint(view,text.left(4)));
    QVERIFY(view.cursor_.blockFormat().hasProperty(QTextFormat::UserProperty+36));
    for(const auto& surface:view.rawSurfaces_)QVERIFY(!surface.source);
    QTest::keyClicks(&view,"Z");QVERIFY(draft(view,source)!=source);
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);
    const auto restored=draft(view,source).toUtf8();int delta=0;while(delta<qMin(restored.size(),bytes.size())&&restored.at(delta)==bytes.at(delta))++delta;
    qInfo()<<"root undo first difference"<<delta<<"actual"<<restored.mid(qMax(0,delta-40),180)<<"expected"<<bytes.mid(qMax(0,delta-40),180);
    QCOMPARE(restored,bytes);
  }
  void renderedTaskImeAndInlineMarksRoundTrip() {
    const QString source="- [ ] **bold** `code` end\n  - [x] **nested *marks***\n";DocumentView view;load(view,source);
    QVERIFY(view.rawSurfaces_.isEmpty());QCOMPARE(draft(view,source),source);
    qInfo()<<"IME initial plain"<<view.document()->toPlainText()<<"plan"<<QJsonDocument(bridge::planFor(source)).toJson(QJsonDocument::Compact);
    QTest::mouseClick(view.viewport(),Qt::LeftButton,Qt::NoModifier,textPoint(view,"end"));
    auto found=view.document()->find("end");view.restoreSelectionState({found.selectionStart(),found.selectionStart()});
    qInfo()<<"IME clicked plain"<<view.document()->toPlainText()<<"selection"<<view.cursor_.anchor()<<view.cursor_.position();
    const QString original=view.document()->toPlainText();composing(view,QStringLiteral("\u4e2d\u6587"),1);
    QCOMPARE(view.document()->toPlainText(),original);QCOMPARE(draft(view,source),source);
    QInputMethodEvent event;event.setCommitString(QStringLiteral("\u4e2d\u6587"));QApplication::sendEvent(&view,&event);
    const QString edited=draft(view,source);qInfo()<<"task IME serialized"<<edited<<"plain"<<view.document()->toPlainText();QVERIFY(edited.contains("**bold**"));QVERIFY(edited.contains("`code`"));
    QVERIFY(edited.contains(QStringLiteral("\u4e2d\u6587end")));QVERIFY(edited.contains("[x]"));
    const auto editedList=bridge::planFor(edited).value("plan").toObject().value("blocks").toArray().first().toObject();
    const auto nested=editedList.value("items").toArray().first().toArray().last().toObject();
    QCOMPARE(nested.value("type").toString(),QString("list"));
    QCOMPARE(nested.value("tasks").toArray().first().toBool(),true);
    bool combined=false;for(const auto& run:nested.value("items").toArray().first().toArray().first().toObject().value("runs").toArray()) {
      const auto object=run.toObject();if(object.value("text").toString().contains("marks"))combined=object.value("bold").toBool()&&object.value("italic").toBool();
    }
    QVERIFY(combined);
    const auto plan=bridge::planFor(edited);QVERIFY(plan.value("ok").toBool());DocumentView reopened;load(reopened,edited);QCOMPARE(draft(reopened,edited),edited);
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(view,source),source);
  }
  void renderedTaskSplitIndentExitAndUndo() {
    const QString source="- [x] alpha beta\n- [ ] second\n";DocumentView view;load(view,source);
    auto found=view.document()->find("beta");view.restoreSelectionState({found.selectionStart(),found.selectionStart()});
    QTest::keyClick(&view,Qt::Key_Return);QVERIFY(draft(view,source).contains("[ ] beta"));
    QVERIFY(view.cursor_.blockFormat().hasProperty(QTextFormat::UserProperty+36));QVERIFY(!view.cursor_.blockFormat().boolProperty(QTextFormat::UserProperty+36));
    QTest::keyClick(&view,Qt::Key_Tab);QVERIFY(view.cursor_.blockFormat().leftMargin()>24);
    QTest::keyClick(&view,Qt::Key_Backtab);QCOMPARE(view.cursor_.blockFormat().leftMargin(),qreal(24));
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(view,source),source);
    found=view.document()->find("beta");view.restoreSelectionState({found.selectionEnd(),found.selectionEnd()});QTest::keyClick(&view,Qt::Key_Return);
    // The empty item between two items goes away, caret back at the end of the item above.
    QTest::keyClick(&view,Qt::Key_Backspace);QVERIFY(view.cursor_.block().text().endsWith("beta"));QCOMPARE(draft(view,source),source);
    QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&view,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(draft(view,source),source);
  }
  void fullFixtureRawParentAllocationMatchesPreviewHeight() {
    QString source="<div><ul>";for(int i=0;i<9;++i)source+=QString("<li>item %1 long preview text for hidden width reflow</li>").arg(i);
    source+="</ul></div>\n\n# Following heading\n\n<div><p>Second preview</p></div>\n";const QByteArray bytes=source.toUtf8();
    DocumentView view;view.resize(100,100);view.setPlan(bridge::planFor(source).value("plan").toObject(),{});view.setPreviewContext(source);
    view.resize(822,932);view.show();QApplication::processEvents();
    // Do not manually relayout: exercise delayed hidden-widget resize delivery.
    for(int pass=0;pass<5;++pass) {
      if(pass) {view.hide();view.resize(pass%2 ? 420 : 822,932);view.show();QApplication::processEvents();}
      qInfo()<<"allocation pass/width"<<pass<<view.width();
    int inspected=0;bool allocation=true;constexpr int owner=QTextFormat::UserProperty+28;
    for(const auto& surface:view.rawSurfaces_) {
      if(!surface.preview)continue;
      auto* child=surface.preview.data();
      for(auto block=view.document()->begin();block.isValid();block=block.next()) {
        if(!block.blockFormat().hasProperty(owner)||block.blockFormat().intProperty(owner)!=surface.node)continue;
        const auto rect=view.document()->documentLayout()->blockBoundingRect(block);
        auto next=block.next();while(next.isValid()&&!next.isVisible())next=next.next();
        const auto nextRect=next.isValid()?view.document()->documentLayout()->blockBoundingRect(next):QRectF();
        const qreal expected=child->document()->size().height()+child->topPadding()+child->bottomPadding();
        qInfo()<<"raw parent node/rect"<<surface.node<<rect<<"child document/geometry/expected"<<child->document()->size()<<child->geometry()<<expected
          <<"format lineHeight/type"<<block.blockFormat().lineHeight()<<block.blockFormat().lineHeightType()<<"layout position"<<block.layout()->position()
          <<"next"<<nextRect<<"next text"<<next.text().left(24);
        for(int i=0;i<block.layout()->lineCount();++i){const auto line=block.layout()->lineAt(i);qInfo()<<"parent line"<<i<<line.y()<<line.height()<<line.ascent()<<line.descent();}
        const auto previous=block.previous();if(previous.isValid())qInfo()<<"raw source previous visible/lines/rect"<<previous.isVisible()<<previous.lineCount()<<view.document()->documentLayout()->blockBoundingRect(previous);
        allocation=allocation && rect.height()<=expected+32 && (!next.isValid()||nextRect.top()<=rect.top()+expected+80);
        ++inspected;
      }
    }
    QVERIFY(inspected>=2);QVERIFY2(allocation,"Raw parent reserves far more height than its measured preview; inspect logged parent/child geometries");
    QCOMPARE(draft(view,source).toUtf8(),bytes);
    }
  }
  void clickAndEnterActivateSourceThenSavePreservesTaskStructure_data() {
    QTest::addColumn<bool>("keyboard");QTest::newRow("click")<<false;QTest::newRow("enter")<<true;
  }
  void clickAndEnterActivateSourceThenSavePreservesTaskStructure() {
    QFETCH(bool,keyboard);const QString source="<div><p>raw editable text</p></div>\n";QTemporaryDir dir;QVERIFY(dir.isValid());
    QFile file(dir.filePath("tasks.md"));QVERIFY(file.open(QIODevice::WriteOnly));file.write(source.toUtf8());file.close();
    const auto opened=bridge::openDocument(file.fileName());QVERIFY(opened.value("ok").toBool());
    const QString path=opened.value("document").toObject().value("path").toString();
    DocumentView view;load(view,source);const int node=view.rawSurfaces_.begin().value().node;auto* child=view.rawSurfaces_[node].preview.data();
    if(keyboard){child->setFocus();QTest::keyClick(child,Qt::Key_Return);}else QTest::mouseClick(child->viewport(),Qt::LeftButton,Qt::NoModifier,textPoint(*child,"raw editable text"));
    QVERIFY(view.rawSurfaces_[node].source);QVERIFY(view.hasFocus());
    QVERIFY(view.revealText("editable"));QTest::keyClicks(&view,"changed");
    QString expected=source;expected.replace("editable","changed");
    QCOMPARE(draft(view,source),expected);
    const auto saved=bridge::saveDocument(path,expected,{});QVERIFY(saved.value("ok").toBool());
    QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(QString::fromUtf8(file.readAll()),expected);file.close();
    view.setPreviewContext(expected);view.setRawSourceVisible(node,false,false);QVERIFY(!view.rawSurfaces_[node].source);
    QCOMPARE(draft(view,source),expected);
    const auto plan=bridge::planFor(expected).value("plan").toObject().value("blocks").toArray().first().toObject();
    QCOMPARE(plan.value("type").toString(),QString("raw"));
    QVERIFY(!plan.value("preview").toObject().value("blocks").toArray().isEmpty());
  }
  void rawSourceReturnsToPreviewWhenCaretLeaves() {
    const QString source="<div><p>raw words here</p></div>\n\nafter paragraph\n";DocumentView view;load(view,source);
    const int node=view.rawSurfaces_.begin().value().node;auto* child=view.rawSurfaces_[node].preview.data();
    QTest::mouseClick(child->viewport(),Qt::LeftButton,Qt::NoModifier,textPoint(*child,"raw words"));
    QVERIFY(view.rawSurfaces_[node].source);
    QVERIFY(view.revealText("words"));QTest::keyClicks(&view,"edited");
    QString expected=source;expected.replace("raw words","raw edited");
    QCOMPARE(draft(view,source),expected);
    // Clicking another block shows the preview again, rebuilt from the edit.
    QTest::mouseClick(view.viewport(),Qt::LeftButton,Qt::NoModifier,textPoint(view,"after paragraph"));
    QVERIFY(!view.rawSurfaces_[node].source);
    QVERIFY(view.rawSurfaces_[node].preview->document()->toPlainText().contains("raw edited"));
    QCOMPARE(draft(view,source),expected);
    // The keyboard does the same: into the block shows source, out shows preview.
    QTest::keyClick(&view,Qt::Key_Up);QVERIFY(view.rawSurfaces_[node].source);
    QTest::keyClick(&view,Qt::Key_Down);QTest::keyClick(&view,Qt::Key_Down);
    QVERIFY(!view.rawSurfaces_[node].source);QCOMPARE(draft(view,source),expected);
  }
  void wrapperTagsHideAndCenterWhatTheyWrap() {
    const QString source="<div align=\"center\">\n\n# Title\n\nCentered words\n\n<p><a href=\"https://example.com\">badge link</a></p>\n\n</div>\n\nLeft words\n";
    DocumentView view;load(view,source);
    // The lone <div> and </div> are hidden; only the HTML paragraph is a raw preview.
    QCOMPARE(view.rawSurfaces_.size(),1);
    QVERIFY(!view.document()->toPlainText().contains("<div"));
    const auto centered=view.document()->find("Centered words").block();
    QVERIFY(centered.blockFormat().alignment()&Qt::AlignHCenter);QCOMPARE(centered.blockFormat().textIndent(),0.0);
    QVERIFY(view.document()->find("Title").block().blockFormat().alignment()&Qt::AlignHCenter);
    QVERIFY(!(view.document()->find("Left words").block().blockFormat().alignment()&Qt::AlignHCenter));
    auto* child=view.rawSurfaces_.begin().value().preview.data();
    QVERIFY(child->document()->find("badge link").block().blockFormat().alignment()&Qt::AlignHCenter);
    QVERIFY(view.revealText("Centered"));QTest::keyClicks(&view,"Middle");
    QString expected=source;expected.replace("Centered words","Middle words");
    QCOMPARE(draft(view,source),expected);
  }
  void networkImagesShowAltTextUntilAllowedAndLoaded() {
    const QString badge="https://example.invalid/badge.png";
    const QString source="<p><img src=\""+badge+"\" alt=\"Badge alt\"></p>\n\n![remote](https://example.invalid/pic.png)\n";
    remote_images::setEnabled(false);
    {
      DocumentView view;load(view,source);
      QCOMPARE(view.rawSurfaces_.size(),1);
      auto* child=view.rawSurfaces_.begin().value().preview.data();
      QVERIFY(child->document()->toPlainText().contains("Badge alt"));
      QVERIFY(child->imageSizes_.isEmpty());QVERIFY(view.imageSizes_.isEmpty());
      QCOMPARE(draft(view,source),source);
    }
    QImage image(4,3,QImage::Format_ARGB32);image.fill(Qt::red);QByteArray png;QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);image.save(&buffer,"PNG");
    remote_images::setEnabled(true);
    {
      DocumentView view;load(view,source);
      auto* child=view.rawSurfaces_.begin().value().preview.data();
      QVERIFY(!child->document()->toPlainText().contains("Badge alt"));
      remote_images::Store::instance().setBytesForTest(badge,png);
      bool sized=false;for(const QSize& size:child->imageSizes_)sized=sized||size==QSize(4,3);
      QVERIFY(sized);QCOMPARE(draft(view,source),source);
    }
    remote_images::setEnabled(false);
  }
  // Turned off after loading: the image is neither shown from what was
  // decoded nor sized from what was downloaded; it is alt text again.
  void networkImagesTurnedOffAreNeitherShownNorSized() {
    const QString url="https://example.invalid/off.png";
    const QString source="![Off alt]("+url+")\n";
    const auto restore=qScopeGuard([]{remote_images::setEnabled(false);remote_images::Store::instance().reset();});
    QImage image(40,30,QImage::Format_ARGB32);image.fill(Qt::blue);QByteArray png;QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);image.save(&buffer,"PNG");
    remote_images::setEnabled(true);
    remote_images::Store::instance().setBytesForTest(url,png);
    DocumentView view;load(view,source);
    QString key;
    for(auto it=view.imageSources_.cbegin();it!=view.imageSources_.cend();++it) if(it.value()==url) key=it.key();
    QVERIFY(!key.isEmpty());
    QCOMPARE(view.imageSizes_.value(key),QSize(40,30));
    QVERIFY(!view.decodedImage(key).isNull());
    remote_images::setEnabled(false);
    QVERIFY(view.decodedImage(key).isNull());
    load(view,source);  // Settings lays the document out again
    QVERIFY(view.imageSizes_.isEmpty());
    QCOMPARE(draft(view,source),source);
  }
  void draggingAndControlLinkDoNotActivateSource() {
    const QString source="<div><p>select words <a href=\"https://example.com\">link</a></p></div>\n";DocumentView view;load(view,source);
    const int node=view.rawSurfaces_.begin().value().node;auto* child=view.rawSurfaces_[node].preview.data();
    const QPoint from=textPoint(*child,"select"),to=textPoint(*child,"words");
    QTest::mousePress(child->viewport(),Qt::LeftButton,Qt::NoModifier,from);
    QMouseEvent move(QEvent::MouseMove,to,child->viewport()->mapToGlobal(to),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(child->viewport(),&move);
    QTest::mouseRelease(child->viewport(),Qt::LeftButton,Qt::NoModifier,to);
    QVERIFY(!view.rawSurfaces_[node].source);QVERIFY(!child->selectedText().isEmpty());
    QSignalSpy links(&view,&DocumentView::linkActivated);
    QTest::mouseClick(child->viewport(),Qt::LeftButton,Qt::ControlModifier,textPoint(*child,"link"));
    QCOMPARE(links.count(),1);QVERIFY(!view.rawSurfaces_[node].source);QCOMPARE(draft(view,source),source);
  }
  void previewCodeCopyDoesNotActivateSource() {
    const QString source="<div><pre><code>copy-me</code></pre></div>\n";DocumentView view;load(view,source);
    QVERIFY(!view.rawSurfaces_.isEmpty());const int node=view.rawSurfaces_.begin().value().node;auto* child=view.rawSurfaces_[node].preview.data();
    // Match code_copy_regressions: capture the actual payload at the platform
    // writer boundary. Offscreen QClipboard cannot read the Win32 clipboard,
    // and this test must not overwrite the user's real clipboard to inspect it.
    auto* captured=new CapturingPreview(view.viewport());
    captured->previewMode_=true;captured->readOnly_=true;
    captured->setGeometry(child->geometry());
    captured->setPlan(view.rawSurfaces_[node].plan,{});
    connect(captured,&DocumentView::sourceEditRequested,&view,[&view,node]{view.setRawSourceVisible(node,true);});
    view.rawSurfaces_[node].preview=captured;delete child;child=captured;
    view.relayout();QApplication::processEvents();
    qInfo()<<"copy fixture plan"<<QJsonDocument(bridge::planFor(source)).toJson(QJsonDocument::Compact);
    qInfo()<<"copy child"<<child->geometry()<<child->viewport()->rect()<<"regions"<<child->horizontalRegions_.size();
    bool clicked=false;
    for(const auto& region:child->horizontalRegions_)if(!region.copy.isEmpty()) {
      const QPoint point=(region.copy.center()+QPointF(child->contentLeft(),child->topPadding()-child->scrollValue())).toPoint();
      qInfo()<<"copy region"<<region.node<<region.rect<<region.copy<<point;
      QTest::mouseClick(child->viewport(),Qt::LeftButton,Qt::NoModifier,point);clicked=true;break;
    }
    qInfo()<<"captured copy"<<captured->writes<<captured->written<<"error"<<child->copyErrorNode_;
    QVERIFY(clicked);QCOMPARE(captured->writes,1);QCOMPARE(captured->written,QString("copy-me"));
    QVERIFY(!view.rawSurfaces_[node].source);QCOMPARE(draft(view,source),source);
  }
  void sourceViewFoldsBase64ImagesWithoutChangingMarkdownAndSearchOffsets() {
    const QString payload1 = QStringLiteral("iVBORw0KGgo") + QString(2000, QLatin1Char('A')) + QStringLiteral("NEEDLE1") + QString(2000, QLatin1Char('B')) + QStringLiteral("==");
    const QString payload2 = QStringLiteral("/9j/4AAQSkZ") + QString(2000, QLatin1Char('C')) + QStringLiteral("NEEDLE2") + QString(2000, QLatin1Char('D')) + QStringLiteral("==");
    const QString img1Line = QStringLiteral("![diagram](data:image/png;base64,") + payload1 + QStringLiteral(")");
    const QString img2Line = QStringLiteral("<img src=\"data:image/jpeg;base64,") + payload2 + QStringLiteral("\" alt=\"photo\">");
    const QString source = QStringLiteral("# Title\n\n") + img1Line + QStringLiteral("\n\nMiddle paragraph.\n\n") + img2Line + QStringLiteral("\n\nTAIL_MARKER\n");

    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    QApplication::processEvents();

    // Default state: both Base64 images are folded while underlying Markdown is untouched.
    QVERIFY(view.hasFoldableBase64Images());
    QCOMPARE(view.base64ImageCount(), 2);
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.toPlainText(), source);
    QVERIFY(!view.markdown().contains(QChar(0x2026)));

    const int img1Start = source.indexOf(img1Line);
    const int payload1Start = source.indexOf(payload1);
    const int payload1End = payload1Start + int(payload1.size());
    const int img2Start = source.indexOf(img2Line);
    QVERIFY(view.isBase64ImageFoldedAt(img1Start));
    QVERIFY(view.isBase64ImageFoldedAt(payload1Start + 10));
    QVERIFY(view.isBase64ImageFoldedAt(img2Start));

    auto blockLineCount = [&](int pos) {
      QTextBlock block = view.document()->findBlock(pos);
      if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(view.document()->documentLayout())) {
        plain->ensureBlockLayout(block);
        plain->blockBoundingRect(block);
      }
      return block.layout() ? block.layout()->lineCount() : 0;
    };
    const int foldedLines = blockLineCount(payload1Start);
    QVERIFY2(foldedLines >= 1 && foldedLines <= 2, qPrintable(QStringLiteral("foldedLines=%1").arg(foldedLines)));

    // Selection and keyboard navigation across the folded payload preserve full Base64 text.
    QTextCursor cursor(view.document());
    cursor.setPosition(img1Start);
    cursor.setPosition(img1Start + int(img1Line.size()), QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
    QCOMPARE(view.selectedText(), img1Line);

    cursor.setPosition(payload1Start);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Right);
    QCOMPARE(view.textCursor().position(), payload1End);
    QTest::keyClick(&view, Qt::Key_Left, Qt::ShiftModifier);
    QCOMPARE(view.textCursor().selectionStart(), payload1Start);
    QCOMPARE(view.textCursor().selectionEnd(), payload1End);
    QCOMPARE(view.selectedText(), payload1);

    // Search offsets stay exact for text both inside and after folded Base64 payloads.
    const QTextCursor tailHit = view.document()->find(QStringLiteral("TAIL_MARKER"));
    QVERIFY(!tailHit.isNull());
    QCOMPARE(tailHit.selectionStart(), source.indexOf(QStringLiteral("TAIL_MARKER")));
    const QTextCursor innerHit = view.document()->find(QStringLiteral("NEEDLE1"));
    QVERIFY(!innerHit.isNull());
    QCOMPARE(innerHit.selectionStart(), source.indexOf(QStringLiteral("NEEDLE1")));
    QTextEdit::ExtraSelection activeSel;
    activeSel.cursor = innerHit;
    activeSel.format.setBackground(theme::searchCurrentBg());
    activeSel.format.setForeground(theme::searchCurrentText());
    view.setExtraSelections({activeSel});
    QVERIFY(!view.activeSearchMatchRects().isEmpty());
    view.setExtraSelections({});

    // Editing and undo/redo preserve exact source text and keep folding intact.
    cursor.setPosition(source.indexOf(QStringLiteral("Middle paragraph.")) + int(QStringLiteral("Middle paragraph.").size()));
    view.setTextCursor(cursor);
    view.insertPlainText(QStringLiteral(" edited"));
    QApplication::processEvents();
    QString expectedEdited = source;
    expectedEdited.replace(QStringLiteral("Middle paragraph."), QStringLiteral("Middle paragraph. edited"));
    QCOMPARE(view.markdown(), expectedEdited);
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);
    view.redo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), expectedEdited);
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);

    // Single-image and global expand/collapse toggle visual line counts without touching text.
    QVERIFY(view.toggleBase64ImageAtPosition(payload1Start));
    QApplication::processEvents();
    QVERIFY(!view.isBase64ImageFoldedAt(payload1Start));
    QVERIFY(view.isBase64ImageFoldedAt(img2Start));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    const int expandedLines = blockLineCount(payload1Start);
    QVERIFY2(expandedLines > 10, qPrintable(QStringLiteral("expandedLines=%1").arg(expandedLines)));
    QCOMPARE(view.markdown(), source);

    view.setAllBase64ImagesFolded(false);
    QApplication::processEvents();
    QCOMPARE(view.collapsedBase64ImageCount(), 0);
    QCOMPARE(view.markdown(), source);

    view.setAllBase64ImagesFolded(true);
    QApplication::processEvents();
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    QVERIFY(blockLineCount(payload1Start) <= 2);
    QCOMPARE(view.markdown(), source);
  }
  void sourceViewPastedImagesAndUndoRefreshFoldRanges() {
    SourceView view;
    view.setMarkdown(QStringLiteral("prefix "));
    view.moveCursor(QTextCursor::End);
    const QString image = QStringLiteral("![x](data:image/png;base64,") + QString(128, 'A') + ')';
    view.insertPlainText(image + image);
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    QVERIFY(view.toggleBase64ImageAtPosition(12));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    view.undo();
    QCOMPARE(view.base64ImageCount(), 0);
    QCOMPARE(view.markdown(), QStringLiteral("prefix "));
    view.redo();
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    view.setMarkdown(QStringLiteral("no images"));
    QCOMPARE(view.base64ImageCount(), 0);
  }
  void sourceViewContextMenuTogglesBase64FoldAndExposesShareCard() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(1024, QLatin1Char('A')) + QStringLiteral("==");
    const QString source = QStringLiteral("Intro line.\n\n![pic](data:image/png;base64,") + payload + QStringLiteral(")\n");

    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    QApplication::processEvents();
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    auto invokeMenu = [&](const QPoint& pos, const QString& triggerLabel, QStringList* labelsOut) {
      bool triggered = false;
      QTimer::singleShot(30, &view, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (QAction* action : menu->actions()) {
          if (!action->isSeparator()) labelsOut->append(action->text());
          if (!triggerLabel.isEmpty() && action->text() == triggerLabel) {
            action->trigger();
            triggered = true;
          }
        }
        if (menu->isVisible()) menu->close();
      });
      QContextMenuEvent event(QContextMenuEvent::Mouse, pos, view.viewport()->mapToGlobal(pos));
      QCoreApplication::sendEvent(view.viewport(), &event);
      QApplication::processEvents();
      return triggered;
    };

    const int imgPos = source.indexOf(QStringLiteral("![pic]"));
    QTextCursor imgCursor(view.document());
    imgCursor.setPosition(imgPos + 2);
    const QPoint imgPoint = view.cursorRect(imgCursor).center();
    QVERIFY(view.viewport()->rect().contains(imgPoint));

    // Right-clicking the image line offers Expand and toggles without altering Markdown.
    QStringList labels;
    QVERIFY(invokeMenu(imgPoint, ui::tr("展开 Base64 图片"), &labels));
    QVERIFY(labels.contains(ui::tr("展开 Base64 图片")));
    QVERIFY(!labels.contains(ui::tr("生成分享卡片")));
    QCOMPARE(view.collapsedBase64ImageCount(), 0);
    QCOMPARE(view.markdown(), source);

    // Right-clicking again offers Fold and collapses back cleanly.
    labels.clear();
    QVERIFY(invokeMenu(imgPoint, ui::tr("折叠 Base64 图片"), &labels));
    QVERIFY(labels.contains(ui::tr("折叠 Base64 图片")));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    QCOMPARE(view.markdown(), source);

    // Selecting non-empty text exposes the Share Card action in the context menu.
    QTextCursor sel(view.document());
    sel.setPosition(0);
    sel.setPosition(11, QTextCursor::KeepAnchor);
    view.setTextCursor(sel);
    QCOMPARE(view.selectedText(), QStringLiteral("Intro line."));
    labels.clear();
    invokeMenu(view.cursorRect(sel).center(), QString(), &labels);
    QVERIFY(labels.contains(ui::tr("生成分享卡片")));
    QCOMPARE(view.markdown(), source);
  }
  void sourceViewImePreeditCommitAndCancelPreserveBase64Fold() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(8000, QLatin1Char('A')) + QStringLiteral("==");
    const QString source = QStringLiteral("prefix ![img](data:image/png;base64,") + payload + QStringLiteral(") suffix\n");

    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    view.setFocus();
    QApplication::processEvents();

    const int payloadStart = source.indexOf(payload);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    auto blockLineCount = [&]() {
      QTextBlock block = view.document()->begin();
      if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(view.document()->documentLayout())) {
        plain->ensureBlockLayout(block);
        plain->blockBoundingRect(block);
      }
      return block.layout() ? block.layout()->lineCount() : 0;
    };
    auto hasFoldFormatAt = [&](int expectedStart) {
      const QTextBlock block = view.document()->begin();
      const auto formats = block.layout()->formats();
      for (const auto& range : formats) {
        if (range.start == expectedStart && range.length == 1 &&
            range.format.foreground().color() == Qt::transparent) {
          return true;
        }
      }
      return false;
    };

    QVERIFY(blockLineCount() <= 2);
    QVERIFY(hasFoldFormatAt(payloadStart));

    auto activeChipRect = [&](int innerPos) {
      QTextCursor hit(view.document());
      hit.setPosition(innerPos);
      hit.setPosition(innerPos + 4, QTextCursor::KeepAnchor);
      QTextEdit::ExtraSelection sel;
      sel.cursor = hit;
      sel.format.setBackground(theme::searchCurrentBg());
      sel.format.setForeground(theme::searchCurrentText());
      view.setExtraSelections({sel});
      const auto rects = view.activeSearchMatchRects();
      view.setExtraSelections({});
      for (const QRectF& r : rects) {
        if (r.width() >= 4.0) return r;
      }
      return QRectF();
    };
    const QRectF chipBefore = activeChipRect(payloadStart + 4);
    QVERIFY(chipBefore.isValid());

    // Place caret before the folded image and simulate Chinese IME preedit updates + Esc cancel.
    QTextCursor cursor(view.document());
    cursor.setPosition(7);  // right after "prefix "
    view.setTextCursor(cursor);

    auto sendPreedit = [&](const QString& text) {
      QTextCharFormat underline;
      underline.setUnderlineStyle(QTextCharFormat::SingleUnderline);
      QList<QInputMethodEvent::Attribute> attrs;
      if (!text.isEmpty()) {
        attrs.append({QInputMethodEvent::TextFormat, 0, int(text.size()), underline});
        attrs.append({QInputMethodEvent::Cursor, int(text.size()), 1, QVariant()});
      }
      QInputMethodEvent ev(text, attrs);
      QApplication::sendEvent(&view, &ev);
      QApplication::processEvents();
    };

    sendPreedit(QStringLiteral("ni"));
    QVERIFY(view.isComposing());
    QCOMPARE(view.document()->begin().layout()->preeditAreaText(), QStringLiteral("ni"));
    QVERIFY2(blockLineCount() <= 2, "IME preedit must not expand folded Base64 line");
    QVERIFY(hasFoldFormatAt(payloadStart + 2));
    {
      bool hasPreeditUnderline = false;
      for (const auto& range : view.document()->begin().layout()->formats()) {
        if (range.start == 7 && range.length == 2 &&
            range.format.underlineStyle() == QTextCharFormat::SingleUnderline) {
          hasPreeditUnderline = true;
          break;
        }
      }
      QVERIFY2(hasPreeditUnderline, "Preedit underline format must be preserved alongside fold formats");
    }
    const QRectF chipDuringPreedit = activeChipRect(payloadStart + 4);
    QVERIFY(chipDuringPreedit.isValid());
    QVERIFY2(chipDuringPreedit.left() > chipBefore.left(),
             qPrintable(QStringLiteral("chipBefore=%1 chipDuring=%2").arg(chipBefore.left()).arg(chipDuringPreedit.left())));

    sendPreedit(QStringLiteral("nihao"));
    QVERIFY2(blockLineCount() <= 2, "Subsequent preedit keystrokes must keep Base64 folded");
    QVERIFY(hasFoldFormatAt(payloadStart + 5));

    // Esc cancel (empty preedit + empty commit) does not emit contentsChange; fold must recover.
    sendPreedit(QString());
    QVERIFY(!view.isComposing());
    QCOMPARE(view.markdown(), source);
    QVERIFY2(blockLineCount() <= 2, "Esc cancel must restore folded Base64 layout");
    QVERIFY(hasFoldFormatAt(payloadStart));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    const QRectF chipAfterCancel = activeChipRect(payloadStart + 4);
    QVERIFY(chipAfterCancel.isValid());
    QVERIFY2(qAbs(chipAfterCancel.left() - chipBefore.left()) < 0.5,
             qPrintable(QStringLiteral("chipBefore=%1 chipAfterCancel=%2").arg(chipBefore.left()).arg(chipAfterCancel.left())));

    // Commit Chinese text before the folded image: fold shifts cleanly without expanding.
    sendPreedit(QStringLiteral("zhongwen"));
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("中文"));
    QApplication::sendEvent(&view, &commit);
    QApplication::processEvents();
    QVERIFY(!view.isComposing());
    QString expectedAfterCommit = source;
    expectedAfterCommit.insert(7, QStringLiteral("中文"));
    QCOMPARE(view.markdown(), expectedAfterCommit);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    QVERIFY2(blockLineCount() <= 2, "IME commit must preserve Base64 folding");
    QVERIFY(hasFoldFormatAt(payloadStart + 2));

    // IME composition/commit when caret was placed inside the folded payload must not corrupt it.
    const int newPayloadStart = view.markdown().indexOf(payload);
    cursor.setPosition(newPayloadStart + 40);
    view.setTextCursor(cursor);
    sendPreedit(QStringLiteral("ce"));
    QInputMethodEvent commit2;
    commit2.setCommitString(QStringLiteral("测"));
    QApplication::sendEvent(&view, &commit2);
    QApplication::processEvents();
    QVERIFY(view.markdown().contains(payload));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    QVERIFY(blockLineCount() <= 2);
  }
  void foldedImageInsertion_data() {
    QTest::addColumn<bool>("left");
    QTest::addColumn<int>("method");
    for (bool left : {true, false}) {
      for (int method = 0; method < 3; ++method)
        QTest::addRow("%s-%d", left ? "left" : "right", method) << left << method;
    }
  }
  void foldedImageInsertion() {
    QFETCH(bool, left);
    QFETCH(int, method);
    struct Editor : SourceView { using SourceView::insertFromMimeData; } view;
    const QString payload(64, 'B');
    const QString image = "![pic](data:image/png;base64," + payload + ")";
    const QString source = image + " tail";
    view.setMarkdown(source);
    QTextCursor cursor(view.document());
    cursor.setPosition(left ? image.size() - 1 : image.indexOf(payload));
    view.setTextCursor(cursor);
    QTest::keyClick(&view, left ? Qt::Key_Left : Qt::Key_Right);
    if (method == 0) {
      QTest::keyClicks(&view, "abc");
    } else if (method == 1) {
      QMimeData mime;
      mime.setText("abc");
      view.insertFromMimeData(&mime);
    } else {
      QInputMethodEvent preedit("a", {});
      QApplication::sendEvent(&view, &preedit);
      QCOMPARE(view.markdown(), source);
      QInputMethodEvent commit;
      commit.setCommitString("abc");
      QApplication::sendEvent(&view, &commit);
    }
    QCOMPARE(view.markdown(), image + "abc tail");
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    view.undo();
    QCOMPARE(view.markdown(), source);
  }
  void foldedImageHeaderEditable() {
    const QString source = "![pic](data:image/png;base64," + QString(64, 'B') + ")";
    for (bool backward : {true, false}) {
      SourceView view;
      view.setMarkdown(source);
      QTextCursor cursor(view.document());
      const int pos = source.indexOf("png");
      cursor.setPosition(pos + int(backward));
      view.setTextCursor(cursor);
      QTest::keyClick(&view, backward ? Qt::Key_Backspace : Qt::Key_Delete);
      QCOMPARE(view.markdown(), QString(source).remove(pos, 1));
      QVERIFY(!view.textCursor().hasSelection());
    }
  }
  void sourceShareCardSkipsImagesBeforeTruncating() {
    SourceView view;
    const QString payload(10000, 'B');
    view.setMarkdown("- first\n2. ![photo](data:image/png;base64," + payload + ") after");
    view.selectAll();
    QCOMPARE(view.selectedShareCardText(), QString("first\nphoto after"));
    auto cursor = view.textCursor();
    cursor.setPosition(100);
    cursor.setPosition(250, QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
    QVERIFY(view.selectedShareCardText().isEmpty());
    view.setMarkdown("![tiny](data:image/png;base64,YWJj) caption");
    view.selectAll();
    QCOMPARE(view.selectedShareCardText(), QString("tiny caption"));
  }
  void foldedBareUriRequiresExplicitExpansion() {
    SourceView view;
    const QString source = "data:image/png;base64," + QString(64, 'B');
    view.setMarkdown(source);
    view.moveCursor(QTextCursor::End);
    QTest::keyClicks(&view, "x");
    QCOMPARE(view.markdown(), source);
    view.setAllBase64ImagesFolded(false);
    QTest::keyClicks(&view, "x");
    QCOMPARE(view.markdown(), source + "x");
  }
  void foldedImageDelimiters_data() {
    QTest::addColumn<QString>("prefix");
    QTest::addColumn<QString>("suffix");
    QTest::newRow("reference") << QString("[img]: ") << QString();
    QTest::newRow("html") << QString("<img src=\"") << QString("\">");
    QTest::newRow("title") << QString("![img](") << QString(" \"title\")");
    QTest::newRow("angle") << QString("![img](<") << QString(">)");
  }
  void foldedImageDelimiters() {
    QFETCH(QString, prefix);
    QFETCH(QString, suffix);
    const QString before = prefix + "data:image/png;base64," + QString(64, 'B');
    SourceView view;
    view.setMarkdown(before + suffix);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    QTextCursor cursor(view.document());
    cursor.setPosition(before.size());
    view.setTextCursor(cursor);
    QTest::keyClicks(&view, "a");
    QCOMPARE(view.markdown(), before + suffix);
    QTest::keyClick(&view, Qt::Key_Return);
    QCOMPARE(view.markdown(), before + "\n" + suffix);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
  }
  void foldedBareUriAllowsNonBase64TrailingEditsAndIme() {
    struct Editor : SourceView { using SourceView::insertFromMimeData; };
    const QString payload(64, 'B');
    const QString source = "data:image/png;base64," + payload;

    // 1. Space at non-')' trailing edge is allowed and preserves folding.
    {
      Editor view;
      view.resize(820, 600);
      view.setMarkdown(source);
      view.show();
      view.moveCursor(QTextCursor::End);
      QTest::keyClick(&view, Qt::Key_Space);
      QCOMPARE(view.markdown(), source + " ");
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
      view.undo();
      QCOMPARE(view.markdown(), source);
    }

    // 2. Enter at non-')' trailing edge splits to a new line cleanly.
    {
      Editor view;
      view.resize(820, 600);
      view.setMarkdown(source);
      view.show();
      view.moveCursor(QTextCursor::End);
      QTest::keyClick(&view, Qt::Key_Return);
      QTest::keyClicks(&view, "next");
      QCOMPARE(view.markdown(), source + "\nnext");
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
    }

    // 3. Chinese printable input at non-')' trailing edge is allowed.
    {
      Editor view;
      view.resize(820, 600);
      view.setMarkdown(source);
      view.show();
      view.moveCursor(QTextCursor::End);
      QKeyEvent zh(QEvent::KeyPress, 0, Qt::NoModifier, QStringLiteral("中文"));
      QApplication::sendEvent(&view, &zh);
      QCOMPARE(view.markdown(), source + QStringLiteral("中文"));
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
    }

    // 4. Paste: non-Base64-leading text allowed; Base64-leading text rejected.
    {
      Editor view;
      view.resize(820, 600);
      view.setMarkdown(source);
      view.show();
      view.moveCursor(QTextCursor::End);
      for (const QString& bad : {QStringLiteral("abc"), QStringLiteral("+x"), QStringLiteral("/x"),
                                 QStringLiteral("=x"), QStringLiteral("-x"), QStringLiteral("_x"),
                                 QStringLiteral("9x")}) {
        QMimeData mime;
        mime.setText(bad);
        view.insertFromMimeData(&mime);
        QCOMPARE(view.markdown(), source);
      }
      QMimeData good;
      good.setText(QStringLiteral(" 中文"));
      view.insertFromMimeData(&good);
      QCOMPARE(view.markdown(), source + QStringLiteral(" 中文"));
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
      view.undo();
      QCOMPARE(view.markdown(), source);
      QMimeData goodNewline;
      goodNewline.setText(QStringLiteral("\nline"));
      view.insertFromMimeData(&goodNewline);
      QCOMPARE(view.markdown(), source + QStringLiteral("\nline"));
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
    }

    // 5. IME preedit + Chinese commit succeeds; Base64 commit is rejected and clears preedit.
    {
      Editor view;
      view.resize(820, 600);
      view.setMarkdown(source);
      view.show();
      view.setFocus();
      view.moveCursor(QTextCursor::End);
      QSignalSpy compSpy(&view, &SourceView::compositionStateChanged);

      QInputMethodEvent preedit(QStringLiteral("ni"), {});
      QApplication::sendEvent(&view, &preedit);
      QVERIFY(view.isComposing());
      QCOMPARE(view.markdown(), source);
      QInputMethodEvent zhCommit;
      zhCommit.setCommitString(QStringLiteral("你"));
      QApplication::sendEvent(&view, &zhCommit);
      QVERIFY(!view.isComposing());
      QCOMPARE(view.markdown(), source + QStringLiteral("你"));
      QCOMPARE(view.collapsedBase64ImageCount(), 1);
      view.undo();
      QCOMPARE(view.markdown(), source);

      QInputMethodEvent preedit2(QStringLiteral("ni"), {});
      QApplication::sendEvent(&view, &preedit2);
      QVERIFY(view.isComposing());
      QInputMethodEvent badCommit;
      badCommit.setCommitString(QStringLiteral("ni"));
      QApplication::sendEvent(&view, &badCommit);
      QVERIFY(!view.isComposing());
      QVERIFY(view.document()->begin().layout()->preeditAreaText().isEmpty());
      QCOMPARE(view.markdown(), source);
      QVERIFY(compSpy.count() >= 4);

      // Inside the payload (not trailing edge), even preedit and space remain blocked.
      QTextCursor inner(view.document());
      inner.setPosition(source.indexOf(payload) + 10);
      view.setTextCursor(inner);
      QInputMethodEvent innerPreedit(QStringLiteral("ni"), {});
      QApplication::sendEvent(&view, &innerPreedit);
      QVERIFY(!view.isComposing());
      QTest::keyClick(&view, Qt::Key_Space);
      QCOMPARE(view.markdown(), source);
    }
  }
  void foldedDropRejectionPreservesOriginalText() {
    const QString payload(64, 'B');
    const QString uri = "data:image/png;base64," + payload;
    const QString source = "hello\n" + uri;
    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QApplication::processEvents();
    QVERIFY(!view.document()->isUndoAvailable());

    // Select "hello" as the source text to drag.
    QTextCursor sel(view.document());
    sel.setPosition(0);
    sel.setPosition(5, QTextCursor::KeepAnchor);
    view.setTextCursor(sel);

    const int uriEnd = source.size();
    QTextCursor endCursor(view.document());
    endCursor.setPosition(uriEnd);
    const QPoint dropEnd = view.cursorRect(endCursor).center() + QPoint(8, 0);
    QCOMPARE(view.cursorForPosition(dropEnd).position(), uriEnd);
    QTextCursor midCursor(view.document());
    midCursor.setPosition(source.indexOf(payload) + 4);
    const QPoint dropMid = view.cursorRect(midCursor).center();

    // DragMove / Drop with Base64-leading text onto bare URI end must be rejected without touching original text.
    QMimeData badMime;
    badMime.setText(QStringLiteral("hello"));
    QDragEnterEvent enterBad(QPointF(dropEnd), Qt::MoveAction, &badMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &enterBad);
    QDragMoveEvent moveBad(QPointF(dropEnd), Qt::MoveAction, &badMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &moveBad);
    QVERIFY(!moveBad.isAccepted());

    QDropEvent dropBadEnd(QPointF(dropEnd), Qt::MoveAction, &badMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &dropBadEnd);
    QVERIFY(!dropBadEnd.isAccepted());
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.selectedText(), QStringLiteral("hello"));
    QVERIFY(!view.document()->isUndoAvailable());
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    // Drop with non-Base64 text strictly inside the bare URI must also be rejected cleanly.
    QMimeData zhMime;
    zhMime.setText(QStringLiteral(" 中文"));
    QDragMoveEvent moveMid(QPointF(dropMid), Qt::CopyAction, &zhMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &moveMid);
    QVERIFY(!moveMid.isAccepted());

    QDropEvent dropMidEv(QPointF(dropMid), Qt::MoveAction, &zhMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &dropMidEv);
    QVERIFY(!dropMidEv.isAccepted());
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.selectedText(), QStringLiteral("hello"));
    QVERIFY(!view.document()->isUndoAvailable());

    // Drop with non-Base64-leading text at the non-')' trailing edge is accepted.
    QDragEnterEvent enterGood(QPointF(dropEnd), Qt::CopyAction, &zhMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &enterGood);
    QDragMoveEvent moveGood(QPointF(dropEnd), Qt::CopyAction, &zhMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &moveGood);
    QVERIFY2(moveGood.isAccepted(),
             qPrintable(QStringLiteral("dropEnd=%1 pos=%2 uriEnd=%3 enter=%4")
                            .arg(QStringLiteral("(%1,%2)").arg(dropEnd.x()).arg(dropEnd.y()))
                            .arg(view.cursorForPosition(dropEnd).position())
                            .arg(uriEnd)
                            .arg(enterGood.isAccepted())));

    QDropEvent dropGood(QPointF(dropEnd), Qt::CopyAction, &zhMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &dropGood);
    QVERIFY(dropGood.isAccepted());
    QCOMPARE(view.markdown(), source + QStringLiteral(" 中文"));
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
  }

  // Moving text within the source view on the same line as a folded image.
  // Qt removes the dragged text before it inserts, so the destination must be
  // resolved against the folds as they were: never inside the Base64, never
  // a removal without the insertion, and always one undo step.
  void foldedInternalDragMoveOnTheImagesLine() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(4096, QLatin1Char('B')) + QStringLiteral("==");
    const QString uri = QStringLiteral("data:image/png;base64,") + payload;
    struct Fixture {
      SourceView view;
      explicit Fixture(const QString& text) {
        view.resize(900, 500);
        view.setMarkdown(text);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QApplication::processEvents();
      }
    };

    const QString inlineDoc = QStringLiteral("word ![a](") + uri + QStringLiteral(") tail\nother line\n");
    const int ps = inlineDoc.indexOf(payload);
    const int pe = ps + payload.size();
    const QString movedAfterImage = QStringLiteral("![a](") + uri + QStringLiteral(")word  tail\nother line\n");
    for (const int target : {ps, pe}) {
      // "word " from before the image, dropped on either edge of its chip:
      // it lands after the closing ')' and the image stays whole.
      Fixture f(inlineDoc);
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
      selectSource(f.view, 0, 5);
      const auto res = dropAt(f.view, target, QStringLiteral("word "), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(), movedAfterImage);
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
      f.view.undo();
      QCOMPARE(f.view.markdown(), inlineDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
    }
    for (const int target : {ps, pe}) {
      // Text immediately after the image's ')', dropped on its own chip edge:
      // resolution lands back at the selection start, so nothing moves, and
      // neither undo nor modified is set.
      Fixture f(inlineDoc);
      const int tail = inlineDoc.indexOf(QStringLiteral(" tail"));
      selectSource(f.view, tail, tail + 5);
      const auto res = dropAt(f.view, target, QStringLiteral(" tail"), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), inlineDoc);
      QCOMPARE(f.view.textCursor().selectionStart(), tail);
      QCOMPARE(f.view.textCursor().selectionEnd(), tail + 5);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }
    {
      // Text after the image moved to the start of the line.
      Fixture f(inlineDoc);
      const int tail = inlineDoc.indexOf(QStringLiteral("tail"));
      selectSource(f.view, tail, tail + 4);
      const auto res = dropAt(f.view, 0, QStringLiteral("tail"), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(), QStringLiteral("tailword ![a](") + uri + QStringLiteral(") \nother line\n"));
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
    }
    {
      // From another line onto the payload's start: after the ')' as well.
      Fixture f(inlineDoc);
      const int other = inlineDoc.indexOf(QStringLiteral("other"));
      selectSource(f.view, other, other + 5);
      const auto res = dropAt(f.view, ps, QStringLiteral("other"), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(),
               QStringLiteral("word ![a](") + uri + QStringLiteral(")other tail\n line\n"));
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
    }
    for (const int target : {ps, pe}) {
      // A drop from outside the view on either edge also lands after ')'.
      Fixture f(inlineDoc);
      const auto res = dropAt(f.view, target, QStringLiteral("ext"), false);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(), QStringLiteral("word ![a](") + uri + QStringLiteral(")ext tail\nother line\n"));
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
    }
    {
      // A selection reaching into the folded payload takes the whole payload
      // along, as cutting it does: the Base64 is never split.
      Fixture f(inlineDoc);
      selectSource(f.view, 0, ps + 10);
      const int other = inlineDoc.indexOf(QStringLiteral(" line"));
      const auto res = dropAt(f.view, other, f.view.textCursor().selectedText(), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(),
               QStringLiteral(") tail\notherword ![a](") + uri + QStringLiteral(" line\n"));
      f.view.undo();
      QCOMPARE(f.view.markdown(), inlineDoc);
    }

    // A reference definition ends at the payload: "[img]" from the same line
    // dropped on its end is inserted there, not just removed.
    const QString refDoc = QStringLiteral("![x][img]\nother\n[img]: ") + uri + QStringLiteral("\nnext\n");
    {
      Fixture f(refDoc);
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
      const int label = refDoc.indexOf(QStringLiteral("[img]:"));
      const int end = refDoc.indexOf(payload) + payload.size();
      selectSource(f.view, label, label + 5);
      const auto res = dropAt(f.view, end, QStringLiteral("[img]"), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(res.moveAccepted);
      QVERIFY(res.dropAccepted);
      QCOMPARE(f.view.markdown(),
               QStringLiteral("![x][img]\nother\n: ") + uri + QStringLiteral("[img]\nnext\n"));
      f.view.undo();
      QCOMPARE(f.view.markdown(), refDoc);
    }
    {
      // Base64-leading text cannot be dropped on that end: refused, and the
      // dragged text stays where it was.
      const QString doc = QStringLiteral("AAAA\n[img]: ") + uri + QStringLiteral("\n");
      Fixture f(doc);
      const int end = doc.indexOf(payload) + payload.size();
      selectSource(f.view, 0, 4);
      const auto res = dropAt(f.view, end, QStringLiteral("AAAA"), true);
      QVERIFY2(res.located, "failed to locate drop point");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), doc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }
  }
  void foldedDragDropConsistencyAndGuards() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(4096, QLatin1Char('B')) + QStringLiteral("==");
    const QString uri = QStringLiteral("data:image/png;base64,") + payload;
    struct Fixture {
      SourceView view;
      explicit Fixture(const QString& text) {
        view.resize(900, 500);
        view.setMarkdown(text);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QApplication::processEvents();
      }
    };

    const QString inlineDoc = QStringLiteral("word ![a](") + uri + QStringLiteral(") tail\nother line\n");
    const int inlineUriStart = inlineDoc.indexOf(uri);
    const int inlinePs = inlineDoc.indexOf(payload);
    const int inlinePe = inlinePs + payload.size();
    const int other = inlineDoc.indexOf(QStringLiteral("other"));

    // 1. Selecting only ')' and dropping on the chip edge resolves to end (in-place):
    //    no edit, no undo, no modified flag, and selection stays intact.
    {
      Fixture f(inlineDoc);
      selectSource(f.view, inlinePe, inlinePe + 1);
      const auto res = dropAt(f.view, inlinePs, QStringLiteral(")"), true);
      QVERIFY2(res.located, "failed to locate chip start");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), inlineDoc);
      QCOMPARE(f.view.textCursor().selectionStart(), inlinePe);
      QCOMPARE(f.view.textCursor().selectionEnd(), inlinePe + 1);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }

    // 2. Dropping plain text directly back inside its own selection: rejected in both
    //    dragMoveEvent and dropEvent without creating an undo step or marking modified.
    {
      Fixture f(inlineDoc);
      selectSource(f.view, 0, 5);
      const auto res = dropAt(f.view, 2, QStringLiteral("word "), true);
      QVERIFY2(res.located, "failed to locate inner selection point");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), inlineDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }

    // 3. Expanded selection preview/drop agreement: dropping a partial payload selection
    //    onto a point inside the expanded URI range (outside the raw selection) is in-place.
    {
      Fixture f(inlineDoc);
      selectSource(f.view, inlinePs + 10, inlinePs + 20);
      const auto res = dropAt(f.view, inlineUriStart + 2, QStringLiteral("BBBBBBBBBB"), true);
      QVERIFY2(res.located, "failed to locate expanded URI point");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), inlineDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }

    // 4. Expanded selection preview/drop agreement for moved text: even if MIME carries
    //    a non-Base64-leading string, the expanded URI ("data:image/...") is Base64-leading
    //    and must be rejected by BOTH dragMoveEvent and dropEvent at a bare URI end.
    const QString bareDoc = QStringLiteral("[img]: ") + uri + QStringLiteral("\n");
    const int barePs = bareDoc.indexOf(payload);
    const int barePe = barePs + payload.size();
    {
      Fixture f(bareDoc);
      selectSource(f.view, barePs + 10, barePs + 20);
      const auto res = dropAt(f.view, barePe, QStringLiteral(" ext"), true);
      QVERIFY2(res.located, "failed to locate bare URI end");
      QVERIFY(!res.moveAccepted);
      QVERIFY(!res.dropAccepted);
      QCOMPARE(f.view.markdown(), bareDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }

    // 5. Empty / null / text-less MIME protection on internal MoveAction (folded and plain).
    for (const QString& doc : {inlineDoc, QStringLiteral("hello world\nother line\n")}) {
      const int moveTarget = doc.indexOf(QStringLiteral("other"));
      {
        Fixture f(doc);
        selectSource(f.view, 0, 5);
        const auto res = dispatchDropAt(f.view, moveTarget, nullptr, true, Qt::MoveAction);
        QVERIFY2(res.located, "failed to locate move target for null MIME");
        QVERIFY(!res.moveAccepted);
        QVERIFY(!res.dropAccepted);
        QCOMPARE(f.view.markdown(), doc);
        QCOMPARE(f.view.textCursor().selectionStart(), 0);
        QCOMPARE(f.view.textCursor().selectionEnd(), 5);
        QVERIFY(!f.view.document()->isUndoAvailable());
        QVERIFY(!f.view.document()->isModified());
      }
      {
        Fixture f(doc);
        selectSource(f.view, 0, 5);
        QMimeData emptyMime;
        const auto res = dispatchDropAt(f.view, moveTarget, &emptyMime, true, Qt::MoveAction);
        QVERIFY2(res.located, "failed to locate move target for empty MIME");
        QVERIFY(!res.moveAccepted);
        QVERIFY(!res.dropAccepted);
        QCOMPARE(f.view.markdown(), doc);
        QCOMPARE(f.view.textCursor().selectionStart(), 0);
        QCOMPARE(f.view.textCursor().selectionEnd(), 5);
        QVERIFY(!f.view.document()->isUndoAvailable());
        QVERIFY(!f.view.document()->isModified());
      }
      {
        Fixture f(doc);
        selectSource(f.view, 0, 5);
        QMimeData emptyTextMime;
        emptyTextMime.setText(QString());
        const auto res = dispatchDropAt(f.view, moveTarget, &emptyTextMime, true, Qt::MoveAction);
        QVERIFY2(res.located, "failed to locate move target for empty-text MIME");
        QVERIFY(!res.moveAccepted);
        QVERIFY(!res.dropAccepted);
        QCOMPARE(f.view.markdown(), doc);
        QCOMPARE(f.view.textCursor().selectionStart(), 0);
        QCOMPARE(f.view.textCursor().selectionEnd(), 5);
        QVERIFY(!f.view.document()->isUndoAvailable());
        QVERIFY(!f.view.document()->isModified());
      }
    }

    // 6. Internal CopyAction must NOT take the internal-move shortcut in dragMoveEvent
    //    when dropping inside the source selection over a folded bare URI.
    {
      Fixture f(bareDoc);
      const int bareUriStart = bareDoc.indexOf(uri);
      selectSource(f.view, bareUriStart, barePe);
      const auto resEnd = dropAt(f.view, barePe, f.view.textCursor().selectedText(), true, Qt::CopyAction);
      QVERIFY2(resEnd.located, "failed to locate bare URI end for CopyAction");
      QVERIFY(!resEnd.moveAccepted);
      QVERIFY(!resEnd.dropAccepted);
      QCOMPARE(f.view.markdown(), bareDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());

      selectSource(f.view, 0, bareDoc.size() - 1);
      const auto resMid = dropAt(f.view, barePs, f.view.textCursor().selectedText(), true, Qt::CopyAction);
      QVERIFY2(resMid.located, "failed to locate bare URI start for CopyAction");
      QVERIFY(!resMid.moveAccepted);
      QVERIFY(!resMid.dropAccepted);
      QCOMPARE(f.view.markdown(), bareDoc);
      QVERIFY(!f.view.document()->isUndoAvailable());
      QVERIFY(!f.view.document()->isModified());
    }

    // 7. Internal CopyAction onto a ')'-terminated chip edge or normal text copies without
    //    deleting the source selection.
    {
      Fixture f(inlineDoc);
      selectSource(f.view, 0, 5);
      const auto resChip = dropAt(f.view, inlinePs, QStringLiteral("word "), true, Qt::CopyAction);
      QVERIFY2(resChip.located, "failed to locate chip start for CopyAction");
      QVERIFY(resChip.moveAccepted);
      QVERIFY(resChip.dropAccepted);
      QCOMPARE(f.view.markdown(), QStringLiteral("word ![a](") + uri + QStringLiteral(")word  tail\nother line\n"));
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
    }
    {
      Fixture f(inlineDoc);
      selectSource(f.view, 0, 5);
      const auto resNormal = dropAt(f.view, other, QStringLiteral("word "), true, Qt::CopyAction);
      QVERIFY2(resNormal.located, "failed to locate other line for CopyAction");
      QVERIFY(resNormal.moveAccepted);
      QVERIFY(resNormal.dropAccepted);
      QCOMPARE(f.view.markdown(), QStringLiteral("word ![a](") + uri + QStringLiteral(") tail\nword other line\n"));
      QCOMPARE(f.view.collapsedBase64ImageCount(), 1);
    }

  }
  void foldedAdjacentLinePartialPaintMatchesFullPaint() {
    struct View : SourceView {
      QRectF geometryOf(const QTextBlock& block) const {
        return blockBoundingGeometry(block).translated(contentOffset());
      }
    } view;
    const QString image = "g ![a](data:image/png;base64," + QString(32768, 'B') + ") y";
    const QString source = "top\n" + image + "\nmiddle\n" + image + "\nend";
    view.resize(820, 320);
    view.setMarkdown(source);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTextCursor cursor(view.document()->findBlockByNumber(2));
    view.setTextCursor(cursor);
    QSignalSpy changes(view.document(), &QTextDocument::contentsChange);
    QTest::keyClicks(&view, "X");
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes.first().at(0).toInt(), cursor.block().position());
    QCOMPARE(changes.first().at(1).toInt(), 0);
    QCOMPARE(changes.first().at(2).toInt(), 1);
    view.clearFocus();
    auto* viewport = view.viewport();
    const auto paint = [&](QRect clip) {
      QImage frame(viewport->size(), QImage::Format_ARGB32_Premultiplied);
      frame.fill(Qt::magenta);
      viewport->render(&frame, clip.topLeft(), QRegion(clip));
      return frame.copy(clip);
    };
    const auto middle = view.geometryOf(cursor.block()).toAlignedRect();
    const QRect damage(0, middle.top() - 1, viewport->width(), middle.height() + 2);
    QVERIFY(viewport->rect().contains(damage));
    const QImage full = paint(viewport->rect());
    QCOMPARE(paint(damage), full.copy(damage));
    view.undo();
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    QVERIFY(!view.document()->isUndoAvailable());
  }

  void foldedTwoImagesPauseEditCost_data() {
    QTest::addColumn<QString>("gap");
    QTest::newRow("separate-paragraph") << QString("\n\n");
    QTest::newRow("adjacent") << QString("\n");
  }
  void foldedTwoImagesPauseEditCost() {
    QFETCH(QString, gap);
    const int payloadSize = qEnvironmentVariableIsSet("VELLORA_LARGE_FOLD") ? 4194304 : 32768;
    const QString img1 = "p ![a](data:image/png;base64," + QString(payloadSize, 'B') + ")";
    const QString img2 = "q ![b](data:image/png;base64," + QString(payloadSize, 'C') + ")";
    const QString source = "header\n" + img1 + gap + "middle" + gap + img2 + "\nfooter\n";
    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QElapsedTimer elapsed;
    elapsed.start();
    view.viewport()->grab();
    const qint64 initialGrabMs = elapsed.elapsed();
    QCOMPARE(view.collapsedBase64ImageCount(), 2);

    // Edit an unrelated normal line between the two visible folded images.
    QTextCursor cursor(view.document());
    const int middlePos = view.markdown().indexOf(QStringLiteral("middle"));
    cursor.setPosition(middlePos + 3);
    view.setTextCursor(cursor);
    QTest::qWait(200);
    elapsed.restart();
    QTest::keyClicks(&view, "X");
    const qint64 key1 = elapsed.elapsed();
    QApplication::processEvents();
    const qint64 normalEdit1Ms = elapsed.elapsed();
    QTest::qWait(200);
    elapsed.restart();
    QTest::keyClicks(&view, "Z");
    const qint64 repeatKey = elapsed.elapsed();
    QApplication::processEvents();
    const qint64 repeatEditMs = elapsed.elapsed();

    // Edit img1 prefix (arms transient cache), pause past the release timer, then edit the normal line again.
    cursor.setPosition(view.markdown().indexOf(QStringLiteral("p ![a]")));
    view.setTextCursor(cursor);
    elapsed.restart();
    QTest::keyClicks(&view, "1");
    QApplication::processEvents();
    const qint64 img1PrefixEditMs = elapsed.elapsed();

    cursor.setPosition(view.markdown().indexOf(QStringLiteral("XZdle")));
    view.setTextCursor(cursor);
    QTest::qWait(200);
    elapsed.restart();
    QTest::keyClicks(&view, "Y");
    const qint64 key2 = elapsed.elapsed();
    QApplication::processEvents();
    const qint64 normalEdit2Ms = elapsed.elapsed();

    qInfo() << "Two folded images" << payloadSize << "x2:"
            << "initialGrab=" << initialGrabMs << "ms"
            << "keys=" << key1 << repeatKey << key2 << "ms"
            << "repeatEdit=" << repeatEditMs << "ms"
            << "normalEdit1=" << normalEdit1Ms << "ms"
            << "img1PrefixEdit=" << img1PrefixEditMs << "ms"
            << "normalEdit2=" << normalEdit2Ms << "ms";
    if (qEnvironmentVariableIsSet("VELLORA_LARGE_FOLD")) {
      QVERIFY2(qMax(repeatKey, key2) < 250, "A paused keystroke laid out the folded images again");
      QVERIFY2(normalEdit1Ms < 250, "The first keystroke inherited pending fold layout changes");
      QVERIFY2(qMax(repeatEditMs, normalEdit2Ms) < 250, "Painting a neighbouring line reshaped a folded image");
    }
    QCOMPARE(view.collapsedBase64ImageCount(), 2);
    QString expected = source;
    expected.replace(QStringLiteral("\nmiddle\n"), QStringLiteral("\nmidYXZdle\n"));
    expected.replace(QStringLiteral("\np ![a]"), QStringLiteral("\n1p ![a]"));
    QCOMPARE(view.markdown(), expected);
  }
  void foldedImageEditCost() {
    SourceView view;
    const QString source = "a ![pic](data:image/png;base64," +
                           QString(qEnvironmentVariableIsSet("VELLORA_LARGE_FOLD") ? 8388608 : 32768, 'B') + ")";
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    view.moveCursor(QTextCursor::Start);
    QApplication::processEvents();
    QElapsedTimer elapsed;
    elapsed.start();
    QTest::keyClicks(&view, "b");
    QApplication::processEvents();
    qInfo() << "Folded edit" << source.size() << "chars:" << elapsed.elapsed() << "ms";
    QCOMPARE(view.markdown(), "b" + source);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    view.moveCursor(QTextCursor::End);
    QTest::keyClick(&view, Qt::Key_Return);
    QTest::keyClicks(&view, "next");
    QCOMPARE(view.markdown(), "b" + source + "\nnext");
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
  }
  void sourceViewFoldedBase64ProtectedFromSilentDeletionAndPartialEdits() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(1024, QLatin1Char('B')) + QStringLiteral("==");
    const QString uri = QStringLiteral("data:image/png;base64,") + payload;
    const QString source = QStringLiteral("top line\nbefore ![pic](") + uri + QStringLiteral(") after\nbottom line\n");

    struct PasteableSourceView : public SourceView {
      using SourceView::insertFromMimeData;
    };
    PasteableSourceView view;
    view.resize(820, 600);
    view.setMarkdown(source);
    view.show();
    view.setFocus();
    QApplication::processEvents();
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    const int uriStart = source.indexOf(uri);
    const int payloadStart = source.indexOf(payload);
    const int payloadEnd = payloadStart + int(payload.size());
    const QString expectedDeleted = source.left(uriStart) + source.mid(payloadEnd);

    // 1. Backspace at payloadEnd first selects the full data URI instead of silently trimming Base64.
    QTextCursor cursor(view.document());
    cursor.setPosition(payloadEnd);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Backspace);
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.textCursor().selectionStart(), uriStart);
    QCOMPARE(view.textCursor().selectionEnd(), payloadEnd);
    QCOMPARE(view.selectedText(), uri);

    // Second Backspace atomically deletes the entire data URI, and Undo restores it cleanly.
    QTest::keyClick(&view, Qt::Key_Backspace);
    QCOMPARE(view.markdown(), expectedDeleted);
    QCOMPARE(view.base64ImageCount(), 0);
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    // 2. Delete at payloadStart first selects the full data URI, then deletes atomically on second press.
    cursor.setPosition(payloadStart);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Delete);
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.textCursor().selectionStart(), uriStart);
    QCOMPARE(view.textCursor().selectionEnd(), payloadEnd);
    QTest::keyClick(&view, Qt::Key_Delete);
    QCOMPARE(view.markdown(), expectedDeleted);
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    // 3. Ctrl+Backspace from right after ')' must not silently bite into the folded Base64 payload.
    cursor.setPosition(payloadEnd + 1);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Backspace, Qt::ControlModifier);
    QCOMPARE(view.markdown(), source);
    QCOMPARE(view.textCursor().selectionStart(), uriStart);
    QCOMPARE(view.textCursor().selectionEnd(), payloadEnd);

    // 4. Partial selection inside the folded payload expands to [uriStart, payloadEnd] on destructive edits.
    cursor.setPosition(payloadStart + 10);
    cursor.setPosition(payloadEnd - 10, QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Backspace);
    QCOMPARE(view.markdown(), expectedDeleted);
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);

    cursor.setPosition(uriStart - 1);
    cursor.setPosition(payloadStart + 30, QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
    QMimeData mime;
    mime.setText(QStringLiteral("(assets/pic.png"));
    view.insertFromMimeData(&mime);
    QCOMPARE(view.markdown(), source.left(uriStart - 1) + QStringLiteral("(assets/pic.png") + source.mid(payloadEnd));
    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), source);

    // 5. Caret navigation (Up/Down/Ctrl+Left) never rests inside (payloadStart, payloadEnd).
    cursor.setPosition(payloadEnd);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Left, Qt::ControlModifier);
    const int afterCtrlLeft = view.textCursor().position();
    QVERIFY2(afterCtrlLeft <= payloadStart || afterCtrlLeft >= payloadEnd,
             qPrintable(QStringLiteral("caret landed inside folded span: %1").arg(afterCtrlLeft)));

    cursor.setPosition(source.indexOf(QStringLiteral("bottom line")) + 4);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Up);
    const int afterUp = view.textCursor().position();
    QVERIFY2(afterUp <= payloadStart || afterUp >= payloadEnd,
             qPrintable(QStringLiteral("Up caret landed inside folded span: %1").arg(afterUp)));

    cursor.setPosition(4);
    view.setTextCursor(cursor);
    QTest::keyClick(&view, Qt::Key_Down);
    const int afterDown = view.textCursor().position();
    QVERIFY2(afterDown <= payloadStart || afterDown >= payloadEnd,
             qPrintable(QStringLiteral("Down caret landed inside folded span: %1").arg(afterDown)));
  }
  void sourceViewReplaceAllUndoableSupportsUndoRedoAndFoldRefresh() {
    const QString payload = QStringLiteral("iVBORw0KGgo") + QString(1024, QLatin1Char('C')) + QStringLiteral("==");
    const QString original = QStringLiteral("# Doc\n\n![pic](data:image/png;base64,") + payload + QStringLiteral(")\n\nEnd\n");
    const QString extracted = QStringLiteral("# Doc\n\n![pic](images/pic.png)\n\nEnd\n");

    SourceView view;
    view.resize(820, 600);
    view.setMarkdown(original);
    view.show();
    QApplication::processEvents();
    QCOMPARE(view.collapsedBase64ImageCount(), 1);
    QVERIFY(!view.document()->isUndoAvailable());

    QTextCursor cursor(view.document());
    cursor.setPosition(original.size() - 1);
    view.setTextCursor(cursor);

    view.replaceAllUndoable(extracted);
    QApplication::processEvents();
    QCOMPARE(view.markdown(), extracted);
    QCOMPARE(view.base64ImageCount(), 0);
    QVERIFY(view.document()->isUndoAvailable());
    QVERIFY(view.textCursor().position() <= extracted.size());

    view.undo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), original);
    QCOMPARE(view.base64ImageCount(), 1);
    QCOMPARE(view.collapsedBase64ImageCount(), 1);

    view.redo();
    QApplication::processEvents();
    QCOMPARE(view.markdown(), extracted);
    QCOMPARE(view.base64ImageCount(), 0);
  }
};
QTEST_MAIN(ImeRawRegressions)
#include "ime_raw_regressions.moc"
