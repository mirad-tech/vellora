#include "source_view.h"
#include "document_view.h"
#include "motion.h"

#include <QContextMenuEvent>
#include <QFontMetricsF>
#include <QMenu>
#include <QPalette>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QSignalBlocker>
#include <QScrollBar>

#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QtMath>

#include "theme.h"

namespace {
// QPlainTextDocumentLayout ignores QTextBlockFormat::lineHeight. Keep the
// native plain-text editor (IME, undo, selection) while assigning CSS line boxes.
class SourceDocumentLayout final : public QPlainTextDocumentLayout {
 public:
  explicit SourceDocumentLayout(QTextDocument* document) : QPlainTextDocumentLayout(document) {}
  void syncSize() { emit documentSizeChanged(documentSize()); }
  QRectF blockBoundingRect(const QTextBlock& block) const override {
    QRectF bounds = QPlainTextDocumentLayout::blockBoundingRect(block);
    if (!block.isVisible()) return bounds;
    QTextLayout* layout = block.layout();
    const qreal lineBox = theme::scaled(23.8);
    for (int index = 0; index < layout->lineCount(); ++index) {
      QTextLine line = layout->lineAt(index);
      line.setPosition(QPointF(line.x(), index * lineBox + (lineBox - line.height()) / 2));
    }
    bounds.setHeight(qMax(1, layout->lineCount()) * lineBox);
    return bounds;
  }
};
}  // namespace

SourceView::SourceView(QWidget* parent) : QPlainTextEdit(parent) {
  document()->setDocumentLayout(new SourceDocumentLayout(document()));
  setFrameShape(QFrame::NoFrame);
  setLineWrapMode(QPlainTextEdit::WidgetWidth);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  document()->setDocumentMargin(0);
  applyTextSize();
  theme::onColorSchemeChanged(this, &SourceView::applyTheme);
  connect(this, &QPlainTextEdit::selectionChanged, this, &SourceView::updateSelectionPalette);
  connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
    QTimer::singleShot(0, this, [this] { rebuildMargins(); });
  });
  connect(verticalScrollBar(), &QScrollBar::actionTriggered, this, [this] {
    if (verticalScrollBar()->sliderPosition() == 0 && topInset_ != 32) restoreTopInset(32);
  });
}

void SourceView::applyTheme() {
  setStyleSheet(QStringLiteral(
                    "QPlainTextEdit { background: %1; color: %2; border: 0;"
                    "  font-family: %3; font-size: %4px; }")
                    .arg(theme::surface().name(), theme::text().name(),
                         theme::cssFamilies(theme::monoFamilies()))
                    .arg(theme::monoFont(14).pixelSize()) +
                theme::verticalScrollBarCss(true) + theme::horizontalScrollBarCss());
  updateSelectionPalette();
  viewport()->update();
}

void SourceView::applyTextSize() {
  const QFont mono = theme::monoFont(14);
  setTabStopDistance(QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')) * tabSpaces_);
  document()->setDefaultFont(mono);
  setFont(mono);
  applyTheme();
  rebuildMargins();
}

void SourceView::setTabSpaces(int spaces) {
  if (spaces == tabSpaces_) return;
  tabSpaces_ = spaces;
  setTabStopDistance(QFontMetricsF(theme::monoFont(14)).horizontalAdvance(QLatin1Char(' ')) * tabSpaces_);
}

void SourceView::setWrapLines(bool wrap) {
  if (wrap == (lineWrapMode() == QPlainTextEdit::WidgetWidth)) return;
  setLineWrapMode(wrap ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
  setHorizontalScrollBarPolicy(wrap ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
  rebuildMargins();
}

void SourceView::setExtraSelections(const QList<QTextEdit::ExtraSelection>& selections) {
  currentSearchMatch_ = QTextCursor();
  for (const auto& selection : selections) {
    if (selection.format.background().color() == theme::searchCurrentBg() &&
        selection.format.foreground().color() == theme::searchCurrentText()) {
      currentSearchMatch_ = selection.cursor;
      break;
    }
  }
  QPlainTextEdit::setExtraSelections(selections);
  updateSelectionPalette();
}

QVector<QRectF> SourceView::activeSearchMatchRects() const {
  QVector<QRectF> result;
  if (currentSearchMatch_.isNull() || !currentSearchMatch_.hasSelection()) return result;
  doc_layout::forEachLineSliceRect(
      document(), currentSearchMatch_.selectionStart(), currentSearchMatch_.selectionEnd(),
      [this](const QTextBlock& block) { return blockBoundingGeometry(block).translated(contentOffset()); },
      [&](const QTextBlock&, const QRectF& rect) { result.append(rect); });
  return result;
}

void SourceView::scrollSearchMatchDown(int pixels) {
  // The native scrollbar counts visual lines; SourceDocumentLayout spaces them at 23.8px.
  verticalScrollBar()->setValue(verticalScrollBar()->value() - qCeil(pixels / theme::scaled(23.8)));
}

void SourceView::updateSelectionPalette() {
  // Native selection paints over ExtraSelections. Preserve the active search
  // colour only for its exact range; unrelated user selections stay warm neutral.
  const QTextCursor selected = textCursor();
  const bool active = selected.hasSelection() && !currentSearchMatch_.isNull() &&
      selected.document() == currentSearchMatch_.document() &&
      selected.selectionStart() == currentSearchMatch_.selectionStart() &&
      selected.selectionEnd() == currentSearchMatch_.selectionEnd();
  QPalette colours = theme::selectionPalette(
      palette(), active ? theme::searchCurrentBg() : theme::selectionBg(),
      active ? theme::searchCurrentText() : theme::selectionText());
  colours.setColor(QPalette::Text, theme::text());
  colours.setColor(QPalette::Base, theme::surface());
  if (colours != palette()) setPalette(colours);
}

void SourceView::rebuildMargins() {
  // Same column model as the reading view: the 800px column is centred in the
  // window. Bottom padding must not shorten the editable viewport itself:
  // the user's source workspace extends to the application's lower edge.
  const int layoutWidth = width() - (verticalScrollBar()->isVisible() ? verticalScrollBar()->width() : 0);
  const int side = theme::readingColumn(layoutWidth, window()->width() < 760).side;
  // Unwrapped, long lines run on to the window's edge rather than stopping
  // short at the reading column's.
  const bool wrap = lineWrapMode() != QPlainTextEdit::NoWrap;
  const QMargins wanted(side, topInset_, wrap ? side : 0, 0);
  if (wanted == viewportMargins()) return;
  setViewportMargins(wanted.left(), wanted.top(), wanted.right(), wanted.bottom());
}

void SourceView::resizeEvent(QResizeEvent* event) {
  QPlainTextEdit::resizeEvent(event);
  if (!marginPending_) {
    marginPending_ = true;
    QTimer::singleShot(0, this, [this] {
      marginPending_ = false;
      rebuildMargins();
    });
  }
}

void SourceView::setMarkdown(const QString& text) {
  const QSignalBlocker blocker(this);
  restoreTopInset(32);
  setPlainText(text);

  document()->setModified(false);
  verticalScrollBar()->setValue(0);
}

void SourceView::restoreTopInset(int inset) {
  topInset_ = qBound(0, inset, 32);
  rebuildMargins();
}

void SourceView::revealOffset(int offset) {
  restoreTopInset(32);
  QTextCursor target(document());
  target.setPosition(qBound(0, offset, qMax(0, document()->characterCount() - 1)));
  setTextCursor(target);
  ensureCursorVisible();
  // QPlainTextEdit scroll values count visual lines, including soft wraps.
  // Aim 24px below the outer content edge. The fixed top padding may make
  // that position unavailable; use the nearest visible line rather than
  // clipping its caret into the padding. Scrollbar bounds govern EOF/BOF.
  const int desiredY = qMax(0, 24 - viewport()->geometry().top());
  QScrollBar* bar = verticalScrollBar();
  for (int pass = 0; pass < 3; ++pass) {
    const int lines = qRound((cursorRect().top() - desiredY) / theme::scaled(23.8));
    if (lines == 0) break;
    const int before = bar->value();
    bar->setValue(before + lines);
    if (bar->value() == before) break;
  }
  if (cursorRect().top() >= 0 && cursorRect().top() <= 24) restoreTopInset(24 - cursorRect().top());
}

int SourceView::visibleTopOffset() const {
  const QScrollBar* bar = verticalScrollBar();
  if (!bar || bar->value() <= bar->minimum()) return 0;
  const QTextBlock block = firstVisibleBlock();
  if (!block.isValid()) return 0;
  if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout())) {
    plain->ensureBlockLayout(block);
    plain->blockBoundingRect(block);
  }
  const QTextLayout* layout = block.layout();
  const int lineCount = layout ? layout->lineCount() : 0;
  if (lineCount <= 0) return qMax(0, block.position());
  const int lineInBlock = qBound(0, bar->value() - block.firstLineNumber(), lineCount - 1);
  const QTextLine line = layout->lineAt(lineInBlock);
  return line.isValid() ? qMax(0, block.position() + line.textStart()) : qMax(0, block.position());
}

void SourceView::restoreReadingOffset(int offset, qreal fallbackRatio) {
  restoreTopInset(32);
  QScrollBar* bar = verticalScrollBar();
  if (!bar) return;
  if (offset == 0) {
    bar->setValue(bar->minimum());
    return;
  }
  if (offset > 0) {
    QTextDocument* doc = document();
    const int maxPos = qMax(0, doc->characterCount() - 1);
    const int pos = qBound(0, offset, maxPos);
    auto* plain = qobject_cast<QPlainTextDocumentLayout*>(doc->documentLayout());
    if (!plain) {
      if (fallbackRatio >= 0.0) {
        bar->setValue(bar->maximum() > 0
                          ? qRound(qBound<qreal>(0.0, fallbackRatio, 1.0) * bar->maximum())
                          : bar->minimum());
      }
      return;
    }
    int targetVisualLine = 0;
    // Showing the scrollbar after laying out soft-wrapped blocks can narrow the
    // viewport margin, so converge layout width, line count, and range together
    // without moving the caret or stealing focus.
    for (int pass = 0; pass < 3; ++pass) {
      const int prevWidth = viewport()->width();
      const bool prevBarVisible = bar->isVisible();
      const QTextBlock targetBlock = doc->findBlock(pos);
      if (!targetBlock.isValid()) break;

      for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        plain->ensureBlockLayout(b);
        if (b == targetBlock) break;
      }
      const qreal targetHeight = plain->blockBoundingRect(targetBlock).height();
      const qreal neededHeight = qMax<qreal>(0.0, viewport()->height()) + targetHeight;
      qreal coveredHeight = 0.0;
      for (QTextBlock b = targetBlock; b.isValid() && coveredHeight < neededHeight; b = b.next()) {
        plain->ensureBlockLayout(b);
        coveredHeight += plain->blockBoundingRect(b).height();
      }
      static_cast<SourceDocumentLayout*>(plain)->syncSize();

      const QTextLayout* layout = targetBlock.layout();
      const int lineCount = layout ? layout->lineCount() : 0;
      int lineInBlock = 0;
      if (lineCount > 0) {
        const int relPos = qBound(0, pos - targetBlock.position(), qMax(0, targetBlock.length() - 1));
        const QTextLine line = layout->lineForTextPosition(relPos);
        if (line.isValid()) lineInBlock = qBound(0, line.lineNumber(), lineCount - 1);
      }
      targetVisualLine = targetBlock.firstLineNumber() + lineInBlock;

      rebuildMargins();
      if (viewport()->width() == prevWidth && bar->isVisible() == prevBarVisible) break;
    }
    bar->setValue(qBound(bar->minimum(), targetVisualLine, bar->maximum()));
    return;
  }
  if (fallbackRatio >= 0.0) {
    bar->setValue(bar->maximum() > 0
                      ? qRound(qBound<qreal>(0.0, fallbackRatio, 1.0) * bar->maximum())
                      : bar->minimum());
  }
}

// The same menu as the reading view (labels, shortcuts and theme), not Qt's
// standard one, which follows the system language and style.
void SourceView::contextMenuEvent(QContextMenuEvent* event) {
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("sourceMenu"));
  styleMenu(&menu);
  const bool editing = !isReadOnly() && !composing_;
  const bool selection = textCursor().hasSelection();
  static constexpr void (QPlainTextEdit::*kSlots[])() = {
      &QPlainTextEdit::undo, &QPlainTextEdit::redo, &QPlainTextEdit::cut,
      &QPlainTextEdit::copy, &QPlainTextEdit::paste, &QPlainTextEdit::selectAll};
  doc_layout::addStandardEditActions(
      menu, {editing && document()->isUndoAvailable(), editing && document()->isRedoAvailable(),
             editing && selection, selection, editing && canPaste(), !document()->isEmpty()},
      [this](QAction* action, QKeySequence::StandardKey, int index) {
        connect(action, &QAction::triggered, this, kSlots[index]);
      });
  menu.addSeparator();
  connect(menu.addAction(ui::tr("文档统计")), &QAction::triggered, this,
          [this] { emit documentStatsRequested(); });
  menu.exec(event->globalPos());
}

void SourceView::keyPressEvent(QKeyEvent* event) {
  if (keyInterceptor && !composing_ && keyInterceptor(event)) return;
  if (!composing_ && event->matches(QKeySequence::MoveToStartOfDocument)) restoreTopInset(32);
  QPlainTextEdit::keyPressEvent(event);
}

QString SourceView::selectedText() const {
  const QTextCursor cursor = textCursor();
  if (!cursor.hasSelection()) return QString();
  return cursor.selectedText().replace(QChar(0x2029), '\n');
}

// Strip at most the enclosing quote depth: a '>' inside code is literal.
static int quotePrefix(QStringView line, int limit, int& depth) {
  int pos = 0;
  depth = 0;
  while (depth < limit) {
    int i = pos;
    while (i < line.size() && i - pos < 3 && line[i] == ' ') ++i;
    if (i == line.size() || line[i] != '>') break;
    pos = i + 1;
    if (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
    ++depth;
  }
  return pos;
}

// Width of a list marker and its padding, relative to its parent container.
static int listPadding(QStringView line) {
  if (line.isEmpty()) return 0;
  int n = 0;
  if (line.front() == '-' || line.front() == '+' || line.front() == '*') {
    n = 1;
  } else {
    while (n < line.size() && n < 9 && line[n] >= '0' && line[n] <= '9') ++n;
    if (!n || n == line.size() || (line[n] != '.' && line[n] != ')')) return 0;
    ++n;
  }
  if (n == line.size()) return n + 1;
  if (line[n] != ' ' && line[n] != '\t') return 0;
  int end = n;
  while (end < line.size() && line[end] == ' ') ++end;
  return end == n || end - n > 4 ? n + 1 : end;
}

bool SourceView::insideCodeBlock(QString* selectedCode) const {
  const QTextCursor cursor = textCursor();
  const int start = cursor.selectionStart();
  const int last = qMax(start, cursor.selectionEnd() - 1);
  QString fence;
  int depth = 0, fenceIndent = 0;
  QList<int> listIndents;
  bool indented = false, canIndent = true;
  QString literal;
  for (auto block = document()->begin(); block.isValid() && block.position() <= last; block = block.next()) {
    const QString text = block.text();
    const bool selected = block.position() + block.length() > start;
    int quotes = 0;
    int prefix = quotePrefix(text, fence.isEmpty() ? 128 : depth, quotes);
    if (quotes != depth) {
      if (block.position() > start) return false;
      fence.clear();
      listIndents.clear();
      indented = false;
      canIndent = true;
      depth = quotes;
    }
    auto line = QStringView(text).mid(prefix);
    if (!listIndents.isEmpty() && !line.trimmed().isEmpty()) {
      int indent = 0;
      while (indent < line.size() && line[indent] == ' ') ++indent;
      while (!listIndents.isEmpty() && listIndents.last() > indent) {
        listIndents.removeLast();
        fence.clear();
        indented = false;
      }
      if (!listIndents.isEmpty()) {
        prefix += listIndents.last();
        line = line.mid(listIndents.last());
      }
    }
    int spaces = 0;
    while (spaces < line.size() && spaces < 4 && line[spaces] == ' ') ++spaces;
    auto body = line.mid(spaces);
    if (!fence.isEmpty()) {
      const auto marker = body.trimmed();
      if (spaces < 4 && body.startsWith(fence) && marker.count(fence.front()) == marker.size()) {
        if (selected) return false;
        fence.clear();
        canIndent = true;
        continue;
      }
      prefix += qMin(spaces, fenceIndent);
    } else if ((canIndent || indented) && (spaces == 4 || body.startsWith('\t'))) {
      indented = true;
      prefix += spaces == 4 ? 4 : spaces + 1;
    } else if (indented && body.trimmed().isEmpty()) {
      prefix += spaces;
    } else {
      // Fence lines and mixed selections go through the Markdown parser.
      if (selected) {
        // A whole continuation line, parsed alone, would look like indented code.
        if (selectedCode && !listIndents.isEmpty() && start >= block.position() &&
            last < block.position() + text.size() && start < block.position() + prefix)
          *selectedCode = text.mid(prefix, qMax(0, cursor.selectionEnd() - block.position() - prefix));
        return false;
      }
      indented = false;
      canIndent = body.trimmed().isEmpty();
      if (spaces < 4) {
        const int padding = listPadding(body);
        if (padding) {
          listIndents.append(listIndents.value(listIndents.size() - 1) + spaces + padding);
          body = body.mid(qMin(padding, int(body.size())));
          spaces = 0;
        }
      }
      if (spaces < 4 && (body.startsWith(u"```") || body.startsWith(u"~~~"))) {
        int length = 3;
        while (length < body.size() && body[length] == body.front()) ++length;
        if (body.front() == '`' && body.mid(length).contains('`')) continue;
        fence = body.left(length).toString();
        fenceIndent = spaces;
      }
      continue;
    }
    if (selected && selectedCode) {
      const int begin = qMax(prefix, start - block.position());
      const int end = qMin(int(text.size()), cursor.selectionEnd() - block.position());
      if (block.position() > start) literal += '\n';
      if (end > begin) literal += QStringView(text).mid(begin, end - begin);
    }
  }
  if (selectedCode) *selectedCode = literal;
  return !fence.isEmpty() || indented;
}

void SourceView::inputMethodEvent(QInputMethodEvent* event) {
  if (isReadOnly()) { event->ignore(); return; }
  const bool composing = !event->preeditString().isEmpty();
  // Mark composition before the edit emits textChanged, and clear it only
  // after the committed text has reached the document.
  if (composing && !composing_) {
    composing_ = true;
    emit compositionStateChanged(true);
  }
  QPlainTextEdit::inputMethodEvent(event);
  if (!composing && composing_) {
    composing_ = false;
    emit compositionStateChanged(false);
  }
}
