#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QAccessible>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>
#include <QTextLayout>
#include <QTextTable>
#include <QTextTableCell>
#include <QTimer>
#include <QToolTip>
#include <QtMath>
#include <algorithm>
#include <utility>

#include "motion.h"
#include "share_card.h"
#include "shortcuts.h"
#include "theme.h"
#include "ui_text.h"

using namespace docview;

namespace {

void clearLinksInRanges(QTextDocument* document, const QVector<QPair<int, int>>& ranges) {
  QVector<QPair<QPair<int, int>, QTextCharFormat>> pieces;
  for (const auto& range : ranges) {
    for (QTextBlock block = document->findBlock(range.first); block.isValid() && block.position() < range.second;
         block = block.next()) {
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        if (!fragment.isValid()) continue;
        const int start = qMax(range.first, fragment.position());
        const int end = qMin(range.second, fragment.position() + fragment.length());
        if (start >= end) continue;
        QTextCharFormat piece = fragment.charFormat();
        clearLinkFormat(piece);
        pieces.append({{start, end}, piece});
      }
    }
  }
  QTextCursor edit(document);
  for (const auto& piece : pieces) {
    edit.setPosition(piece.first.first);
    edit.setPosition(piece.first.second, QTextCursor::KeepAnchor);
    edit.setCharFormat(piece.second);
  }
}
QTextBlockFormat changedBodyBlock(const QTextBlock& source, int segment) {
  QTextBlockFormat format = bodyBlock();
  format.setProperty(NodeProperty, source.blockFormat().intProperty(NodeProperty));
  format.setProperty(SegmentProperty, segment);
  format.setProperty(StructureChangedProperty, true);
  return format;
}

void clearListBlockProperties(QTextBlockFormat& format) {
  for (int prop : {ListDepthProperty, ListNumberProperty, ListOrderedProperty, ListDelimiterProperty,
                   NewListItemProperty, TaskCheckedProperty, ListLooseProperty})
    format.clearProperty(prop);
}

int segmentOfBlock(const QTextBlock& block) {
  return block.isValid() && block.blockFormat().hasProperty(SegmentProperty)
             ? block.blockFormat().intProperty(SegmentProperty) : -1;
}

// A front matter cell holds one YAML line: line breaks become spaces.
QString singleYamlLine(QString text) {
  return normalizeLineBreaks(std::move(text), QLatin1Char(' '), true);
}

// A block image is a painted placeholder only while it is the sole content.
// Once edited, promote a surviving image to a real inline object, or restore a
// normal paragraph after its removal. Call inside the user's undo transaction.
void normalizeBlockImage(QTextCursor& cursor, bool forceInline = false) {
  const QTextBlock block = cursor.block();
  const auto previous = block.blockFormat();
  if (previous.intProperty(RoleProperty) != RoleImage) return;
  bool hasImage = false, hasText = false;
  for (auto it=block.begin();!it.atEnd();++it) {
    const auto fragment=it.fragment();
    if(fragment.charFormat().hasProperty(ImageSourceProperty)) hasImage=true;
    else if(!fragment.text().isEmpty()) hasText=true;
  }
  if(hasImage && !hasText && !forceInline) return;
  struct ImageFragment { int position; int length; QTextCharFormat format; };
  QVector<ImageFragment> images;
  for(auto it=block.begin();!it.atEnd();++it) {
    const auto fragment=it.fragment();
    if(fragment.charFormat().hasProperty(ImageSourceProperty)) images.append({fragment.position(),fragment.length(),fragment.charFormat()});
  }
  for(int i=images.size()-1;i>=0;--i) {
    const auto& image=images.at(i); auto format=image.format;
    format.setFont(theme::bodyFont(kBody));
    format.clearProperty(QTextFormat::ForegroundBrush);
    format.setObjectType(SafeInlineImageObjectType);
    format.setProperty(ImagePathProperty,previous.stringProperty(ImagePathProperty));
    format.setProperty(ImageHeightProperty, previous.doubleProperty(ImageHeightProperty));
    format.setProperty(ImageWidthProperty, previous.doubleProperty(ImageWidthProperty));
    QTextCursor replacement(block);replacement.setPosition(image.position);replacement.setPosition(image.position+image.length,QTextCursor::KeepAnchor);
    replacement.insertText(QString(QChar::ObjectReplacementCharacter),format);
  }
  auto format=previous;
  format.setProperty(RoleProperty,RoleBody);
  format.clearProperty(ImagePathProperty);format.clearProperty(ImageWidthProperty);format.clearProperty(ImageHeightProperty);
  format.setLineHeight(theme::bodyLineHeight(),hasImage ? QTextBlockFormat::MinimumHeight : QTextBlockFormat::FixedHeight);
  QTextCursor change(block);change.setBlockFormat(format);
}


}  // namespace

bool DocumentView::writeCodeClipboard(const QString& text) {
#ifdef Q_OS_WIN
  // QClipboard::setText is void. Check the actual Win32 transfer instead of
  // reporting success for a locked clipboard (or an unchanged previous value).
  const SIZE_T bytes = (SIZE_T(text.size()) + 1) * sizeof(wchar_t);
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!data) return false;
  void* target = GlobalLock(data);
  if (!target) { GlobalFree(data); return false; }
  std::memcpy(target, text.utf16(), bytes);
  GlobalUnlock(data);
  if (!OpenClipboard(reinterpret_cast<HWND>(window()->winId()))) {
    GlobalFree(data); return false;
  }
  const bool accepted = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
  CloseClipboard();
  // On success the OS owns the allocation, including after this widget closes.
  if (!accepted) GlobalFree(data);
  return accepted;
#else
  auto* clipboard = QApplication::clipboard();
  if (!clipboard) return false;
  clipboard->setText(text);
  return clipboard->ownsClipboard() && clipboard->text() == text;
#endif
}

void DocumentView::updateCopyAccessibleDescription(const QString& description) {
  setAccessibleDescription(description);
  QAccessibleEvent changed(this, QAccessible::DescriptionChanged);
  QAccessible::updateAccessibility(&changed);
}

void DocumentView::resetCodeCopyFeedback() {
  if (copyFeedbackTimer_) copyFeedbackTimer_->stop();
  const bool hadFeedback = copiedNode_ >= 0 || copyErrorNode_ >= 0;
  copiedNode_ = copyErrorNode_ = -1;
  if (hadFeedback) updateCopyAccessibleDescription(QString());
  viewport()->update();
}

void DocumentView::copyCodeText(int node, const QString& text) {
  resetCodeCopyFeedback();
  if (!copyFeedbackTimer_) {
    copyFeedbackTimer_ = new QTimer(this);
    copyFeedbackTimer_->setSingleShot(true);
    copyFeedbackTimer_->setTimerType(Qt::PreciseTimer);
    connect(copyFeedbackTimer_, &QTimer::timeout, this, &DocumentView::resetCodeCopyFeedback);
  }
  const bool copied = writeCodeClipboard(text);
  if (copied) copiedNode_ = node;
  else copyErrorNode_ = node;
  updateCopyAccessibleDescription(copied ? ui::tr("已复制") : ui::tr("复制失败，请重试或手动复制"));
  QAccessibleAnnouncementEvent announcement(this, accessibleDescription());
  QAccessible::updateAccessibility(&announcement);
  if (copied) copyFeedbackTimer_->start(2500);
  viewport()->update();
}

// The first block is the zero-height layout spacer inserted by
// BuildContext::insertLeadingZeroHeightBlock; it has no segment, and neither
// have a leading front matter table's anchor block and its cells' spacers. A
// caret or selection end inside one lets an edit merge text into a block that
// belongs to no segment, and that text is dropped on save. Returns the first
// block with a segment (where setPlan() puts the caret), or 0 when there is no
// spacer.
namespace docview {
int contentStartPosition(const QTextDocument* document) {
  const QTextBlock first = document->begin();
  const QTextBlock next = first.next();
  if (!next.isValid() || first.blockFormat().hasProperty(SegmentProperty)) return 0;
  for (QTextBlock block = next; block.isValid(); block = block.next())
    if (block.blockFormat().hasProperty(SegmentProperty)) return block.position();
  return next.position();
}

void clampToContent(QTextCursor& cursor, const QTextDocument* document) {
  const int start = contentStartPosition(document);
  if (start == 0 || (cursor.anchor() >= start && cursor.position() >= start)) return;
  const int anchor = qMax(cursor.anchor(), start);
  cursor.setPosition(anchor);
  cursor.setPosition(qMax(cursor.position(), start), QTextCursor::KeepAnchor);
}
}  // namespace docview

static bool isRuleBlock(const QTextBlock& block) {
  return block.isValid() && block.blockFormat().intProperty(RoleProperty) == RoleRule;
}

// Code and visible raw-source blocks serialize as block.text(). Merging another
// block into them turns images into U+FFFC and drops link targets and marks;
// merging them into a paragraph rewrites their text as inline content.
static bool keepsVerbatimText(const QTextBlock& block) {
  if (!block.isValid()) return false;
  const QTextBlockFormat format = block.blockFormat();
  return format.intProperty(RoleProperty) == RoleCode || format.boolProperty(RawProperty);
}

// Deletes a horizontal rule as a whole. Merging across it would keep the rule's
// block format (Qt keeps the earlier block's format), so the neighbouring text
// would serialize as "---" and its own segment would come out empty.
static bool removeRuleBlock(QTextDocument* document, const QTextBlock& rule) {
  const QTextBlock before = rule.previous();
  if (!isRuleBlock(rule) || !before.isValid() || QTextCursor(before).currentTable()) return false;
  QTextCursor range(document);
  range.setPosition(rule.position() - 1);  // the separator that ends `before`
  range.setPosition(rule.position() + rule.length() - 1, QTextCursor::KeepAnchor);
  range.removeSelectedText();
  return true;
}

QString DocumentView::linkAtCursor(const QTextCursor& cursor) const {
  QString href = cursor.charFormat().anchorHref();
  if (!href.isEmpty()) return href;
  QTextCursor probe = cursor;
  probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  return probe.charFormat().anchorHref();
}

void DocumentView::finishComposition() {
  if (!isComposing()) return;
  if (auto* method = QGuiApplication::inputMethod()) method->commit();
  if (isComposing()) {
    clearPreeditLayout();
    preedit_.clear();
    relayout();
    // The links skipped while the paragraph was being composed.
    if (std::exchange(wikiRefreshPending_, false)) refreshWikiLinks();
    emit contentEdited();
  }
}

// The marker is a painted control backed by a leading text fragment. Never
// insert into or before that fragment. Keep range selections intact.
static void skipListMarker(QTextCursor& cursor, bool backwards = false) {
  if (cursor.hasSelection() || cursor.isNull()) return;
  const auto first = cursor.block().begin();
  if (first.atEnd()) return;
  const auto marker = first.fragment();
  if (!marker.isValid() || !marker.charFormat().boolProperty(ListMarkerProperty)) return;
  const int end = marker.position() + marker.length();
  if (cursor.position() >= end) return;
  cursor.setPosition(backwards && marker.position() > contentStartPosition(cursor.document())
                         ? marker.position() - 1 : end);
}

void DocumentView::finishCaretAction() {
  resetCaretBlink();
  ensureCaretVisible();
}

void DocumentView::mousePressEvent(QMouseEvent* event) {
  searchSelection_ = false;
  stopHeadingScroll();
  if (empty_) {
    if (event->button() == Qt::LeftButton && emptyButtonRect_.contains(event->pos())) {
      emit openRequested();
      return;
    }
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  if (event->button() != Qt::LeftButton) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }

  finishComposition();
  const QPointF documentPoint = toDocument(event->pos());
  for (int index = 0; index < horizontalRegions_.size(); ++index) {
    auto& region = horizontalRegions_[index];
    if (!region.copy.isEmpty() && region.copy.contains(documentPoint)) {
      copyCodeText(region.node, blockTextWithNewlines(document_->findBlock(region.blockPosition)));
      return;
    }
    if (region.maximum > 0 && region.track.adjusted(0, -5, 0, 5).contains(documentPoint)) {
      draggingRegion_ = index; dragStartX_ = documentPoint.x(); dragStartScroll_ = region.scroll;
      if (!region.thumb.contains(documentPoint)) {
        horizontalOffsets_[region.node] = qBound<qreal>(0, (documentPoint.x() - region.track.left()) / region.track.width() * region.maximum, region.maximum);
        rebuildDecorations(); dragStartScroll_ = horizontalRegions_[index].scroll; viewport()->update();
      }
      return;
    }
  }

  if (mathEditor_) commitMathEditor(true);
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position < 0) return;
  if (event->modifiers() == Qt::NoModifier && !readOnly_) {
    const int math = mathObjectAt(event->pos());
    if (math >= 0 && blockEditable(document_->findBlock(math))) {
      cursor_.setPosition(math + 1);
      dragging_ = false;
      editMathAt(math);
      return;
    }
  }
  const QTextBlock taskBlock = document_->findBlock(position);
  if (event->modifiers() == Qt::NoModifier && blockEditable(taskBlock) &&
      taskBlock.blockFormat().hasProperty(TaskCheckedProperty)) {
    const auto fragment = taskBlock.begin().fragment();
    auto* layout = taskBlock.layout();
    if (fragment.isValid() && fragment.charFormat().boolProperty(ListMarkerProperty) && layout && layout->lineCount()) {
      const auto line = layout->lineAt(0);
      const QRectF bounds = document_->documentLayout()->blockBoundingRect(taskBlock);
      const qreal left = bounds.left() + line.cursorToX(0);
      const qreal right = bounds.left() + line.cursorToX(fragment.length());
      const QRectF hit(left, bounds.top() + line.y(), qMax<qreal>(16, right-left), line.height());
      if (hit.contains(documentPoint)) {
        QTextCursor change(taskBlock); change.beginEditBlock();
        auto format = taskBlock.blockFormat();
        const bool checked = !format.boolProperty(TaskCheckedProperty);
        format.setProperty(TaskCheckedProperty, checked); change.setBlockFormat(format);
        change.setPosition(fragment.position());
        change.setPosition(fragment.position()+fragment.length(), QTextCursor::KeepAnchor);
        change.insertText(listMarkerText(false, 0, 0, true, checked), listMarkerFormat());
        change.endEditBlock(); cursor_ = change; dragging_ = false;
        setFocus(Qt::MouseFocusReason); finishCaretAction();
        return;
      }
    }
  }
  QTextCursor cursor(document_);
  cursor.setPosition(position);
  if (doubleClickTimer_.isValid() && doubleClickTimer_.elapsed() <= QApplication::doubleClickInterval() &&
      cursor.block().position() == doubleClickedBlock_) {
    // Select the block's own text only. BlockUnderCursor also takes the previous
    // block's separator, so typing over it merged the text into that block.
    const QTextBlock clicked = cursor.block();
    cursor.setPosition(clicked.position());
    cursor.setPosition(clicked.position() + clicked.length() - 1, QTextCursor::KeepAnchor);
    clampToContent(cursor, document_);
    cursor_ = cursor; dragging_ = false;
    doubleClickTimer_.invalidate(); setFocus(Qt::MouseFocusReason); viewport()->update(); return;
  }
  if (event->modifiers() & Qt::ShiftModifier) {
    cursor.setPosition(cursor_.anchor(), QTextCursor::KeepAnchor);
  }
  cursor_ = cursor;
  dragging_ = true;
  setFocus(Qt::MouseFocusReason);
  resetCaretBlink();
  viewport()->update();
}

void DocumentView::mouseMoveEvent(QMouseEvent* event) {
  if (empty_) {
    viewport()->setCursor(emptyButtonRect_.contains(event->pos()) ? Qt::PointingHandCursor
                                                                  : Qt::ArrowCursor);
    return;
  }
  if (draggingRegion_ >= 0 && draggingRegion_ < horizontalRegions_.size() && (event->buttons() & Qt::LeftButton)) {
    const auto& region = horizontalRegions_[draggingRegion_];
    const qreal range = region.track.width() - region.thumb.width();
    if (range > 0) horizontalOffsets_[region.node] = qBound<qreal>(0, dragStartScroll_ + (toDocument(event->pos()).x() - dragStartX_) * region.maximum / range, region.maximum);
    rebuildDecorations(); viewport()->update(); return;
  }
  if (dragging_ && (event->buttons() & Qt::LeftButton)) {
    const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
    if (position >= 0) {
      QTextCursor cursor(document_);
      cursor.setPosition(cursor_.anchor());
      cursor.setPosition(position, QTextCursor::KeepAnchor);
      cursor_ = cursor;
      viewport()->update();
    }
    return;
  }
  const QPointF documentPoint = toDocument(event->pos());
  viewport()->update();
  for (const auto& region : horizontalRegions_) {
    if ((!region.copy.isEmpty() && region.copy.contains(documentPoint)) ||
        (region.maximum > 0 && region.thumb.adjusted(-3,-4,3,4).contains(documentPoint))) {
      viewport()->setCursor(Qt::PointingHandCursor); return;
    }
  }
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  QString href;
  if (position >= 0) {
    QTextCursor probe(document_);
    probe.setPosition(qMin(position + 1, document_->characterCount() - 1));
    href = probe.charFormat().anchorHref();
  }
  viewport()->setCursor(href.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
}

void DocumentView::mouseReleaseEvent(QMouseEvent* event) {
  if (draggingRegion_ >= 0) { draggingRegion_ = -1; return; }
  if (empty_) {
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }
  const bool wasDragging = dragging_;
  dragging_ = false;
  if (!wasDragging || event->button() != Qt::LeftButton) return;
  if (cursor_.hasSelection()) return;
  if (showPreviewsAwayFromCaret()) viewport()->update();
  syncCalloutReveal();
  const QString href = linkAtCursor(cursor_);
  if (!href.isEmpty() && (event->modifiers() & Qt::ControlModifier)) { emit linkActivated(href); return; }
  if (previewMode_ && readOnly_ && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier)))
    emit sourceEditRequested();
}

void DocumentView::mouseDoubleClickEvent(QMouseEvent* event) {
  if (empty_) return;
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position < 0) return;
  QTextCursor cursor(document_);
  cursor.setPosition(position);
  cursor.select(QTextCursor::WordUnderCursor);
  doubleClickTimer_.start(); doubleClickedBlock_ = cursor.block().position();
  cursor_ = cursor;
  viewport()->update();
}

bool DocumentView::focusNextPrevChild(bool next) {
  const int role=cursor_.blockFormat().intProperty(RoleProperty);
  if(!empty_ && !readOnly_ && (role==RoleCode || role==RoleListItem || cursor_.currentTable()))return false;
  return QAbstractScrollArea::focusNextPrevChild(next);
}

bool DocumentView::handleReadOnlyOrEmptyKey(QKeyEvent* event) {
  if (empty_) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
        event->key() == Qt::Key_Space) {
      event->accept();
      emit openRequested();
      return true;
    }
    QAbstractScrollArea::keyPressEvent(event);
    return true;
  }

  if (previewMode_ && readOnly_ && event->modifiers() == Qt::NoModifier &&
      (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
       event->key() == Qt::Key_Space)) {
    emit sourceEditRequested();
    event->accept();
    return true;
  }

  if (readOnly_ &&
      (event->matches(QKeySequence::Cut) || event->matches(QKeySequence::Paste) ||
       event->matches(QKeySequence::Undo) || event->matches(QKeySequence::Redo) ||
       event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete ||
       event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
       (!event->text().isEmpty() && !(event->modifiers() & Qt::ControlModifier)))) {
    event->ignore();
    return true;
  }
  return false;
}

namespace {

bool blockContainsInlineImage(const QTextBlock& block) {
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto character = it.fragment().charFormat();
    if (character.objectType() == SafeInlineImageObjectType || character.isImageFormat() ||
        character.objectType() == MathObjectType) {
      return true;
    }
  }
  return false;
}

// Ordered list markers are literal text. After an item is inserted, removed
// or moved, number the whole list again the way serialization will write it,
// so the screen matches the saved file without reopening it.
void renumberOrderedList(const QTextBlock& anchor) {
  const int segment = segmentOfBlock(anchor);
  if (segment < 0) return;
  QTextBlock block = anchor;
  while (segmentOfBlock(block.previous()) == segment) block = block.previous();
  QHash<int, int> numbers;
  int previousDepth = -1;
  for (; segmentOfBlock(block) == segment; block = block.next()) {
    QTextBlockFormat format = block.blockFormat();
    const bool list = format.hasProperty(ListNumberProperty) || format.intProperty(RoleProperty) == RoleListItem;
    if (!list) continue;
    const int depth = format.hasProperty(ListDepthProperty) ? format.intProperty(ListDepthProperty) : -1;
    if (depth <= previousDepth) {
      for (int key : numbers.keys()) if (key > depth) numbers.remove(key);
    }
    previousDepth = depth;
    if (!format.boolProperty(ListOrderedProperty)) continue;
    const int number = numbers.contains(depth) ? numbers.value(depth) : format.intProperty(ListNumberProperty);
    numbers[depth] = number + 1;
    if (format.hasProperty(TaskCheckedProperty)) {
      if (format.intProperty(ListNumberProperty) != number) {
        format.setProperty(ListNumberProperty, number);
        QTextCursor(block).setBlockFormat(format);
      }
      continue;
    }
    const QString marker = listMarkerText(true, number);
    auto it = block.begin();
    if (it.atEnd() || !it.fragment().charFormat().boolProperty(ListMarkerProperty)) continue;
    const QTextFragment fragment = it.fragment();
    if (fragment.text() == marker && format.intProperty(ListNumberProperty) == number) continue;
    const QTextCharFormat markerFormat = fragment.charFormat();
    QTextCursor edit(block);
    edit.setPosition(fragment.position());
    edit.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    edit.insertText(marker, markerFormat);
    format = block.blockFormat();
    format.setProperty(ListNumberProperty, number);
    format.setTextIndent(listMarkerIndent(marker));
    QTextCursor(block).setBlockFormat(format);
  }
}

// The first item of an ordered list hands its number to the next item at its
// level when it leaves the list, so "1. one / 2. two" without "one" becomes
// "1. two", not "2. two".
void handOnFirstOrderedNumber(const QTextBlock& block) {
  const auto format = block.blockFormat();
  if (!format.boolProperty(ListOrderedProperty) || !format.hasProperty(ListDepthProperty)) return;
  const int segment = segmentOfBlock(block);
  const auto listBlock = [&](const QTextBlock& other) {
    return other.isValid() && segmentOfBlock(other) == segment && other.blockFormat().hasProperty(ListDepthProperty);
  };
  const int depth = format.intProperty(ListDepthProperty);
  for (auto before = block.previous(); listBlock(before); before = before.previous()) {
    const int beforeDepth = before.blockFormat().intProperty(ListDepthProperty);
    if (beforeDepth < depth) break;
    if (beforeDepth == depth) return;
  }
  for (auto after = block.next(); listBlock(after); after = after.next()) {
    auto afterFormat = after.blockFormat();
    const int afterDepth = afterFormat.intProperty(ListDepthProperty);
    if (afterDepth < depth) return;
    if (afterDepth > depth) continue;
    if (afterFormat.boolProperty(ListOrderedProperty)) {
      afterFormat.setProperty(ListNumberProperty, format.intProperty(ListNumberProperty));
      QTextCursor(after).setBlockFormat(afterFormat);
    }
    return;
  }
}

void removeLeadingListMarker(const QTextBlock& block) {
  QTextCursor marker(block);
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    if (!fragment.charFormat().boolProperty(ListMarkerProperty)) break;
    marker.setPosition(fragment.position());
    marker.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    marker.removeSelectedText();
    break;
  }
}

void restyleBlockFragments(const QTextBlock& block, const QTextBlockFormat& format, int level) {
  const bool heading = format.intProperty(RoleProperty) == RoleHeading;
  const int size = heading ? headingFontSize(level) : kBody;
  const bool isCodeBlock = format.intProperty(RoleProperty) == RoleCode;
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    auto character = fragment.charFormat();
    character.setFont(character.boolProperty(InlineCodeProperty) || isCodeBlock
                          ? theme::monoFont(kCode)
                          : theme::bodyFont(size));
    character.setFontWeight(
        heading || character.boolProperty(MarkBoldProperty) ? QFont::DemiBold : QFont::Normal);
    character.setFontItalic(character.boolProperty(MarkItalicProperty));
    character.setFontStrikeOut(character.boolProperty(MarkStrikeProperty));
    if (!(character.hasProperty(QTextFormat::ForegroundBrush) &&
          character.foreground().color() == Qt::transparent)) {
      character.clearProperty(QTextFormat::ForegroundBrush);
    }
    QTextCursor span(block);
    span.setPosition(fragment.position());
    span.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    span.setCharFormat(character);
  }
}

}  // namespace

bool DocumentView::handleBlockStructureShortcut(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable) return false;
  using shortcuts::Action;
  const Action action = shortcuts::matchAny(
      event, {Action::CodeBlock, Action::Paragraph, Action::Heading1, Action::Heading2, Action::Heading3,
              Action::Heading4, Action::Heading5, Action::Heading6, Action::OrderedList, Action::BulletList,
              Action::Quote});
  return action != Action::Count && applyBlockStructureAction(static_cast<int>(action));
}

bool DocumentView::applyBlockStructureAction(int rawAction) {
  using shortcuts::Action;
  const auto action = static_cast<Action>(rawAction);
  const bool codeKey = action == Action::CodeBlock;
  const bool headingKey = action == Action::Paragraph ||
                          (action >= Action::Heading1 && action <= Action::Heading6);
  const bool listKey = action == Action::OrderedList || action == Action::BulletList;
  const bool quoteKey = action == Action::Quote;
  if (!(headingKey || listKey || quoteKey || codeKey)) return false;
  if (protectNestedStructure(cursor_)) return true;

  QVector<QTextBlock> blocks;
  for (auto block = document_->findBlock(cursor_.selectionStart());
       block.isValid() && block.position() <= cursor_.selectionEnd(); block = block.next()) {
    if (cursor_.hasSelection() && block.position() == cursor_.selectionEnd()) break;
    const auto format = block.blockFormat();
    if (format.boolProperty(RawProperty) || format.intProperty(RoleProperty) == RoleTable ||
        format.intProperty(RoleProperty) == RoleImage) {
      continue;
    }
    blocks.append(block);
    if (!cursor_.hasSelection()) break;
  }

  const int level = action == Action::Paragraph ? 0
                    : headingKey ? static_cast<int>(action) - static_cast<int>(Action::Heading1) + 1
                                 : 0;
  const bool ordered = action == Action::OrderedList;
  const auto initial = cursor_.blockFormat();
  const bool lift =
      codeKey ? initial.intProperty(RoleProperty) == RoleCode
      : headingKey ? (initial.intProperty(RoleProperty) == RoleHeading &&
                      initial.intProperty(HeadingLevelProperty) == level)
      : listKey ? (initial.intProperty(RoleProperty) == RoleListItem &&
                   initial.boolProperty(ListOrderedProperty) == ordered)
                : initial.intProperty(QuoteDepthProperty) > 0;

  cursor_.beginEditBlock();
  int number = 1;
  for (const auto& block : blocks) {
    auto format = block.blockFormat();
    bool hasImage = blockContainsInlineImage(block);
    // Code serializes plain text. Convert image objects to their Markdown
    // spelling first, within this same undo transaction, rather than losing
    // their alt text, destination and title as an object replacement glyph.
    if (codeKey && !lift && hasImage) {
      QString literal = inlineMarkdown(block);
      literal.replace(QLatin1Char('\n'), QChar::LineSeparator);
      QTextCursor replacement(block);
      replacement.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
      replacement.insertText(literal, bodyFormat());
      hasImage = false;
    }
    if (!quoteKey) {
      removeLeadingListMarker(block);
      clearListBlockProperties(format);
      format.clearProperty(HeadingLevelProperty);
      format.setProperty(RoleProperty, RoleBody);
      format.setTextIndent(0);
      format.setLineHeight(theme::bodyLineHeight(), QTextBlockFormat::FixedHeight);
      format.setTopMargin(16);
      format.setBottomMargin(0);
    } else {
      const int nextQuoteDepth = lift ? qMax(0, format.intProperty(QuoteDepthProperty) - 1)
                                      : format.intProperty(QuoteDepthProperty) + 1;
      format.setProperty(QuoteDepthProperty, nextQuoteDepth);
      if (!format.hasProperty(ListDepthProperty)) {
        format.setTextIndent(nextQuoteDepth == 0 && format.intProperty(RoleProperty) == RoleBody
                                 ? chineseFirstLineIndent(block.text())
                                 : 0);
      }
    }
    if (codeKey && !lift) {
      format.setProperty(RoleProperty, RoleCode);
      format.setProperty(CodeLanguageProperty, QString());
      format.setLineHeight(theme::scaled(25.6), QTextBlockFormat::FixedHeight);
      format.setTopMargin(32);
      format.setBottomMargin(16);
      format.setNonBreakableLines(true);
    } else if (codeKey && lift) {
      format.setNonBreakableLines(false);
      format.clearProperty(CodeLanguageProperty);
    }
    if (headingKey && level && !lift) {
      format.setProperty(RoleProperty, RoleHeading);
      format.setProperty(HeadingLevelProperty, level);
      format.setLineHeight(theme::scaled(headingFontSize(level) * 1.3), QTextBlockFormat::FixedHeight);
      format.setTopMargin(block.previous().previous().isValid() ? 32 : 0);
    }
    if (listKey && !lift) {
      format.setProperty(RoleProperty, RoleListItem);
      format.setProperty(ListDepthProperty, 0);
      format.setProperty(ListOrderedProperty, ordered);
      format.setProperty(ListNumberProperty, number++);
      format.setProperty(ListDelimiterProperty, QStringLiteral("."));
      format.setProperty(NewListItemProperty, true);
      format.setTopMargin(0);
    }
    format.setLeftMargin(format.intProperty(QuoteDepthProperty) * 18 +
                         (format.hasProperty(ListDepthProperty)
                              ? 24 * (format.intProperty(ListDepthProperty) + 1)
                              : 0) +
                         (format.intProperty(RoleProperty) == RoleCode ? 16 : 0));
    // A text-only fixed line height clips inline images after a structure
    // change. Keep the normal text height as a minimum for these blocks.
    if (hasImage) relaxFixedLineHeight(format);
    format.setProperty(StructureChangedProperty, true);
    QTextCursor change(block);
    change.setBlockFormat(format);
    restyleBlockFragments(block, format, level);
    if (listKey && !lift) {
      const QString marker = listMarkerText(ordered, format.intProperty(ListNumberProperty));
      format.setTextIndent(listMarkerIndent(marker));
      QTextCursor item(block);
      item.setBlockFormat(format);
      item.insertText(marker, listMarkerFormat());
    }
  }
  cursor_.endEditBlock();
  if (highlighter_) {
    for (const auto& block : blocks) {
      if (block.isValid()) highlighter_->rehighlightBlock(block);
    }
  }
  resetCaretBlink();
  viewport()->update();
  return true;
}

bool DocumentView::handleInlineMarkShortcut(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable) return false;
  using shortcuts::Action;
  if (shortcuts::matches(Action::Math, event)) {
    insertMath();
    return true;
  }
  const Action mark = shortcuts::matchAny(event, {Action::Bold, Action::Italic, Action::InlineCode, Action::Strike});
  if (mark == Action::Count) return false;
  if (isFrontMatterBlock(cursor_.block())) return true;  // plain source text: no marks

  QTextCharFormat format;
  const int property = mark == Action::InlineCode ? InlineCodeProperty
                       : mark == Action::Bold     ? MarkBoldProperty
                       : mark == Action::Italic   ? MarkItalicProperty
                                                  : MarkStrikeProperty;
  const bool enabled = !cursor_.charFormat().boolProperty(property);
  format.setProperty(property, enabled);
  if (property == InlineCodeProperty) {
    format.setFont(enabled ? theme::monoFont(kCode) : theme::bodyFont(kBody));
    if (enabled) {
      for (int mark : {MarkBoldProperty, MarkItalicProperty, MarkStrikeProperty}) {
        format.setProperty(mark, false);
      }
      format.setFontWeight(QFont::Normal);
      format.setFontItalic(false);
      format.setFontStrikeOut(false);
      format.setAnchor(false);
      format.setAnchorHref(QString());
    }
  }
  if (property == MarkBoldProperty) {
    format.setFontWeight(
        enabled || cursor_.blockFormat().intProperty(RoleProperty) == RoleHeading
            ? QFont::DemiBold
            : QFont::Normal);
  }
  if (property == MarkItalicProperty) format.setFontItalic(enabled);
  if (property == MarkStrikeProperty) format.setFontStrikeOut(enabled);
  // Code is never a link: a merge cannot remove a link's properties, so the
  // code text loses them one piece at a time (a renamed note's link would
  // otherwise come back to life inside it). The pieces are found before the
  // merge, which already turns the anchor off: wiki links, and Markdown links
  // by their reference, title or address.
  const auto linkPiece = [](const QTextCharFormat& piece) {
    return piece.isAnchor() || piece.hasProperty(WikiLinkProperty) || piece.hasProperty(LinkReferenceProperty) ||
           piece.hasProperty(LinkTitleProperty) || !piece.anchorHref().isEmpty();
  };
  QVector<QPair<int, int>> linkRanges;
  const bool clearLinks = property == InlineCodeProperty && enabled;
  if (clearLinks && cursor_.hasSelection()) {
    const int from = cursor_.selectionStart(), to = cursor_.selectionEnd();
    for (QTextBlock block = document_->findBlock(from); block.isValid() && block.position() < to; block = block.next()) {
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        if (!fragment.isValid()) continue;
        const int start = qMax(from, fragment.position());
        const int end = qMin(to, fragment.position() + fragment.length());
        if (start < end && linkPiece(fragment.charFormat())) linkRanges.append({start, end});
      }
    }
  }
  cursor_.beginEditBlock();
  cursor_.mergeCharFormat(format);
  if (clearLinks) {
    if (cursor_.hasSelection()) {
      clearLinksInRanges(document_, linkRanges);
    } else {
      QTextCharFormat typing = cursor_.charFormat();
      clearLinkFormat(typing);
      cursor_.setCharFormat(typing);
    }
  }
  cursor_.endEditBlock();
  viewport()->update();
  return true;
}

bool DocumentView::handleCodeBlockKey(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable ||
      cursor_.blockFormat().intProperty(RoleProperty) != RoleCode ||
      cursor_.blockFormat().boolProperty(RawProperty)) {
    return false;
  }
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const bool atStart = cursor_.position() == cursor_.block().position();
  const bool atEnd =
      cursor_.position() == cursor_.block().position() + cursor_.block().length() - 1;

  if (event->key() == Qt::Key_Backspace && !cursor_.hasSelection() && atStart &&
      (cursor_.block().text().isEmpty() || !cursor_.block().previous().previous().isValid())) {
    applyBlockStructureAction(static_cast<int>(shortcuts::Action::CodeBlock));
    return true;
  }

  if (!cursor_.hasSelection() && !shift && !control &&
      ((event->key() == Qt::Key_Up && atStart && !cursor_.block().previous().previous().isValid()) ||
       (event->key() == Qt::Key_Down && atEnd &&
        (!cursor_.block().next().isValid() || segmentOf(cursor_.block().next()) < 0)))) {
    if (protectNestedStructure(cursor_)) return true;
    const bool before = event->key() == Qt::Key_Up;
    cursor_.beginEditBlock();
    auto original = cursor_.blockFormat();
    original.setProperty(StructureChangedProperty, true);
    const QTextBlockFormat body = changedBodyBlock(cursor_.block(), segmentOf(cursor_.block()));
    cursor_.insertBlock(before ? original : body, before ? cursor_.charFormat() : bodyFormat());
    if (before) {
      cursor_.movePosition(QTextCursor::PreviousBlock);
      cursor_.setBlockFormat(body);
      cursor_.setCharFormat(bodyFormat());
    }
    cursor_.endEditBlock();
    ensureCaretVisible();
    return true;
  }

  if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return true;
    const bool outdent = shift || event->key() == Qt::Key_Backtab;
    if (cursor_.hasSelection()) {
      // Indent only inside this one code block. A selection reaching into a
      // neighbouring block would be re-inserted as plain text and joined.
      const QTextBlock first = document_->findBlock(cursor_.selectionStart());
      if (first != document_->findBlock(cursor_.selectionEnd()) || !blockEditable(first) ||
          first.blockFormat().intProperty(RoleProperty) != RoleCode || first.blockFormat().boolProperty(RawProperty))
        return true;
      QString selected = cursor_.selectedText();
      selected.replace(QChar::ParagraphSeparator, QChar::LineSeparator);
      auto lines = selected.split(QChar::LineSeparator);
      for (auto& line : lines) {
        if (outdent) {
          int count = 0;
          while (count < 2 && count < line.size() && line.at(count) == QLatin1Char(' ')) ++count;
          line.remove(0, count);
        } else {
          line.prepend(QStringLiteral("  "));
        }
      }
      cursor_.beginEditBlock();
      cursor_.insertText(lines.join(QChar::LineSeparator));
      cursor_.endEditBlock();
    } else if (!outdent) {
      insertTyped(QStringLiteral("  "));
    } else {
      const auto block = cursor_.block();
      const QString text = block.text();
      const int offset = cursor_.position() - block.position();
      const int start = offset ? text.lastIndexOf(QChar::LineSeparator, offset - 1) + 1 : 0;
      int count = 0;
      while (count < 2 && start + count < text.size() && text.at(start + count) == QLatin1Char(' ')) {
        ++count;
      }
      if (count) {
        QTextCursor line(block);
        line.setPosition(block.position() + start);
        line.setPosition(block.position() + start + count, QTextCursor::KeepAnchor);
        line.removeSelectedText();
      }
    }
    ensureCaretVisible();
    return true;
  }
  return false;
}

bool DocumentView::handleStructuralKey(QKeyEvent* event, bool editable) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const bool isReturn = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
  const bool isTab = event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab;

  // A front matter value is one YAML line, so Return never breaks it: like a
  // form, it moves to the end of the next row's value, and from the last row
  // to the start of the document body. The file is not changed.
  if (isReturn && isFrontMatterCell(cursor_.block())) {
    QTextTable* table = cursor_.currentTable();
    const int row = table ? table->cellAt(cursor_).row() : -1;
    if (table && row + 1 < table->rows()) {
      cursor_ = table->cellAt(row + 1, 1).lastCursorPosition();
    } else if (table) {
      QTextBlock next = table->lastCursorPosition().block().next();
      while (next.isValid() && (!holdsEditableText(next) || segmentOf(next) == segmentOf(cursor_.block()))) next = next.next();
      if (next.isValid()) cursor_ = QTextCursor(next);
    }
    typingContinuation_ = false;
    finishCaretAction();
    return true;
  }

  // Ctrl+Return (with or without Shift) leaves a code block; elsewhere it and Shift+Return break the line.
  if (isReturn && editable && (control ? cursor_.blockFormat().intProperty(RoleProperty) != RoleCode : shift)) {
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return true;
    cursor_.beginEditBlock();
    if (removeSelectionForEdit(cursor_)) cursor_.insertText(QString(QChar::LineSeparator));
    cursor_.endEditBlock();
    finishCaretAction();
    return true;
  }

  if (isReturn && control && editable) {
    if (protectNestedStructure(cursor_)) return true;
    cursor_.movePosition(QTextCursor::EndOfBlock);
    cursor_.insertBlock(changedBodyBlock(cursor_.block(), segmentOf(cursor_.block())), bodyFormat());
    finishCaretAction();
    return true;
  }

  const bool frontMatter = isFrontMatterCell(cursor_.block());
  if (isTab && (frontMatter || (editable && cursor_.currentTable()))) {
    if (QTextTable* table = cursor_.currentTable()) {
      const int columns = table->columns();
      const auto cell = table->cellAt(cursor_);
      const int index = cell.row() * columns + cell.column() + (shift || event->key() == Qt::Key_Backtab ? -1 : 1);
      if (index < 0 || (frontMatter && index >= table->rows() * columns)) {
        if (frontMatter) finishCaretAction();
        return true;
      }
      if (index >= table->rows() * columns) {
        cursor_.beginEditBlock();
        const auto prototype = cursor_.blockFormat();
        table->appendRows(1);
        for (int column = 0; column < columns; ++column) {
          QTextCursor cellCursor = table->cellAt(table->rows() - 1, column).firstCursorPosition();
          auto format = prototype;
          format.setProperty(TableRowProperty, table->rows() - 1);
          format.setProperty(TableColumnProperty, column);
          cellCursor.setBlockFormat(format);
          cellCursor.setCharFormat(bodyFormat());
        }
        cursor_.endEditBlock();
      }
      cursor_ = table->cellAt(index / columns, index % columns).lastCursorPosition();
      cursor_.movePosition(QTextCursor::StartOfBlock);
    }
    finishCaretAction();
    return true;
  }

  if (isTab && editable && cursor_.blockFormat().intProperty(RoleProperty) == RoleListItem) {
    changeListLevel(shift || event->key() == Qt::Key_Backtab ? -1 : 1);
    return true;
  }

  if (event->key() == Qt::Key_Tab && editable &&
      cursor_.blockFormat().intProperty(RoleProperty) == RoleCode) {
    insertTyped(QStringLiteral("  "));
    return true;
  }

  return false;
}

bool DocumentView::handleClipboardAndHistoryKey(QKeyEvent* event, bool editable) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;

  if (event->matches(QKeySequence::Copy)) {
    copySelection();
    return true;
  }
  if (event->matches(QKeySequence::Cut)) {
    if (cursor_.hasSelection()) {
      copySelection();
      deleteBackward();
      finishCaretAction();
    }
    return true;
  }
  if (event->matches(QKeySequence::Paste)) {
    if (editable || cursor_.hasSelection()) insertTyped(QApplication::clipboard()->text());
    return true;
  }
  if (event->matches(QKeySequence::Undo) && !(control && shift && event->key() == Qt::Key_Z)) {
    if (!readOnly_ && !document_->isUndoAvailable() && replacementHistory_ && !replacementIsRedo_) {
      emit replacementRequested(*replacementHistory_, true);
      return true;
    }
    document_->undo(&cursor_);
    finishCaretAction();
    return true;
  }
  if (!readOnly_ &&
      (event->matches(QKeySequence::Redo) || (control && shift && event->key() == Qt::Key_Z))) {
    if (!document_->isRedoAvailable() && replacementHistory_ && replacementIsRedo_) {
      emit replacementRequested(*replacementHistory_, false);
      return true;
    }
    document_->redo(&cursor_);
    finishCaretAction();
    return true;
  }
  if (event->matches(QKeySequence::SelectAll)) {
    QTextCursor cursor(document_);
    const int start = contentStartPosition(document_);
    if (start > 0) cursor.setPosition(start); else cursor.movePosition(QTextCursor::NextBlock);
    cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    cursor_ = cursor;
    viewport()->update();
    return true;
  }
  if (event->key() == Qt::Key_Escape) {
    if (cursor_.hasSelection()) {
      cursor_.clearSelection();
      viewport()->update();
    }
    return true;
  }
  return false;
}

bool DocumentView::handleNavigationAndEditKey(QKeyEvent* event) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const QTextCursor::MoveMode moveMode =
      shift ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor;

  switch (event->key()) {
    case Qt::Key_Left:
      moveCursor(control ? QTextCursor::WordLeft : QTextCursor::Left, moveMode);
      return true;
    case Qt::Key_Right:
      moveCursor(control ? QTextCursor::WordRight : QTextCursor::Right, moveMode);
      return true;
    case Qt::Key_Up:
      moveCursor(QTextCursor::Up, moveMode);
      return true;
    case Qt::Key_Down:
      moveCursor(QTextCursor::Down, moveMode);
      return true;
    case Qt::Key_Home:
      if (!control) {
        moveCursor(QTextCursor::StartOfLine, moveMode);
      } else {
        moveCursor(QTextCursor::Start, moveMode);
        while (segmentOf(cursor_.block()) < 0 && cursor_.block().next().isValid())
          moveCursor(QTextCursor::NextBlock, moveMode);
      }
      return true;
    case Qt::Key_End:
      moveCursor(control ? QTextCursor::End : QTextCursor::EndOfLine, moveMode);
      return true;
    case Qt::Key_Backspace:
      if (control && !cursor_.hasSelection()) {
        cursor_.movePosition(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
      }
      deleteBackward();
      return true;
    case Qt::Key_Delete:
      if (control && !cursor_.hasSelection()) {
        cursor_.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
      }
      deleteForward();
      return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (!control) {
        splitBlockAtCursor();
        return true;
      }
      break;
    case Qt::Key_PageDown:
    case Qt::Key_PageUp: {
      const bool down = event->key() == Qt::Key_PageDown;
      cursor_.movePosition(down ? QTextCursor::Down : QTextCursor::Up, moveMode,
                           qMax(1, viewport()->height() / 28 - 1));
      verticalScrollBar()->setValue(verticalScrollBar()->value() +
                                    (down ? 1 : -1) * viewport()->height() * 9 / 10);
      finishCaretAction();
      return true;
    }
    default:
      break;
  }

  if (!control && !event->text().isEmpty() && event->text().at(0).isPrint()) {
    insertTyped(event->text());
    return true;
  }
  return false;
}

void DocumentView::keyPressEvent(QKeyEvent* event) {
  // While an input method composes, its keys are its own, not the list's.
  if (keyInterceptor && !isComposing() && keyInterceptor(event)) return;
  searchSelection_ = false;
  stopHeadingScroll();
  if (handleReadOnlyOrEmptyKey(event)) return;

  if (event->text().isEmpty() || (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
    typingContinuation_ = false;
  }
  const bool editable = blockEditable(cursor_.block());

  // Alt+Return link activation precedes structure/code shortcuts, matching original dispatch order.
  if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
      (event->modifiers() & Qt::AltModifier)) {
    const QString href = linkAtCursor(cursor_);
    if (!href.isEmpty()) emit linkActivated(href);
    return;
  }
  if (handleBlockStructureShortcut(event, editable)) return;
  if (handleInlineMarkShortcut(event, editable)) return;
  if (handleCodeBlockKey(event, editable)) return;
  if (handleStructuralKey(event, editable)) return;
  if (handleClipboardAndHistoryKey(event, editable)) return;
  if (handleNavigationAndEditKey(event)) return;

  QAbstractScrollArea::keyPressEvent(event);
}

QJsonObject DocumentView::selectionMime() const {
  if(!cursor_.hasSelection())return {};
  bool hasImage = false;
  for (QTextBlock block = document_->findBlock(cursor_.selectionStart()); block.isValid() && block.position() < cursor_.selectionEnd(); block = block.next())
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (fragment.position() < cursor_.selectionEnd() && fragment.position() + fragment.length() > cursor_.selectionStart() &&
          fragment.charFormat().hasProperty(ImageSourceProperty)) hasImage = true;
    }
  if (hasImage) {
    // Export semantic images, never the painted failure label. The isolated
    // document cannot load filesystem/network resources while producing HTML.
    SafeImageDocument copy(nullptr); QTextCursor insertion(&copy);
    insertion.insertFragment(QTextDocumentFragment(cursor_));
    struct ImageExport { int position; QTextCharFormat format; };
    QVector<ImageExport> images;
    for (QTextBlock block = copy.begin(); block.isValid(); block = block.next())
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const auto fragment = it.fragment();
        if (fragment.charFormat().hasProperty(ImageSourceProperty))
          for (int i = 0; i < fragment.length(); ++i)
            images.append({fragment.position() + i, fragment.charFormat()});
      }
    QString text = copy.toPlainText();
    for (int i = images.size() - 1; i >= 0; --i) {
      const auto& item = images[i]; const auto& format = item.format;
      const QString source = format.stringProperty(ImageSourceProperty);
      const QString alt = format.stringProperty(ImageAltProperty);
      const QString title = format.stringProperty(ImageTitleProperty);
      // Match ProseMirror's textBetween default: image leaves contribute no
      // plain text, while HTML carries the complete semantic image.
      text.remove(item.position, 1);
      QTextImageFormat exported; exported.setName(source);
      exported.setProperty(QTextFormat::ImageAltText, alt);
      exported.setProperty(QTextFormat::ImageTitle, title);
      QTextCursor image = charCursorAt(&copy, item.position);
      image.setCharFormat(exported);
    }
    QString html = copy.toHtml();
    // Legacy LocalImage exports data-local-src, not a loadable src. Preserve
    // that inert contract even for rejected schemes; Qt escaped the value.
    html.replace(QRegularExpression(QStringLiteral("(<img\\b[^>]*?)\\bsrc=")), QStringLiteral("\\1data-local-src="));
    return {{"text", text}, {"html", html}};
  }
  QString text=cursor_.selectedText();text.replace(QChar::ParagraphSeparator,QLatin1Char('\n'));text.replace(QChar::LineSeparator,QLatin1Char('\n'));
  return {{"text",text},{"html",QTextDocumentFragment(cursor_).toHtml()}};
}

void DocumentView::copySelection() {
  const auto data=selectionMime();if(data.isEmpty())return;
  auto* mime=new QMimeData;mime->setText(data.value("text").toString());mime->setHtml(data.value("html").toString());
  QApplication::clipboard()->setMimeData(mime);
}

int DocumentView::segmentOf(const QTextBlock& block) const {
  return segmentOfBlock(block);
}

bool DocumentView::blockEditable(const QTextBlock& block) const {
  if (readOnly_) return false;
  // A thematic break saves as `---` whatever its paragraph holds: text typed
  // there was shown and never saved. The caret may rest on it; typing may not.
  if (block.blockFormat().intProperty(RoleProperty) == RoleRule) return false;
  const int segment = segmentOf(block);
  return segment >= 0 && editableSegments_.contains(segment);
}


void DocumentView::snapshotBlocks() {
  blockSnapshot_.clear(); nodeBlocks_.clear(); segmentBlocks_.clear();
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const int segment = segmentOf(block);
    blockSnapshot_.append({block.position(), block.position() + block.length() - 1, segment,block.blockFormat().hasProperty(NodeProperty)?block.blockFormat().intProperty(NodeProperty):-1,block.blockFormat().intProperty(RoleProperty)});
    if(segment>=0)segmentBlocks_[segment].append(block);
    const auto format=block.blockFormat();
    if(format.hasProperty(NodeProperty))nodeBlocks_[format.intProperty(NodeProperty)].append(block);
  }
}

void DocumentView::refreshAfterEdit() {
  if (building_ || empty_) return;
  const bool previous = suppressEdits_;
  suppressEdits_ = true;
  if (refreshParagraphIndents(fullGeometryPending_ ? QTextBlock() : pendingGeometryBlock_)) fullGeometryPending_ = true;
  if(!fullGeometryPending_ && pendingGeometryBlock_.isValid())refreshBlockGeometry(pendingGeometryBlock_);
  else relayout();
  pendingGeometryBlock_=QTextBlock();fullGeometryPending_=false;
  suppressEdits_ = previous;
  applySearchHighlight(query_);
  ensureCaretVisible();
}

QString DocumentView::selectedText() const {
  if (isComposing() || !cursor_.hasSelection() ||
      document_->findBlock(cursor_.selectionStart()) != document_->findBlock(cursor_.selectionEnd())) return {};
  QString text = cursor_.selectedText();
  if (text.contains(QChar::ObjectReplacementCharacter) || text.contains(QChar::LineSeparator)) return {};
  return text;
}

QString DocumentView::selectedStatsText() const {
  if (isComposing() || !cursor_.hasSelection() || empty_ || !document_) return {};
  const auto extract = [](auto&& self, const DocumentView* view, int start, int end, int depth) -> QString {
    if (!view || view->empty_ || !view->document_ || start >= end || depth > 16) return {};
    QString out;
    bool needSeparator = false;
    auto separate = [&] {
      if (needSeparator && !out.isEmpty() && !out.endsWith(QLatin1Char('\n'))) {
        out.append(QLatin1Char('\n'));
      }
      needSeparator = false;
    };
    const QTextDocument* doc = view->document_;
    for (QTextBlock block = doc->findBlock(start);
         block.isValid() && block.position() < end; block = block.next()) {
      const QTextBlockFormat format = block.blockFormat();
      const int role = format.intProperty(RoleProperty);
      if (format.boolProperty(FrontMatterProperty) || format.boolProperty(RawProperty) ||
          format.boolProperty(DisplayMutedProperty) || role == RoleCode || role == RoleRule ||
          role == RoleImage) {
        if (!out.isEmpty()) needSeparator = true;
        continue;
      }
      if (format.hasProperty(RawPreviewOwnerProperty)) {
        if (start < block.position() + block.length() - 1) {
          const auto it = view->rawSurfaces_.constFind(format.intProperty(RawPreviewOwnerProperty));
          if (it != view->rawSurfaces_.constEnd() && it.value().preview && !it.value().preview->empty_ &&
              it.value().preview->document()) {
            const int previewEnd = qMax(0, it.value().preview->document()->characterCount() - 1);
            const QString previewText = self(self, it.value().preview.data(), 0, previewEnd, depth + 1);
            if (!previewText.isEmpty()) {
              needSeparator = true;
              separate();
              out.append(previewText);
              needSeparator = true;
            }
          }
        }
        continue;
      }
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        if (!fragment.isValid()) continue;
        const int fragStart = qMax(start, fragment.position());
        const int fragEnd = qMin(end, fragment.position() + fragment.length());
        if (fragStart >= fragEnd) continue;
        const QTextCharFormat cf = fragment.charFormat();
        if (cf.boolProperty(ListMarkerProperty) ||
            (cf.hasProperty(QTextFormat::ForegroundBrush) &&
             cf.foreground().style() != Qt::NoBrush &&
             cf.foreground().color().alpha() == 0)) {
          continue;
        }
        if (cf.boolProperty(InlineCodeProperty) || isMathFormat(cf) ||
            cf.hasProperty(ImageSourceProperty) || cf.objectType() != QTextFormat::NoObject ||
            cf.isImageFormat()) {
          if (!out.isEmpty()) needSeparator = true;
          continue;
        }
        const QString slice = fragment.text().mid(fragStart - fragment.position(), fragEnd - fragStart);
        for (const QChar ch : slice) {
          if (ch == QChar::ObjectReplacementCharacter || ch == QChar::LineSeparator ||
              ch == QChar::ParagraphSeparator || ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            if (!out.isEmpty()) needSeparator = true;
          } else {
            separate();
            out.append(ch);
          }
        }
      }
      if (!out.isEmpty()) needSeparator = true;
    }
    return out;
  };
  QString text = extract(extract, this, cursor_.selectionStart(), cursor_.selectionEnd(), 0);
  // A selection entirely inside code still has readable text of its own.
  if (text.isEmpty()) {
    text = cursor_.selectedText();
    text.remove(QChar::ObjectReplacementCharacter);
    text.replace(QChar::ParagraphSeparator, '\n');
    text.replace(QChar::LineSeparator, '\n');
  }
  return text;
}

QString DocumentView::selectedShareCardText() const {
  if (isComposing() || !cursor_.hasSelection() || empty_ || !document_) return {};
  const int start = cursor_.selectionStart();
  const int end = cursor_.selectionEnd();
  if (start >= end) return {};
  QString out;
  // Include one extra character so the renderer can signal truncation.
  constexpr int limit = share_card::Limits::kMaxTextChars + 1;
  for (QTextBlock block = document_->findBlock(start);
       block.isValid() && block.position() < end; block = block.next()) {
    const QTextBlockFormat bf = block.blockFormat();
    if (bf.boolProperty(DisplayMutedProperty)) continue;
    if (!out.isEmpty()) out.append(QLatin1Char('\n'));
    if (out.size() >= limit) break;
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid()) continue;
      const int fragStart = qMax(start, fragment.position());
      const int fragEnd = qMin(end, fragment.position() + fragment.length());
      if (fragStart >= fragEnd) continue;
      const QTextCharFormat cf = fragment.charFormat();
      if (cf.boolProperty(ListMarkerProperty) || cf.hasProperty(ImageSourceProperty) ||
          cf.objectType() == SafeInlineImageObjectType || cf.isImageFormat()) {
        continue;
      }
      if (cf.hasProperty(QTextFormat::ForegroundBrush) &&
          cf.foreground().style() != Qt::NoBrush && cf.foreground().color().alpha() == 0) {
        continue;
      }
      QTextCursor range(document_);
      range.setPosition(fragStart);
      range.setPosition(fragStart + qMin(fragEnd - fragStart, limit - int(out.size())), QTextCursor::KeepAnchor);
      QString slice = range.selectedText();
      slice.remove(QChar::ObjectReplacementCharacter);
      slice.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
      slice.replace(QChar::LineSeparator, QLatin1Char('\n'));
      out.append(slice);
      if (out.size() >= limit) return out;
    }
  }
  return out;
}

static void intersectCharFormat(QTextCharFormat& target, const QTextCharFormat& other) {
  const auto properties = target.properties();
  for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
    if (other.property(it.key()) != it.value()) target.clearProperty(it.key());
  }
}

void DocumentView::replaceRange(QTextCursor& range, const QString& replacement) {
  // Like typing, a replacement never breaks a front matter cell's YAML line.
  const QString text = isFrontMatterCell(document_->findBlock(range.selectionStart())) ? singleYamlLine(replacement) : replacement;
  QTextCharFormat format;
  bool first = true;
  for (int position = range.selectionStart(); position < range.selectionEnd(); ++position) {
    const QTextCharFormat cf = charFormatAt(document_, position);
    if (first) { format = cf; first = false; }
    else intersectCharFormat(format, cf);
  }
  if (first) format = range.charFormat();
  clearObjectCharProperties(format);
  range.insertText(text, format);
}

bool DocumentView::replaceCurrent(const QString& replacement) {
  if (readOnly_ || isComposing() || activeMatch_ < 0 || activeMatch_ >= matches_.size()) return false;
  QTextCursor range = matches_.at(activeMatch_);
  if (replacesBlockStructure(range, replacement) && protectNestedStructure(range)) return false;
  const QString text = isFrontMatterCell(range.block()) ? singleYamlLine(replacement) : replacement;
  const bool changed = range.selectedText() != text;
  const int delta = changed ? text.size() - (range.selectionEnd() - range.selectionStart()) : 0;
  QVector<QPair<int,int>> following;
  for (int i = activeMatch_ + 1; i < matches_.size(); ++i)
    following.append({matches_[i].selectionStart() + delta, matches_[i].selectionEnd() + delta});
  if (changed) {
    range.beginEditBlock(); replaceRange(range, replacement); range.endEditBlock();
    cursor_ = range;
    refreshAfterEdit();
  }
  // Select only a surviving original range, never a match introduced by the
  // replacement. Exact endpoints matter when previously adjacent matches merge.
  activeMatch_ = -1;
  for (const auto& old : following) {
    for (int i = 0; i < matches_.size(); ++i) {
      if (matches_[i].selectionStart() == old.first && matches_[i].selectionEnd() == old.second) {
        focusSearchResult(i); return changed;
      }
    }
  }
  viewport()->update();
  return changed;
}

int DocumentView::replaceAll(const QString& replacement) {
  if (readOnly_ || isComposing()) return 0;
  const auto ranges = matches_;
  for (const auto& range : ranges)
    if (replacesBlockStructure(range, replacement) && protectNestedStructure(range)) return 0;
  const int changes = replacementChangeCount(replacement);
  if (changes == 0) return 0;
  QTextCursor transaction(document_); transaction.beginEditBlock();
  for (int i = ranges.size() - 1; i >= 0; --i) {
    QTextCursor range = ranges.at(i);
    const QString text = isFrontMatterCell(range.block()) ? singleYamlLine(replacement) : replacement;
    if (range.selectedText() != text) replaceRange(range, text);
  }
  transaction.endEditBlock();
  refreshAfterEdit();
  return changes;
}


void DocumentView::moveCursor(QTextCursor::MoveOperation operation, QTextCursor::MoveMode mode) {
  QTextCursor next = cursor_;
  if (next.hasSelection() && mode == QTextCursor::MoveAnchor &&
      (operation == QTextCursor::Left || operation == QTextCursor::Right)) {
    next.setPosition(operation == QTextCursor::Left ? next.selectionStart() : next.selectionEnd());
  } else next.movePosition(operation, mode);
  clampToContent(next, document_);
  skipListMarker(next, operation == QTextCursor::Left || operation == QTextCursor::PreviousCharacter);
  cursor_ = next;
  finishCaretAction();
}


bool DocumentView::protectNestedStructure(const QTextCursor& range) {
  std::function<bool(const QJsonObject&, int, int)> risky = [&](const QJsonObject& node, int lists, int quotes) {
    const QString type = node.value("type").toString();
    lists += type == "list"; quotes += type == "quote";
    if (lists >= 2 && quotes > 0) return true;
    return !forEachPlanChild(node, [&](const QJsonObject& child) { return !risky(child, lists, quotes); });
  };
  QSet<int> checked;
  for (QTextBlock block = document_->findBlock(range.selectionStart()); block.isValid() && block.position() <= range.selectionEnd(); block = block.next()) {
    const int segment = segmentOf(block);
    if (!checked.contains(segment)) {
      checked.insert(segment);
      if (risky(segmentModels_.value(segment), 0, 0)) {
        QToolTip::showText(viewport()->mapToGlobal(QPoint(24, 24)),
            ui::tr("此嵌套结构请在源码模式中调整，以保留原有层级。普通文字和任务勾选仍可直接编辑。"), this, QRect(), 6000);
        return true;
      }
    }
    if (!range.hasSelection()) break;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Cross-block selection edits
//
// Single-key Backspace/Delete never merge text into a rule, code/raw-source or
// placeholder block (removeRuleBlock, keepsVerbatimText, blockEditable). A
// selection that crosses a block boundary used to skip those checks and call
// removeSelectedText() directly. Qt keeps the *first* block's format when it
// joins two blocks, so the surviving text would serialize as "---", be pulled
// into a code block, or land in a block that owns no segment and vanish on
// save while the screen still showed it. Every path that replaces or deletes
// a selection (Backspace, Delete, typing, paste, input-method commit, line
// breaks, cut, accessibility) first calls prepareSelectionEdit() and then
// removes the range with removeSelectionForEdit().

static int textEnd(const QTextBlock& block) { return block.position() + block.length() - 1; }

// Blocks in different table cells (or a cell and the surrounding flow) are not
// joined by Qt; it clears cells or the whole table instead.
static bool sameCell(const QTextBlock& a, const QTextBlock& b) {
  if (!a.isValid() || !b.isValid()) return false;
  const QTextCursor first(a), second(b);
  if (first.currentFrame() != second.currentFrame()) return false;
  QTextTable* table = first.currentTable();
  return !table || table->cellAt(a.position()) == table->cellAt(b.position());
}

static bool isPlaceholderBlock(const QTextBlock& block) {
  return !block.blockFormat().hasProperty(SegmentProperty) ||
         block.blockFormat().hasProperty(RawPreviewOwnerProperty);
}

static bool selectsWholeDocument(const QTextDocument* document, int start, int end) {
  const QTextBlock firstContent = document->begin().next();
  // A leading front matter table puts blocks without a segment before the
  // first text; Select All starts after them.
  return firstContent.isValid() && start <= qMax(firstContent.position(), contentStartPosition(document)) &&
         end >= document->characterCount() - 1;
}

// The front matter key/value table, which is always the document's first frame.
static QTextTable* frontMatterTable(const QTextDocument* document) {
  const QList<QTextFrame*> frames = document->rootFrame()->childFrames();
  auto* table = frames.isEmpty() ? nullptr : qobject_cast<QTextTable*>(frames.first());
  return table && table->format().boolProperty(FrontMatterProperty) ? table : nullptr;
}

static void setOrderedSelection(QTextCursor& range, int start, int end, bool backward) {
  range.setPosition(backward ? end : start);
  range.setPosition(backward ? start : end, QTextCursor::KeepAnchor);
}

bool DocumentView::holdsEditableText(const QTextBlock& block) const {
  return block.isValid() && blockEditable(block) && block.isVisible() &&
         !block.blockFormat().hasProperty(RawPreviewOwnerProperty);
}

bool DocumentView::mergesSafely(const QTextBlock& block) const {
  return holdsEditableText(block) && !isRuleBlock(block) && !keepsVerbatimText(block);
}

namespace {
struct SelectionRemovalPlan {
  QVector<QPair<int, int>> tails;   // in-block ranges, document order
  int from = 0;                     // final range [from, end)
  bool adopt = false;               // give the joined block the last block's format
  QTextBlockFormat adoptFormat;
  bool clear = false;               // both ends consumed: leave an empty paragraph
  QTextBlockFormat clearFormat;
};
}  // namespace

// Plans the removal of [start, end) so no block whose text must not absorb
// another block's text keeps its format over joined content. Returns false
// when the range cannot be removed that way (the caller refuses the edit).
static bool planSelectionRemoval(const QTextDocument* document, int start, int end,
                                 const std::function<bool(const QTextBlock&)>& safe,
                                 SelectionRemovalPlan& plan) {
  plan = SelectionRemovalPlan();
  plan.from = start;
  for (;;) {
    const QTextBlock first = document->findBlock(plan.from);
    const QTextBlock last = document->findBlock(end);
    if (first == last || !sameCell(first, last)) return true;
    const bool tail = end < textEnd(last);
    if (safe(first) && (!tail || safe(last))) return true;
    if (plan.from == first.position()) {
      if (tail) {
        plan.adopt = true;
        plan.adoptFormat = last.blockFormat();
      } else if (first.blockFormat().hasProperty(SegmentProperty)) {
        // An empty rule or code block would still serialize as "---" or a
        // fence; an empty paragraph in the same segment serializes as nothing.
        plan.clear = true;
        plan.clearFormat = bodyBlock();
        plan.clearFormat.setProperty(SegmentProperty, first.blockFormat().intProperty(SegmentProperty));
        plan.clearFormat.setProperty(NodeProperty, first.blockFormat().intProperty(NodeProperty));
        plan.clearFormat.setProperty(StructureChangedProperty, true);
      }
      return true;
    }
    // Keep the boundary after `first`: trim its selected end and continue.
    const QTextBlock next = first.next();
    if (!next.isValid() || !sameCell(first, next)) return false;
    if (plan.from < textEnd(first)) plan.tails.append({plan.from, textEnd(first)});
    plan.from = next.position();
  }
}

DocumentView::SelectionEdit DocumentView::prepareSelectionEdit(QTextCursor& range) const {
  if (!range.hasSelection()) return SelectionEdit::Ready;
  if (readOnly_) return SelectionEdit::Refused;
  const bool backward = range.position() < range.anchor();
  const int originalStart = range.selectionStart(), originalEnd = range.selectionEnd();
  if (selectsWholeDocument(document_, originalStart, originalEnd)) return SelectionEdit::Ready;
  // Each front matter row is one YAML line. A selection reaching past one cell
  // (into another cell, the table's anchor or the body) would clear cells or
  // drop rows, so only a selection inside a single cell is edited there.
  if (QTextTable* frontMatter = frontMatterTable(document_)) {
    if (originalStart <= frontMatter->lastPosition() && originalEnd >= frontMatter->firstPosition()) {
      const QTextBlock first = document_->findBlock(originalStart), last = document_->findBlock(originalEnd);
      if (!sameCell(first, last) || QTextCursor(first).currentTable() != frontMatter) return SelectionEdit::Refused;
    }
  }
  int start = originalStart, end = originalEnd;
  // Trim leading and trailing edges so selections never start/end inside a
  // placeholder or cross a non-mergeable boundary.
  auto trimEdge = [&](bool leading) {
    for (;;) {
      const int pos = leading ? start : end;
      const QTextBlock block = document_->findBlock(pos);
      if (!block.isValid() || start >= end || block == document_->findBlock(leading ? end : start)) break;
      const QTextBlock neighbour = leading ? block.next() : block.previous();
      if (!sameCell(leading ? block : neighbour, leading ? neighbour : block)) break;
      const bool atEdge = leading ? (start == textEnd(block)) : (end == block.position());
      if (isPlaceholderBlock(block) || (atEdge && (!mergesSafely(block) || !mergesSafely(neighbour)))) {
        if (leading) start = neighbour.position();
        else end = textEnd(neighbour);
        continue;
      }
      break;
    }
  };
  trimEdge(true);
  trimEdge(false);
  if (start >= end) {
    // Only block separators were selected; edit at the boundary instead.
    range.setPosition(qBound(originalStart, start, originalEnd));
    return SelectionEdit::Collapsed;
  }
  const QTextBlock first = document_->findBlock(start);
  const QTextBlock last = document_->findBlock(end);
  if (first == last) {
    // The same rule as accessibility canEdit(): only real, editable text.
    if (!holdsEditableText(first) || isRuleBlock(first)) return SelectionEdit::Refused;
  } else if (sameCell(first, last)) {
    if (start > first.position() && !holdsEditableText(first)) return SelectionEdit::Refused;
    if (end < textEnd(last) && !holdsEditableText(last)) return SelectionEdit::Refused;
    SelectionRemovalPlan plan;
    if (!planSelectionRemoval(document_, start, end, [this](const QTextBlock& b) { return mergesSafely(b); }, plan))
      return SelectionEdit::Refused;
  }
  setOrderedSelection(range, start, end, backward);
  return SelectionEdit::Ready;
}

bool DocumentView::removeSelectionForEdit(QTextCursor& range) {
  const SelectionEdit state = prepareSelectionEdit(range);
  if (state == SelectionEdit::Refused) return false;
  if (state == SelectionEdit::Collapsed || !range.hasSelection()) return true;
  const int start = range.selectionStart(), end = range.selectionEnd();
  QTextCursor edit(document_);
  edit.beginEditBlock();
  if (selectsWholeDocument(document_, start, end)) {
    // The block after the spacer may own no segment (a front matter table's
    // anchor), so the text left behind takes the first segment that exists.
    int firstSegment = -1;
    for (QTextBlock block = document_->begin(); block.isValid() && firstSegment < 0; block = block.next())
      firstSegment = segmentOf(block);
    if (firstSegment < 0)
      for (int segment : editableSegments_)
        if (firstSegment < 0 || segment < firstSegment) firstSegment = segment;
    range.setPosition(qMin(start, document_->begin().next().position()));
    range.setPosition(end, QTextCursor::KeepAnchor);
    range.removeSelectedText();
    if (firstSegment >= 0) {
      QTextBlockFormat format = bodyBlock();
      format.setProperty(SegmentProperty, firstSegment);
      format.setProperty(NodeProperty, -1000);
      format.setProperty(FlattenProperty, true);
      range.setBlockFormat(format); range.setCharFormat(bodyFormat());
    }
    edit.endEditBlock();
    return true;
  }
  SelectionRemovalPlan plan;
  if (!planSelectionRemoval(document_, start, end, [this](const QTextBlock& b) { return mergesSafely(b); }, plan)) {
    edit.endEditBlock();
    return false;
  }
  edit.setPosition(plan.from);
  edit.setPosition(end, QTextCursor::KeepAnchor);
  edit.removeSelectedText();
  if (plan.adopt) {
    edit.setBlockFormat(plan.adoptFormat);
  } else if (plan.clear) {
    edit.setBlockFormat(plan.clearFormat);
    edit.setBlockCharFormat(bodyFormat());
  }
  for (int i = plan.tails.size() - 1; i >= 0; --i) {
    edit.setPosition(plan.tails.at(i).first);
    edit.setPosition(plan.tails.at(i).second, QTextCursor::KeepAnchor);
    edit.removeSelectedText();
  }
  edit.endEditBlock();
  range.setPosition(start);
  return true;
}

void DocumentView::insertTyped(const QString& text) {
  if (text.isEmpty()) return;
  clampToContent(cursor_, document_);
  skipListMarker(cursor_);
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  const bool inlineNewlines = cursor_.blockFormat().intProperty(RoleProperty) == RoleCode ||
      cursor_.blockFormat().intProperty(RoleProperty) == RoleTable;
  if (replacesBlockStructure(cursor_, inlineNewlines ? QString() : text) && protectNestedStructure(cursor_)) return;
  if (!blockEditable(cursor_.block()) && !cursor_.hasSelection()) return;
  const bool join = typingContinuation_ && !cursor_.hasSelection() && cursor_.position() == lastTypingPosition_;
  if (join) cursor_.joinPreviousEditBlock(); else cursor_.beginEditBlock();
  // Preserve a replaced label only when every selected character belongs to
  // one link identity, excluding plain text and distinct reference sourceIds.
  QTextCharFormat selectedFormat;
  const bool replacedSelection = cursor_.hasSelection();
  bool selectedLink = replacedSelection;
  bool firstSelected = true;
  for (int position = cursor_.selectionStart(); selectedLink && position < cursor_.selectionEnd(); ++position) {
    const QTextCursor probe = charCursorAt(document_, position);
    const QTextCharFormat candidate = probe.charFormat();
    if (!candidate.isAnchor() || candidate.hasProperty(ImageSourceProperty) ||
        candidate.boolProperty(ListMarkerProperty) || probe.selectedText().contains(QChar::ParagraphSeparator)) {
      selectedLink = false;
      break;
    }
    if (firstSelected) { selectedFormat = candidate; firstSelected = false; }
    else {
      if (candidate.anchorHref() != selectedFormat.anchorHref() ||
          candidate.property(LinkTitleProperty) != selectedFormat.property(LinkTitleProperty) ||
          candidate.property(LinkReferenceProperty) != selectedFormat.property(LinkReferenceProperty)) {
        selectedLink = false;
        break;
      }
      intersectCharFormat(selectedFormat, candidate);
    }
  }
  if (cursor_.hasSelection()) deleteBackward();
  if (cursor_.hasSelection()) { cursor_.endEditBlock(); return; }  // never insertText over a joined range
  QTextCharFormat format = selectedLink ? selectedFormat : cursor_.charFormat();
  if (replacedSelection && !selectedLink && format.isAnchor()) clearLinkFormat(format);
  // Typing right after a wiki link continues the text, not the link.
  if (!selectedLink && format.hasProperty(WikiLinkProperty)) {
    const QTextCursor next = charCursorAt(document_, cursor_.position());
    const QTextCharFormat after = next.hasSelection() ? next.charFormat() : QTextCharFormat();
    if (next.selectedText().contains(QChar::ParagraphSeparator) ||
        after.property(LinkReferenceProperty) != format.property(LinkReferenceProperty))
      clearLinkFormat(format);
  }
  if (format.boolProperty(ListMarkerProperty) || format.hasProperty(ImageSourceProperty)) format = bodyFormat();
  if (isMathFormat(format)) format = plainAfterMath(format);
  const QChar lineBreak = isFrontMatterCell(cursor_.block()) ? QLatin1Char(' ')  // a value stays one YAML line
      : (cursor_.blockFormat().intProperty(RoleProperty) == RoleCode ||
         cursor_.blockFormat().intProperty(RoleProperty) == RoleTable)
            ? QChar(QChar::LineSeparator)
            : QLatin1Char('\n');
  const QString normalized = normalizeLineBreaks(text, lineBreak);
  const int insertedFrom = cursor_.position();
  cursor_.insertText(normalized, format);
  normalizeBlockImage(cursor_);
  // `[[note]]` typed out becomes a wiki link as its last bracket lands. Text
  // pasted or committed at once converts every link it closes, its own and
  // one it finishes that began before it.
  if (normalized.size() > 1 && normalized.contains(QLatin1Char(']'))) {
    const int insertedTo = cursor_.position();
    // Only the paragraphs the text landed in: a closing pair never spans two.
    const int scanFrom = qMax(0, insertedFrom - 1);
    QVector<int> ends;
    const QTextBlock last = document_->findBlock(insertedTo);
    for (QTextBlock block = document_->findBlock(scanFrom); block.isValid(); block = block.next()) {
      const QString text = block.text();
      const int base = block.position();
      for (int at = text.indexOf(QStringLiteral("]]"), qMax(0, scanFrom - base));
           at >= 0 && base + at + 2 <= insertedTo + 1; at = text.indexOf(QStringLiteral("]]"), at + 1))
        if (base + at + 2 > insertedFrom) ends.prepend(base + at + 2);
      if (block == last) break;
    }
    // Right to left: a conversion never moves the positions before it.
    for (const int end : std::as_const(ends)) {
      const bool atCaret = end == cursor_.position();
      const int linkEnd = convertWikiLinkEndingAt(end);
      if (linkEnd >= 0 && atCaret) cursor_.setPosition(linkEnd);
    }
  } else if (normalized.endsWith(QLatin1Char(']'))) {
    if (const int end = convertWikiLinkEndingAt(cursor_.position()); end >= 0) cursor_.setPosition(end);
  }
  cursor_.endEditBlock();
  typingContinuation_ = true; lastTypingPosition_ = cursor_.position();
  finishCaretAction();
}

void DocumentView::finishDeletionEdit() {
  normalizeBlockImage(cursor_);
  renumberOrderedList(cursor_.block());
  // A join across segments leaves the list in the block after the caret's.
  if (segmentOf(cursor_.block().next()) != segmentOf(cursor_.block())) renumberOrderedList(cursor_.block().next());
  cursor_.endEditBlock();
  finishCaretAction();
}

void DocumentView::deleteBackward() {
  clampToContent(cursor_, document_);
  // A selection of only block separators collapses to the boundary and is
  // then handled like a single Backspace there (rule removal, step into code).
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  QTextCursor affected = cursor_;
  if (!affected.hasSelection() && affected.position() == affected.block().position())
    affected.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
  if (replacesBlockStructure(affected) && protectNestedStructure(affected)) return;
  const QTextBlock block = cursor_.block();
  cursor_.beginEditBlock();
  if (cursor_.hasSelection()) {
    removeSelectionForEdit(cursor_);
  } else if (blockEditable(block) && cursor_.position() > block.position()) {
    // The character Backspace removes is the one just before the caret. (A
    // cursor selecting it backwards reports the format of the character
    // before that one, which made the last letter after a list marker
    // remove the marker instead.)
    QTextCursor previous = cursor_;
    previous.clearSelection();
    if (previous.charFormat().boolProperty(ListMarkerProperty)) {
      // An empty item between two items (Enter, then Backspace) goes away
      // with the caret at the end of the item above: lifting it out of the
      // list left an empty paragraph that split the list and was saved as
      // "&nbsp;", and a nested one became an empty outer item.
      const bool emptyItem = cursor_.position() == block.position() + block.length() - 1;
      const auto listItem = [this, &block](const QTextBlock& other) {
        if (!other.isValid() || !blockEditable(other) || segmentOf(other) != segmentOf(block)) return false;
        if (other.blockFormat().intProperty(QuoteDepthProperty) != block.blockFormat().intProperty(QuoteDepthProperty))
          return false;
        const auto first = other.begin();
        return !first.atEnd() && first.fragment().isValid() &&
               first.fragment().charFormat().boolProperty(ListMarkerProperty);
      };
      if (emptyItem && listItem(block.previous()) && listItem(block.next())) {
        const QTextBlock above = block.previous();
        const int aboveEnd = above.position() + above.length() - 1;
        QTextCursor remove(document_);
        remove.setPosition(aboveEnd);
        remove.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
        remove.removeSelectedText();
        cursor_.setPosition(aboveEnd);
        renumberOrderedList(cursor_.block());
        if (cursor_.block().next().isValid()) renumberOrderedList(cursor_.block().next());
        cursor_.endEditBlock();
        finishCaretAction();
        return;
      }
      changeListLevel(-1, block.blockFormat().intProperty(ListDepthProperty) == 0);
      cursor_.endEditBlock(); return;
    }
    cursor_.deletePreviousChar();
  } else if (blockEditable(block) && block.previous().isValid() && blockEditable(block.previous())) {
    const QTextBlock previous = block.previous();
    const int previousEnd = previous.position() + previous.length() - 1;
    if (isRuleBlock(previous) || isRuleBlock(block)) {
      if (!removeRuleBlock(document_, isRuleBlock(previous) ? previous : block)) cursor_.setPosition(previousEnd);
    } else if (keepsVerbatimText(previous) || keepsVerbatimText(block)) {
      cursor_.setPosition(previousEnd);  // step into the neighbour instead of merging
    } else {
      // An emptied item whose marker went with a selection joins the line
      // above. Leaving the list that way renumbers it the same as Backspace
      // on the marker does.
      if (segmentOf(previous) != segmentOf(block)) handOnFirstOrderedNumber(block);
      cursor_.deletePreviousChar();
    }
  }
  finishDeletionEdit();
}

void DocumentView::deleteForward() {
  if (cursor_.hasSelection()) {
    const int originalStart = cursor_.selectionStart();
    const SelectionEdit state = prepareSelectionEdit(cursor_);
    if (state == SelectionEdit::Refused) return;
    // Only separators were selected: act like a single Delete at their start.
    if (state == SelectionEdit::Collapsed) cursor_.setPosition(originalStart);
  }
  QTextCursor affected = cursor_;
  if (!affected.hasSelection() && affected.position() == affected.block().position() + affected.block().length() - 1)
    affected.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  if (replacesBlockStructure(affected) && protectNestedStructure(affected)) return;
  if (cursor_.hasSelection()) { deleteBackward(); return; }
  const QTextBlock block = cursor_.block();
  if (!blockEditable(block)) return;
  const bool atBlockEnd = cursor_.position() == block.position() + block.length() - 1;
  if (atBlockEnd && (!block.next().isValid() || !blockEditable(block.next()))) return;
  if (atBlockEnd) {
    const QTextBlock following = block.next();
    if (isRuleBlock(block) || isRuleBlock(following)) {
      const bool ruleIsCurrent = isRuleBlock(block);
      cursor_.beginEditBlock();
      const bool removed = removeRuleBlock(document_, ruleIsCurrent ? block : following);
      cursor_.endEditBlock();
      if (!removed || ruleIsCurrent) moveCursor(QTextCursor::NextBlock, QTextCursor::MoveAnchor);
      viewport()->update();
      return;
    }
    if (keepsVerbatimText(block) || keepsVerbatimText(following)) {
      moveCursor(QTextCursor::NextBlock, QTextCursor::MoveAnchor);
      return;
    }
  }
  if (charFormatAt(document_, cursor_.position()).boolProperty(ListMarkerProperty)) {
    moveCursor(QTextCursor::NextCharacter, QTextCursor::MoveAnchor); return;
  }
  cursor_.beginEditBlock();
  if (atBlockEnd && segmentOf(block.next()) != segmentOf(block)) handOnFirstOrderedNumber(block.next());
  cursor_.deleteChar();
  finishDeletionEdit();
}

void DocumentView::splitBlockAtCursor() {
  skipListMarker(cursor_);
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return;
  if (cursor_.blockFormat().intProperty(RoleProperty) != RoleCode &&
      cursor_.blockFormat().intProperty(RoleProperty) != RoleTable && protectNestedStructure(cursor_)) return;
  if (!blockEditable(cursor_.block()) && !cursor_.hasSelection()) return;
  cursor_.beginEditBlock();
  if (cursor_.hasSelection()) deleteBackward();
  if (cursor_.hasSelection()) { cursor_.endEditBlock(); return; }
  normalizeBlockImage(cursor_, true);
  const QTextBlock block = cursor_.block();
  const int segment = segmentOf(block);
  if (block.blockFormat().intProperty(RoleProperty) == RoleCode ||
      block.blockFormat().intProperty(RoleProperty) == RoleTable) {
    cursor_.insertText(QString(QChar::LineSeparator));
    cursor_.endEditBlock();
    finishCaretAction();
    return;
  }
  if (block.text().isEmpty() && block.blockFormat().intProperty(QuoteDepthProperty) > 0) {
    auto lifted = block.blockFormat();
    lifted.setProperty(QuoteDepthProperty, lifted.intProperty(QuoteDepthProperty) - 1);
    lifted.setLeftMargin(qMax<qreal>(0, lifted.leftMargin() - 18));
    lifted.setProperty(StructureChangedProperty, true);
    cursor_.setBlockFormat(lifted);
    cursor_.setCharFormat(bodyFormat());
    cursor_.endEditBlock();
    if (highlighter_) highlighter_->rehighlightBlock(cursor_.block());
    finishCaretAction();
    return;
  }
  const bool splitHeading = block.blockFormat().intProperty(RoleProperty) == RoleHeading &&
                            cursor_.position() < block.position() + block.length() - 1;
  QTextBlockFormat format = splitHeading ? block.blockFormat() : bodyBlock();
  format.setProperty(NodeProperty, block.blockFormat().intProperty(NodeProperty));
  format.setProperty(FlattenProperty, block.blockFormat().boolProperty(FlattenProperty));
  format.setProperty(QuoteDepthProperty, block.blockFormat().intProperty(QuoteDepthProperty));
  if (block.blockFormat().hasProperty(QuoteNodeProperty))
    format.setProperty(QuoteNodeProperty, block.blockFormat().intProperty(QuoteNodeProperty));
  format.setProperty(QuoteListInsetsProperty, block.blockFormat().property(QuoteListInsetsProperty));
  format.setLeftMargin(block.blockFormat().leftMargin());
  format.setProperty(SegmentProperty, segment);
  const bool list = block.blockFormat().intProperty(RoleProperty) == RoleListItem;
  if (list && inlineMarkdown(block).isEmpty()) {
    changeListLevel(-1, block.blockFormat().intProperty(ListDepthProperty) == 0);
    cursor_.endEditBlock();
    finishCaretAction();
    return;
  }
  if (list) {
    format = block.blockFormat();
    format.setProperty(NewListItemProperty, true);
    format.setProperty(StructureChangedProperty, true);
    format.setProperty(ListNumberProperty, format.intProperty(ListNumberProperty) + 1);
    format.setTopMargin(4);
    if (format.hasProperty(TaskCheckedProperty)) format.setProperty(TaskCheckedProperty, false);
  }
  // Enter inside a wiki link: the part after the caret leaves the link, so
  // the two lines never hold two links with one source identity.
  QVariant splitLink;
  if (cursor_.position() > block.position() && cursor_.position() < block.position() + block.length() - 1) {
    const QTextCharFormat leftFormat = charFormatAt(document_, cursor_.position() - 1);
    const QTextCharFormat rightFormat = charFormatAt(document_, cursor_.position());
    if (leftFormat.hasProperty(WikiLinkProperty) && rightFormat.hasProperty(WikiLinkProperty) &&
        leftFormat.property(LinkReferenceProperty) == rightFormat.property(LinkReferenceProperty))
      splitLink = leftFormat.property(LinkReferenceProperty);
  }
  QTextCharFormat continuation=cursor_.charFormat();
  continuation.clearProperty(ListMarkerProperty);
  if (continuation.hasProperty(WikiLinkProperty)) clearLinkFormat(continuation);
  if(!splitHeading) {
    QFont font=continuation.boolProperty(InlineCodeProperty)?theme::monoFont(kCode):theme::bodyFont(kBody);
    font.setWeight(continuation.boolProperty(MarkBoldProperty)?QFont::DemiBold:QFont::Normal);
    font.setItalic(continuation.boolProperty(MarkItalicProperty));font.setStrikeOut(continuation.boolProperty(MarkStrikeProperty));
    continuation.setFont(font);
    continuation.clearProperty(QTextFormat::ForegroundBrush);
    continuation.clearProperty(QTextFormat::TextUnderlineColor);
  }
  cursor_.insertBlock(format, continuation);
  if (splitLink.isValid()) {
    QVector<QPair<int, int>> ranges;
    for (auto it = cursor_.block().begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid() || fragment.charFormat().property(LinkReferenceProperty) != splitLink) break;
      ranges.append({fragment.position(), fragment.position() + fragment.length()});
    }
    clearLinksInRanges(document_, ranges);
    cursor_.setCharFormat(continuation);
  }
  if (list) {
    const QString marker = listMarkerText(format.boolProperty(ListOrderedProperty),
                                          format.intProperty(ListNumberProperty), 0,
                                          format.hasProperty(TaskCheckedProperty), false);
    QTextCharFormat markerFormat = listMarkerFormat();
    // Number the items after this one first: editing the document drops the
    // cursor's pending format, and typing must continue as body text.
    renumberOrderedList(cursor_.block());
    cursor_.insertText(marker, markerFormat); cursor_.setCharFormat(continuation);
  }
  cursor_.endEditBlock();
  finishCaretAction();
}

void DocumentView::clearPreeditLayout() {
  if (preeditBlock_.isValid() && preeditBlock_.layout()) {
    preeditBlock_.layout()->setPreeditArea(-1, QString());
    preeditBlock_.layout()->setFormats(preeditBaseFormats_);
    document_->markContentsDirty(preeditBlock_.position(), preeditBlock_.length());
  }
  preeditBlock_ = QTextBlock(); preeditBaseFormats_.clear();
  preeditPosition_ = preeditCursor_ = 0;
  preeditCursorVisible_ = true; preeditCursorColor_ = QColor();
}

void DocumentView::inputMethodEvent(QInputMethodEvent* event) {
  // Preedit text changes the picture without touching the document.
  endMotionSnapshot();
  if (empty_ || readOnly_ || (!blockEditable(cursor_.block()) && !cursor_.hasSelection())) { event->ignore(); return; }
  if (!event->commitString().isEmpty() || event->replacementLength() > 0) {
    if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) { event->ignore(); return; }
    // A boundary selection may have collapsed out of an HTML preview whose
    // source the caret had opened. Close it before the edit block: toggling it
    // inside one calls markContentsDirty, which swallows the pending
    // contentsChange so the commit would never be marked for saving.
    if (showPreviewsAwayFromCaret()) viewport()->update();
    if (replacesBlockStructure(cursor_, event->commitString()) && protectNestedStructure(cursor_)) { event->ignore(); return; }
    if (event->replacementStart() != 0 || event->replacementLength() != 0) {
      QTextCursor affected = cursor_;
      const int start = qBound(0, cursor_.selectionStart() + event->replacementStart(), document_->characterCount() - 1);
      const int end = qBound(start, start + event->replacementLength() + (cursor_.hasSelection() ? cursor_.selectionEnd() - cursor_.selectionStart() : 0), document_->characterCount() - 1);
      affected.setPosition(start); affected.setPosition(end, QTextCursor::KeepAnchor);
      if (replacesBlockStructure(affected, event->commitString()) && protectNestedStructure(affected)) { event->ignore(); return; }
    }
  }
  const bool wasComposing = isComposing();
  clearPreeditLayout();
  preedit_ = event->preeditString();
  if (!event->commitString().isEmpty() || event->replacementLength() > 0) {
    cursor_.beginEditBlock();
    // Keep a selected range intact while composing; replace it once on commit.
    // This also makes cancelling a composition non-destructive.
    if (event->replacementStart() != 0 || event->replacementLength() != 0) {
      if (cursor_.hasSelection()) deleteBackward();
      const int start = qBound(0, cursor_.position() + event->replacementStart(), document_->characterCount() - 1);
      cursor_.setPosition(start);
      cursor_.setPosition(qBound(start, start + event->replacementLength(), document_->characterCount() - 1), QTextCursor::KeepAnchor);
    }
    clampToContent(cursor_, document_);
    if (event->commitString().isEmpty()) removeSelectionForEdit(cursor_); else insertTyped(event->commitString());
    cursor_.endEditBlock();
  }
  for (const auto& attribute : event->attributes()) if (attribute.type == QInputMethodEvent::Selection) {
    const int base = cursor_.block().position();
    const int end = document_->characterCount() - 1;
    cursor_.setPosition(qBound(0, base + attribute.start, end));
    cursor_.setPosition(qBound(0, base + attribute.start + attribute.length, end), QTextCursor::KeepAnchor);
  }
  if (!preedit_.isEmpty()) {
    const int start = cursor_.hasSelection() ? cursor_.selectionStart() : cursor_.position();
    preeditBlock_ = document_->findBlock(start);
    preeditPosition_ = start - preeditBlock_.position();
    preeditCursor_ = preedit_.size();
    auto* layout = preeditBlock_.layout();
    preeditBaseFormats_ = layout->formats();
    auto formats = preeditBaseFormats_;
    for (auto& format : formats) {
      if (format.start >= preeditPosition_) format.start += preedit_.size();
      else if (format.start + format.length > preeditPosition_) format.length += preedit_.size();
    }
    QTextLayout::FormatRange fallback;
    fallback.start = preeditPosition_; fallback.length = preedit_.size();
    fallback.format.setUnderlineStyle(QTextCharFormat::SingleUnderline);
    formats.append(fallback);
    for (const auto& attribute : event->attributes()) {
      if (attribute.type == QInputMethodEvent::Cursor) {
        preeditCursor_ = qBound(0, attribute.start, int(preedit_.size()));
        preeditCursorVisible_ = attribute.length != 0;
        if (attribute.value.canConvert<QColor>()) preeditCursorColor_ = attribute.value.value<QColor>();
      } else if (attribute.type == QInputMethodEvent::TextFormat) {
        QTextLayout::FormatRange range;
        range.start = preeditPosition_ + qBound(0, attribute.start, int(preedit_.size()));
        range.length = qMin(attribute.length, int(preedit_.size()) - (range.start - preeditPosition_));
        range.format = qvariant_cast<QTextFormat>(attribute.value).toCharFormat();
        if (range.length > 0) formats.append(range);
      }
    }
    layout->setPreeditArea(preeditPosition_, preedit_);
    layout->setFormats(formats);
    document_->markContentsDirty(preeditBlock_.position(), preeditBlock_.length());
  }
  relayout(); ensureCaretVisible();
  if (wasComposing && preedit_.isEmpty() && std::exchange(wikiRefreshPending_, false)) refreshWikiLinks();
  if (wasComposing && preedit_.isEmpty()) emit contentEdited();
  resetCaretBlink(); viewport()->update(); event->accept();
  if (auto* method = QGuiApplication::inputMethod()) method->update(Qt::ImQueryAll);
}

QVariant DocumentView::inputMethodQuery(Qt::InputMethodQuery query) const {
  switch (query) {
    case Qt::ImEnabled: return !empty_ && !readOnly_;
    case Qt::ImCursorRectangle:
    case Qt::ImAnchorRectangle: {
      QRectF caret = caretRectangle();
      if (query == Qt::ImAnchorRectangle && cursor_.hasSelection() && !isComposing()) {
        const QTextBlock block = document_->findBlock(cursor_.anchor());
        const QRectF anchorRect = caretRectangleAt(
            block, qBound(0, cursor_.anchor() - block.position(), qMax(0, block.length() - 1)));
        if (!anchorRect.isEmpty()) caret = anchorRect;
      }
      return QRect(qRound(caret.left() + contentLeft() + viewport()->x()),
                   qRound(caret.top() + topPadding() - verticalScrollBar()->value() + viewport()->y()), 1,
                   qMax(1, qRound(caret.height())));
    }
    case Qt::ImSurroundingText: return cursor_.block().text();
    case Qt::ImCursorPosition: return cursor_.position() - cursor_.block().position();
    case Qt::ImAnchorPosition: return cursor_.anchor() - cursor_.block().position();
    case Qt::ImAbsolutePosition: return cursor_.position();
    case Qt::ImCurrentSelection: return cursor_.selectedText();
    case Qt::ImFont: return cursor_.charFormat().font();
    case Qt::ImTextBeforeCursor: return cursor_.block().text().left(cursor_.positionInBlock());
    case Qt::ImTextAfterCursor: return cursor_.block().text().mid(cursor_.positionInBlock());
    case Qt::ImHints: return static_cast<int>(Qt::ImhNone);
    default: return QVariant();
  }
}


void DocumentView::changeListLevel(int delta, bool exitList) {
  if (protectNestedStructure(cursor_)) return;
  QTextBlock block = cursor_.block();
  auto format = block.blockFormat();
  if (format.intProperty(RoleProperty) != RoleListItem) return;
  const int oldDepth = format.intProperty(ListDepthProperty);
  if (delta > 0) {
    const auto previous = block.previous();
    if (!previous.isValid() || segmentOf(previous) != segmentOf(block) ||
        !previous.blockFormat().hasProperty(ListDepthProperty)) return;
  }
  const int depth = qMax(0, oldDepth + delta);
  exitList = exitList || (delta < 0 && oldDepth == 0);
  cursor_.beginEditBlock();
  if (exitList) {
    handOnFirstOrderedNumber(block);
    removeLeadingListMarker(block);
    format.setProperty(RoleProperty, RoleBody);
    clearListBlockProperties(format);
    format.setTextIndent(0);
    format.setLeftMargin(format.intProperty(QuoteDepthProperty) * 18);
  } else {
    format.setProperty(ListDepthProperty, depth);
    format.setLeftMargin(24 * (depth + 1) + format.intProperty(QuoteDepthProperty) * 18);
    if (depth > oldDepth && format.boolProperty(ListOrderedProperty)) {
      // An item indented into a list of its own starts that list at 1; one
      // indented after an existing sibling continues its numbering.
      int number = 1;
      for (auto before = block.previous(); before.isValid() && segmentOf(before) == segmentOf(block); before = before.previous()) {
        const auto beforeFormat = before.blockFormat();
        if (!beforeFormat.hasProperty(ListDepthProperty)) continue;
        const int beforeDepth = beforeFormat.intProperty(ListDepthProperty);
        if (beforeDepth < depth) break;
        if (beforeDepth == depth) { number = beforeFormat.intProperty(ListNumberProperty) + 1; break; }
      }
      format.setProperty(ListNumberProperty, number);
    }
  }
  format.setProperty(StructureChangedProperty, true);
  QTextCursor change(block); change.setBlockFormat(format);
  // Children of a nested item move with their parent until its next sibling.
  for (auto child = block.next(); child.isValid() && segmentOf(child) == segmentOf(block); child = child.next()) {
    auto childFormat = child.blockFormat();
    if (!childFormat.hasProperty(ListDepthProperty) || childFormat.intProperty(ListDepthProperty) <= oldDepth) break;
    const int childDepth = qMax(0, childFormat.intProperty(ListDepthProperty) + (exitList ? -1 : depth-oldDepth));
    childFormat.setProperty(ListDepthProperty, childDepth);
    childFormat.setLeftMargin(24*(childDepth+1)+childFormat.intProperty(QuoteDepthProperty)*18);
    QTextCursor childCursor(child); childCursor.setBlockFormat(childFormat);
  }
  renumberOrderedList(block);
  cursor_.endEditBlock();
  finishCaretAction();
}


void DocumentView::contextMenuEvent(QContextMenuEvent* event) {
  if (empty_) return;
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position >= 0 && !cursor_.hasSelection()) cursor_.setPosition(position);
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("documentMenu"));
  styleMenu(&menu);
  // Each item replays the platform's own key for it, so Redo sends
  // Ctrl+Shift+Z on Linux and Cmd+Shift+Z on macOS rather than Ctrl+Y,
  // which only Windows binds to Redo.
  const bool editing = !readOnly_ && !isComposing();
  doc_layout::addStandardEditActions(
      menu, {editing && (document_->isUndoAvailable() || (replacementHistory_ && !replacementIsRedo_)),
             editing && (document_->isRedoAvailable() || (replacementHistory_ && replacementIsRedo_)),
             editing && cursor_.hasSelection(), cursor_.hasSelection(),
             editing && !QApplication::clipboard()->text().isEmpty(), true},
      [this](QAction* action, QKeySequence::StandardKey standard, int) {
        if (const QKeySequence keys(standard); !keys.isEmpty())
          connect(action, &QAction::triggered, this, [this, c = keys[0]] {
            QKeyEvent press(QEvent::KeyPress, c.key(), c.keyboardModifiers()); keyPressEvent(&press);
          });
      });
  if (!previewMode_ && exportWidth_ <= 0 && !isComposing() && cursor_.hasSelection()) {
    const QString text = selectedShareCardText();
    if (!text.trimmed().isEmpty()) {
      menu.addSeparator();
      connect(menu.addAction(ui::tr("生成分享卡片")), &QAction::triggered, this, [this, text] {
        emit shareCardRequested(text);
      });
    }
  }
  const QString href = linkAtCursor(cursor_);
  if (!href.isEmpty()) {
    menu.addSeparator();
    connect(menu.addAction(ui::tr("打开链接")), &QAction::triggered, this, [this, href] { emit linkActivated(href); });
    // A wiki link copies as written ([[note|alias]]), never as the
    // internal vellora-wikilink: address.
    QString copied = href;
    if (href.startsWith(kWikiScheme)) {
      // The character the link is under: before the caret, or after it.
      QTextCharFormat format = cursor_.charFormat();
      int at = cursor_.position() - 1;
      if (format.anchorHref() != href) {
        QTextCursor probe = cursor_;
        probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        format = probe.charFormat();
        at = cursor_.position();
      }
      const QVariant identity = format.property(LinkReferenceProperty);
      const QVariantMap reference = identity.toMap();
      // As the document would write it now: the link's pieces as they read,
      // an edited text being its alias (what saving writes, too).
      const QTextBlock block = document_->findBlock(qMax(0, at));
      QString shown;
      bool found = false;
      forEachWikiLinkSpan(block, [&](const WikiLinkSpan& span) {
        if (span.identity == identity && at >= span.start && at < span.end) {
          shown = span.shown;
          found = true;
          return false;
        }
        return true;
      });
      QString inner = reference.value(QStringLiteral("textSource")).toString();
      if (found && !inner.isEmpty())
        inner = wikiInnerAsShown(reference, shown, block.blockFormat().hasProperty(TableRowProperty));
      if (inner.isEmpty()) inner = reference.value(QStringLiteral("label")).toString();
      if (inner.isEmpty()) inner = href.mid(kWikiScheme.size());
      copied = QStringLiteral("[[") + inner + QStringLiteral("]]");
    }
    connect(menu.addAction(ui::tr("复制链接")), &QAction::triggered, this, [copied] {
      if (QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(copied);
    });
  }
  if (event->reason() != QContextMenuEvent::Keyboard) {
    const int mathPos = mathObjectAt(event->pos());
    if (mathPos >= 0) {
      QTextCharFormat format;
      if (!mathCursorAt(document_, mathPos, &format).isNull() && format.hasProperty(MathTexProperty)) {
        QString tex = format.stringProperty(MathTexProperty);
        // Block delimiters on their own lines leave a newline at each end.
        if (tex.startsWith('\n')) tex.remove(0, 1);
        if (tex.endsWith('\n')) tex.chop(1);
        if (!tex.trimmed().isEmpty()) {
          menu.addSeparator();
          connect(menu.addAction(ui::tr("复制 LaTeX")), &QAction::triggered, this, [tex] {
            if (QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(tex);
          });
        }
      }
    }
  }
  if (!previewMode_ && exportWidth_ <= 0) {
    menu.addSeparator();
    connect(menu.addAction(ui::tr("文档统计")), &QAction::triggered, this,
            [this] { emit documentStatsRequested(); });
    menu.addSeparator();
    connect(menu.addAction(ui::tr("导出…")), &QAction::triggered, this, &DocumentView::exportRequested);
    emit documentToolsRequested(&menu);
  }
  menu.exec(event->globalPos());
}

bool DocumentView::insertEmbeddedImages(const QVector<EmbeddedImage>& images) {
  if (images.isEmpty() || !document_ || empty_ || previewMode_ || readOnly_) return false;
  clampToContent(cursor_, document_);
  skipListMarker(cursor_);
  if (cursor_.hasSelection() && prepareSelectionEdit(cursor_) == SelectionEdit::Refused) {
    cursor_.setPosition(cursor_.selectionEnd());
  }
  auto acceptsInlineImage = [&](const QTextBlock& block) {
    if (!block.isValid() || !blockEditable(block)) return false;
    if (block.blockFormat().intProperty(RoleProperty) == RoleCode) return false;
    if (isFrontMatterBlock(block)) return false;
    return true;
  };
  if (!acceptsInlineImage(cursor_.block())) {
    QTextBlock fallback;
    for (QTextBlock b = cursor_.block().next(); b.isValid(); b = b.next()) {
      if (acceptsInlineImage(b)) {
        fallback = b;
        break;
      }
    }
    if (!fallback.isValid()) {
      for (QTextBlock b = document_->lastBlock(); b.isValid(); b = b.previous()) {
        if (acceptsInlineImage(b)) {
          fallback = b;
          break;
        }
      }
    }
    if (!fallback.isValid()) return false;
    cursor_ = QTextCursor(fallback);
    cursor_.movePosition(QTextCursor::EndOfBlock);
  }

  typingContinuation_ = false;
  cursor_.beginEditBlock();
  if (cursor_.hasSelection()) deleteBackward();
  if (cursor_.hasSelection()) {
    cursor_.endEditBlock();
    return false;
  }
  const bool inTable = cursor_.blockFormat().hasProperty(TableRowProperty);
  for (int i = 0; i < images.size(); ++i) {
    const EmbeddedImage& img = images.at(i);
    if (img.dataUri.isEmpty() || !img.size.isValid()) continue;
    relaxFixedLineHeight(cursor_);
    const QString path = QStringLiteral("data-image:") + img.sha256Hex;
    const QString key = normalizedImagePath(path);
    authorizedImages_.insert(key);
    imageSources_.insert(key, img.dataUri);
    imageSizes_.insert(key, img.size);
    imageStats_.insert(key, ImageStat{true, img.binaryBytes, QStringLiteral("inline:") + img.sha256Hex});

    QTextImageFormat imageFormat;
    imageFormat.setName(path);
    const QSizeF fitted = fitImageSize(img.size, contentWidth());
    imageFormat.setWidth(fitted.width());
    imageFormat.setHeight(fitted.height());
    imageFormat.setProperty(ImageWidthProperty, fitted.width());
    imageFormat.setProperty(ImageHeightProperty, fitted.height());
    imageFormat.setProperty(ImageSourceProperty, img.dataUri);
    imageFormat.setProperty(ImageAltProperty, img.alt);
    imageFormat.setProperty(ImageTitleProperty, QString());
    imageFormat.setProperty(ImagePathProperty, path);
    imageFormat.setObjectType(SafeInlineImageObjectType);

    cursor_.insertText(QString(QChar::ObjectReplacementCharacter), imageFormat);
    if (i + 1 < images.size()) {
      cursor_.insertText(QString(inTable ? QChar::Space : QChar::LineSeparator), bodyFormat());
    }
  }
  normalizeBlockImage(cursor_);
  cursor_.endEditBlock();
  refreshAfterEdit();
  emit contentEdited();
  return true;
}

