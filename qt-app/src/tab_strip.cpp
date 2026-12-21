#include "tab_strip.h"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QToolButton>
#include <QWheelEvent>
#include <algorithm>

#include "chrome.h"
#include "theme.h"
#include "ui_text.h"

namespace {
constexpr int kHeight = 38;
constexpr int kTabHeight = 28;
constexpr int kLeft = 8;
constexpr int kGap = 2;
constexpr int kMinWidth = 96;
constexpr int kMaxWidth = 200;
constexpr int kListWidth = 32;
constexpr int kEnd = 22;  // the dot or the close button
const char* const kPinSvg =
    "<path d='M12 3.5l4.5 4.5-2 1-2.5 2.5.5 3-1.5 1.5-3-3-3.5 3.5M8 9.5l-2-2 1.5-1.5 3 .5L13 4'/>";
}  // namespace

TabStrip::TabStrip(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("tabStrip"));
  setAccessibleName(ui::tr("标签页"));
  setAttribute(Qt::WA_StyledBackground, true);
  setMouseTracking(true);
  setFixedHeight(kHeight);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  listButton_ = makeIconButton(this, ui::tr("全部标签"), 26, 14);
  listButton_->setObjectName(QStringLiteral("tabListButton"));
  connect(listButton_, &QToolButton::clicked, this, [this] {
    emit listRequested(listButton_->mapToGlobal(QPoint(listButton_->width(), listButton_->height())));
  });
  clock_ = new motion::SpringClock(this, [this](double now) { return motionFrame(now); });
  applyTheme();
  theme::onColorSchemeChanged(this, &TabStrip::applyTheme);
}

void TabStrip::applyTheme() {
  setStyleSheet(QStringLiteral("#tabStrip { background: %1; border: 0; }").arg(theme::bg().name()) +
                chromeGhostButtonStyle(QStringLiteral("QToolButton#tabListButton"), 6));
  listButton_->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M5.5 8l4.5 4.5L14.5 8'/>"), theme::muted()));
  update();
}

QSize TabStrip::sizeHint() const { return QSize(400, kHeight); }
QSize TabStrip::minimumSizeHint() const { return QSize(120, kHeight); }

void TabStrip::setItems(const QVector<Item>& items, int current) {
  const int nextCurrent = items.isEmpty() ? -1 : qBound(0, current, int(items.size()) - 1);
  // Called on every edit and status change: nothing to lay out or draw again.
  if (items == items_ && nextCurrent == current_) return;
  // A press or drag began on a tab that may no longer be the same one.
  if (items.size() != items_.size()) {
    pressed_ = -1;
    dragging_ = false;
  } else if (pressed_ >= items.size()) {
    pressed_ = -1;
    dragging_ = false;
  }
  // Where the highlight is drawn now, before the current tab changes.
  const double now = motion::now();
  const bool hadHighlight = !highlightKey_.isEmpty() && motion_.contains(highlightKey_);
  const double highlightLeft =
      hadHighlight ? motion_.value(highlightKey_).x.value(now) + highlightX_.value(now) : 0;
  const double highlightWidth =
      hadHighlight ? motion_.value(highlightKey_).width.value(now) + highlightWidth_.value(now) : 0;
  items_ = items;
  current_ = nextCurrent;
  if (hover_ >= items_.size()) hover_ = -1;
  layoutTabs();
  keepCurrentVisible();
  // A tab that is new is simply there, at full width, and the ones after it
  // make room; one gone is dropped and the others close the gap.
  QSet<QString> present;
  for (int i = 0; i < items_.size(); ++i) {
    const QString key = keyOf(i);
    present.insert(key);
    if (!motion_.contains(key)) {
      TabMotion fresh;
      fresh.x.jump(rects_.at(i).left());
      fresh.width.jump(rects_.at(i).width());
      motion_.insert(key, fresh);
    }
  }
  for (auto it = motion_.begin(); it != motion_.end();) {
    if (present.contains(it.key())) ++it;
    else it = motion_.erase(it);
  }
  retargetMotion(motion::kReflow);
  // The highlight slides from where it was to the current tab.
  const QString key = current_ >= 0 ? keyOf(current_) : QString();
  if (key != highlightKey_) {
    highlightKey_ = key;
    if (hadHighlight && !key.isEmpty() && isVisible() && surfaceMotionEnabled()) {
      const TabMotion& to = motion_[key];
      highlightX_.settleFrom(now, 0, highlightLeft - to.x.value(now), highlightX_.velocity(now), motion::kSnap,
                             motion::kPixelEpsilon);
      highlightWidth_.settleFrom(now, 0, highlightWidth - to.width.value(now), highlightWidth_.velocity(now),
                                 motion::kSnap, motion::kPixelEpsilon);
    } else {
      highlightX_.jump(0);
      highlightWidth_.jump(0);
    }
  }
  setAccessibleDescription(current_ >= 0 ? items_.at(current_).title : QString());
  clock_->wake();
  update();
}

QString TabStrip::keyOf(int index) const {
  const Item& item = items_.at(index);
  if (item.id) return QLatin1Char('#') + QString::number(item.id);
  return item.tooltip.isEmpty() ? item.title + QLatin1Char('\n') + item.hint : item.tooltip;
}

void TabStrip::retargetMotion(const motion::Spring& spring) {
  const double now = motion::now();
  const bool moves = isVisible() && surfaceMotionEnabled();
  // While a tab is dragged the others make room where it would land: laid
  // out as if it were already there, the dragged one left out.
  QVector<int> order;
  for (int i = 0; i < items_.size(); ++i) order.append(i);
  if (dragging_ && pressed_ >= 0 && pressed_ < items_.size()) {
    int target = dropIndex(dragX_);
    if (target > pressed_) --target;
    order.removeAt(pressed_);
    order.insert(qBound(0, target, int(order.size())), pressed_);
  }
  int x = kLeft;
  for (int i : order) {
    const int w = rects_.at(i).width();
    auto it = motion_.find(keyOf(i));
    if (it != motion_.end()) {
      const bool dragged = dragging_ && i == pressed_;
      if (dragged) {
        // The hand moves it; where it lets go is where it starts from.
      } else if (!moves) {
        it->x.jump(x);
        it->width.jump(w);
      } else {
        if (it->x.target() != x || it->x.moving(now)) it->x.retarget(now, x, spring, motion::kPixelEpsilon);
        if (it->width.target() != w || it->width.moving(now))
          it->width.retarget(now, w, spring, motion::kPixelEpsilon);
      }
    }
    x += w + kGap;
  }
  if (!moves) {
    scroll_.jump(offset_);
    highlightX_.jump(0);
    highlightWidth_.jump(0);
  }
  clock_->wake();
}

QRectF TabStrip::shownRect(int index, double now) const {
  const QRect target = rects_.at(index);
  const auto it = motion_.constFind(keyOf(index));
  if (it == motion_.constEnd()) return QRectF(target).translated(-scroll_.value(now), 0);
  return QRectF(it->x.value(now) - scroll_.value(now), target.top(), qMax(0.0, it->width.value(now)), target.height());
}

QRect TabStrip::shownTabRect(int index) const {
  if (index < 0 || index >= items_.size()) return QRect();
  const QRectF r = shownRect(index, motion::now());
  return QRect(qRound(r.left()), int(r.top()), qRound(r.width()), int(r.height()));
}

bool TabStrip::motionFrame(double now) {
  bool moving = scroll_.moving(now) || highlightX_.moving(now) || highlightWidth_.moving(now);
  for (const TabMotion& tab : std::as_const(motion_)) moving = moving || tab.x.moving(now) || tab.width.moving(now);
  update();
  return moving;
}

int TabStrip::stripWidth() const { return qMax(0, width() - kListWidth - kLeft); }

int TabStrip::tabWidth(int index) const {
  const Item& item = items_.at(index);
  QFont font = theme::uiFont(13);
  const QFontMetrics metrics(font);
  QFont small = theme::uiFont(12);
  const QFontMetrics smallMetrics(small);
  int text = metrics.horizontalAdvance(item.title);
  if (!item.hint.isEmpty()) text += 6 + smallMetrics.horizontalAdvance(item.hint);
  const int pin = item.pinned ? 18 : 0;
  const int width = 10 + pin + text + 4 + kEnd + 4;
  if (item.pinned) return qMin(width, 160);
  return qBound(kMinWidth, width, kMaxWidth);
}

void TabStrip::layoutTabs() {
  rects_.clear();
  int x = kLeft;
  for (int i = 0; i < items_.size(); ++i) {
    const int w = tabWidth(i);
    rects_.append(QRect(x, (kHeight - kTabHeight) / 2, w, kTabHeight));
    x += w + kGap;
  }
  const int total = x - kLeft;
  offset_ = qBound(0, offset_, qMax(0, total - stripWidth()));
  listButton_->move(width() - kListWidth + 2, (kHeight - listButton_->height()) / 2);
}

void TabStrip::keepCurrentVisible() {
  if (current_ < 0 || current_ >= rects_.size()) return;
  const QRect r = rects_.at(current_);
  if (r.left() - offset_ < kLeft) offset_ = r.left() - kLeft;
  else if (r.right() - offset_ > kLeft + stripWidth()) offset_ = r.right() - kLeft - stripWidth() + 1;
  layoutTabs();
  scrollTo(motion::kSettle);
}

void TabStrip::scrollTo(const motion::Spring& spring) {
  const double now = motion::now();
  if (!isVisible() || !surfaceMotionEnabled()) scroll_.jump(offset_);
  else if (scroll_.target() != offset_) scroll_.retarget(now, offset_, spring, motion::kPixelEpsilon);
  clock_->wake();
}

QRect TabStrip::tabRect(int index) const {
  if (index < 0 || index >= rects_.size()) return {};
  return rects_.at(index).translated(-offset_, 0);
}

QRect TabStrip::closeRect(int index) const {
  const QRect tab = tabRect(index);
  if (tab.isEmpty()) return {};
  return QRect(tab.right() - kEnd - 2, tab.top() + (tab.height() - 18) / 2, 18, 18);
}

int TabStrip::indexAt(const QPoint& position) const {
  if (position.x() > width() - kListWidth) return -1;
  for (int i = 0; i < rects_.size(); ++i)
    if (tabRect(i).contains(position)) return i;
  return -1;
}

int TabStrip::dropIndex(int x) const {
  int index = int(rects_.size());
  for (int i = 0; i < rects_.size(); ++i) {
    const QRect r = tabRect(i);
    if (x < r.center().x()) { index = i; break; }
  }
  if (pressed_ < 0 || pressed_ >= items_.size()) return index;
  int pinned = 0;
  while (pinned < items_.size() && items_.at(pinned).pinned) ++pinned;
  // Pinned tabs come first: a pinned tab stays among them, any other after them.
  return items_.at(pressed_).pinned ? qMin(index, pinned) : qMax(index, pinned);
}

void TabStrip::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.fillRect(rect(), theme::bg());
  // The hairline under the strip, as under the top bar.
  painter.fillRect(QRect(0, height() - 1, width(), 1), theme::border());
  painter.setClipRect(QRect(0, 0, width() - kListWidth, height()));
  const QIcon close = chromeStrokeIcon(QStringLiteral("<path d='M6 6l8 8M14 6l-8 8'/>"), theme::muted());
  const QIcon pin = chromeStrokeIcon(QString::fromLatin1(kPinSvg), theme::muted());
  const double now = motion::now();
  // Where each tab is this frame: on its springs, the dragged one under the hand.
  auto shown = [&](int i) {
    if (dragging_ && i == pressed_) return QRect(rects_.at(i).translated(dragX_ - pressPos_.x() - offset_, 0));
    const QRectF r = shownRect(i, now);
    return QRect(qRound(r.left()), int(r.top()), qRound(r.width()), int(r.height()));
  };
  auto paintRaisedCard = [&](const QRect& r) {
    QPainterPath path;
    path.addRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    painter.fillPath(path, theme::raised());
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(theme::border(), 1));
    painter.drawPath(path);
  };
  // The current tab's raised fill, sliding over from the tab it was on.
  if (current_ >= 0 && current_ < items_.size() && !(dragging_ && current_ == pressed_)) {
    QRect r = shown(current_);
    r = QRect(qRound(r.left() + highlightX_.value(now)), r.top(), qRound(r.width() + highlightWidth_.value(now)),
              r.height());
    paintRaisedCard(r);
  }
  // The dragged tab is drawn last, over the ones making room for it.
  QVector<int> order;
  for (int i = 0; i < items_.size(); ++i)
    if (!(dragging_ && i == pressed_)) order.append(i);
  if (dragging_ && pressed_ >= 0 && pressed_ < items_.size()) order.append(pressed_);
  for (int i : std::as_const(order)) {
    const Item& item = items_.at(i);
    const QRect r = shown(i);
    if (r.width() < 4) continue;
    painter.save();
    // A tab changing width shows only as much of itself as it has room for.
    painter.setClipRect(QRect(r.left(), 0, r.width(), height()).intersected(QRect(0, 0, width() - kListWidth, height())));
    const bool on = i == current_;
    const bool hover = i == hover_;
    const bool dragged = dragging_ && i == pressed_;
    if (dragged) {
      if (on) {
        paintRaisedCard(r);
      } else {
        QPainterPath path;
        path.addRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        painter.fillPath(path, theme::bg());
        painter.fillPath(path, theme::hover());
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme::border(), 1));
        painter.drawPath(path);
      }
    } else if (hover && !on) {
      QPainterPath path;
      path.addRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
      painter.fillPath(path, theme::hover());
    }
    int x = r.left() + 10;
    if (item.pinned) {
      pin.paint(&painter, QRect(x - 2, r.top() + 7, 14, 14));
      x += 18;
    }
    const int textRight = r.right() - kEnd - 6;
    QFont font = theme::uiFont(13);
    painter.setFont(font);
    painter.setPen(on || hover ? theme::text() : theme::muted());
    const QFontMetrics metrics(font);
    QString title = item.title;
    int available = textRight - x;
    QFont small = theme::uiFont(12);
    const QFontMetrics smallMetrics(small);
    const int hintWidth = item.hint.isEmpty() ? 0 : smallMetrics.horizontalAdvance(item.hint) + 6;
    const QString shown = metrics.elidedText(title, Qt::ElideMiddle, qMax(16, available - qMin(hintWidth, available / 2)));
    painter.drawText(QRect(x, r.top(), available, r.height()), Qt::AlignVCenter | Qt::AlignLeft, shown);
    if (hintWidth > 0) {
      const int hx = x + metrics.horizontalAdvance(shown) + 6;
      painter.setFont(small);
      painter.setPen(theme::faint());
      painter.drawText(QRect(hx, r.top(), qMax(0, textRight - hx), r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                       smallMetrics.elidedText(item.hint, Qt::ElideRight, qMax(0, textRight - hx)));
    }
    const QRect end(r.right() - kEnd - 2, r.top() + (r.height() - 18) / 2, 18, 18);
    const bool showClose = !item.pinned && (hover || on) && !(item.dirty && !hover);
    if (showClose) {
      if (hover && hoverClose_) {
        QPainterPath path;
        path.addRoundedRect(QRectF(end), 4, 4);
        painter.fillPath(path, theme::pressed());
      }
      close.paint(&painter, end.adjusted(2, 2, -2, -2));
    } else if (item.dirty) {
      painter.setPen(Qt::NoPen);
      painter.setBrush(on ? theme::text() : theme::muted());
      painter.drawEllipse(QPointF(end.center()) + QPointF(0.5, 0.5), 3.5, 3.5);
    }
    painter.restore();
  }
}

void TabStrip::mousePressEvent(QMouseEvent* event) {
  const int index = indexAt(event->position().toPoint());
  if (index < 0) { QWidget::mousePressEvent(event); return; }
  if (event->button() == Qt::MiddleButton) {
    if (!items_.at(index).pinned) emit closeRequested(index);
    return;
  }
  if (event->button() != Qt::LeftButton) return;
  if (!items_.at(index).pinned && closeRect(index).contains(event->position().toPoint())) {
    emit closeRequested(index);
    return;
  }
  pressed_ = index;
  pressPos_ = event->position().toPoint();
  dragX_ = pressPos_.x();
  if (index != current_) emit activated(index);
}

void TabStrip::mouseMoveEvent(QMouseEvent* event) {
  const QPoint position = event->position().toPoint();
  if (pressed_ >= 0 && (event->buttons() & Qt::LeftButton)) {
    if (!dragging_ && (position - pressPos_).manhattanLength() > 6) dragging_ = true;
    if (dragging_) {
      const int before = dropIndex(dragX_);
      dragX_ = position.x();
      // The others slide aside where it would land.
      if (dropIndex(dragX_) != before) retargetMotion(motion::kReflow);
      update();
      return;
    }
  }
  const int index = indexAt(position);
  const bool overClose = index >= 0 && closeRect(index).contains(position);
  if (index != hover_ || overClose != hoverClose_) {
    hover_ = index;
    hoverClose_ = overClose;
    setToolTip(index >= 0 ? items_.at(index).tooltip : QString());
    update();
  }
}

void TabStrip::mouseReleaseEvent(QMouseEvent* event) {
  if (dragging_ && pressed_ >= 0 && pressed_ < items_.size()) {
    int target = dropIndex(event->position().toPoint().x());
    if (target > pressed_) --target;
    const int from = pressed_;
    // It settles into its place from where it was let go.
    const QRect let = rects_.at(from).translated(event->position().toPoint().x() - pressPos_.x(), 0);
    if (auto it = motion_.find(keyOf(from)); it != motion_.end()) it->x.jump(let.left());
    dragging_ = false;
    pressed_ = -1;
    if (target != from) emit moved(from, target);
    retargetMotion(motion::kSettle);
  }
  dragging_ = false;
  pressed_ = -1;
  update();
}

void TabStrip::leaveEvent(QEvent* event) {
  hover_ = -1;
  hoverClose_ = false;
  update();
  QWidget::leaveEvent(event);
}

void TabStrip::wheelEvent(QWheelEvent* event) {
  const int delta = event->angleDelta().x() ? event->angleDelta().x() : event->angleDelta().y();
  offset_ -= delta / 2;
  layoutTabs();
  // Wheel notches come in bursts: each one carries on from the last.
  scrollTo(motion::kInstant);
  update();
}

void TabStrip::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  layoutTabs();
  keepCurrentVisible();
  scroll_.jump(offset_);
}

void TabStrip::contextMenuEvent(QContextMenuEvent* event) {
  const int index = indexAt(event->pos());
  if (index >= 0) emit menuRequested(index, event->globalPos());
}
