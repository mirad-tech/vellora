#include "wiki_ui.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QVBoxLayout>

#include "chrome.h"
#include "document_view.h"
#include "hairline.h"
#include "source_view.h"
#include "theme.h"
#include "ui_text.h"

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
  items_ = items;
  first_ = 0;
  hovered_ = -1;
  current_ = items_.isEmpty() ? -1 : 0;
  QWidget* host = parentWidget();
  if (!host || items_.isEmpty()) {
    dismiss();
    return;
  }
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
  const int steps = event->angleDelta().y() / 120;
  if (steps != 0 && items_.size() > kMaxRows) {
    first_ = qBound(0, first_ - steps, int(items_.size()) - kMaxRows);
    update();
  }
  event->accept();
}

// ---------------------------------------------------------------- completer

WikiCompleter::WikiCompleter(WikiIndex* index, std::function<QString()> documentPath, QWidget* window)
    : QObject(window), index_(index), documentPath_(std::move(documentPath)),
      popup_(new WikiCompletionPopup(window)) {
  connect(popup_, &WikiCompletionPopup::chosen, this, &WikiCompleter::choose);
}

void WikiCompleter::attach(DocumentView* view) {
  documentView_ = view;
  view->keyInterceptor = [this](QKeyEvent* event) { return handleKey(event); };
  connect(view, &DocumentView::contentEdited, this, [this] { refresh(true); });
  connect(view, &DocumentView::viewportChanged, this, [this] { if (isOpen()) refresh(false); });
  view->installEventFilter(this);
  view->viewport()->installEventFilter(this);
}

void WikiCompleter::attach(SourceView* view) {
  sourceView_ = view;
  view->keyInterceptor = [this](QKeyEvent* event) { return handleKey(event); };
  connect(view, &QPlainTextEdit::textChanged, this, [this] { refresh(true); });
  connect(view, &QPlainTextEdit::cursorPositionChanged, this, [this] {
    QTimer::singleShot(0, this, [this] { if (isOpen()) refresh(false); });
  });
  connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { if (isOpen()) refresh(false); });
  view->installEventFilter(this);
  view->viewport()->installEventFilter(this);
}

bool WikiCompleter::isOpen() const { return popup_->isVisible(); }

bool WikiCompleter::eventFilter(QObject* watched, QEvent* event) {
  // Tab would move the focus before the editor saw it.
  if (isOpen() && event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab &&
      handleKey(static_cast<QKeyEvent*>(event)))
    return true;
  // Clicking elsewhere in the text, or leaving it, closes the list.
  if (isOpen() && (event->type() == QEvent::FocusOut || event->type() == QEvent::MouseButtonPress ||
                   event->type() == QEvent::Hide))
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
  } else if (sourceView_ && sourceView_->isVisible() && sourceView_->hasFocus() && !sourceView_->isReadOnly() &&
             !sourceView_->isComposing()) {
    const QTextCursor cursor = sourceView_->textCursor();
    if (cursor.hasSelection()) return context;
    before = cursor.block().text().left(cursor.positionInBlock());
    // Inside a code span on this line, or a fenced block: not a link.
    if (before.count(QLatin1Char('`')) % 2 == 1) return context;
    if (before.contains(QStringLiteral("[[")) && insideFence(cursor.block())) return context;
    const QRect local = sourceView_->cursorRect(cursor);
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
      items.append({candidate.name, candidate.folder});
      targets_.append(candidate.target);
    }
  } else {
    const QString note = next.note.trimmed();
    const QString path = note.isEmpty() ? from : index_->resolve(note, from);
    QVector<QPair<int, QString>> ranked;
    QStringList seen;
    for (const QString& heading : index_->headings(path)) {
      const int score = headingScore(heading, next.query);
      if (score < 0 || seen.contains(heading)) continue;
      seen << heading;
      ranked.append({score, heading});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& heading : ranked) {
      items.append({heading.second, QString()});
      targets_.append(heading.second);
    }
  }
  if (items.isEmpty()) {
    dismiss();
    return;
  }
  // Same entries: keep the highlighted one.
  const int keep = isOpen() && popup_->items().size() == items.size() ? popup_->current() : 0;
  open_ = next;
  popup_->showItems(items, next.caret);
  popup_->setCurrent(keep);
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
  QTimer::singleShot(0, this, [this] { refresh(false); });
  return false;
}

void WikiCompleter::choose(int index) {
  if (index < 0 || index >= targets_.size() || open_.kind == Kind::None) return;
  const Context context = open_;
  const QString chosen = targets_.at(index);
  const QString inner =
      context.kind == Kind::Notes ? chosen : context.note.trimmed() + QLatin1Char('#') + chosen;
  dismiss();
  if (context.document) {
    if (documentView_) documentView_->completeWikiLink(context.typed, inner);
    return;
  }
  if (!sourceView_) return;
  QTextCursor cursor = sourceView_->textCursor();
  const QString after = cursor.block().text().mid(cursor.positionInBlock());
  cursor.beginEditBlock();
  cursor.setPosition(cursor.position() - context.typed, QTextCursor::KeepAnchor);
  cursor.insertText(QStringLiteral("[[") + inner);
  if (after.startsWith(QStringLiteral("]]"))) cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::MoveAnchor, 2);
  else cursor.insertText(QStringLiteral("]]"));
  cursor.endEditBlock();
  sourceView_->setTextCursor(cursor);
  dismiss();
}

// ---------------------------------------------------------------- backlinks

namespace {
constexpr int kRowPadX = 10;
constexpr int kRowPadY = 8;
constexpr int kNameHeight = 18;
constexpr int kContextLine = 18;
}  // namespace

BacklinkButton::BacklinkButton(const WikiBacklink& backlink, QWidget* parent)
    : QPushButton(parent), backlink_(backlink) {
  setObjectName(QStringLiteral("backlinkRow"));
  setCursor(Qt::PointingHandCursor);
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  setMinimumWidth(0);
  setAccessibleName(backlink.name);
  setAccessibleDescription(backlink.link.context);
  setToolTip(backlink.path);
  setFixedHeight(heightForWidth(200));
}

int BacklinkButton::contextLines(int width) const {
  if (backlink_.link.context.isEmpty()) return 0;
  QTextLayout layout(backlink_.link.context, theme::uiFont(12));
  layout.beginLayout();
  int lines = 0;
  while (lines < 2) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(qMax(20, width - 2 * kRowPadX));
    ++lines;
  }
  layout.endLayout();
  return qMax(1, lines);
}

int BacklinkButton::heightForWidth(int width) const {
  return 2 * kRowPadY + kNameHeight + contextLines(width) * kContextLine;
}

QSize BacklinkButton::sizeHint() const { return QSize(200, heightForWidth(width() > 0 ? width() : 200)); }

void BacklinkButton::resizeEvent(QResizeEvent* event) {
  QPushButton::resizeEvent(event);
  const int height = heightForWidth(width());
  if (height != this->height()) setFixedHeight(height);
}

void BacklinkButton::paintEvent(QPaintEvent*) {
  QStyleOptionButton option;
  initStyleOption(&option);
  option.text.clear();
  QStylePainter painter(this);
  painter.drawControl(QStyle::CE_PushButton, option);
  const int textWidth = qMax(20, width() - 2 * kRowPadX);
  // The linking note's name.
  QFont nameFont = theme::uiFont(13, QFont::Medium);
  painter.setFont(nameFont);
  painter.setPen(theme::text());
  painter.drawText(QRect(kRowPadX, kRowPadY, textWidth, kNameHeight), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(nameFont).elidedText(backlink_.name, Qt::ElideRight, textWidth));
  // Its line, the link itself in the text colour: two lines at most.
  const QString context = backlink_.link.context;
  if (context.isEmpty()) return;
  const QFont contextFont = theme::uiFont(12);
  QTextLayout layout(context, contextFont);
  QTextCharFormat link;
  link.setForeground(theme::text());
  QTextLayout::FormatRange range;
  range.start = backlink_.link.contextStart;
  range.length = backlink_.link.contextLength;
  range.format = link;
  layout.setFormats({range});
  const QString ellipsis = QStringLiteral("…");
  const qreal ellipsisWidth = QFontMetricsF(contextFont).horizontalAdvance(ellipsis);
  layout.beginLayout();
  QVector<QTextLine> lines;
  qreal y = 0;
  while (lines.size() < 2) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(textWidth);
    line.setPosition(QPointF(0, y));
    y += kContextLine;
    lines.append(line);
  }
  bool cut = false;
  if (lines.size() == 2) {
    QTextLine& last = lines.last();
    if (last.textStart() + last.textLength() < context.size()) {
      last.setLineWidth(textWidth - ellipsisWidth);
      cut = true;
    }
  }
  layout.endLayout();
  painter.setPen(theme::muted());
  const QPointF origin(kRowPadX, kRowPadY + kNameHeight + (kContextLine - QFontMetricsF(contextFont).height()) / 2);
  layout.draw(&painter, origin);
  if (cut) {
    painter.setFont(contextFont);
    painter.setPen(theme::muted());
    const QTextLine& last = lines.last();
    painter.drawText(QPointF(origin.x() + last.naturalTextWidth(), origin.y() + last.y() + last.ascent()), ellipsis);
  }
}

BacklinksPanel::BacklinksPanel(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("backlinksPanel"));
  setAttribute(Qt::WA_StyledBackground, true);
  setAccessibleName(ui::tr("反向链接"));
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(2);
  summary_ = new QLabel(this);
  summary_->setObjectName(QStringLiteral("backlinksSummary"));
  layout->addWidget(summary_);
  scroll_ = new QScrollArea(this);
  scroll_->setWidgetResizable(true);
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto* contents = new QWidget(scroll_);
  list_ = new QVBoxLayout(contents);
  list_->setContentsMargins(0, 0, 8, 0);
  list_->setSpacing(2);
  list_->setAlignment(Qt::AlignTop);
  empty_ = new QLabel(contents);
  empty_->setObjectName(QStringLiteral("backlinksEmpty"));
  empty_->setWordWrap(true);
  list_->addWidget(empty_);
  scroll_->setWidget(contents);
  layout->addWidget(scroll_, 1);
  note_ = new QLabel(this);
  note_->setObjectName(QStringLiteral("backlinksNote"));
  note_->setWordWrap(true);
  note_->hide();
  layout->addWidget(note_);
  setBacklinks(State::NoDocument, {});
  applyTheme();
  theme::onColorSchemeChanged(this, &BacklinksPanel::applyTheme);
}

QString BacklinksPanel::emptyText() const { return empty_->isVisible() ? empty_->text() : QString(); }

void BacklinksPanel::applyTheme() {
  setStyleSheet(QStringLiteral(
                    "#backlinksPanel { background: transparent; border: 0; }"
                    "QLabel#backlinksSummary { color: %3; font-size: 12px; padding: 4px 10px 6px 10px; }"
                    "QLabel#backlinksEmpty { color: %3; font-size: 13px; padding: 8px 12px; }"
                    "QLabel#backlinksNote { color: %4; font-size: 12px; padding: 6px 12px 0 10px; }"
                    "QPushButton#backlinkRow { border: 0; border-radius: %5px; background: transparent; text-align: left; }"
                    "QPushButton#backlinkRow:hover { background: %2; }"
                    "QPushButton#backlinkRow:pressed { background: %1; }"
                    "QPushButton#backlinkRow:focus { outline: 0; }")
                    .arg(theme::rgbaCss(theme::pressed()), theme::rgbaCss(theme::hover()), theme::muted().name(),
                         theme::faint().name())
                    .arg(theme::radiusRow()));
  scroll_->setStyleSheet(QStringLiteral(
      "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }"
      "QScrollArea::corner { background: transparent; border: 0; }"));
  for (BacklinkButton* row : std::as_const(rows_)) row->update();
  update();
}

void BacklinksPanel::setBacklinks(State state, const QVector<WikiBacklink>& backlinks, bool truncated) {
  for (BacklinkButton* row : std::as_const(rows_)) {
    list_->removeWidget(row);
    row->deleteLater();
  }
  rows_.clear();
  QString empty;
  switch (state) {
    case State::NoDocument: empty = ui::tr("打开文档后可查看反向链接"); break;
    case State::NoFolder: empty = ui::tr("打开文件夹后，这里会列出链接到当前笔记的其他笔记。"); break;
    case State::Building: empty = ui::tr("正在建立链接索引…"); break;
    case State::Ready:
      if (backlinks.isEmpty()) empty = ui::tr("还没有其他笔记链接到这里。");
      break;
  }
  if (state == State::Ready && !backlinks.isEmpty()) {
    summary_->setText(ui::tr("%n 处引用", int(backlinks.size())));
    summary_->show();
  } else {
    summary_->hide();
  }
  empty_->setText(empty);
  empty_->setVisible(!empty.isEmpty());
  for (const WikiBacklink& backlink : backlinks) {
    auto* row = new BacklinkButton(backlink, list_->parentWidget());
    connect(row, &QPushButton::clicked, this, [this, row] { emit backlinkActivated(row->backlink()); });
    list_->addWidget(row);
    rows_.append(row);
  }
  note_->setText(ui::tr("文件夹里的笔记太多，只索引了前 20000 篇。"));
  note_->setVisible(truncated && state == State::Ready);
}
