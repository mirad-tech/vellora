#include "source_view.h"
#include "motion.h"

#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontMetricsF>
#include <QMenu>
#include <QGuiApplication>
#include <QPalette>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QStyleHints>

#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QtMath>

#include "theme.h"
#include "ui_text.h"

namespace {
// QPlainTextDocumentLayout ignores QTextBlockFormat::lineHeight. Keep the
// native plain-text editor (IME, undo, selection) while assigning CSS line boxes.
class SourceDocumentLayout final : public QPlainTextDocumentLayout {
 public:
  explicit SourceDocumentLayout(QTextDocument* document) : QPlainTextDocumentLayout(document) {}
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
                theme::verticalScrollBarCss(true));
  updateSelectionPalette();
  viewport()->update();
}

void SourceView::applyTextSize() {
  const QFont mono = theme::monoFont(14);
  setTabStopDistance(QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')) * 2);
  document()->setDefaultFont(mono);
  setFont(mono);
  applyTheme();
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
  const int end = currentSearchMatch_.selectionEnd();
  for (QTextBlock block = document()->findBlock(currentSearchMatch_.selectionStart());
       block.isValid() && block.position() < end; block = block.next()) {
    const QRectF bounds = blockBoundingGeometry(block).translated(contentOffset());
    const int start = qMax(0, currentSearchMatch_.selectionStart() - block.position());
    const int stop = qMin(block.length() - 1, end - block.position());
    for (int index = 0; index < block.layout()->lineCount(); ++index) {
      const QTextLine line = block.layout()->lineAt(index);
      const int from = qMax(start, line.textStart());
      const int to = qMin(stop, line.textStart() + line.textLength());
      if (from >= to) continue;
      const qreal left = line.cursorToX(from), right = line.cursorToX(to);
      result.append(QRectF(bounds.left() + qMin(left, right), bounds.top() + line.y(),
                           qAbs(right - left), line.height()));
    }
  }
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
  const int available = qMin(theme::documentMaxWidth(), layoutWidth);
  const bool narrow = window()->width() < 760;
  const int padding = narrow ? 20 : theme::documentPaddingInline();
  const int column = qMax(160, available - padding * 2);
  const int side = qMax(padding, (layoutWidth - column) / 2);
  const QMargins wanted(side, topInset_, side, 0);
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

// The same menu as the reading view (labels, shortcuts and theme), not Qt's
// standard one, which follows the system language and style.
void SourceView::contextMenuEvent(QContextMenuEvent* event) {
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("sourceMenu"));
  styleMenu(&menu);
  const bool editing = !isReadOnly() && !composing_;
  const bool selection = textCursor().hasSelection();
  auto command = [&](const QString& label, const QKeySequence& keys, bool enabled, auto slot) {
    QAction* action = menu.addAction(label);
    action->setShortcut(keys);
    action->setEnabled(enabled);
    connect(action, &QAction::triggered, this, slot);
  };
  command(ui::tr("撤销"), QKeySequence::Undo, editing && document()->isUndoAvailable(), &QPlainTextEdit::undo);
  command(ui::tr("重做"), QKeySequence::Redo, editing && document()->isRedoAvailable(),
          &QPlainTextEdit::redo);
  menu.addSeparator();
  command(ui::tr("剪切"), QKeySequence::Cut, editing && selection, &QPlainTextEdit::cut);
  command(ui::tr("复制"), QKeySequence::Copy, selection, &QPlainTextEdit::copy);
  command(ui::tr("粘贴"), QKeySequence::Paste, editing && canPaste(), &QPlainTextEdit::paste);
  command(ui::tr("全选"), QKeySequence::SelectAll, !document()->isEmpty(), &QPlainTextEdit::selectAll);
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
