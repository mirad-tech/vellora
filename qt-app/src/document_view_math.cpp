#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QFontMetricsF>
#include <QFrame>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QtMath>
#include <cmath>

#include "hairline.h"
#include "math_render.h"
#include "theme.h"
#include "ui_text.h"

using namespace docview;

namespace {

// A formula wider than its room shrinks to fit. A scrollable display formula
// (MathScrollableProperty) stops shrinking at kMathMinDisplayScale and scrolls
// sideways instead (#48), so a very long one stays readable; every other
// formula (inline, or in a quote, list or table) keeps fitting its room.
constexpr qreal kMathMinDisplayScale = 0.75;
qreal mathScale(qreal full, qreal available, bool scrollable) {
  if (full <= available || full <= 0) return 1.0;
  const qreal fit = available / full;
  return scrollable ? qMax(fit, kMathMinDisplayScale) : fit;
}


}  // namespace

// ---------------------------------------------------------------------------
// Math: `$...$` and `$$...$$` as one object character drawn by math_render.

class MathPreview final : public QWidget {
 public:
  explicit MathPreview(QWidget* parent) : QWidget(parent) {}
  void setFormula(const QString& tex, bool display, qreal pixelSize) {
    tex_ = tex; display_ = display; pixelSize_ = pixelSize;
    const auto metrics = math_render::measure(tex_, display_, pixelSize_);
    const qreal height = metrics.ok ? metrics.ascent + metrics.depth : QFontMetricsF(theme::bodyFont(13)).height();
    setFixedHeight(qMin(240, qCeil(height) + 16));
    update();
  }
 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(rect());
    const auto metrics = math_render::measure(tex_, display_, pixelSize_);
    if (!metrics.ok) {
      painter.setFont(theme::bodyFont(13));
      painter.setPen(tex_.trimmed().isEmpty() ? theme::muted() : theme::danger());
      painter.drawText(rect().adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                       tex_.trimmed().isEmpty() ? ui::tr("输入 LaTeX 公式") : metrics.error);
      return;
    }
    const qreal full = math_render::fullWidth(metrics);
    const qreal scale = full > width() - 16 ? (width() - 16) / full : 1.0;
    painter.translate(8, 8);
    painter.scale(scale, scale);
    math_render::paint(&painter, QPointF(0, metrics.ascent), tex_, display_, pixelSize_, theme::text());
  }
 private:
  QString tex_;
  bool display_ = false;
  qreal pixelSize_ = 17.5;
};

struct DocumentView::MathLayout {
  QString tex;
  bool display = false;
  qreal pixelSize = 0, full = 0, available = 0, scale = 1.0;
  math_render::Metrics metrics;
};

// The scrollable mark counts only while its paragraph still is a lone
// top-level display formula (an edit can nest it or add text beside it).
bool DocumentView::mathScrolls(const QTextFormat& format, int position) const {
  // Printed PDF pages cannot scroll horizontally: shrink wide formulas to fit.
  if (exportWidth_ > 0) return false;
  if (!format.boolProperty(MathDisplayProperty) || !format.boolProperty(MathScrollableProperty)) return false;
  return position < 0 || scrollableDisplayMathBlock(document_->findBlock(position));
}

// The room a display formula has: the column less its paragraph's quote and
// list indents.
qreal DocumentView::mathAvailableWidth(int position) const {
  qreal width = contentWidth();
  if (position >= 0) {
    const QTextBlock block = document_->findBlock(position);
    if (block.isValid()) width -= block.blockFormat().leftMargin() + block.blockFormat().rightMargin();
  }
  return qMax<qreal>(1, width);
}

DocumentView::MathLayout DocumentView::resolveMathLayout(const QTextFormat& format, int position) const {
  MathLayout layout;
  layout.tex = format.stringProperty(MathTexProperty);
  layout.display = format.boolProperty(MathDisplayProperty);
  layout.pixelSize = mathPixelSize(format);
  layout.metrics = math_render::measure(layout.tex, layout.display, layout.pixelSize);
  layout.available = layout.display ? mathAvailableWidth(position) : contentWidth();
  if (layout.metrics.ok) {
    layout.full = math_render::fullWidth(layout.metrics);
    layout.scale = mathScale(layout.full, layout.available, mathScrolls(format, position));
  }
  return layout;
}

QSizeF DocumentView::mathObjectSize(const QTextFormat& format, int position) const {
  const MathLayout layout = resolveMathLayout(format, position);
  const QFontMetricsF font(format.toCharFormat().font());
  if (!layout.metrics.ok) {
    const QFontMetricsF label(theme::monoFont(kCode));
    return QSizeF(qMin<qreal>(layout.available, label.horizontalAdvance(mathMarkdown(format)) + 12),
                  font.ascent() + font.descent());
  }
  // A numbered display formula spans the line: body centered, tag at the right.
  if (layout.display)
    return QSizeF(layout.metrics.tagWidth > 0 ? qMax<qreal>(layout.available, layout.full * layout.scale)
                                              : layout.full * layout.scale,
                  (layout.metrics.ascent + layout.metrics.depth) * layout.scale + 16);
  // AlignBaseline puts font.descent() below the baseline; a deeper formula
  // (a fraction) draws its last pixels into the line gap.
  return QSizeF(layout.full * layout.scale, layout.metrics.ascent * layout.scale + font.descent());
}

void DocumentView::paintMathObject(QPainter* painter, const QRectF& rect, const QTextFormat& format, int position) const {
  const MathLayout layout = resolveMathLayout(format, position);
  if (!layout.metrics.ok) {
    // Unrenderable TeX stays visible as its Markdown, marked as an error.
    paintStatusChip(*painter, rect.adjusted(0, 1, 0, -1), rect.adjusted(6, 0, -6, 0), mathMarkdown(format),
                    theme::monoFont(kCode), layout.tex.trimmed().isEmpty(),
                    Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, false);
    return;
  }
  const QColor color = format.hasProperty(QTextFormat::ForegroundBrush)
      ? format.toCharFormat().foreground().color() : theme::text();
  painter->save();
  painter->translate(rect.left(), rect.top() + (layout.display ? 8 : 0));
  painter->scale(layout.scale, layout.scale);
  if (layout.display && layout.metrics.tagWidth > 0) {
    // As in LaTeX: the body is centered unless that would crowd the tag.
    const qreal span = rect.width() / layout.scale;
    const qreal tagX = span - layout.metrics.tagWidth;
    const qreal bodyX = qMax<qreal>(0, qMin((span - layout.metrics.width) / 2,
                                            tagX - layout.metrics.tagGap - layout.metrics.width));
    math_render::paint(painter, QPointF(bodyX, layout.metrics.ascent), layout.tex, layout.display,
                       layout.pixelSize, color, tagX);
  } else {
    math_render::paint(painter, QPointF(0, layout.metrics.ascent), layout.tex, layout.display,
                       layout.pixelSize, color);
  }
  painter->restore();
}

QTextFragment DocumentView::singleMathFragment(const QTextBlock& block) const {
  QTextFragment found;
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const QTextFragment fragment = it.fragment();
    if (!fragment.isValid() || fragment.charFormat().boolProperty(ListMarkerProperty)) continue;
    if (found.isValid() || !isMathFormat(fragment.charFormat()) ||
        fragment.text() != QString(QChar::ObjectReplacementCharacter))
      return {};
    found = fragment;
  }
  return found;
}

QRectF DocumentView::mathObjectViewportRect(int position) const {
  const QTextBlock block = document_->findBlock(position);
  if (!block.isValid() || !block.layout()) return {};
  QTextCharFormat format;
  if (mathCursorAt(document_, position, &format).isNull()) return {};
  const int local = position - block.position();
  const QTextLine line = block.layout()->lineForTextPosition(local);
  if (!line.isValid()) return {};
  const QRectF bounds = document_->documentLayout()->blockBoundingRect(block);
  const QSizeF size = mathObjectSize(format, position);
  const qreal left = bounds.left() + line.cursorToX(local) - horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty));
  const qreal top = bounds.top() + line.y() + line.ascent() - (size.height() - QFontMetricsF(format.font()).descent());
  return QRectF(left + contentLeft(), top + topPadding() - verticalScrollBar()->value(), size.width(), size.height());
}

int DocumentView::mathObjectAt(const QPoint& viewportPosition) const {
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(viewportPosition), Qt::FuzzyHit);
  if (position < 0) return -1;
  for (int candidate : {position, position - 1}) {
    if (candidate < 0) continue;
    const QRectF rect = mathObjectViewportRect(candidate);
    if (!rect.isEmpty() && rect.adjusted(-2, -2, 2, 2).contains(viewportPosition)) return candidate;
  }
  return -1;
}

bool DocumentView::insertMath() {
  if (readOnly_ || empty_ || isComposing() || mathEditor_) return false;
  const QTextBlock block = cursor_.block();
  if (!blockEditable(block)) return false;
  const int role = block.blockFormat().intProperty(RoleProperty);
  if (role == RoleCode || role == RoleRule || role == RoleImage || isFrontMatterBlock(block)) return false;
  if (cursor_.hasSelection()) {
    if (document_->findBlock(cursor_.selectionStart()) != document_->findBlock(cursor_.selectionEnd())) return false;
    QString selected = cursor_.selectedText();
    if (selected.contains(QChar::ObjectReplacementCharacter) || selected.contains(QChar::LineSeparator)) return false;
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return false;
    const QTextCharFormat base = cursor_.charFormat();
    cursor_.beginEditBlock();
    relaxFixedLineHeight(cursor_);
    cursor_.insertText(QString(QChar::ObjectReplacementCharacter), mathFormat(base, selected.trimmed(), false, {}));
    cursor_.endEditBlock();
    finishCaretAction();
    return true;
  }
  const QTextBlockFormat blockFormat = block.blockFormat();
  const bool display = role == RoleBody && block.text().isEmpty() && !blockFormat.hasProperty(ListDepthProperty) &&
      !blockFormat.hasProperty(TableRowProperty) && blockFormat.intProperty(QuoteDepthProperty) == 0;
  const int position = cursor_.position();
  cursor_.beginEditBlock();
  relaxFixedLineHeight(cursor_);
  if (display) {
    QTextBlockFormat centered = blockFormat;
    centered.setAlignment(Qt::AlignHCenter);
    centered.setTextIndent(0);
    cursor_.setBlockFormat(centered);
  }
  QTextCharFormat base = cursor_.charFormat();
  if (isMathFormat(base)) base = plainAfterMath(base);
  cursor_.insertText(QString(QChar::ObjectReplacementCharacter), mathFormat(base, QString(), display, {}));
  cursor_.endEditBlock();
  mathEditorInserted_ = true;
  finishCaretAction();
  editMathAt(position);
  return true;
}

bool DocumentView::editMathAt(int position) {
  if (readOnly_ || empty_) return false;
  if (mathEditor_) commitMathEditor(true);
  const QTextBlock block = document_->findBlock(position);
  if (!blockEditable(block)) { mathEditorInserted_ = false; return false; }
  QTextCharFormat format;
  if (mathCursorAt(document_, position, &format).isNull()) {
    mathEditorInserted_ = false;
    return false;
  }
  const bool display = format.boolProperty(MathDisplayProperty);
  auto* frame = new QFrame(viewport());
  frame->setObjectName(QStringLiteral("MathEditor"));
  frame->setStyleSheet(QStringLiteral("#MathEditor{background:%1;border:1px solid transparent;border-radius:8px;}"
                                      "QPlainTextEdit{background:transparent;border:none;color:%2;}")
                           .arg(theme::surface().name(QColor::HexArgb), theme::text().name(QColor::HexArgb)));
  hairline::set(frame, theme::HairlineAll, theme::radiusControl());
  auto* layout = new QVBoxLayout(frame);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(4);
  auto* text = new QPlainTextEdit(frame);
  text->setFont(theme::monoFont(kCode));
  text->setTabChangesFocus(true);
  text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
  text->setPlainText(format.stringProperty(MathTexProperty));
  text->setPlaceholderText(display ? ui::tr("输入 LaTeX 公式，Ctrl+Enter 完成") : ui::tr("输入 LaTeX 公式，Enter 完成"));
  text->setAccessibleName(ui::tr("公式"));
  auto* preview = new MathPreview(frame);
  layout->addWidget(text);
  layout->addWidget(preview);
  mathEditor_ = frame;
  mathEditorText_ = text;
  mathEditorPreview_ = preview;
  mathEditorPosition_ = position;
  const qreal pixelSize = mathPixelSize(format);
  const auto refresh = [this, display, pixelSize] {
    if (!mathEditorText_ || !mathEditorPreview_) return;
    mathEditorPreview_->setFormula(mathEditorText_->toPlainText(), display, pixelSize);
    const QFontMetricsF metrics(mathEditorText_->font());
    const int lines = qBound(1, mathEditorText_->document()->blockCount(), 6);
    mathEditorText_->setFixedHeight(qCeil(metrics.lineSpacing() * lines) + 10);
    placeMathEditor();
  };
  connect(text, &QPlainTextEdit::textChanged, frame, refresh);
  text->installEventFilter(this);
  refresh();
  frame->show();
  text->setFocus(Qt::OtherFocusReason);
  text->moveCursor(QTextCursor::End);
  return true;
}

void DocumentView::placeMathEditor() {
  if (!mathEditor_) return;
  const QRectF anchor = mathObjectViewportRect(mathEditorPosition_);
  const int width = qBound(260, qMax(qCeil(anchor.width()) + 24, 360), qMax(260, viewport()->width() - 16));
  mathEditor_->setFixedWidth(width);
  mathEditor_->adjustSize();
  const QSize size = mathEditor_->size();
  int left = anchor.isEmpty() ? contentLeft() : qRound(anchor.left());
  left = qBound(8, left, qMax(8, viewport()->width() - size.width() - 8));
  int top = anchor.isEmpty() ? 8 : qRound(anchor.bottom()) + 6;
  if (!anchor.isEmpty() && top + size.height() > viewport()->height() - 8 && anchor.top() - size.height() - 6 >= 8)
    top = qRound(anchor.top()) - size.height() - 6;
  mathEditor_->move(left, top);
  mathEditor_->raise();
}

void DocumentView::setMathEditorText(const QString& tex) {
  if (mathEditorText_) mathEditorText_->setPlainText(tex);
}

void DocumentView::commitMathEditor(bool apply) {
  if (!mathEditor_) return;
  const QString tex = mathEditorText_ ? mathEditorText_->toPlainText() : QString();
  const int position = mathEditorPosition_;
  const bool inserted = mathEditorInserted_;
  QWidget* editor = mathEditor_;
  mathEditor_ = nullptr; mathEditorText_ = nullptr; mathEditorPreview_ = nullptr;
  mathEditorPosition_ = -1; mathEditorInserted_ = false;
  editor->hide();
  editor->deleteLater();
  QTextCharFormat format;
  if (QTextCursor target = mathCursorAt(document_, position, &format); !target.isNull()) {
    const bool remove = tex.trimmed().isEmpty() && (apply || inserted);
    if (remove) {
      // An empty formula is no formula. Inserting one and cancelling undoes it.
      if (inserted) target.joinPreviousEditBlock(); else target.beginEditBlock();
      target.removeSelectedText();
      target.endEditBlock();
      cursor_.setPosition(position);
    } else if (apply && tex != format.stringProperty(MathTexProperty)) {
      QTextCharFormat changed = format;
      changed.setProperty(MathTexProperty, tex);
      changed.clearProperty(MathSourceProperty);
      // Re-decide the scrollable mark: a formula just inserted on its own
      // top-level line gets it, one that no longer stands alone loses it.
      changed.setProperty(MathScrollableProperty, true);
      if (!scrollableDisplayMathBlock(document_->findBlock(position), false)) changed.clearProperty(MathScrollableProperty);
      if (inserted) target.joinPreviousEditBlock(); else target.beginEditBlock();
      relaxFixedLineHeight(target);
      target.setCharFormat(changed);
      target.endEditBlock();
      cursor_.setPosition(position + 1);
    } else {
      cursor_.setPosition(position + 1);
    }
  }
  setFocus(Qt::OtherFocusReason);
  finishCaretAction();
  viewport()->update();
}

