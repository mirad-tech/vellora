#include "wiki_ui.h"

#include <algorithm>

#include <QApplication>
#include <QDateTime>
#include <QEnterEvent>
#include <QGraphicsDropShadowEffect>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QWheelEvent>
#include <QtMath>

#include "chrome.h"
#include "document_view.h"
#include "hairline.h"
#include "motion.h"
#include "shortcuts.h"
#include "source_view.h"
#include "theme.h"
#include "ui_text.h"

#if defined(Q_OS_LINUX) && __has_include(<qpa/qplatformnativeinterface.h>)
#include <QGuiApplication>
#include <qpa/qplatformnativeinterface.h>
#define VELLORA_ASK_COMPOSITOR 1
#endif

namespace {
constexpr int kRowHeight = 32;
constexpr int kMaxRows = 8;
constexpr int kPopupWidth = 300;
constexpr int kPad = 4;

// Same rule as fuzzy note matching: a prefix first, then any match inside.
int headingScore(const QString& heading, const QString& query) {
  if (query.isEmpty()) return 0;
  const QString folded = heading.toCaseFolded();
  const int at = folded.indexOf(query);
  if (at == 0) return 0;
  if (at > 0) return 1;
  int position = 0;
  for (const QChar c : query) {
    position = folded.indexOf(c, position);
    if (position < 0) return -1;
    ++position;
  }
  return 2;
}

// A note a link can name: the parser's rule for the note part (wikilink.rs
// is_valid_note_name), which also keeps # and | out of it.
bool writableNote(const QString& target) {
  if (target.contains(QLatin1Char('#')) || target.contains(QLatin1Char('|'))) return false;
  return DocumentView::isValidWikiInner(target);
}

// Inside a fenced code block, counting fences from the top of the document.
bool insideFence(const QTextBlock& current) {
  bool inside = false;
  QString fence;
  for (QTextBlock block = current.document()->begin(); block.isValid() && block != current; block = block.next()) {
    const QString line = block.text().trimmed();
    if (!inside && (line.startsWith(QStringLiteral("```")) || line.startsWith(QStringLiteral("~~~")))) {
      inside = true;
      fence = line.left(3);
    } else if (inside && line.startsWith(fence)) {
      inside = false;
    }
  }
  return inside;
}
}  // namespace

// ---------------------------------------------------------------- popup

WikiCompletionPopup::WikiCompletionPopup(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("wikiCompletion"));
  setAttribute(Qt::WA_StyledBackground, true);
  setFocusPolicy(Qt::NoFocus);
  setMouseTracking(true);
  setAccessibleName(ui::tr("链接补全"));
  setGraphicsEffect(createSurfaceEffect(this, theme::Elevation::Card, QPointF(0, -4)));
  hide();
  applyTheme();
  theme::onColorSchemeChanged(this, &WikiCompletionPopup::applyTheme);
}

void WikiCompletionPopup::applyTheme() {
  setStyleSheet(QStringLiteral("#wikiCompletion { background: %1; border: 1px solid transparent; border-radius: %2px; }")
                    .arg(theme::popover().name())
                    .arg(theme::radiusCard()));
  hairline::set(this, theme::HairlineAll, theme::radiusCard());
  update();
}

int WikiCompletionPopup::visibleRows() const { return qMin(int(items_.size()), kMaxRows); }

QRect WikiCompletionPopup::rowRect(int row) const {
  return QRect(kPad, kPad + (row - first_) * kRowHeight, width() - 2 * kPad, kRowHeight);
}

int WikiCompletionPopup::rowAt(const QPoint& position) const {
  if (position.y() < kPad) return -1;
  const int row = first_ + (position.y() - kPad) / kRowHeight;
  return row >= first_ && row < first_ + visibleRows() && row < items_.size() ? row : -1;
}

void WikiCompletionPopup::showItems(const QVector<Item>& items, const QRect& caretGlobal) {
  const bool wasVisible = isVisible();
  // The same list again (another keystroke that matched the same notes):
  // it stays scrolled where it was, with the same entry highlighted.
  const bool same = wasVisible && items_ == items;
  items_ = items;
  first_ = same ? qBound(0, first_, qMax(0, int(items_.size()) - kMaxRows)) : 0;
  if (!same) wheelRemainder_ = 0;
  hovered_ = -1;
  current_ = items_.isEmpty() ? -1 : (same ? qBound(0, current_, int(items_.size()) - 1) : 0);
  QWidget* host = parentWidget();
  if (!host || items_.isEmpty()) {
    dismiss();
    return;
  }
  if (current_ < first_) first_ = current_;
  if (current_ >= first_ + kMaxRows) first_ = current_ - kMaxRows + 1;
  const int height = visibleRows() * kRowHeight + 2 * kPad;
  const QPoint caretTop = host->mapFromGlobal(caretGlobal.topLeft());
  const QPoint caretBottom = host->mapFromGlobal(caretGlobal.bottomLeft());
  int x = qBound(8, caretTop.x() - 12, qMax(8, host->width() - kPopupWidth - 8));
  int y = caretBottom.y() + 6;
  // No room below the caret: open above it.
  if (y + height > host->height() - 8) y = qMax(8, caretTop.y() - 6 - height);
  setGeometry(x, y, kPopupWidth, height);
  raise();
  if (!wasVisible) show();
  update();
}

void WikiCompletionPopup::dismiss() {
  items_.clear();
  current_ = -1;
  hovered_ = -1;
  wheelRemainder_ = 0;
  hide();
}

void WikiCompletionPopup::setCurrent(int index) {
  if (items_.isEmpty()) return;
  current_ = qBound(0, index, int(items_.size()) - 1);
  if (current_ < first_) first_ = current_;
  if (current_ >= first_ + kMaxRows) first_ = current_ - kMaxRows + 1;
  update();
}

void WikiCompletionPopup::move(int delta) {
  if (items_.isEmpty()) return;
  // Up from the first entry wraps to the last and back, as menus do.
  int next = current_ + delta;
  if (qAbs(delta) == 1) next = (next + int(items_.size())) % int(items_.size());
  setCurrent(next);
}

void WikiCompletionPopup::paintEvent(QPaintEvent* event) {
  QFrame::paintEvent(event);
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  const QFont titleFont = theme::uiFont(13);
  const QFont detailFont = theme::uiFont(12);
  for (int row = first_; row < first_ + visibleRows(); ++row) {
    const QRect rect = rowRect(row);
    if (row == current_ || row == hovered_) {
      QPainterPath path;
      path.addRoundedRect(QRectF(rect), theme::radiusRow(), theme::radiusRow());
      painter.fillPath(path, row == current_ ? theme::pressed() : theme::hover());
    }
    const Item& item = items_.at(row);
    QRect text = rect.adjusted(10, 0, -10, 0);
    QString detail;
    int detailWidth = 0;
    if (!item.detail.isEmpty()) {
      const QFontMetrics metrics(detailFont);
      detail = metrics.elidedText(item.detail, Qt::ElideLeft, text.width() / 2);
      detailWidth = metrics.horizontalAdvance(detail);
    }
    painter.setFont(titleFont);
    painter.setPen(theme::text());
    const QRect titleRect = text.adjusted(0, 0, detailWidth > 0 ? -(detailWidth + 12) : 0, 0);
    painter.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                     QFontMetrics(titleFont).elidedText(item.title, Qt::ElideRight, titleRect.width()));
    if (!detail.isEmpty()) {
      painter.setFont(detailFont);
      painter.setPen(theme::faint());
      painter.drawText(text, Qt::AlignRight | Qt::AlignVCenter, detail);
    }
  }
}

void WikiCompletionPopup::mouseMoveEvent(QMouseEvent* event) {
  const int row = rowAt(event->position().toPoint());
  if (row != hovered_) {
    hovered_ = row;
    update();
  }
  setCursor(row >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void WikiCompletionPopup::leaveEvent(QEvent* event) {
  hovered_ = -1;
  update();
  QFrame::leaveEvent(event);
}

void WikiCompletionPopup::mousePressEvent(QMouseEvent* event) {
  const int row = rowAt(event->position().toPoint());
  if (event->button() == Qt::LeftButton && row >= 0) emit chosen(row);
  event->accept();
}

void WikiCompletionPopup::wheelEvent(QWheelEvent* event) {
  // Small touchpad deltas add up to whole rows instead of being dropped.
  wheelRemainder_ += event->angleDelta().y();
  const int steps = wheelRemainder_ / 120;
  wheelRemainder_ -= steps * 120;
  if (steps != 0 && items_.size() > kMaxRows) {
    first_ = qBound(0, first_ - steps, int(items_.size()) - kMaxRows);
    // The rows moved under a still pointer: so does the hover.
    hovered_ = rowAt(event->position().toPoint());
    update();
  }
  event->accept();
}

// ---------------------------------------------------------------- completer

WikiCompleter::WikiCompleter(WikiIndex* index, std::function<QString()> documentPath, QWidget* window)
    : QObject(window), index_(index), documentPath_(std::move(documentPath)), window_(window),
      popup_(new WikiCompletionPopup(window)) {
  connect(popup_, &WikiCompletionPopup::chosen, this, &WikiCompleter::choose);
  // The list follows the caret when the window is resized or moved.
  if (window) window->installEventFilter(this);
}

// The views may outlive the completer: they must not call into it then.
WikiCompleter::~WikiCompleter() {
  for (const QPointer<DocumentView>& view : std::as_const(documentViews_))
    if (view) view->keyInterceptor = nullptr;
  for (const QPointer<SourceView>& view : std::as_const(sourceViews_))
    if (view) view->keyInterceptor = nullptr;
}

void WikiCompleter::attach(DocumentView* view) {
  if (!view || documentViews_.contains(view)) return;
  documentViews_.append(view);
  if (!documentView_) documentView_ = view;
  connect(view, &QObject::destroyed, this, [this] {
    documentViews_.removeAll(QPointer<DocumentView>());
    if (!documentView_) dismiss();
  });
  view->keyInterceptor = [this, view](QKeyEvent* event) { return view == documentView_ && handleKey(event); };
  connect(view, &DocumentView::contentEdited, this, [this, view] { if (view == documentView_) refresh(true); });
  connect(view, &DocumentView::viewportChanged, this, [this, view] {
    if (view == documentView_ && isOpen()) refresh(false);
  });
  view->installEventFilter(this);
  view->viewport()->installEventFilter(this);
}

void WikiCompleter::attach(SourceView* view) {
  if (!view || sourceViews_.contains(view)) return;
  sourceViews_.append(view);
  if (!sourceView_) sourceView_ = view;
  connect(view, &QObject::destroyed, this, [this] {
    sourceViews_.removeAll(QPointer<SourceView>());
    if (!sourceView_) dismiss();
  });
  view->keyInterceptor = [this, view](QKeyEvent* event) { return view == sourceView_ && handleKey(event); };
  connect(view, &QPlainTextEdit::textChanged, this, [this, view] { if (view == sourceView_) refresh(true); });
  // Text an input method commits arrives while the view still counts as
  // composing; look again once the composition has ended.
  connect(view, &SourceView::compositionStateChanged, this, [this, view](bool composing) {
    if (view != sourceView_) return;
    if (composing) dismiss();
    else refresh(true);
  });
  connect(view, &QPlainTextEdit::cursorPositionChanged, this, [this, view] {
    if (view == sourceView_) scheduleRefresh();
  });
  connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this, view] {
    if (view == sourceView_ && isOpen()) refresh(false);
  });
  view->installEventFilter(this);
  view->viewport()->installEventFilter(this);
}

void WikiCompleter::setActive(DocumentView* document, SourceView* source) {
  if (document == documentView_ && source == sourceView_) return;
  dismiss();
  attach(document);
  attach(source);
  documentView_ = document;
  sourceView_ = source;
}

void WikiCompleter::scheduleRefresh() {
  QTimer::singleShot(0, this, [this] { if (isOpen()) refresh(false); });
}

bool WikiCompleter::isOpen() const { return popup_->isVisible(); }

bool WikiCompleter::composing() const {
  return (documentView_ && documentView_->isComposing()) || (sourceView_ && sourceView_->isComposing());
}

bool WikiCompleter::eventFilter(QObject* watched, QEvent* event) {
  if (!isOpen()) return QObject::eventFilter(watched, event);
  const QEvent::Type type = event->type();
  // The window or editor moved or changed size: the list follows the caret,
  // or closes once the caret is out of sight.
  if (type == QEvent::Resize || type == QEvent::Move) {
    scheduleRefresh();
    return QObject::eventFilter(watched, event);
  }
  if (watched == window_) return QObject::eventFilter(watched, event);
  // An input method starts composing: its own candidate window takes the
  // keys, so the list closes and opens again with what it commits.
  if (type == QEvent::InputMethod && !static_cast<QInputMethodEvent*>(event)->preeditString().isEmpty()) {
    dismiss();
    return QObject::eventFilter(watched, event);
  }
  // Tab would move the focus before the editor saw it; while composing it
  // belongs to the input method.
  if (type == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab && !composing() &&
      handleKey(static_cast<QKeyEvent*>(event)))
    return true;
  // Clicking elsewhere in the text, or leaving it, closes the list.
  if (type == QEvent::FocusOut || type == QEvent::MouseButtonPress || type == QEvent::Hide)
    dismiss();
  return QObject::eventFilter(watched, event);
}

void WikiCompleter::dismiss() {
  open_ = Context();
  targets_.clear();
  popup_->dismiss();
}

WikiCompleter::Context WikiCompleter::context() const {
  Context context;
  QString before;
  const bool documentMode = documentView_ && documentView_->isVisible();
  if (documentMode) {
    if (!documentView_->hasFocus() || !documentView_->wikiCompletionContext(&before, &context.caret)) return context;
    // Scrolled out of sight: nothing to hang the list from.
    const QRect visible(documentView_->viewport()->mapToGlobal(QPoint(0, 0)), documentView_->viewport()->size());
    if (!visible.intersects(context.caret.adjusted(0, 0, 1, 1))) return context;
  } else if (sourceView_ && sourceView_->isVisible() && sourceView_->hasFocus() && !sourceView_->isReadOnly() &&
             !sourceView_->isComposing()) {
    const QTextCursor cursor = sourceView_->textCursor();
    if (cursor.hasSelection()) return context;
    before = cursor.block().text().left(cursor.positionInBlock());
    // Inside a code span on this line, or a fenced block: not a link.
    if (before.count(QLatin1Char('`')) % 2 == 1) return context;
    if (before.contains(QStringLiteral("[[")) && insideFence(cursor.block())) return context;
    const QRect local = sourceView_->cursorRect(cursor);
    if (!sourceView_->viewport()->rect().intersects(local.adjusted(0, 0, 1, 1))) return context;
    context.caret = QRect(sourceView_->viewport()->mapToGlobal(local.topLeft()), local.size());
  } else {
    return context;
  }
  context.document = documentMode;
  const int open = before.lastIndexOf(QStringLiteral("[["));
  if (open < 0) return context;
  if (open > 0 && (before.at(open - 1) == QLatin1Char('!') || before.at(open - 1) == QLatin1Char('[') ||
                   before.at(open - 1) == QLatin1Char('\\')))
    return context;
  const QString typed = before.mid(open + 2);
  if (typed.size() > 120 || typed.contains(QLatin1Char('[')) || typed.contains(QLatin1Char(']')) ||
      typed.contains(QLatin1Char('|')) || typed.contains(QChar::ObjectReplacementCharacter) ||
      typed.contains(QChar::LineSeparator))
    return context;
  context.typed = int(typed.size()) + 2;
  const int hash = typed.indexOf(QLatin1Char('#'));
  if (hash >= 0) {
    context.kind = Kind::Headings;
    context.note = typed.left(hash);
    context.query = typed.mid(hash + 1).trimmed().toCaseFolded();
  } else {
    context.kind = Kind::Notes;
    context.query = typed;
  }
  return context;
}

void WikiCompleter::refresh(bool edited) {
  if (!edited && !isOpen()) return;
  if (index_->root().isEmpty()) {
    dismiss();
    return;
  }
  const Context next = context();
  if (next.kind == Kind::None) {
    dismiss();
    return;
  }
  QVector<WikiCompletionPopup::Item> items;
  targets_.clear();
  const QString from = documentPath_();
  if (next.kind == Kind::Notes) {
    for (const WikiCandidate& candidate : index_->completions(next.query, from)) {
      // A note whose name or path holds # [ ] or | cannot be spelled in a
      // link (the parser reads # as a heading and | as an alias): not offered.
      if (!writableNote(candidate.target)) continue;
      items.append({candidate.name, candidate.folder});
      targets_.append(candidate.target);
    }
  } else {
    const QString note = next.note.trimmed();
    const QString path = note.isEmpty() ? from : index_->resolve(note, from);
    // The open note: the headings it has now, unsaved ones included.
    const bool current = currentHeadings_ && !from.isEmpty() && WikiIndex::samePath(path, from);
    const QStringList headings = current ? currentHeadings_() : index_->headings(path);
    QVector<QPair<int, QString>> ranked;
    QStringList seen;
    for (const QString& heading : headings) {
      const int score = headingScore(heading, next.query);
      if (score < 0 || seen.contains(heading)) continue;
      seen << heading;
      ranked.append({score, heading});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& heading : ranked) {
      items.append({heading.second, QString()});
      // A heading a link cannot spell ([, ], |, a line break or a closing
      // backslash) is named by its outline id; the list still shows its text.
      const bool awkward =
          heading.second.contains(QLatin1Char('|')) ||
          !DocumentView::isValidWikiInner(QStringLiteral("#") + heading.second);
      targets_.append(awkward ? WikiIndex::headingSlug(heading.second) : heading.second);
    }
  }
  if (items.isEmpty()) {
    dismiss();
    return;
  }
  open_ = next;
  popup_->showItems(items, next.caret);
}

bool WikiCompleter::handleKey(QKeyEvent* event) {
  if (!isOpen()) return false;
  const bool plain = !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
  switch (event->key()) {
    case Qt::Key_Up:
      if (!plain) break;
      popup_->move(-1);
      return true;
    case Qt::Key_Down:
      if (!plain) break;
      popup_->move(1);
      return true;
    case Qt::Key_PageUp:
      popup_->move(-kMaxRows);
      return true;
    case Qt::Key_PageDown:
      popup_->move(kMaxRows);
      return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Tab:
      if (!plain || popup_->current() < 0) break;
      choose(popup_->current());
      return true;
    case Qt::Key_Escape:
      dismiss();
      return true;
    default:
      break;
  }
  // Anything else edits or moves the caret; look again once it has.
  scheduleRefresh();
  return false;
}

void WikiCompleter::choose(int index) {
  if (index < 0 || index >= targets_.size() || open_.kind == Kind::None) return;
  const Context context = open_;
  const QString chosen = targets_.at(index);
  const QString inner =
      context.kind == Kind::Notes ? chosen : context.note.trimmed() + QLatin1Char('#') + chosen;
  dismiss();
  // Never write a link the parser would not read back as one.
  if (!DocumentView::isValidWikiInner(inner)) return;
  if (context.document) {
    if (documentView_) documentView_->completeWikiLink(context.typed, inner);
    return;
  }
  if (!sourceView_ || sourceView_->isReadOnly() || sourceView_->isComposing()) return;
  QTextCursor cursor = sourceView_->textCursor();
  // Only over what was typed after [[, still where the list opened for it.
  if (cursor.hasSelection() || context.typed < 2 || context.typed > cursor.positionInBlock()) return;
  const QString blockText = cursor.block().text();
  if (blockText.mid(cursor.positionInBlock() - context.typed, 2) != QStringLiteral("[[")) return;
  const QString after = blockText.mid(cursor.positionInBlock());
  // Inside a link already closed on this line ([[Pro|ject|alias]] or
  // [[Pro|ject\|alias]] in a table): the rest of the part being completed is
  // replaced too, and what follows it (the heading, the alias, the closing ]])
  // is kept as written.
  int tail = 0;
  bool closed = false;
  const int close = after.indexOf(QStringLiteral("]]"));
  if (close >= 0 && after.mid(close + 2, 1) != QStringLiteral("]")) {
    const QString beforeClose = after.left(close);
    int trailingSlashes = 0;
    while (trailingSlashes < beforeClose.size() &&
           beforeClose.at(beforeClose.size() - 1 - trailingSlashes) == QLatin1Char('\\'))
      ++trailingSlashes;
    if (trailingSlashes % 2 == 0 && !beforeClose.contains(QLatin1Char('[')) &&
        !beforeClose.contains(QLatin1Char(']'))) {
      int end = close;
      int bar = beforeClose.indexOf(QLatin1Char('|'));
      if (bar > 0 && beforeClose.at(bar - 1) == QLatin1Char('\\')) --bar;
      if (bar >= 0 && bar < end) end = bar;
      const int hash = context.kind == Kind::Notes ? beforeClose.indexOf(QLatin1Char('#')) : -1;
      if (hash >= 0 && hash < end) end = hash;
      tail = end;
      closed = true;
    }
  }
  const int at = cursor.position();
  cursor.beginEditBlock();
  cursor.setPosition(at - context.typed);
  cursor.setPosition(at + tail, QTextCursor::KeepAnchor);
  cursor.insertText(QStringLiteral("[[") + inner);
  if (after.mid(tail).startsWith(QStringLiteral("]]")))
    cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::MoveAnchor, 2);
  else if (!closed)
    cursor.insertText(QStringLiteral("]]"));
  cursor.endEditBlock();
  sourceView_->setTextCursor(cursor);
  dismiss();
}

// ---------------------------------------------------------------- backlinks

namespace {
constexpr int kRowPadX = 8;
constexpr int kRowPadY = 7;

constexpr int kCardWidth = 340;
constexpr int kCardMaxHeight = 420;
constexpr int kCardPadX = 14;   // text inset; rows reach 8 px further out
constexpr int kCardPadY = 8;
constexpr int kCardBorder = 1;
// The scroll bar runs along the card's right edge like every other scroll bar
// in the app, kept clear of the rounded corners at both ends.
int scrollBarInset() { return theme::radiusCard() - kCardBorder; }

// Whether translucent windows blend with what is behind them. On X11 without
// a compositor their transparent pixels show black, so a popup's rounded card
// is cut out with a mask there instead (and its soft shadow is lost).
bool windowsComposite(const QWidget* widget) {
#ifdef VELLORA_ASK_COMPOSITOR
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return true;
  QPlatformNativeInterface* native = QGuiApplication::platformNativeInterface();
  QScreen* screen = widget->screen();
  if (native == nullptr || screen == nullptr) return true;
  return native->nativeResourceForScreen(QByteArrayLiteral("compositingenabled"), screen) != nullptr;
#else
  Q_UNUSED(widget);
  return true;
#endif
}
// Room around the card for its shadow (blur 40, 12 px down).
constexpr int kShadowX = 28;
constexpr int kShadowTop = 18;
constexpr int kShadowBottom = 42;
constexpr int kWindowEdge = 8;  // the card keeps this far inside the window
constexpr int kEntranceMs = 120;

// The interface family at pixel sizes, so the card measures the same at any
// screen DPI; row heights follow from the fonts' own metrics.
QFont nameFont() { return theme::uiFont(13, QFont::Medium); }
QFont contextFont() { return theme::uiFont(12); }
int nameHeight() { return QFontMetrics(nameFont()).height() + 4; }
int contextLine() { return QFontMetrics(contextFont()).lineSpacing() + 3; }

QTextOption contextOption() {
  QTextOption option;
  // A long line without spaces (a URL, CJK text) wraps instead of running out.
  option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  return option;
}

QColor cardShadow() { return theme::pick(QColor(0, 0, 0, 40), QColor(0, 0, 0, 140)); }
}  // namespace

BacklinkButton::BacklinkButton(const WikiBacklink& backlink, QWidget* parent)
    : QPushButton(parent), backlink_(backlink) {
  setObjectName(QStringLiteral("backlinkRow"));
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::NoFocus);
  setMouseTracking(true);
  setFlat(true);
  // Its height follows its width (one or two context lines), through the layout.
  QSizePolicy policy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  policy.setHeightForWidth(true);
  setSizePolicy(policy);
  setMinimumWidth(0);
  setAccessibleName(backlink.name);
  setAccessibleDescription(backlink.link.context);
  setToolTip(backlink.path);
}

void BacklinkButton::setCurrent(bool current) {
  if (current_ == current) return;
  current_ = current;
  setProperty("current", current);
  update();
}

int BacklinkButton::layoutContext(QTextLayout& layout, int textWidth, int lineStep,
                                  qreal ellipsisWidth, bool* cut) const {
  layout.setTextOption(contextOption());
  layout.beginLayout();
  qreal y = 0;
  while (layout.lineCount() < 2) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(textWidth);
    line.setPosition(QPointF(0, y));
    y += lineStep;
  }
  if (cut) {
    *cut = false;
    if (layout.lineCount() == 2) {
      QTextLine last = layout.lineAt(1);
      if (last.textStart() + last.textLength() < layout.text().size()) {
        last.setLineWidth(qMax<qreal>(0.0, textWidth - ellipsisWidth));
        *cut = true;
      }
    }
  }
  layout.endLayout();
  return layout.lineCount();
}

int BacklinkButton::contextLines(int width) const {
  if (backlink_.link.context.isEmpty()) return 0;
  // Measured on this widget, as it is painted: the same font resolution.
  QTextLayout layout(backlink_.link.context, contextFont(), const_cast<BacklinkButton*>(this));
  return qMax(1, layoutContext(layout, qMax(20, width - 2 * kRowPadX), 0));
}

int BacklinkButton::heightForWidth(int width) const {
  return 2 * kRowPadY + nameHeight() + contextLines(width) * contextLine();
}

QSize BacklinkButton::sizeHint() const { return QSize(300, heightForWidth(width() > 0 ? width() : 300)); }

void BacklinkButton::resizeEvent(QResizeEvent* event) {
  QPushButton::resizeEvent(event);
  // A new width can change how many lines the context takes.
  if (event->oldSize().width() != width()) updateGeometry();
}

void BacklinkButton::enterEvent(QEnterEvent* event) {
  QPushButton::enterEvent(event);
  emit pointerMoved(event->globalPosition().toPoint());
}

void BacklinkButton::mouseMoveEvent(QMouseEvent* event) {
  QPushButton::mouseMoveEvent(event);
  if (rect().contains(event->position().toPoint())) emit pointerMoved(event->globalPosition().toPoint());
  else emit pointerLeft();
}

void BacklinkButton::mouseReleaseEvent(QMouseEvent* event) {
  const QPointer<BacklinkButton> self(this);
  clickNewTab_ = event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::ControlModifier);
  QPushButton::mouseReleaseEvent(event);
  if (self) clickNewTab_ = false;
}

void BacklinkButton::leaveEvent(QEvent* event) {
  QPushButton::leaveEvent(event);
  emit pointerLeft();
}

void BacklinkButton::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  if (isDown() || current_) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(isDown() ? theme::pressed() : theme::hover());
    painter.drawRoundedRect(QRectF(rect()), theme::radiusRow(), theme::radiusRow());
  }
  const int textWidth = qMax(20, width() - 2 * kRowPadX);
  const int kNameHeight = nameHeight();
  const int kContextLine = contextLine();
  // The linking note's name.
  const QFont titleFont = nameFont();
  painter.setFont(titleFont);
  painter.setPen(theme::text());
  painter.drawText(QRect(kRowPadX, kRowPadY, textWidth, kNameHeight), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(titleFont).elidedText(backlink_.name, Qt::ElideRight, textWidth));
  // Its line, the link in the accent colour: two lines at most.
  const QString context = backlink_.link.context;
  if (context.isEmpty()) return;
  const QFont contextFont = ::contextFont();
  QTextLayout layout(context, contextFont, this);
  QTextCharFormat link;
  link.setForeground(theme::accent());
  QTextLayout::FormatRange range;
  range.start = backlink_.link.contextStart;
  range.length = backlink_.link.contextLength;
  range.format = link;
  layout.setFormats({range});
  const QString ellipsis = QStringLiteral("…");
  const qreal ellipsisWidth = QFontMetricsF(contextFont).horizontalAdvance(ellipsis);
  bool cut = false;
  layoutContext(layout, textWidth, kContextLine, ellipsisWidth, &cut);
  painter.setPen(theme::muted());
  const QPointF origin(kRowPadX, kRowPadY + kNameHeight + (kContextLine - QFontMetricsF(contextFont).height()) / 2);
  const QTextLine last = cut ? layout.lineAt(layout.lineCount() - 1) : QTextLine();
  // Right after the cut line's text, and never past the row's right edge or
  // left of its start; the text never runs under it.
  const qreal ellipsisX =
      cut ? origin.x() + qBound<qreal>(0.0, last.naturalTextWidth(), qMax<qreal>(0.0, textWidth - ellipsisWidth))
          : 0.0;
  painter.save();
  QRegion clip(QRect(kRowPadX, 0, textWidth, height()));
  if (cut) clip -= QRect(qFloor(ellipsisX), qFloor(origin.y() + last.y()), width(), qCeil(last.height()) + 1);
  painter.setClipRegion(clip);
  layout.draw(&painter, origin);
  painter.restore();
  if (cut) {
    painter.setFont(contextFont);
    painter.setPen(theme::muted());
    painter.drawText(QPointF(ellipsisX, origin.y() + last.y() + last.ascent()), ellipsis);
  }
}

BacklinksPopup::BacklinksPopup(QWidget* parent)
    : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint) {
  setObjectName(QStringLiteral("backlinksPopup"));
  setAttribute(Qt::WA_TranslucentBackground, true);
  setAttribute(Qt::WA_NoSystemBackground, true);
  setFocusPolicy(Qt::StrongFocus);
  setAccessibleName(ui::tr("反向链接"));
  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(kShadowX, kShadowTop, kShadowX, kShadowBottom);
  outer->setSpacing(0);
  card_ = new QFrame(this);
  card_->setObjectName(QStringLiteral("backlinksCard"));
  card_->setAttribute(Qt::WA_StyledBackground, true);
  auto* shadow = new QGraphicsDropShadowEffect(card_);
  shadow->setBlurRadius(40);
  shadow->setOffset(0, 12);
  card_->setGraphicsEffect(shadow);
  outer->addWidget(card_);

  auto* layout = new QVBoxLayout(card_);
  // Only the left inset sits outside the scroll area: its right side (and so
  // its scroll bar) reaches the card's edge, and the vertical padding scrolls
  // with the rows.
  layout->setContentsMargins(kCardPadX - kRowPadX, 0, 0, 0);
  layout->setSpacing(0);
  scroll_ = new QScrollArea(card_);
  scroll_->setObjectName(QStringLiteral("backlinksScroll"));
  scroll_->setWidgetResizable(true);
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setFocusPolicy(Qt::NoFocus);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_->viewport()->setAutoFillBackground(false);
  auto* contents = new QWidget(scroll_);
  contents->setObjectName(QStringLiteral("backlinksList"));
  contents->setAutoFillBackground(false);
  list_ = new QVBoxLayout(contents);
  // The right inset the rows had before the scroll area reached the edge.
  list_->setContentsMargins(0, kCardPadY, kCardPadX - kRowPadX, kCardPadY);
  list_->setSpacing(0);
  list_->addStretch(1);
  scroll_->setWidget(contents);
  layout->addWidget(scroll_, 1);
  note_ = new QLabel(card_);
  note_->setObjectName(QStringLiteral("backlinksNote"));
  note_->setFont(contextFont());
  note_->setWordWrap(true);
  note_->setContentsMargins(kRowPadX, 0, kCardPadX, kCardPadY);
  note_->hide();
  layout->addWidget(note_);

  // In: a fade while settling 4 px down from just above its place.
  entrance_ = new QVariantAnimation(this);
  entrance_->setDuration(kEntranceMs);
  entrance_->setStartValue(0.0);
  entrance_->setEndValue(1.0);
  entrance_->setEasingCurve(QEasingCurve::OutCubic);
  // The whole window moves, not the card inside it: a card moved inside the
  // translucent window (under its shadow effect) left a stale strip of the
  // first row's highlight along its top edge.
  connect(entrance_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    const qreal t = value.toReal();
    setWindowOpacity(t);
    entranceLift_ = qRound(4 * (1 - t));
    move(placed_.x(), placed_.y() - entranceLift_);
  });
  connect(entrance_, &QVariantAnimation::finished, this, [this] {
    setWindowOpacity(1.0);
    entranceLift_ = 0;
    move(placed_);
    update();
  });
  applyTheme();
  theme::onColorSchemeChanged(this, &BacklinksPopup::applyTheme);
}

QRect BacklinksPopup::cardGeometry() const { return QRect(mapToGlobal(card_->pos()), card_->size()); }

void BacklinksPopup::applyTheme() {
  // The popover surface, radius and hairline every other card uses.
  card_->setStyleSheet(
      QStringLiteral("#backlinksCard { background: %1; border: 1px solid transparent; border-radius: %2px; }"
                     "QLabel#backlinksNote { color: %3; background: transparent; border: 0; }"
                     "QScrollArea#backlinksScroll, QWidget#backlinksList { background: transparent; border: 0; }"
                     "QScrollArea#backlinksScroll > QWidget { background: transparent; }"
                     "QScrollArea::corner { background: transparent; border: 0; }")
          .arg(theme::popover().name())
          .arg(theme::radiusCard())
          .arg(theme::muted().name()) +
      theme::verticalScrollBarCss(true) +
      QStringLiteral("QScrollArea#backlinksScroll QScrollBar:vertical { margin: %1px 0 %1px 0; }").arg(scrollBarInset()));
  hairline::set(card_, theme::HairlineAll, theme::radiusCard());
  if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(card_->graphicsEffect())) shadow->setColor(cardShadow());
  for (BacklinkButton* row : std::as_const(rows_)) row->update();
  update();
}

void BacklinksPopup::setBacklinks(const QVector<WikiBacklink>& backlinks, bool truncated) {
  const bool visible = isVisible();
  const int previous = visible ? current_ : -1;
  const bool wasHovered = visible && hovered_;
  for (BacklinkButton* row : std::as_const(rows_)) {
    // Out of sight at once: deleteLater leaves it painted until then.
    row->hide();
    list_->removeWidget(row);
    row->deleteLater();
  }
  rows_.clear();
  scroll_->verticalScrollBar()->setValue(0);
  setAccessibleDescription(ui::tr("%n 处引用", int(backlinks.size())));
  for (const WikiBacklink& backlink : backlinks) {
    auto* row = new BacklinkButton(backlink, list_->parentWidget());
    connect(row, &QPushButton::clicked, this, [this, row] {
      const bool newTab = row->clickNewTab() || QApplication::keyboardModifiers().testFlag(Qt::ControlModifier);
      activate(int(rows_.indexOf(row)), newTab);
    });
    connect(row, &QPushButton::pressed, this, [this, row] {
      const int index = int(rows_.indexOf(row));
      if (index >= 0) setCurrentRow(index, false, true);
    });
    connect(row, &BacklinkButton::pointerMoved, this, [this, row](const QPoint& globalPos) {
      if (hasLastMouse_ && globalPos == lastMouseGlobal_) return;
      lastMouseGlobal_ = globalPos;
      hasLastMouse_ = true;
      const int index = int(rows_.indexOf(row));
      if (index >= 0) setCurrentRow(index, false, true);
    });
    connect(row, &BacklinkButton::pointerLeft, this, [this, row] {
      const int index = int(rows_.indexOf(row));
      if (hovered_ && index >= 0 && current_ == index) {
        setCurrentRow(-1, false, false);
        hasLastMouse_ = false;
      }
    });
    // Before the closing stretch: rows stay packed at the top.
    list_->insertWidget(list_->count() - 1, row);
    rows_.append(row);
  }
  note_->setText(ui::tr("文件夹里的笔记太多，只索引了前 20000 篇。"));
  note_->setVisible(truncated);
  current_ = -1;
  hovered_ = false;
  if (visible) {
    reposition();
    if (wasHovered) QTimer::singleShot(0, this, [this] { if (isVisible() && current_ < 0) updateHoverAt(QCursor::pos()); });
    else if (previous >= 0 && !rows_.isEmpty()) setCurrentRow(qMin(previous, int(rows_.size()) - 1), true, false);
  }
}

void BacklinksPopup::setCurrent(int index) { setCurrentRow(index, true, false); }

void BacklinksPopup::setCurrentRow(int index, bool ensureVisible, bool fromMouse) {
  const int next = (index < 0 || rows_.isEmpty()) ? -1 : qBound(0, index, int(rows_.size()) - 1);
  if (BacklinkButton* old = rows_.value(current_); old && current_ != next) old->setCurrent(false);
  current_ = next;
  hovered_ = fromMouse && current_ >= 0;
  if (BacklinkButton* row = rows_.value(current_)) {
    row->setCurrent(true);
    if (ensureVisible) scroll_->ensureWidgetVisible(row, 0, kCardPadY);
  }
}

void BacklinksPopup::updateHoverAt(const QPoint& globalPos) {
  const QPoint inViewport = scroll_->viewport()->mapFromGlobal(globalPos);
  if (scroll_->viewport()->rect().contains(inViewport)) {
    for (int i = 0; i < rows_.size(); ++i) {
      BacklinkButton* row = rows_.at(i);
      if (row->rect().contains(row->mapFromGlobal(globalPos))) {
        lastMouseGlobal_ = globalPos;
        hasLastMouse_ = true;
        setCurrentRow(i, false, true);
        return;
      }
    }
  }
  if (hovered_) {
    setCurrentRow(-1, false, false);
    hasLastMouse_ = false;
  }
}

void BacklinksPopup::open(QWidget* anchor, bool selectFirst) {
  anchor_ = anchor;
  anchorPressAt_ = -1;
  syncHoverOnWheel_ = false;
  lastMouseGlobal_ = QCursor::pos();
  hasLastMouse_ = true;
  setCurrentRow(selectFirst && !rows_.isEmpty() ? 0 : -1, true, false);
  reposition();
  const bool motion = surfaceMotionEnabled();
  setWindowOpacity(motion ? 0.0 : 1.0);
  show();
  raise();
  activateWindow();
  setFocus(Qt::PopupFocusReason);
  if (motion) {
    entranceLift_ = 4;
    move(placed_.x(), placed_.y() - entranceLift_);
    entrance_->start();
  }
}

void BacklinksPopup::reposition() {
  if (!anchor_) return;
  QWidget* host = anchor_->window();
  QRect bounds(host->mapToGlobal(QPoint(0, 0)), host->size());
  // Never off the screen either, where the window reaches past its edge.
  if (QScreen* screen = host->screen()) {
    const QRect visible = bounds.intersected(screen->availableGeometry());
    if (!visible.isEmpty()) bounds = visible;
  }
  const QPoint below = anchor_->mapToGlobal(QPoint(0, anchor_->height()));
  const int width = qMin(kCardWidth, qMax(180, bounds.width() - 2 * kWindowEdge));
  // Without a scroll bar the rows get the card's whole inner width; when the
  // list is taller than the card can be, it scrolls anyway.
  const int rowWidth = width - 2 * (kCardPadX - kRowPadX) - 2 * kCardBorder;
  int rowsHeight = 0;
  for (BacklinkButton* row : std::as_const(rows_)) rowsHeight += row->heightForWidth(rowWidth);
  int wanted = 2 * kCardPadY + rowsHeight + 2 * kCardBorder;
  // The note's own margins hold its insets and the card's bottom padding.
  if (!note_->isHidden()) wanted += note_->heightForWidth(width - 2 * kCardBorder - (kCardPadX - kRowPadX));
  const int top = below.y() + 6;
  // Never past the window's bottom: the list scrolls instead.
  const int room = qMax(2 * kCardPadY + 60, bounds.bottom() - kWindowEdge - top);
  const int height = std::min({wanted, kCardMaxHeight, room});
  // Left-aligned with the count, kept inside the window.
  const int left = qBound(bounds.left() + kWindowEdge, below.x(),
                          qMax(bounds.left() + kWindowEdge, bounds.right() - kWindowEdge - width));
  placed_ = QPoint(left - kShadowX, top - kShadowTop);
  setGeometry(placed_.x(), placed_.y() - entranceLift_, width + 2 * kShadowX, height + kShadowTop + kShadowBottom);
  if (BacklinkButton* row = rows_.value(current_)) scroll_->ensureWidgetVisible(row, 0, kCardPadY);
}

void BacklinksPopup::dismiss() {
  if (isVisible()) close();
}

bool BacklinksPopup::takeClosedByAnchorPress() {
  const bool recent = anchorPressAt_ >= 0 && QDateTime::currentMSecsSinceEpoch() - anchorPressAt_ < 400;
  anchorPressAt_ = -1;
  return recent;
}

void BacklinksPopup::activate(int index, bool newTab) {
  BacklinkButton* row = rows_.value(index);
  if (!row) return;
  const WikiBacklink backlink = row->backlink();
  dismiss();
  emit backlinkActivated(backlink, newTab);
}

void BacklinksPopup::keyPressEvent(QKeyEvent* event) {
  const int count = int(rows_.size());
  // The shortcut that opened it closes it again.
  if (shortcuts::matches(shortcuts::Action::Backlinks, event)) {
    dismiss();
    return;
  }
  const auto selectKey = [this](int index) {
    syncHoverOnWheel_ = false;
    lastMouseGlobal_ = QCursor::pos();
    hasLastMouse_ = true;
    setCurrentRow(index, true, false);
  };
  switch (event->key()) {
    case Qt::Key_Down:
      if (count) selectKey(current_ < 0 ? 0 : (current_ + 1) % count);
      return;
    case Qt::Key_Up:
      if (count) selectKey(current_ < 0 ? count - 1 : (current_ - 1 + count) % count);
      return;
    case Qt::Key_Home:
      if (count) selectKey(0);
      return;
    case Qt::Key_End:
      if (count) selectKey(count - 1);
      return;
    case Qt::Key_PageDown:
      if (count) selectKey(current_ < 0 ? 0 : qMin(count - 1, current_ + 5));
      return;
    case Qt::Key_PageUp:
      if (count) selectKey(current_ < 0 ? 0 : qMax(0, current_ - 5));
      return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (current_ >= 0) {
        const bool newTab = event->modifiers().testFlag(Qt::ControlModifier) ||
                            QApplication::keyboardModifiers().testFlag(Qt::ControlModifier);
        activate(current_, newTab);
      }
      return;
    case Qt::Key_Escape:
      dismiss();
      return;
    default:
      break;
  }
  QWidget::keyPressEvent(event);
}

void BacklinksPopup::mousePressEvent(QMouseEvent* event) {
  const QPoint global = event->globalPosition().toPoint();
  if (!cardGeometry().contains(global)) {
    // Outside the card (the shadow's room included): it closes, as menus do.
    // On the count itself, the same click must not open it again.
    if (anchor_ && QRect(anchor_->mapToGlobal(QPoint(0, 0)), anchor_->size()).contains(global))
      anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
    dismiss();
    return;
  }
  QWidget::mousePressEvent(event);
}

// While open: the anchor and the widgets holding it. The card follows them
// when they move and closes when the top bar goes away.
void BacklinksPopup::watch(bool on) {
  watched_.clear();
  qApp->removeEventFilter(this);
  if (!on) return;
  for (QWidget* widget = anchor_; widget; widget = widget->parentWidget()) {
    watched_.append(widget);
    if (widget->isWindow()) break;
  }
  qApp->installEventFilter(this);
}

bool BacklinksPopup::eventFilter(QObject* watched, QEvent* event) {
  switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
      // Presses Qt hands straight to a widget elsewhere (not through the
      // pop-up) close it too.
      auto* widget = qobject_cast<QWidget*>(watched);
      if (!widget || !isVisible() || widget->window() == this) break;
      if (anchor_ && (widget == anchor_ || anchor_->isAncestorOf(widget)))
        anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
      dismiss();
      break;
    }
    case QEvent::Wheel:
      if (isVisible() && watched == scroll_->viewport()) {
        wheelHoverGlobal_ = static_cast<QWheelEvent*>(event)->globalPosition().toPoint();
        syncHoverOnWheel_ = true;
        QTimer::singleShot(0, this, [this] {
          if (!syncHoverOnWheel_ || !isVisible()) return;
          syncHoverOnWheel_ = false;
          updateHoverAt(wheelHoverGlobal_);
        });
      }
      break;
    case QEvent::Move:
    case QEvent::Resize:
      if (isVisible() && watched_.contains(qobject_cast<QWidget*>(watched)))
        QTimer::singleShot(0, this, [this] { if (isVisible()) reposition(); });
      break;
    case QEvent::Hide:
      if (watched_.contains(qobject_cast<QWidget*>(watched))) QTimer::singleShot(0, this, [this] { dismiss(); });
      break;
    default:
      break;
  }
  return QWidget::eventFilter(watched, event);
}

void BacklinksPopup::updateMask() {
  const bool composite = windowsComposite(this);
  // Without a compositor the mask cuts the card out and the shadow around it
  // could only leave dark pixels at its rounded corners: no shadow there.
  if (QGraphicsEffect* shadow = card_->graphicsEffect()) shadow->setEnabled(composite);
  if (composite) {
    clearMask();
    return;
  }
  QPainterPath card;
  card.addRoundedRect(QRectF(rect().adjusted(kShadowX, kShadowTop, -kShadowX, -kShadowBottom)), theme::radiusCard(),
                     theme::radiusCard());
  setMask(QRegion(card.toFillPolygon().toPolygon()));
}

void BacklinksPopup::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateMask();
}

void BacklinksPopup::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  updateMask();
  watch(true);
  emit visibilityChanged(true);
}

void BacklinksPopup::hideEvent(QHideEvent* event) {
  QWidget::hideEvent(event);
  entrance_->stop();
  entranceLift_ = 0;
  syncHoverOnWheel_ = false;
  hovered_ = false;
  hasLastMouse_ = false;
  setWindowOpacity(1.0);
  watch(false);
  emit visibilityChanged(false);
}
