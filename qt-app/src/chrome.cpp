#include "chrome.h"
#include <QClipboard>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <memory>
#include <algorithm>
#include <utility>

#include <QApplication>
#include <QEventLoop>
#include <QTimer>
#include <QInputMethodEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QGraphicsEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QHash>
#include <QIconEngine>
#include <QSvgRenderer>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QCloseEvent>
#include <QPropertyAnimation>
#include <QVariantAnimation>
#include <QStyleOptionToolButton>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include "shortcuts.h"
#include "hairline.h"
#include "theme.h"
#include "ui_text.h"

namespace {

int outlineIndent(int level) { return 8 + (level - 1) * 12; }

// Chinese text breaks between any two characters, so a paragraph can end on
// a line holding one character and its full stop ("盖。"), or split the
// phrase it ends on ("或确 / 认覆盖。"). Each paragraph's closing punctuation
// and the four characters before it (two two-character words, "确认覆盖")
// are joined with WORD JOINER (U+2060, invisible, no width), so its last line
// always carries the whole phrase it ends on.
static QString keepParagraphEndsTogether(const QString& text) {
  QStringList lines = text.split(u'\n');
  for (QString& line : lines) {
    const QString trimmed = line.trimmed();
    if (trimmed.size() < 6) continue;
    bool cjk = false;
    for (const QChar c : trimmed)
      if (c.unicode() >= 0x2E80 && c.unicode() <= 0x9FFF) { cjk = true; break; }
    if (!cjk) continue;
    const int end = int(line.indexOf(trimmed) + trimmed.size());
    QString tail;
    int start = end;
    // Closing punctuation (。！？」…) rides along without counting.
    while (start > 0 && line.at(start - 1).unicode() >= 0x2E80 && line.at(start - 1).isPunct()) --start;
    for (int taken = 0; start > 0 && taken < 4; ++taken) {
      const QChar c = line.at(start - 1);
      if (c.isSpace() || c.unicode() < 0x2E80 || c.isPunct()) break;
      --start;
    }
    if (end - start < 2) continue;
    for (int i = start; i < end; ++i) {
      if (i > start) tail += QChar(0x2060);
      tail += line.at(i);
    }
    line = line.left(start) + tail + line.mid(end);
  }
  return lines.join(u'\n');
}

// The radius a card surface rounds its card shadow to: its own, else the
// card token.
qreal cardRadius(const QWidget* widget) {
  const QVariant radius = widget ? widget->property("velloraCardRadius") : QVariant();
  return radius.isValid() ? radius.toReal() : theme::radiusCard();
}

// CSS surface-enter: --cds-dur-base opacity + travel from one side
// (translateY(-4px) for the search box). Animate the effect, not widget
// geometry or focus/hit-test state, so the widget is in its place the moment
// it shows. A card also gets the card shadow under it; nothing else has one.
class SurfaceEffect final : public QGraphicsEffect {
 public:
  SurfaceEffect(QWidget* owner, theme::Elevation level, QPointF from, qreal fromScale, bool enterOnShow = true,
                qreal radius = -1)
      : QGraphicsEffect(owner), level_(level), from_(from), fromScale_(fromScale),
        radius_(radius >= 0 ? radius : cardRadius(owner)), animation_(this, motion::kSettle) {
    animation_.setObjectName("surfaceEnterAnimation");
    connect(&animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      progress_ = value.toReal(); update();
    });
    theme::onColorSchemeChanged(this, [this] { update(); });
    if (enterOnShow) owner->installEventFilter(this);
  }
  // Runs the motion between two points: 0 is away (`from`, faded out), 1 is
  // in place. Leaving takes the shorter exit spring.
  void play(qreal start, qreal end) {
    progress_ = start; update();
    animation_.setValueNow(start);
    animation_.animateTo(end, end < start ? motion::kSettleExit : motion::kSettle);
  }
  QVariantAnimation* animation() { return &animation_; }
 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Show) {
      animation_.stop(); progress_ = surfaceMotionEnabled() ? 0 : 1;
      if (progress_ == 0) animation_.animate(0.0, 1.0);
      update();
    } else if (event->type() == QEvent::Hide) {
      animation_.stop(); progress_ = 1; update();
    }
    return QGraphicsEffect::eventFilter(watched, event);
  }
  QRectF boundingRectFor(const QRectF& rect) const override {
    const QMargins reach = level_ == theme::Elevation::Card ? theme::cardShadowMargins() : QMargins();
    const QRectF shadowed = rect.adjusted(-reach.left(), -reach.top(), reach.right(), reach.bottom());
    // Room for the travel, on the side it comes from.
    return shadowed.adjusted(qMin<qreal>(0, from_.x()), qMin<qreal>(0, from_.y()),
                             qMax<qreal>(0, from_.x()), qMax<qreal>(0, from_.y()));
  }
  void draw(QPainter* painter) override {
    const bool still = progress_ >= 1;
    painter->save();
    // Through its picture at device resolution: drawn straight, the widget's
    // later frames never reached the screen. The picture is taken before the
    // motion is applied: Qt sizes a device-coordinate picture to the
    // painter's transformed rectangle but renders the widget into it
    // untransformed, so a picture taken mid-scale was smaller than the
    // widget and cut its right and bottom edges off straight (the corners
    // there square) until the scale reached 1.
    QPoint offset;
    const QPixmap picture = sourcePixmap(Qt::DeviceCoordinates, &offset, QGraphicsEffect::NoPad);
    const QTransform base = painter->worldTransform();
    QTransform motion;
    if (!still) {
      painter->setOpacity(painter->opacity() * qMax<qreal>(0, progress_));
      const qreal away = 1 - progress_;
      motion.translate(from_.x() * away, from_.y() * away);
      if (fromScale_ != 1.0) {
        const qreal scale = 1 - (1 - fromScale_) * away;
        const QPointF centre = sourceBoundingRect(Qt::LogicalCoordinates).center();
        motion.translate(centre.x(), centre.y()); motion.scale(scale, scale); motion.translate(-centre.x(), -centre.y());
      }
    }
    painter->setWorldTransform(motion * base);
    if (level_ == theme::Elevation::Card)
      theme::paintCardShadow(*painter, sourceBoundingRect(Qt::LogicalCoordinates), radius_);
    if (!picture.isNull()) {
      // The picture is in the painter's untransformed coordinates; the same
      // motion, carried into them, moves and scales it with its shadow.
      painter->setWorldTransform(still ? QTransform() : base.inverted() * motion * base);
      if (!still) painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
      painter->drawPixmap(offset, picture);
    }
    painter->restore();
  }
 private:
  theme::Elevation level_;
  QPointF from_;
  qreal fromScale_ = 1.0;
  qreal radius_;
  motion::SpringAnimation animation_;
  qreal progress_ = 1;
};

// What is left of a surface on its way out: its picture, which the surface
// effect moves and fades, then deletes. It never takes a click or focus.
class SurfaceGhost final : public QWidget {
 public:
  SurfaceGhost(QWidget* parent, const QRect& geometry, const QPixmap& picture) : QWidget(parent), picture_(picture) {
    setObjectName(QStringLiteral("surfaceGhost"));
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    setGeometry(geometry);
  }
 protected:
  void paintEvent(QPaintEvent*) override { QPainter(this).drawPixmap(rect(), picture_); }
 private:
  QPixmap picture_;
};

// What a surface paints of itself, on a clear picture. grab() would first fill
// its rectangle with the palette's window colour, so a see-through part (a
// select's shadow margin, the dimming over the window) would leave as an
// opaque slab.
QPixmap surfacePicture(QWidget* widget) {
  const qreal ratio = widget->devicePixelRatioF();
  QPixmap picture((QSizeF(widget->size()) * ratio).toSize());
  picture.setDevicePixelRatio(ratio);
  picture.fill(Qt::transparent);
  widget->render(&picture, QPoint(), QRegion(), QWidget::DrawChildren);
  return picture;
}

SurfaceGhost* spawnSurfaceGhost(QWidget* widget, QWidget* host, const QRect& geometry,
                                QPointF to, theme::Elevation level, qreal toScale,
                                bool stackUnderSource) {
  // The picture is the surface alone; the ghost draws its own shadow.
  QGraphicsEffect* own = widget->graphicsEffect();
  const bool ownEnabled = own && own->isEnabled();
  if (own) own->setEnabled(false);
  const QPixmap picture = surfacePicture(widget);
  if (own) own->setEnabled(ownEnabled);
  auto* ghost = new SurfaceGhost(host, geometry, picture);
  auto* effect = new SurfaceEffect(ghost, level, to, toScale, false, cardRadius(widget));
  ghost->setGraphicsEffect(effect);
  if (stackUnderSource) ghost->stackUnder(widget);
  ghost->show();
  if (!stackUnderSource) ghost->raise();
  QObject::connect(effect->animation(), &QVariantAnimation::finished, ghost, &QObject::deleteLater);
  effect->play(1.0, 0.0);
  return ghost;
}



// A vertical hairline the height of the widget: one device pixel wide at
// any scale, filled on exactly one whole device pixel column. A style sheet
// background on a 1px widget is 1.5 device pixels at 150 % and comes out 2
// wide; and a 1px widget can hold no whole device pixel at all (at 150 % a
// widget on an even logical x covers 1.5 device pixels, the pixel a line
// snapped to its middle lands on is clipped away, and nothing shows). So the
// widget is kLineRoom wide, the line sits kLineX in (where a 1px rule's
// middle was), and the column it is filled on is the device pixel holding
// that x, moved if need be to one the widget covers whole, which a widget
// at least two logical pixels wide always has.
class VerticalHairline final : public QWidget {
 public:
  static constexpr int kLineRoom = 2;
  static constexpr qreal kLineX = 0.5;
  using QWidget::QWidget;
 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    const QTransform& t = painter.deviceTransform();
    if (t.type() > QTransform::TxScale || !t.isInvertible() || t.m11() <= 0 || t.m22() <= 0) {
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(QPen(theme::border(), theme::hairlineWidth(painter), Qt::SolidLine, Qt::FlatCap));
      painter.drawLine(theme::snapLineToDevice(painter, QLineF(kLineX, 0, kLineX, height())));
      return;
    }
    constexpr qreal e = 0.01;
    const QRectF box = t.mapRect(QRectF(rect()));
    const qreal first = std::ceil(box.left() - e), last = std::floor(box.right() + e) - 1;
    qreal column = std::floor(t.map(QPointF(kLineX, 0)).x() + e);
    if (first <= last) column = qBound(first, column, last);
    const QRectF band(QPointF(column, std::round(box.top())), QPointF(column + 1, std::round(box.bottom())));
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.fillRect(t.inverted().mapRect(band), theme::border());
  }
};

class CentredToolButton final : public QToolButton {
 public:
  using QToolButton::QToolButton;
 protected:
  void paintEvent(QPaintEvent*) override {
    QStyleOptionToolButton option; initStyleOption(&option);
    option.state &= ~QStyle::State_HasFocus; // keep real keyboard focus, without its visual outline
    const QIcon contentIcon = option.icon; const QString label = option.text;
    option.icon = QIcon(); option.text.clear();
    QStylePainter painter(this); painter.drawComplexControl(QStyle::CC_ToolButton, option);
    painter.setFont(option.font);
    const int textWidth = QFontMetrics(option.font).horizontalAdvance(label);
    const int iconWidth = contentIcon.isNull() ? 0 : iconSize().width();
    const int gap = iconWidth && !label.isEmpty() ? theme::kSpaceXs : 0;
    const int left = (width() - iconWidth - gap - textWidth) / 2;
    if (iconWidth) contentIcon.paint(&painter, QRect(left, (height() - iconSize().height()) / 2,
                                                   iconWidth, iconSize().height()), Qt::AlignCenter,
                                      isEnabled() ? QIcon::Normal : QIcon::Disabled);
    const QColor colour = !isEnabled() ? theme::disabled()
        : property("primary").toBool() ? theme::surface()
        : underMouse() ? theme::text() : theme::muted();
    painter.setPen(colour);
    painter.drawText(QRect(left + iconWidth + gap, 0, textWidth, height()), Qt::AlignCenter, label);
  }
};

QString scrollAreaStyle(bool zeroBorder = false) {
  return QStringLiteral(
             "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent;%1 }"
             "QScrollBar::up-arrow:vertical, QScrollBar::down-arrow:vertical { width: 0; height: 0; background: transparent; }"
             "QScrollArea::corner { background: transparent; border: 0; }")
             .arg(zeroBorder ? QStringLiteral(" border: 0;") : QString()) +
         theme::verticalScrollBarCss(true);
}

// Renders the stroke SVG at the exact device size each time Qt asks, so an
// icon drawn at 16 px on a 125% or 150% display is rasterised once at that
// size instead of being resampled from a fixed 2x bitmap.
class StrokeIconEngine final : public QIconEngine {
 public:
  explicit StrokeIconEngine(QByteArray svg) : svg_(std::move(svg)) {}

  void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override {
    const qreal scale = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
    painter->drawPixmap(rect, scaledPixmap(rect.size(), mode, state, scale));
  }

  QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
    return scaledPixmap(size, mode, state, 1.0);
  }

  // File-tree rows repaint often, so each (size, scale, mode) is rendered once.
  QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State, qreal scale) override {
    const QSize device = (QSizeF(size) * scale).toSize();
    if (device.isEmpty()) return {};
    const QString key = QStringLiteral("%1x%2@%3/%4").arg(size.width()).arg(size.height()).arg(scale).arg(int(mode));
    if (const auto it = cache_.constFind(key); it != cache_.constEnd()) return *it;
    QPixmap pixmap(device);
    pixmap.fill(Qt::transparent);
    {
      QSvgRenderer renderer(svg_);
      QPainter painter(&pixmap);
      painter.setRenderHint(QPainter::Antialiasing, true);
      renderer.render(&painter, QRectF(QPointF(0, 0), QSizeF(device)));
    }
    pixmap.setDevicePixelRatio(scale);
    if (mode == QIcon::Disabled) {
      QStyleOption option;
      pixmap = QApplication::style()->generatedIconPixmap(QIcon::Disabled, pixmap, &option);
    }
    if (cache_.size() >= 8) cache_.clear();
    cache_.insert(key, pixmap);
    return pixmap;
  }

  QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }
  QIconEngine* clone() const override { return new StrokeIconEngine(svg_); }
  QString key() const override { return QStringLiteral("vellora-stroke"); }

 private:
  QByteArray svg_;
  QHash<QString, QPixmap> cache_;
};

// "查找 (Ctrl+F)": a tooltip with the action's current shortcut, if any.
QString withShortcut(const QString& text, shortcuts::Action action) {
  const QKeySequence sequence = shortcuts::sequence(action);
  if (sequence.isEmpty()) return text;
  return QStringLiteral("%1 (%2)").arg(text, sequence.toString(QKeySequence::NativeText));
}

// QPushButton otherwise clips long outline labels without CSS text-overflow.
class ElidedOutlineButton final : public QPushButton {
 public:
  ElidedOutlineButton(const QString& text, int level, QWidget* parent)
      : QPushButton(text, parent), inset_(outlineIndent(level)) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setFixedHeight(32);
    setMinimumWidth(0);
  }
 protected:
  void paintEvent(QPaintEvent*) override {
    QStyleOptionButton option;
    initStyleOption(&option);
    // QStyleSheetStyle performs its own push-button text layout. Passing an
    // already-elided label through it can clip the ellipsis a second time.
    // Paint the chrome through the style, then lay out the label exactly once.
    option.text.clear();
    QStylePainter painter(this);
    painter.drawControl(QStyle::CE_PushButton, option);
    const QRect labelRect = rect().adjusted(inset_, 0, -8, 0);
    painter.save();
    painter.setClipRect(labelRect);
    painter.setPen(isEnabled() ? theme::text() : theme::faint());
    painter.drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter,
                     fontMetrics().elidedText(text(), Qt::ElideRight, qMax(0, labelRect.width())));
    painter.restore();
    if (property("currentHeading").toBool()) {
      painter.setPen(Qt::NoPen);
      painter.setBrush(theme::muted());
      painter.drawRoundedRect(QRectF(0, 8, 2, height() - 16), 1, 1);
    }
  }
 private:
  int inset_;
};

/// In-window modal backdrop: the stylesheet dims the whole app with 24% ink
/// rather than opening a separate OS window.
class Scrim : public QWidget {
 public:
  explicit Scrim(QWidget* parent) : QWidget(parent), fade_(this, motion::kSettle) {
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::ArrowCursor);
    if (parent) parent->installEventFilter(this);
    theme::onColorSchemeChanged(this, [this] { update(); });
    // The dimming comes up with the dialog.
    connect(&fade_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) { dim_ = value.toReal(); update(); });
  }

  std::function<void()> onDismiss;

  // On its way out: the dimming fades off the window at the surface pace,
  // taking no clicks, keys or focus, then goes. The window under it is drawn
  // live the whole time.
  // Whether it is fading out (leave()), and how dim it is now.
  bool leaving() const { return leaving_; }
  qreal dim() const { return dim_; }
  // Comes up from `dim` instead of clear: it takes over from a dimming that
  // was still fading out, so a dialog right after another never flashes.
  void continueFrom(qreal dim) { startDim_ = qBound<qreal>(0, dim, 1); }

  void leave() {
    leaving_ = true;
    onDismiss = {};
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);
    if (hasFocus()) clearFocus();
    connect(&fade_, &QVariantAnimation::finished, this, &QObject::deleteLater);
    // From how dim it is now, still coming up or not.
    if (fade_.state() != QAbstractAnimation::Running) fade_.setValueNow(dim_);
    fade_.animateTo(0.0, motion::kSettleExit);
  }

  // While leaving: stays as dim as it is now for `graceMs` (a dialog that
  // opens meanwhile takes it over), then fades out from there.
  void hold(int graceMs) {
    if (!leaving_) return;
    fade_.stop();
    dim_ = qMax(dim_, fade_.startValue().toReal());
    update();
    holding_ = true;
    QTimer::singleShot(qMax(0, graceMs), this, [this] {
      if (!holding_) return;
      holding_ = false;
      fade_.setValueNow(dim_);
      fade_.animateTo(0.0, motion::kSettleExit);
    });
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
      setGeometry(parentWidget()->rect());
      for (auto* dialog : findChildren<ModalCard*>(QString(), Qt::FindDirectChildrenOnly)) {
        dialog->fitToParent();
      }
    }
    return QWidget::eventFilter(watched, event);
  }
  void showEvent(QShowEvent* event) override {
    QWidget::showEvent(event);
    dim_ = 1;
    if (surfaceMotionEnabled() && startDim_ < 1) {
      dim_ = startDim_;
      fade_.animate(startDim_, 1.0);
    }
  }
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setOpacity(dim_);
    painter.fillRect(rect(), theme::scrim());
  }

  void mousePressEvent(QMouseEvent* event) override {
    // A label or blank part of a card may ignore the press and propagate it.
    // Only an actual press outside every card is a backdrop dismissal.
    for (auto* dialog : findChildren<ModalCard*>(QString(), Qt::FindDirectChildrenOnly)) {
      if (dialog->isVisible() && dialog->geometry().contains(event->position().toPoint())) {
        event->accept(); return;
      }
    }
    if (onDismiss) onDismiss();
    event->accept();
  }

  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Escape && onDismiss) onDismiss();
  }

 private:
  motion::SpringAnimation fade_;
  qreal dim_ = 1;
  qreal startDim_ = 0;
  bool leaving_ = false;
  bool holding_ = false;
};

}  // namespace

// Native focus/action targets share the existing custom-painted surface. They
// deliberately paint nothing, so accessibility adds no focus outline or layout.
class SegmentButton final : public QPushButton {
 public:
  using QPushButton::QPushButton;
 protected:
  void paintEvent(QPaintEvent*) override {}
  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
        event->key() == Qt::Key_Home || event->key() == Qt::Key_End) {
      QApplication::sendEvent(parentWidget(), event);
      return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      click(); event->accept(); return;
    }
    QPushButton::keyPressEvent(event);
  }
};

// ---------------------------------------------------------------- SegmentedControl

SegmentedControl::SegmentedControl(QWidget* parent) : QWidget(parent) {
  setAccessibleName(ui::tr("查看方式"));
  setFixedSize(preferredSize_);
  setCursor(Qt::PointingHandCursor);
  setAttribute(Qt::WA_Hover, true);
  setMouseTracking(true);
  setFocusPolicy(Qt::NoFocus);
  for (int index = 0; index < labels_.size(); ++index) {
    auto* button = new SegmentButton(labels_[index], this);
    button->setAccessibleName(labels_[index]);
    button->setCheckable(true);
    button->setAutoExclusive(true);
    button->setChecked(index == current_);
    button->setFocusPolicy(Qt::StrongFocus);
    button->setGeometry(segmentRect(index));
    button->setCursor(Qt::PointingHandCursor);
    segments_.append(button);
    connect(button, &QPushButton::clicked, this, [this, index] { setCurrent(index); });
  }
  setFocusProxy(segments_[current_]);
  // The thumb slides on a spring: a second switch before it lands turns it
  // round from where it is, at the speed it has.
  animation_ = new motion::SpringAnimation(this, motion::kSnap);
  animation_->setObjectName(QStringLiteral("segmentThumbMotion"));
  connect(animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) { setSlider(value.toReal()); });
  theme::onColorSchemeChanged(this, [this] { update(); });
}

QSize SegmentedControl::sizeHint() const { return preferredSize_; }

QRect SegmentedControl::segmentRect(int index) const {
  // 1px track padding, then equal segments: for the toolbar switch the
  // stylesheet's 56px button plus the 1px inset on each side.
  const int width = (this->width() - 2) / qMax(1, int(labels_.size()));
  return QRect(1 + index * width, 1, width, height() - 2);
}

void SegmentedControl::setCurrent(int index, bool animate) {
  index = qBound(0, index, labels_.size() - 1);
  if (index == current_ && animation_->state() != QAbstractAnimation::Running) return;
  const bool changed = current_ != index;
  current_ = index;
  const bool hadFocus = std::any_of(segments_.cbegin(), segments_.cend(), [](QPushButton* button) { return button->hasFocus(); });
  for (int i = 0; i < segments_.size(); ++i) segments_[i]->setChecked(i == index);
  setFocusProxy(segments_[index]);
  if (hadFocus) segments_[index]->setFocus();
  if (animate) {
    if (animation_->state() != QAbstractAnimation::Running) animation_->setValueNow(slider_);
    animation_->animateTo(index);
  } else {
    animation_->setValueNow(index);
    slider_ = index;
    update();
  }
  if (changed) emit currentChanged(index);
}

void SegmentedControl::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  for (int i = 0; i < segments_.size(); ++i) segments_[i]->setGeometry(segmentRect(i));
  // The thumb is placed by segment, so a resize part way leaves it sliding.
  if (animation_->state() != QAbstractAnimation::Running) {
    animation_->setValueNow(current_);
    slider_ = current_;
  }
  update();
}

void SegmentedControl::enterEvent(QEnterEvent* event) {
  QWidget::enterEvent(event);
  hovered_ = -1;
}

void SegmentedControl::leaveEvent(QEvent* event) {
  hovered_ = -1;
  update();
  QWidget::leaveEvent(event);
}

void SegmentedControl::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton) {
    for (int index = 0; index < labels_.size(); ++index) {
      if (segmentRect(index).contains(event->pos())) setCurrent(index);
    }
  }
  QWidget::mouseReleaseEvent(event);
}

void SegmentedControl::mouseMoveEvent(QMouseEvent* event) {
  hovered_ = labels_.size() - 1;
  for (int index = 0; index < labels_.size() - 1; ++index) {
    if (event->pos().x() < segmentRect(index).right() + 1) { hovered_ = index; break; }
  }
  update();
  QWidget::mouseMoveEvent(event);
}

void SegmentedControl::keyPressEvent(QKeyEvent* event) {
  // With two segments Left/Right pick the first/last and Space toggles.
  const int last = labels_.size() - 1;
  if (event->key() == Qt::Key_Home) setCurrent(0);
  else if (event->key() == Qt::Key_End) setCurrent(last);
  else if (event->key() == Qt::Key_Left) setCurrent(qMax(0, current_ - 1));
  else if (event->key() == Qt::Key_Right) setCurrent(qMin(last, current_ + 1));
  else if (event->key() == Qt::Key_Space) setCurrent((current_ + 1) % labels_.size());
  else { QWidget::keyPressEvent(event); return; }
  event->accept();
}

void SegmentedControl::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  if (!isEnabled()) painter.setOpacity(0.4);
  painter.setRenderHint(QPainter::Antialiasing, true);

  // The CDS pill: a rounded-full track with 1 px padding, and a thumb in the
  // popover surface with a hairline, no shadow.
  painter.setPen(Qt::NoPen);
  painter.setBrush(theme::segmentedTrack());
  const qreal trackRadius = height() / 2.0;
  painter.drawRoundedRect(QRectF(0, 0, width(), height()), trackRadius, trackRadius);

  QRectF thumb = segmentRect(0);
  thumb.translate(slider_ * thumb.width(), 0);
  const qreal thumbRadius = thumb.height() / 2.0;
  painter.setBrush(theme::segmentedThumb());
  painter.drawRoundedRect(thumb, thumbRadius, thumbRadius);
  theme::paintHairline(painter, thumb, theme::HairlineAll, thumbRadius);


  for (int i = 0; i < labels_.size(); ++i) {
    const bool active = i == current_;
    painter.setFont(theme::uiFont(12, active ? QFont::Medium : QFont::Normal));
    painter.setPen(active || hovered_ == i ? theme::text() : theme::muted());
    painter.drawText(segmentRect(i), Qt::AlignCenter, labels_.at(i));
  }

}

// ---------------------------------------------------------------- SearchPanel

SearchPanel::SearchPanel(QWidget* parent) : QFrame(parent) {
  setObjectName("searchPanel");
  setAttribute(Qt::WA_StyledBackground, true);

  auto* outer = zeroLayout<QVBoxLayout>(this);

  auto smallButton = [](QWidget* host, const QString& name = QString(), bool tooltip = true) {
    auto* button = makeIconButton(host, name, theme::compactControlHeight(), theme::iconSize(), tooltip);
    button->setAutoRaise(true);
    return button;
  };
  auto makeInputRow = [&](const char* objectName, const QString& placeholder,
                          QWidget*& rowOut, QHBoxLayout*& rowLayoutOut, QLineEdit*& inputOut) {
    rowOut = new QWidget(this);
    rowOut->setFixedHeight(40);
    if (objectName) {
      rowOut->setObjectName(QLatin1String(objectName));
      rowOut->setAttribute(Qt::WA_StyledBackground, true);
    }
    rowLayoutOut = new QHBoxLayout(rowOut);
    rowLayoutOut->setContentsMargins(theme::kSpaceSm, 0, theme::kSpaceSm, 0);
    rowLayoutOut->setSpacing(theme::kSpaceXs);
    auto* prefix = new QWidget(rowOut);
    prefix->setFixedWidth(52);
    rowLayoutOut->addWidget(prefix);
    inputOut = new QLineEdit(rowOut);
    inputOut->setPlaceholderText(placeholder);
    inputOut->setFixedHeight(40);
    inputOut->setMinimumWidth(0);
    rowLayoutOut->addWidget(inputOut, 1);
    outer->addWidget(rowOut);
    return prefix;
  };

  QWidget* fieldRow = nullptr;
  QHBoxLayout* fieldLayout = nullptr;
  auto* prefix = makeInputRow(nullptr, ui::tr("查找"), fieldRow, fieldLayout, query_);
  auto* prefixLayout = zeroLayout<QHBoxLayout>(prefix, theme::kSpaceXs);
  replaceToggle_ = smallButton(prefix, ui::tr("展开替换"), false);
  refreshShortcutHints();
  prefixLayout->addWidget(replaceToggle_);
  setTabOrder(replaceToggle_, query_);  // Tab reaches the toggle before the field
  // The magnifier sits directly over the down arrow below (24px column).
  searchIcon_ = new QLabel(prefix);
  searchIcon_->setObjectName(QStringLiteral("searchIcon"));
  searchIcon_->setFixedWidth(theme::compactControlHeight());
  searchIcon_->setAlignment(Qt::AlignCenter);
  prefixLayout->addWidget(searchIcon_);
  closeButton_ = smallButton(fieldRow, ui::tr("关闭查找"), false);
  fieldLayout->addWidget(closeButton_);

  // Replacement row: 40px, icon aligned under the search icon in the prefix column.
  QHBoxLayout* replaceLayout = nullptr;
  auto* replacePrefix = makeInputRow("replacementRow", ui::tr("替换为"), replaceRow_, replaceLayout, replacement_);
  auto* replacePrefixLayout = new QHBoxLayout(replacePrefix);
  replacePrefixLayout->setContentsMargins(0, 0, theme::kSpaceXs, 0);
  replacePrefixLayout->addStretch(1);
  replaceIcon_ = new QLabel(replacePrefix);
  replacePrefixLayout->addWidget(replaceIcon_);
  auto* tail = new QWidget(replaceRow_);
  tail->setFixedWidth(theme::compactControlHeight());
  replaceLayout->addWidget(tail);

  // Navigation row: 32px, 1px inset top rule, actions left, count right.
  navRow_ = new QWidget(this);
  navRow_->setFixedHeight(theme::controlHeight());
  navRow_->setObjectName("navigationRow");
  navRow_->setAttribute(Qt::WA_StyledBackground, true);
  auto* navLayout = new QHBoxLayout(navRow_);
  // The arrows sit in the exact same 24px columns as the chevron and magnifier above.
  navLayout->setContentsMargins(theme::kSpaceSm, theme::kSpaceXs, theme::kSpaceMd, theme::kSpaceXs);
  navLayout->setSpacing(theme::kSpaceXs);

  auto* previous = previous_ = smallButton(navRow_, ui::tr("上一个匹配项"));
  navLayout->addWidget(previous);

  auto* next = next_ = smallButton(navRow_, ui::tr("下一个匹配项"));
  navLayout->addWidget(next);

  replaceOne_ = new QToolButton(navRow_);
  replaceOne_->setText(ui::tr("替换"));
  replaceAll_ = new QToolButton(navRow_);
  replaceAll_->setText(ui::trShort("全部替换"));
  if (replaceAll_->text() != ui::tr("全部替换")) replaceAll_->setToolTip(ui::tr("全部替换"));
  // A short hairline keeps the text actions apart from the count beside them.
  replaceRule_ = new VerticalHairline(navRow_);
  replaceRule_->setObjectName(QStringLiteral("replaceActionRule"));
  replaceRule_->setFixedSize(VerticalHairline::kLineRoom, theme::kSpaceLg);
  replaceRule_->hide();
  navLayout->addWidget(replaceRule_);
  navLayout->addSpacing(theme::kSpaceXs - VerticalHairline::kLineRoom);
  for (QToolButton* button : {replaceOne_, replaceAll_}) {
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(theme::compactControlHeight());
    button->hide();
    navLayout->addWidget(button);
  }

  counter_ = new QLabel(navRow_);
  counter_->setContentsMargins(theme::kSpaceXs, 0, 0, 0);
  counter_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  navLayout->insertWidget(2, counter_);
  outer->addWidget(navRow_);
  // The replace result ("已替换 2 处") sits in the action row, ahead of the
  // hairline, rather than on a line of its own.
  feedback_ = new QLabel(navRow_);
  feedback_->setTextFormat(Qt::PlainText);
  feedback_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  feedback_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  feedback_->hide();
  navLayout->insertWidget(navLayout->indexOf(replaceRule_), feedback_, 100);

  replaceRow_->hide();
  navRow_->hide();
  // Keep a single graphics effect on the panel. Nested effects can leave child
  // rows permanently blank in the Windows backing-store composition path.
  auto makeRowAnimation = [this](const char* name, QWidget* row, auto onFinish) {
    auto* anim = new motion::SpringAnimation(this, motion::kReflow, motion::kPixelEpsilon);
    anim->setObjectName(QString::fromLatin1(name));
    connect(anim, &QVariantAnimation::valueChanged, this, [this, row](const QVariant& value) {
      row->setFixedHeight(qRound(value.toReal()));
      adjustSize();
    });
    connect(anim, &QVariantAnimation::finished, this, [this, onFinish] {
      onFinish();
      adjustSize();
    });
    return anim;
  };
  navigationAnimation_ = makeRowAnimation("searchNavigationAnimation", navRow_, [this] {
    if (navigationAnimation_->endValue().toInt() == 0) navRow_->hide();
  });
  replacementAnimation_ = makeRowAnimation("searchReplacementAnimation", replaceRow_, [this] {
    replaceRow_->setVisible(replaceMode_);
  });

  connect(query_, &QLineEdit::textChanged, this, [this](const QString& text) {
    setNavigationVisible(!text.trimmed().isEmpty() || replaceMode_);
    setFeedback(QString());
    setCounter(0, 0);
    emit queryChanged(text);
    adjustSize();
  });
  connect(query_, &QLineEdit::returnPressed, this, [this] {
    if (composing_ || count_ == 0) return;
    emit navigateRequested((QApplication::keyboardModifiers() & Qt::ShiftModifier) ? -1 : 1);
  });
  query_->installEventFilter(this);
  replacement_->installEventFilter(this);
  query_->setAccessibleName(ui::tr("搜索当前文档"));
  replacement_->setAccessibleName(ui::tr("替换为"));
  connect(replacement_, &QLineEdit::textChanged, this, [this] { setFeedback(QString()); });
  connect(replacement_, &QLineEdit::returnPressed, this, [this] {
    if (!composing_ && replaceOne_->isEnabled()) emit replaceRequested();
  });
  setCounter(0, 0);
  connect(previous, &QToolButton::clicked, this, [this] { emit navigateRequested(-1); });
  connect(next, &QToolButton::clicked, this, [this] { emit navigateRequested(1); });
  connect(closeButton_, &QToolButton::clicked, this, [this] { emit closed(); });
  connect(replaceOne_, &QToolButton::clicked, this, [this] { emit replaceRequested(); });
  connect(replaceAll_, &QToolButton::clicked, this, [this] { emit replaceAllRequested(); });
  connect(replaceToggle_, &QToolButton::clicked, this, [this] {
    emit replaceToggled(!replaceMode_);
  });

  // In from just above, under the bar's search button.
  setProperty("velloraCardRadius", theme::radiusInput());
  setGraphicsEffect(new SurfaceEffect(this, theme::Elevation::Card, QPointF(0, -4), 1.0));
  hairline::set(this, theme::HairlineAll, theme::radiusInput());
  hairline::set(replaceRow_, theme::HairlineTop);
  hairline::set(navRow_, theme::HairlineTop);

  setFixedWidth(theme::searchWidth());
  applyTheme();
  theme::onColorSchemeChanged(this, &SearchPanel::applyTheme);
  hide();
}

void SearchPanel::applyTheme() {
  const QString hoverCss = theme::rgbaCss(theme::hover());
  setStyleSheet(QStringLiteral(
                    "#searchPanel { background: %1; border: 1px solid transparent; border-radius: %6px; }"
                    "#replacementRow, #navigationRow { background: transparent; border-top: 1px solid transparent; }"
                    "QLineEdit { border: 0; background: transparent; font-size: 14px; color: %3;"
                    "  selection-background-color: %4; selection-color: %5; padding: 0; }"
                    "QLineEdit:focus { outline: 0; }")
                    .arg(theme::raised().name(), theme::text().name(),
                         theme::selectionBg().name(), theme::selectionText().name())
                    .arg(theme::radiusInput()));

  const QPalette sel = theme::selectionPalette(palette());
  setPalette(sel);
  QPalette inputPalette = sel;
  inputPalette.setColor(QPalette::Text, theme::text());
  inputPalette.setColor(QPalette::PlaceholderText, theme::faintText());
  query_->setPalette(inputPalette);
  replacement_->setPalette(inputPalette);

  const QString smallCss = chromeGhostButtonStyle(QStringLiteral("QToolButton"), theme::radiusRow());
  for (QToolButton* button : {replaceToggle_, closeButton_, previous_, next_}) {
    button->setStyleSheet(smallCss);
  }

  updateReplaceToggleIcon();
  searchIcon_->setPixmap(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kSearch)).pixmap(16, 16));
  closeButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kClose)));
  replaceIcon_->setPixmap(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kReplace)).pixmap(16, 16));
  previous_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kArrowUp)));
  next_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kArrowDown)));

  // Quiet text actions: no fill until hovered, like the icon buttons beside them.
  const QString actionCss = QStringLiteral(
      "QToolButton { border: 0; border-radius: %1px;"
      "  padding: 0 8px; color: %2; background: transparent; font-size: 13px; }"
      "QToolButton:hover:enabled { background: %3; color: %4; }"
      "QToolButton:disabled { color: %5; }"
      "QToolButton:focus { outline: 0; }")
      .arg(theme::radiusRow())
      .arg(theme::muted().name(), hoverCss, theme::text().name(), theme::disabled().name());
  replaceOne_->setStyleSheet(actionCss);
  replaceAll_->setStyleSheet(actionCss);
  replaceRule_->update();

  counter_->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(theme::muted().name()));
  feedback_->setStyleSheet(QStringLiteral("color: %1; font-size: 12px; padding: 0 8px 0 0;").arg(theme::muted().name()));
  update();
}

bool SearchPanel::hasNavigation() const { return !query_->text().trimmed().isEmpty() || replaceMode_; }

void SearchPanel::updateReplaceToggleIcon() {
  replaceToggle_->setIcon(chromeStrokeIcon(
      QString::fromLatin1(replaceMode_ ? chrome_icons::kChevronDown : chrome_icons::kChevronRight)));
}

void SearchPanel::animateRow(QWidget* row, motion::SpringAnimation* animation, bool visible, int openHeight) {
  const int target = visible ? openHeight : 0;
  if (isVisible() && animation->state() == QAbstractAnimation::Running && animation->endValue().toInt() == target) return;
  const bool running = animation->state() == QAbstractAnimation::Running;
  const int start = row->isHidden() ? 0 : row->height();
  if (!isVisible() || !surfaceMotionEnabled() || (!running && start == target)) {
    animation->setValueNow(target);
    row->setFixedHeight(target);
    row->setVisible(visible);
    adjustSize();
    return;
  }
  // Turned round part way: on from the height and speed it has.
  if (!running) animation->setValueNow(start);
  row->show();
  animation->animateTo(target, visible ? motion::kReflow : motion::kReflowExit);
}

void SearchPanel::setNavigationVisible(bool visible) {
  animateRow(navRow_, navigationAnimation_, visible, 32);
}

void SearchPanel::openWith(bool replaceMode, const QString& selection) {
  setReplaceVisible(replaceMode);
  show();
  raise();
  if (!selection.isEmpty()) query_->setText(selection);
  setNavigationVisible(hasNavigation());
  auto* input = replaceMode && !query_->text().trimmed().isEmpty() ? replacement_ : query_;
  input->setFocus();
  if (input == query_) input->selectAll();
  adjustSize();
}

void SearchPanel::closePanel() {
  // Back up the way it came.
  leaveSurface(this, QPointF(0, -4), theme::Elevation::Card);
  hide();
  composing_ = false;
  syncActionButtons();
  setFeedback(QString());
  animateRow(replaceRow_, replacementAnimation_, replaceMode_, 40);
  setNavigationVisible(hasNavigation());
}

QString SearchPanel::query() const { return query_->text(); }
QString SearchPanel::replacement() const { return replacement_->text(); }

void SearchPanel::setFeedback(const QString& text) {
  feedback_->setText(text);
  feedback_->setToolTip(text);
  feedback_->setVisible(!text.isEmpty());
  adjustSize();
}

void SearchPanel::syncActionButtons() {
  previous_->setEnabled(count_ > 0 && !composing_);
  next_->setEnabled(count_ > 0 && !composing_);
  replaceOne_->setEnabled(count_ > 0 && current_ > 0 && !composing_);
  replaceAll_->setEnabled(count_ > 0 && !composing_);
}

void SearchPanel::setCounter(int current, int total) {
  current_ = qMax(0, current);
  count_ = qMax(0, total);
  syncActionButtons();

  counter_->setText(total > 0 ? QStringLiteral("%1 / %2").arg(current).arg(total)
                              : QStringLiteral("0 / 0"));
}

void SearchPanel::refreshShortcutHints() {
  const QString label = replaceMode_ ? ui::tr("收起替换") : ui::tr("展开替换");
  replaceToggle_->setAccessibleName(label);
  replaceToggle_->setToolTip(withShortcut(label, shortcuts::Action::Replace));
}

void SearchPanel::setReplaceVisible(bool visible) {
  // Never hide the IME target mid-composition or move focus on animation ticks.
  if (!visible && composing_) return;
  if (!visible && replacement_->hasFocus()) query_->setFocus(Qt::OtherFocusReason);
  replaceMode_ = visible;
  if (!visible) setFeedback(QString());
  refreshShortcutHints();
  setNavigationVisible(hasNavigation());
  animateRow(replaceRow_, replacementAnimation_, visible, 40);
  replaceOne_->setVisible(visible);
  replaceAll_->setVisible(visible);
  replaceRule_->setVisible(visible);
  updateReplaceToggleIcon();
  adjustSize();
}

bool SearchPanel::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::InputMethod) {
    composing_ = !static_cast<QInputMethodEvent*>(event)->preeditString().isEmpty();
    syncActionButtons();
  }
  if (event->type() == QEvent::KeyPress &&
      static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
    if (!composing_) emit closed();
    return true;
  }
  return QFrame::eventFilter(watched, event);
}

void SearchPanel::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && !composing_) {
    emit closed();
    return;
  }
  QFrame::keyPressEvent(event);
}

// ---------------------------------------------------------------- OutlinePanel

OutlinePanel::OutlinePanel(QWidget* parent) : QFrame(parent) {
  setObjectName("outlinePanel");
  setAttribute(Qt::WA_StyledBackground, true);
  setFixedWidth(232);

  auto* layout = new QVBoxLayout(this);
  // Keep the scroll track at the panel's inside edge. Text/header padding is
  // separate from the scroll area's geometry; the bottom inset clears corners.
  layout->setContentsMargins(theme::kSpaceSm, theme::kSpaceSm, 0, theme::kSpaceMd);
  layout->setSpacing(theme::kSpaceXs);

  auto* header = new QWidget(this);
  header->setFixedHeight(theme::controlHeight());
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(theme::kSpaceSm, 0, theme::kSpaceMd, 0);
  titleLabel_ = new QLabel(ui::tr("目录"), header);
  headerLayout->addWidget(titleLabel_);
  headerLayout->addStretch(1);
  closeButton_ = makeIconButton(header, ui::tr("关闭目录"), theme::compactControlHeight(), theme::iconSize());
  connect(closeButton_, &QToolButton::clicked, this, &OutlinePanel::closeRequested);
  headerLayout->addWidget(closeButton_);
  layout->addWidget(header);

  scroll_ = makeVerticalScrollArea(this);
  auto* contents = new QWidget(scroll_);
  list_ = new QVBoxLayout(contents);
  list_->setContentsMargins(0, 0, 8, 0);
  list_->setSpacing(0);
  list_->setAlignment(Qt::AlignTop);
  scroll_->setWidget(contents);
  layout->addWidget(scroll_, 1);

  applyTheme();
  theme::onColorSchemeChanged(this, &OutlinePanel::applyTheme);
}

void OutlinePanel::applyTheme() {
  const QString hoverCss = theme::rgbaCss(theme::hover());
  const QString panelRule = applySidebarPanelChrome(this, "outlinePanel", floating_, embedded_);
  setStyleSheet(panelRule + QStringLiteral(
      "QPushButton { border: 0; border-radius: %4px; text-align: left;"
      "  padding: 0 8px; height: 32px; font-size: 13px; color: %1; background: transparent; }"
      "QPushButton:hover { background: %2; }"
      "QPushButton:focus { outline: 0; }"
      "QLabel#outlineEmpty { color: %3; font-size: 13px; padding: 8px 12px; }")
      .arg(theme::text().name(), hoverCss, theme::muted().name())
      .arg(theme::radiusRow()));
  titleLabel_->setStyleSheet(QStringLiteral("color: %1; font-size: 12px; font-weight: 500;").arg(theme::muted().name()));
  closeButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kClose), theme::muted()));
  closeButton_->setStyleSheet(chromeGhostButtonStyle(QStringLiteral("QToolButton"), theme::radiusRow()));
  scroll_->setStyleSheet(scrollAreaStyle(false));
  applyCurrentHeadingStyle();
  update();
}

void OutlinePanel::applyCurrentHeadingStyle() {
  const QString activeBg = theme::rgbaCss(theme::pressed());
  for (int i = 0; i < items_.size(); ++i) {
    items_.at(i)->setProperty("currentHeading", i == current_);
    items_.at(i)->setStyleSheet(QStringLiteral("padding-left: %1px; %2")
                                    .arg(outlineIndent(levels_.at(i)))
                                    .arg(i == current_
                                             ? QStringLiteral("background: %1; font-weight: 500;").arg(activeBg)
                                             : QString()));
    items_.at(i)->update();
  }
}

void OutlinePanel::setFloating(bool floating) {
  if (floating_ == floating) return;
  floating_ = floating;
  setFixedWidth(floating ? 248 : 232);
  applyTheme();
  setGraphicsEffect(floating ? createSurfaceEffect(this, theme::Elevation::Card, QPointF(-12, 0)) : nullptr);
}

void OutlinePanel::setEmbedded(bool embedded) {
  if (embedded_ == embedded) return;
  embedded_ = embedded;
  // Inside the sidebar its tabs name the panel and close it.
  if (QWidget* header = closeButton_->parentWidget()) header->setVisible(!embedded);
  if (embedded) {
    setMinimumWidth(0);
    setMaximumWidth(QWIDGETSIZE_MAX);
  } else {
    setFixedWidth(floating_ ? 248 : 232);
  }
  if (auto* box = layout()) {
    box->setContentsMargins(embedded ? QMargins(0, 0, 0, 0)
                                     : QMargins(theme::kSpaceSm, theme::kSpaceSm, 0, theme::kSpaceMd));
  }
  applyTheme();
}

void OutlinePanel::setHeadings(const QJsonArray& headings) {
  while (auto* item = list_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  levels_.clear();
  items_.clear();
  current_ = -1;

  if (headings.isEmpty()) {
    auto* emptyLabel = new QLabel(ui::tr("没有标题"), this);
    emptyLabel->setObjectName(QStringLiteral("outlineEmpty"));
    list_->addWidget(emptyLabel);
    return;
  }

  for (int index = 0; index < headings.size(); ++index) {
    const QJsonObject heading = headings.at(index).toObject();
    const int level = heading.value("level").toInt(1);
    auto* item = new ElidedOutlineButton(heading.value("text").toString(), level, this);
    item->setCursor(Qt::PointingHandCursor);
    levels_.append(level);
    item->setToolTip(item->text());
    connect(item, &QPushButton::clicked, this, [this, index] { emit headingSelected(index); });
    list_->addWidget(item);
    items_.append(item);
  }
  applyCurrentHeadingStyle();
}

void OutlinePanel::setCurrentHeading(int index) {
  if (index == current_) return;
  current_ = index;
  applyCurrentHeadingStyle();
}

// ---------------------------------------------------------------- Toolbar

Toolbar::Toolbar(QWidget* parent) : QWidget(parent) {
  setFixedHeight(theme::toolbarHeight());
  setAttribute(Qt::WA_StyledBackground, true);

  openButton_ = new QToolButton(this);
  openButton_->setAccessibleName(ui::tr("打开文件"));
  openButton_->setText(ui::tr("打开"));
  openButton_->setIconSize(QSize(16, 16));
  openButton_->setFixedSize(64, 32);
  openButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  openButton_->setCursor(Qt::PointingHandCursor);
  connect(openButton_, &QToolButton::clicked, this, &Toolbar::openRequested);

  auto* identity = identity_ = new QWidget(this);

  nameLabel_ = new QLabel(QStringLiteral("Vellora"), identity);
  nameLabel_->setObjectName(QStringLiteral("documentNameLabel"));
  nameLabel_->setTextFormat(Qt::PlainText);
  nameLabel_->setAttribute(Qt::WA_Hover, true);
  nameLabel_->installEventFilter(this);
  statusLabel_ = new QLabel(ui::tr("未打开文件"), identity);
  statusLabel_->setObjectName(QStringLiteral("documentStatusLabel"));
  statusLabel_->setTextFormat(Qt::PlainText);
  statusLabel_->setAttribute(Qt::WA_Hover, true);
  statusLabel_->installEventFilter(this);
  // How many links in the folder point at this note; a click lists them.
  backlinksButton_ = new QToolButton(identity);
  backlinksButton_->setObjectName(QStringLiteral("backlinkCount"));
  backlinksButton_->setToolButtonStyle(Qt::ToolButtonTextOnly);
  backlinksButton_->setCursor(Qt::PointingHandCursor);
  backlinksButton_->setFocusPolicy(Qt::TabFocus);
  backlinksButton_->hide();
  connect(backlinksButton_, &QToolButton::clicked, this, &Toolbar::backlinksRequested);

  // The stylesheet centres the switch in the toolbar's middle grid column, so it
  // is positioned manually instead of being part of the flex row.
  mode_ = new SegmentedControl(this);
  connect(mode_, &SegmentedControl::currentChanged, this, &Toolbar::modeChanged);
  mode_->raise();

  saveButton_ = new CentredToolButton(this);
  saveButton_->setAccessibleName(ui::tr("保存"));
  saveButton_->setText(ui::tr("保存"));
  saveButton_->setIconSize(QSize(16, 16));
  saveButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  saveButton_->setCursor(Qt::PointingHandCursor);
  saveButton_->setFixedSize(72, theme::controlHeight());
  connect(saveButton_, &QToolButton::clicked, this, &Toolbar::saveRequested);

  auto makeToolbarButton = [this](const QString& name, bool checkable, void (Toolbar::*signal)()) {
    auto* button = makeIconButton(this, name, 32, 16, false);
    button->setCheckable(checkable);
    connect(button, &QToolButton::clicked, this, signal);
    return button;
  };
  searchButton_ = makeToolbarButton(ui::tr("查找"), true, &Toolbar::searchRequested);
  outlineButton_ = makeToolbarButton(ui::tr("侧边栏"), true, &Toolbar::sidebarRequested);
  settingsButton_ = makeToolbarButton(ui::tr("设置"), false, &Toolbar::settingsRequested);

  applyTheme();
  theme::onColorSchemeChanged(this, &Toolbar::applyTheme);
  theme::onWindowActivityChanged(this, &Toolbar::applyTheme);
  layoutControls();
  updateAvailability();
}

void Toolbar::syncSaveIcon() {
  const bool primary = saveButton_->property("primary").toBool();
  saveButton_->setIcon(saveButton_->isEnabled() ? (primary ? saveIconLight_ : saveIconMuted_) : saveIconFaint_);
}

void Toolbar::applyTheme() {
  setStyleSheet(QStringLiteral("Toolbar { background: %1; border-bottom: 1px solid transparent; }")
                    .arg(theme::bg().name()));
  hairline::set(this, theme::HairlineBottom);

  const QString buttonCss = chromeToolButtonStyle();
  const QString iconButtonCss = chromeToolButtonStyle(true);
  openButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kFolderOpen)));
  // The button keeps its fixed 64 px. A label wider than 打开 (English "Open")
  // trims the side padding instead of eliding to "...": icon, the style's 4 px
  // gap and the 13 px label are centred in what is left.
  openButton_->setStyleSheet(buttonCss);
  const int label = openButton_->iconSize().width() + theme::kSpaceXs +
                    openButton_->fontMetrics().horizontalAdvance(openButton_->text());
  const int padding = qBound(0, (openButton_->width() - label) / 2, theme::kSpaceSm);
  if (padding < theme::kSpaceSm) {
    openButton_->setStyleSheet(buttonCss + QStringLiteral("QToolButton { padding: 0 %1px; }").arg(padding));
  }

  styleName();
  styleStatus();

  const QString saveBody = QString::fromLatin1(chrome_icons::kSave);
  saveIconMuted_ = chromeStrokeIcon(saveBody);
  saveIconLight_ = chromeStrokeIcon(saveBody, theme::surface());
  saveIconFaint_ = chromeStrokeIcon(saveBody, theme::disabled());
  saveButton_->setStyleSheet(QStringLiteral(
      "QToolButton { border: 0; border-radius: %7px; background: transparent; color: %1;"
      "  font-size: 13px; font-weight: 500; padding: 0 8px; }"
      "QToolButton:hover { background: %5; color: %2; }"
      "QToolButton:pressed { background: %6; }"
      "QToolButton:disabled { color: %3; }"
      "QToolButton[primary=\"true\"] { color: %4; }")
      .arg(theme::muted().name(), theme::text().name(), theme::disabled().name(),
           theme::surface().name(), theme::rgbaCss(theme::hover()),
           theme::rgbaCss(theme::pressed()))
      .arg(theme::radiusControl()) +
      theme::primaryFillCss(QStringLiteral("QToolButton[primary=\"true\"]")));
  syncSaveIcon();
  repolish(saveButton_);

  searchButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kSearch)));
  searchButton_->setStyleSheet(iconButtonCss);

  outlineButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kSidebar)));
  outlineButton_->setStyleSheet(iconButtonCss);

  settingsButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kSettings)));
  settingsButton_->setStyleSheet(
      iconButtonCss + QStringLiteral("QToolButton[active=\"true\"] { background: %1; color: %2; }")
                          .arg(theme::rgbaCss(theme::pressed()), theme::text().name()));

  mode_->update();
  update();
}

void Toolbar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  layoutControls();
}

void Toolbar::layoutControls() {
  if (!mode_ || !outlineButton_ || !settingsButton_) return;
  const bool narrow = width() < 760;
  setFixedHeight(narrow ? 80 : theme::toolbarHeight());
  const int y = theme::kSpaceSm;
  openButton_->move(theme::kSpaceMd, y);
  mode_->move((width() - mode_->width()) / 2, y);
  // Right-edge group: 12px outer margin, 4px between icon buttons, 8px before Save.
  settingsButton_->move(width() - 44, y);
  outlineButton_->move(width() - 80, y);
  searchButton_->move(width() - 116, y);
  saveButton_->move(width() - 196, y);
  identity_->setGeometry(narrow ? QRect(theme::kSpaceLg, 44, width() - theme::kSpace2Xl, 32)
                                : QRect(84, 6, qMax(0, mode_->x() - 92), 36));
  // "Markdown document · 3 links": the count follows the status text, when
  // all of it fits inside the identity area. Otherwise there is no count and
  // no " ·", and the status keeps the whole width.
  backlinksButton_->ensurePolished();
  const int countButtonWidth =
      backlinkCount_ > 0 ? backlinksButton_->fontMetrics().horizontalAdvance(backlinksButton_->text()) + theme::kSpaceSm : 0;
  QString status;
  const QString nameText = documentName_.isEmpty() ? QStringLiteral("Vellora") : documentName_;
  const auto place = [&](bool counted) {
    status = counted ? documentStatus_ + QStringLiteral(" ·") : documentStatus_;
    const int countWidth = counted ? countButtonWidth : 0;
    const int statusText = statusLabel_->fontMetrics().horizontalAdvance(status);
    int countX = 0;
    if (narrow) {
      const int statusWidth = qMax(0, qMin(identity_->width() * 45 / 100, statusText + theme::kSpaceSm + countWidth));
      const int nameWidth = qMax(0, qMin(identity_->width() - statusWidth - theme::kSpaceSm,
                                         nameLabel_->fontMetrics().horizontalAdvance(nameText) + theme::kSpaceMd));
      nameLabel_->setGeometry(0, 4, nameWidth, 24);
      statusLabel_->setGeometry(nameWidth + theme::kSpaceSm, 4, qMax(0, statusWidth - countWidth), 24);
      countX = statusLabel_->x() + qMin(statusLabel_->width(), statusText + 2);
      backlinksButton_->setGeometry(countX, 6, countWidth, 20);
    } else {
      const int nameWidth = qMax(0, qMin(identity_->width(),
                                         nameLabel_->fontMetrics().horizontalAdvance(nameText) + theme::kSpaceMd));
      nameLabel_->setGeometry(0, 0, nameWidth, 19);
      statusLabel_->setGeometry(theme::kSpaceXs, 19, qMax(0, identity_->width() - theme::kSpaceXs - countWidth), 17);
      countX = statusLabel_->x() + qMin(statusLabel_->width(), statusText + 2);
      backlinksButton_->setGeometry(countX, 19, countWidth, 17);
    }
    // The whole status, not an elided one, and the count after it.
    return counted && countWidth > 0 && statusText <= statusLabel_->width() && countX >= 0 &&
           countX + countWidth <= identity_->width();
  };
  const bool fits = backlinkCount_ > 0 && place(true);
  if (!fits) place(false);
  backlinksButton_->setVisible(fits);
  const int nameInnerWidth = qMax(0, nameLabel_->width() - theme::kSpaceSm);
  nameLabel_->setText(nameLabel_->fontMetrics().elidedText(nameText, Qt::ElideRight, nameInnerWidth));
  const QString shown = statusLabel_->fontMetrics().elidedText(status, Qt::ElideRight, statusLabel_->width());
  statusLabel_->setText(shown);
  // The whole status under the pointer when it had to be cut, or the reasons
  // the caller gave; nothing when the line says it all. When clickable (clean
  // export confirmation), tell the user clicking opens the folder.
  const QString clickableTip = ui::tr("点击打开所在文件夹");
  statusLabel_->setToolTip(!documentStatusTip_.isEmpty() ? documentStatusTip_
      : statusClickable_ ? (shown != status ? documentStatus_ + QLatin1Char('\n') + clickableTip : clickableTip)
      : shown != status  ? documentStatus_
                         : QString());
  mode_->raise();
}

void Toolbar::styleName() {
  const bool interactive = documentAvailable_ && !busy_;
  const QString bgCss = statsOpen_ ? theme::rgbaCss(theme::pressed())
                        : (interactive && nameHovered_) ? theme::rgbaCss(theme::hover())
                                                        : QStringLiteral("transparent");
  nameLabel_->setStyleSheet(
      QStringLiteral("QLabel#documentNameLabel { color: %1; font-size: 13px; font-weight: 500;"
                     "  background: %2; border-radius: %3px; padding: 0 4px; }")
          .arg(theme::text().name(), bgCss)
          .arg(theme::radiusBadge()));
}

// Same colour and size on the status line and the backlink count beside it.
void Toolbar::styleStatus() {
  const QString baseColor = (statusMuted_ ? theme::muted() : theme::faintText()).name();
  const bool hover = statusClickable_ && statusHovered_;
  const QString statusColor = hover ? theme::text().name() : baseColor;
  statusLabel_->setStyleSheet(
      hover ? QStringLiteral("color: %1; font-size: 12px; text-decoration: underline;").arg(statusColor)
            : QStringLiteral("color: %1; font-size: 12px;").arg(statusColor));
  QFont font = statusLabel_->font();
  if (font.underline() != hover) {
    font.setUnderline(hover);
    statusLabel_->setFont(font);
  }
  backlinksButton_->setStyleSheet(QStringLiteral(
      "QToolButton#backlinkCount { border: 0; border-radius: %5px; background: transparent; color: %1;"
      "  font-size: 12px; padding: 0 4px; }"
      "QToolButton#backlinkCount:hover, QToolButton#backlinkCount[open=\"true\"] { background: %2; color: %3; }"
      "QToolButton#backlinkCount:pressed { background: %4; }"
      "QToolButton#backlinkCount:focus { outline: 0; }")
      .arg(baseColor, theme::rgbaCss(theme::hover()), theme::text().name(), theme::rgbaCss(theme::pressed()))
      .arg(theme::radiusBadge()));
}

void Toolbar::setDocumentName(const QString& name, const QString& status, bool unsaved, const QString& statusTip,
                              bool statusClickable) {
  documentName_ = name.isEmpty() ? QStringLiteral("Vellora") : name;
  documentStatus_ = (unsaved ? QStringLiteral("● ") : QString()) + status;
  documentStatusTip_ = statusTip;
  statusClickable_ = statusClickable;
  if (!statusClickable_) statusHovered_ = false;
  statusLabel_->setCursor(statusClickable_ ? Qt::PointingHandCursor : Qt::ArrowCursor);
  statusLabel_->setAccessibleDescription(statusClickable_ ? ui::tr("点击打开所在文件夹") : QString());
  statusMuted_ = true;
  nameLabel_->setToolTip(name.isEmpty() ? QString()
                                        : QStringLiteral("%1 · %2").arg(name, ui::tr("文档统计")));
  layoutControls();
  styleName();
  styleStatus();
  saveButton_->setProperty("primary", unsaved);
  syncSaveIcon();
  repolish(saveButton_);
}

bool Toolbar::filterStatusEvent(QEvent* event) {
    if (event->type() == QEvent::Enter && statusClickable_) {
      statusHovered_ = true;
      styleStatus();
    } else if (event->type() == QEvent::Leave) {
      if (statusHovered_) {
        statusHovered_ = false;
        styleStatus();
      }
    } else if (event->type() == QEvent::MouseButtonPress && statusClickable_) {
      if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) return true;
    } else if (event->type() == QEvent::MouseButtonRelease && statusClickable_) {
      auto* mouse = static_cast<QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton && statusLabel_->rect().contains(mouse->pos())) {
        emit statusClicked();
        return true;
      }
    }
  return false;
}

void Toolbar::setBacklinkCount(int count) {
  count = qMax(0, count);
  if (count == backlinkCount_) return;
  backlinkCount_ = count;
  const QString text = count > 0 ? ui::tr("%n 处引用", count) : QString();
  backlinksButton_->setText(text);
  backlinksButton_->setAccessibleName(text);
  if (count == 0) setBacklinksOpen(false);
  layoutControls();
}

void Toolbar::setBacklinksOpen(bool open) {
  if (backlinksButton_->property("open").toBool() == open) return;
  backlinksButton_->setProperty("open", open);
  repolish(backlinksButton_);
}

void Toolbar::setDocumentStatsOpen(bool open) {
  if (statsOpen_ == open) return;
  statsOpen_ = open;
  nameLabel_->setProperty("open", open);
  styleName();
}

bool Toolbar::eventFilter(QObject* watched, QEvent* event) {
  if (watched == statusLabel_) return filterStatusEvent(event);
  if (watched == nameLabel_) {
    if (event->type() == QEvent::Enter) {
      nameHovered_ = true;
      styleName();
    } else if (event->type() == QEvent::Leave) {
      if (nameHovered_) {
        nameHovered_ = false;
        styleName();
      }
    }
    if (!documentAvailable_ || busy_) {
      namePressed_ = false;
      return false;
    }
    if (event->type() == QEvent::MouseButtonPress) {
      auto* mouse = static_cast<QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton) {
        namePressed_ = true;
        namePressPos_ = mouse->globalPosition().toPoint();
      }
      // Never swallow press so parent/window dragging remains unaffected.
      return false;
    }
    if (event->type() == QEvent::MouseMove) {
      if (namePressed_) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if ((mouse->globalPosition().toPoint() - namePressPos_).manhattanLength() >=
            QApplication::startDragDistance()) {
          namePressed_ = false;
        }
      }
      return false;
    }
    if (event->type() == QEvent::MouseButtonRelease) {
      auto* mouse = static_cast<QMouseEvent*>(event);
      const bool wasPressed = std::exchange(namePressed_, false);
      if (wasPressed && mouse->button() == Qt::LeftButton &&
          nameLabel_->rect().contains(mouse->position().toPoint()) &&
          (mouse->globalPosition().toPoint() - namePressPos_).manhattanLength() <
              QApplication::startDragDistance()) {
        emit documentStatsRequested();
        return true;
      }
      return false;
    }
  }
  return QWidget::eventFilter(watched, event);
}

void Toolbar::setMode(int mode) { mode_->setCurrent(mode, false); }
void Toolbar::setBusy(bool busy) { busy_ = busy; updateAvailability(); }
void Toolbar::setDocumentAvailable(bool available) { documentAvailable_ = available; updateAvailability(); }
void Toolbar::updateAvailability() {
  openButton_->setEnabled(!busy_);
  const bool enabled = documentAvailable_ && !busy_;
  nameLabel_->setCursor(enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
  if (!enabled) {
    namePressed_ = false;
    nameHovered_ = false;
  }
  styleName();
  mode_->setEnabled(enabled);
  mode_->setCursor(enabled ? Qt::PointingHandCursor : Qt::ForbiddenCursor);
  searchButton_->setEnabled(enabled);
  // The sidebar also holds the file panel, which works without a document.
  outlineButton_->setEnabled(!busy_);
}
void Toolbar::setSaveEnabled(bool enabled) {
  saveButton_->setEnabled(enabled);
  syncSaveIcon();
}
void Toolbar::setSidebarChecked(bool checked) { outlineButton_->setChecked(checked); }
void Toolbar::setSearchChecked(bool checked) { searchButton_->setChecked(checked); }
void Toolbar::setSettingsChecked(bool checked) {
  // Not a checkable button (a click toggles the page in MainWindow); the
  // "active" property draws the same pressed look as the checked buttons.
  settingsButton_->setProperty("active", checked);
  repolish(settingsButton_);
}

// ---------------------------------------------------------------- ModalCard & ModalDialog

QLabel* ModalCard::makeWrappedLabel(const QString& text, QWidget* parent, const char* objectName,
                                    int minHeight, QSizePolicy::Policy verticalPolicy) {
  auto* label = new QLabel(text, parent);
  if (objectName) label->setObjectName(QString::fromLatin1(objectName));
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, verticalPolicy);
  label->setFocusPolicy(Qt::NoFocus);
  if (minHeight > 0) label->setMinimumHeight(minHeight);
  return label;
}

int ModalCard::fitLabelHeight(QLabel* label, int width, int minHeight) {
  label->ensurePolished();
  label->setMinimumHeight(0);
  label->setMaximumHeight(QWIDGETSIZE_MAX);
  const int floor = minHeight < 0 ? label->fontMetrics().height() : minHeight;
  const int required = qMax(floor, label->heightForWidth(qMax(1, width)));
  label->setFixedHeight(required);
  return required;
}

bool ModalCard::scrollBodyForKey(QScrollArea* scroll, QKeyEvent* event) {
  auto* bar = scroll->verticalScrollBar();
  if (bar->maximum() <= 0 || event->modifiers() != Qt::NoModifier) return false;
  QAbstractSlider::SliderAction action;
  switch (event->key()) {
    case Qt::Key_PageUp: action = QAbstractSlider::SliderPageStepSub; break;
    case Qt::Key_PageDown: action = QAbstractSlider::SliderPageStepAdd; break;
    case Qt::Key_Up: action = QAbstractSlider::SliderSingleStepSub; break;
    case Qt::Key_Down: action = QAbstractSlider::SliderSingleStepAdd; break;
    case Qt::Key_Home: action = QAbstractSlider::SliderToMinimum; break;
    case Qt::Key_End: action = QAbstractSlider::SliderToMaximum; break;
    default: return false;
  }
  bar->triggerAction(action);
  event->accept();
  return true;
}

void ModalCard::fitScrollBody(QScrollArea* scroll, QWidget* content, int textWidth, int maximumBody,
                              const std::function<int(int)>& measureBody) {
  int bodyHeight = measureBody(textWidth);
  const bool needsScroll = bodyHeight > maximumBody;
  if (needsScroll) {
    auto* bar = scroll->verticalScrollBar();
    bar->ensurePolished();
    bodyHeight = measureBody(qMax(1, textWidth - bar->sizeHint().width()));
  }
  scroll->setVerticalScrollBarPolicy(needsScroll ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
  content->setMinimumHeight(bodyHeight);
  scroll->setFixedHeight(qMin(bodyHeight, maximumBody));
}

// A dialog button's fill: secondary, primary (greyed while the window is
// inactive) or destructive, a little stronger under the pointer, round
// theme::radiusControl() on whole device pixels. A style sheet fill is drawn
// from the button's logical rectangle, which at 150 % starts half a device
// pixel into a pixel whenever the button sits at an odd logical position (as
// the centred card's buttons do); the widget's clip then shaves that half
// pixel off every side and the corners came out round 10 device pixels (6.7
// logical) instead of 12. Moved in to whole pixels first, the corners keep
// their full radius at any scale, as the toolbar's do.
void ModalCard::paintButtonFill(QPushButton* button) {
  const bool hover = button->isEnabled() && button->underMouse();
  QColor fill;
  if (button->property("destructive").toBool()) fill = hover ? theme::dangerBgHover() : theme::dangerBg();
  else if (button->property("primary").toBool()) fill = hover ? theme::primaryFillHover() : theme::primaryFill();
  else fill = hover ? theme::secondaryFillHover() : theme::secondaryFill();
  QPainter painter(button);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(fill);
  const qreal radius = theme::radiusControl();
  painter.drawRoundedRect(theme::snapToDevice(painter, QRectF(button->rect()), true), radius, radius);
}

ModalDialog::ModalDialog(QWidget* parent, const QString& title, const QString& message,
                         const QString& primary, const QString& secondary, bool destructive)
    : ModalCard(parent) {
  setObjectName("modal");
  setAttribute(Qt::WA_NoMousePropagation, true);
  setAttribute(Qt::WA_StyledBackground, true);
  setAttribute(Qt::WA_DeleteOnClose, false);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(24, 24, 24, 24);
  layout->setSpacing(0);
  titleLabel_ = makeWrappedLabel(title, this, "title", 24);
  layout->addWidget(titleLabel_);
  layout->addSpacing(8);
  bodyScroll_ = makeVerticalScrollArea(this, "modalBodyScroll");
  bodyText_ = new QWidget;
  bodyText_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  bodyTextLayout_ = zeroLayout<QVBoxLayout>(bodyText_);
  messageLabel_ = makeWrappedLabel(keepParagraphEndsTogether(message), bodyText_, "message", 22);
  messageLabel_->setAccessibleName(message);
  bodyTextLayout_->addWidget(messageLabel_);
  bodyScroll_->setWidget(bodyText_);
  layout->addWidget(bodyScroll_);
  layout->addSpacing(32);

  buttonRow_ = new QHBoxLayout();
  buttonRow_->setSpacing(8);
  buttonRow_->addStretch(1);
  if (!secondary.isEmpty()) {
    auto* secondaryButton = new QPushButton(secondary, this);
    secondaryButton->setFixedHeight(32);
    connect(secondaryButton, &QPushButton::clicked, this, [this] { finish(1); });
    buttonRow_->addWidget(secondaryButton);
  }
  auto* primaryButton = new QPushButton(primary, this);
  primaryButton->setFixedHeight(32);
  primaryButton->setProperty("primary", true);
  if (destructive) primaryButton->setProperty("destructive", true);
  primaryButton->setDefault(true);
  connect(primaryButton, &QPushButton::clicked, this, [this] { finish(2); });
  buttonRow_->addWidget(primaryButton);
  layout->addLayout(buttonRow_);

  // In from the middle of the window: it grows into place as it fades in.
  setProperty("velloraCardRadius", theme::radiusDialog());
  setGraphicsEffect(createSurfaceEffect(this, theme::Elevation::Card, QPointF(0, 8), 0.96));
  hairline::set(this, theme::HairlineAll, theme::radiusDialog());
  applyTheme();
  theme::onColorSchemeChanged(this, &ModalDialog::applyTheme);
  theme::onWindowActivityChanged(this, &ModalDialog::applyTheme);
  fitToParent();
}

void ModalDialog::applyTheme() {
  setStyleSheet(QStringLiteral(
                    "#modal, #conflictModal { background: %1; border: 1px solid transparent; border-radius: %5px; }"
                    "QLabel#title { color: %3; font-size: 16px; font-weight: 600; }"
                    "QLabel#message { color: %4; font-size: 14px; }"
                    "QLabel#conflictError { color: %2; font-size: 13px; margin-top: 12px; }"
                    // The buttons' fills are painted by paintButtonFill(), not
                    // the style sheet: the sheet only sets their text and size.
                    "QPushButton { border: 0; height: 32px; padding: 0 16px;"
                    "  background: transparent; color: %3; font-size: 13px; font-weight: 500; }"
                    // A hover rule, so the style repaints the button (and its
                    // fill) as the pointer comes and goes.
                    "QPushButton:hover { background: transparent; }"
                    "QPushButton:focus { outline: 0; }"
                    "QPushButton[primary=\"true\"] { color: %1; }"
                    "QPushButton[destructive=\"true\"] { color: %2; }")
                    .arg(theme::raised().name(), theme::dangerText().name(), theme::text().name(),
                         theme::muted().name())
                    .arg(theme::radiusDialog()));
  bodyScroll_->setStyleSheet(scrollAreaStyle(true));
  update();
}

void ModalDialog::fitToParent() {
  // Measure wrapped labels at the final card width, never QLabel's heuristic
  // preferred width (which differs between otherwise equivalent short prompts).
  ensurePolished();
  const int availableHeight = parentWidget() ? qMax(1, parentWidget()->height() - 32) : 800;
  auto* outer = qobject_cast<QVBoxLayout*>(layout());
  const int margin = availableHeight < 260 ? 12 : 24;
  outer->setContentsMargins(margin, margin, margin, margin);
  int buttonsWidth = 0, buttonsCount = 0;
  for (int i = 0; i < buttonRow_->count(); ++i) {
    if (auto* widget = buttonRow_->itemAt(i)->widget()) {
      // Every button, shown or not, gets its fill (and the key routing)
      // from this dialog; repaints on hover for the fill's hover tone.
      widget->setAttribute(Qt::WA_Hover, true);
      widget->removeEventFilter(this);
      widget->installEventFilter(this);
      if (widget->isHidden()) continue;
      widget->ensurePolished(); buttonsWidth += widget->sizeHint().width(); ++buttonsCount;
    }
  }
  const int preferredWidth = buttonsCount >= 4 ? 640 : 440;
  const int cardWidth = parentWidget() ? qMin(preferredWidth, qMax(1, parentWidget()->width() - 32)) : preferredWidth;
  setFixedWidth(cardWidth);
  const int textWidth = qMax(1, cardWidth - 2 * margin - 2 * frameWidth());
  const int titleHeight = fitLabelHeight(titleLabel_, textWidth, 24);
  const bool stacked = buttonsWidth + qMax(0, buttonsCount - 1) * buttonRow_->spacing() > textWidth;
  buttonRow_->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
  const int actionHeight = stacked ? buttonsCount * 32 + qMax(0, buttonsCount - 1) * buttonRow_->spacing() : 32;
  const int gap = availableHeight < 260 ? 16 : 32;
  outer->itemAt(outer->count()-2)->spacerItem()->changeSize(0, gap, QSizePolicy::Minimum, QSizePolicy::Fixed);
  const int fixedHeight = 2 * margin + 2 * frameWidth() + titleHeight + 8 + gap + actionHeight;
  const int maximumBody = qMax(1, availableHeight - fixedHeight);
  fitScrollBody(bodyScroll_, bodyText_, textWidth, maximumBody, [&](int width) {
    int height = 0;
    for (auto* label : bodyText_->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly)) {
      if (!label->isHidden())
        height += fitLabelHeight(label, width, label == messageLabel_ ? 22 : 0);
    }
    return height;
  });
  outer->invalidate();
  setFixedHeight(fixedHeight + bodyScroll_->height());
  outer->activate();
  if (parentWidget()) move(qMax(0, (parentWidget()->width()-width())/2),
                           qMax(0, (parentWidget()->height()-height())/2));
}

bool ModalDialog::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::Paint) {
    // Under the button's own painting (its text, from the style sheet).
    if (auto* button = qobject_cast<QPushButton*>(watched); button && isAncestorOf(button)) paintButtonFill(button);
    return QFrame::eventFilter(watched, event);
  }
  // Buttons normally consume arrow keys to move focus. In a scrolling card,
  // route only these reading keys to its body and leave decisions untouched.
  if (event->type() == QEvent::KeyPress && !property("conflictBusy").toBool() &&
      scrollBodyForKey(bodyScroll_, static_cast<QKeyEvent*>(event))) {
    return true;
  }
  return QFrame::eventFilter(watched, event);
}

void ModalDialog::keyPressEvent(QKeyEvent* event) {
  if (property("conflictBusy").toBool()) { event->accept(); return; }
  if (scrollBodyForKey(bodyScroll_, event)) return;
  if (event->key() == Qt::Key_Escape) {
    finish(1);
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    if (auto* button = qobject_cast<QPushButton*>(QApplication::focusWidget())) {
      if (isAncestorOf(button)) { button->click(); return; }
    }
  }
  // Keep window shortcuts behind the modal inert.
  event->accept();
}

bool ModalDialog::focusNextPrevChild(bool next) {
  const auto buttons = findChildren<QPushButton*>();
  if (buttons.isEmpty()) return false;
  int current = buttons.indexOf(qobject_cast<QPushButton*>(QApplication::focusWidget()));
  for (int step = 1; step <= buttons.size(); ++step) {
    int index = (current + (next ? step : -step) + buttons.size() * 2) % buttons.size();
    if (buttons.at(index)->isEnabled() && buttons.at(index)->isVisible()) {
      buttons.at(index)->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
      return true;
    }
  }
  return false;
}

void ModalDialog::closeEvent(QCloseEvent* event) {
  if (property("conflictBusy").toBool()) { event->ignore(); return; }
  ModalCard::closeEvent(event);
}

void ModalCard::closeEvent(QCloseEvent* event) {
  QFrame::closeEvent(event);
  emit finished();
}

namespace {

// One modal card's life on the window: the dimming, the card `make` builds on
// it, the wait until it closes, and the way out.
int runCardSession(QWidget* parent, const std::function<ModalCard*(Scrim*)>& make,
                   const std::function<void(Scrim*, ModalCard*, QEventLoop&)>& setup,
                   const std::function<void()>& afterLoop = {},
                   const std::function<bool()>& restoreFocus = {},
                   bool syncDelete = false) {
  QWidget* host = parent ? parent->window() : nullptr;
  // A dialog right after another: the last one's leaving card and dimming go
  // at once, so the two never show together half see-through (and leave no
  // trace in the new one's first frames); the new dimming carries on from
  // where the old one was.
  qreal carriedDim = 0;
  if (host) {
    for (QWidget* child : host->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
      if (child->property("velloraDialogGhost").toBool()) {
        child->hide();
        child->deleteLater();
      } else if (auto* old = dynamic_cast<Scrim*>(child); old && old->leaving()) {
        carriedDim = qMax(carriedDim, old->dim());
        old->hide();
        old->deleteLater();
      }
    }
  }
  auto* scrim = new Scrim(host);
  scrim->continueFrom(carriedDim);
  if (host) scrim->setGeometry(host->rect());
  ModalCard* dialog = make(scrim);
  QPointer<QWidget> previousFocus = QApplication::focusWidget();
  QEventLoop loop;
  QObject::connect(dialog, &ModalCard::finished, &loop, &QEventLoop::quit);
  setup(scrim, dialog, loop);
  loop.exec();
  scrim->onDismiss = {};
  if (afterLoop) afterLoop();
  const int result = dialog->result();
  // Out the way it came: the dialog and the dimming fade together. Only the
  // card leaves as a picture (on a clear base, with its own modal shadow);
  // the dimming fades on its own over the live window, so no frame ever
  // shows a snapshot of the window, and a dialog that opens right after
  // comes up over the document.
  // `syncDelete`: the session's buttons and timers point into its caller's
  // stack, so the dialog and everything on the backdrop are deleted before
  // this returns; the dimming itself holds nothing of the caller's and
  // fades like any other, so a dialog that opens right after (keep editing,
  // then "changed elsewhere") carries it on instead of starting clear.
  if (host && scrim->isVisible() && surfaceMotionEnabled()) {
    // A button has closed the dialog by now, and its own effect draws
    // nothing once it is hidden: the card alone.
    auto* ghost = spawnSurfaceGhost(dialog, host, QRect(scrim->mapTo(host, dialog->pos()), dialog->size()),
                                    QPointF(0, 0), theme::Elevation::Card, 1.0, false);
    ghost->setProperty("velloraDialogGhost", true);
    // The dialog and anything else the session put on the backdrop go now,
    // as before; only the dimming stays for its fade.
    for (QWidget* child : scrim->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
      child->hide();
      if (syncDelete) delete child;
      else child->deleteLater();
    }
    scrim->leave();
  } else {
    scrim->hide();
    if (syncDelete) delete scrim;
    else scrim->deleteLater();
  }
  if (!restoreFocus || restoreFocus()) {
    if (previousFocus && previousFocus->isVisible()) {
      previousFocus->setFocus(Qt::OtherFocusReason);
    } else if (host && host->isVisible() && !QApplication::activeModalWidget() && !QApplication::activePopupWidget()) {
      // The widget that had the keyboard is gone or hidden (two dialogs in a
      // row, or one opened while nothing had focus): the window takes it, so
      // the next shortcut is not lost. Only when the keyboard really went
      // nowhere, and never while another card is still up on the window.
      QWidget* now = QApplication::focusWidget();
      const bool lost = !now || !now->isVisible();
      bool otherCard = false;
      for (QWidget* child : host->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        auto* other = dynamic_cast<Scrim*>(child);
        if (other && other != scrim && other->isVisible() && !other->leaving()) otherCard = true;
      }
      if (lost && !otherCard) {
        host->activateWindow();
        QWidget* target = host->focusWidget();
        bool onCard = false;
        for (QWidget* up = target; up && !onCard; up = up->parentWidget()) onCard = dynamic_cast<Scrim*>(up) != nullptr;
        if (target && target->isVisible() && !onCard) target->setFocus(Qt::OtherFocusReason);
        else host->setFocus(Qt::OtherFocusReason);
      }
    }
  }
  return result;
}

void presentCard(Scrim* scrim, ModalCard* card, bool preferDefault, std::function<void()> onDismiss) {
  card->fitToParent();
  scrim->show();
  scrim->raise();
  scrim->setFocus();
  card->show();
  card->raise();
  const auto buttons = card->findChildren<QPushButton*>();
  QPushButton* target = buttons.isEmpty() ? nullptr : buttons.first();
  if (preferDefault) {
    for (auto* button : buttons)
      if (button->isDefault()) { target = button; break; }
  }
  if (target) target->setFocus(Qt::OtherFocusReason);
  scrim->onDismiss = std::move(onDismiss);
}

}  // namespace

int ModalCard::run(QWidget* parent, const std::function<ModalCard*(QWidget*)>& make, int dismissResult) {
  return runCardSession(
      parent, [&](Scrim* scrim) { return make(scrim); },
      [&](Scrim* scrim, ModalCard* card, QEventLoop& loop) {
        presentCard(scrim, card, true, [&loop, card, dismissResult] {
          card->result_ = dismissResult;
          loop.quit();
        });
      });
}

QPushButton* ModalDialog::addCompareButton(const std::function<void()>& compare) {
  auto* button = new QPushButton(ui::tr("查看差异"), this);
  button->setFixedHeight(32);
  buttonRow_->insertWidget(0, button);
  connect(button, &QPushButton::clicked, this, compare);
  return button;
}

int ModalDialog::ask(QWidget* parent, const QString& title, const QString& message,
                     const QString& primary, const QString& secondary, bool destructive,
                     const QString& tertiary, const std::function<void()>& compare) {
  const int result = runCardSession(
      parent,
      [&](Scrim* scrim) {
        auto* dialog = new ModalDialog(scrim, title, message, primary, secondary, destructive);
        // Created after secondary/primary so findChildren<QPushButton*>() stays
        // {secondary, primary, tertiary} and initial focus stays on secondary.
        if (!tertiary.isEmpty()) {
          auto* tertiaryButton = new QPushButton(tertiary, dialog);
          tertiaryButton->setFixedHeight(32);
          QObject::connect(tertiaryButton, &QPushButton::clicked, dialog, [dialog] { dialog->finish(3); });
          dialog->buttonRow_->insertWidget(0, tertiaryButton);
        }
        if (compare) dialog->addCompareButton(compare);
        return dialog;
      },
      [&](Scrim* scrim, ModalCard* card, QEventLoop& loop) {
        auto* dialog = static_cast<ModalDialog*>(card);
        presentCard(scrim, dialog, false, [&loop, dialog] {
          dialog->result_ = 1;
          loop.quit();
        });
      });
  return result == 0 ? 1 : result;
}

int ModalDialog::resolveConflict(QWidget* parent, QJsonObject conflict,
    const std::function<QJsonObject(bool, const QString&)>& resolve,
    const std::function<bool()>& current, const std::function<void()>& compare) {
  QTimer stale;
  int step = 0;  // choose, overwrite, reload (must outlive runCardSession)
  return runCardSession(
      parent,
      [&](Scrim* scrim) {
        return new ModalDialog(scrim, ui::tr("文件已被外部修改"), conflict.value("message").toString(),
                               ui::tr("覆盖外部版本"), ui::tr("继续编辑"), true);
      },
      [&](Scrim* scrim, ModalCard* card, QEventLoop&) {
        auto* dialog = static_cast<ModalDialog*>(card);
        dialog->setObjectName(QStringLiteral("conflictModal"));
        dialog->setAccessibleName(ui::tr("文件已被外部修改"));
        const auto existing = dialog->findChildren<QPushButton*>();
        auto* cancel = existing.at(0);
        auto* confirm = existing.at(1);
        auto* reload = new QPushButton(ui::tr("重新加载"), dialog);
        reload->setFixedHeight(32);
        dialog->buttonRow_->insertWidget(dialog->buttonRow_->count() - 1, reload);
        auto* saveAs = new QPushButton(ui::tr("另存为…"), dialog);
        saveAs->setFixedHeight(32);
        dialog->buttonRow_->insertWidget(0, saveAs);
        QObject::connect(saveAs, &QPushButton::clicked, dialog, [dialog] { dialog->finish(4); });
        auto* diff = compare ? dialog->addCompareButton(compare) : nullptr;
        auto* feedback = makeWrappedLabel(QString(), dialog->bodyText_, "conflictError");
        feedback->hide();
        dialog->bodyTextLayout_->addWidget(feedback);
        QObject::disconnect(confirm, nullptr, dialog, nullptr);
        confirm->setDefault(false);
        const auto choose = [dialog, feedback, confirm, reload, cancel, diff, saveAs, &step, &conflict](int next) {
          step = next;
          feedback->clear(); feedback->hide();
          const QString message = step == 1 ? ui::tr("确认用当前草稿覆盖检测到的外部版本？")
              : step == 2 ? ui::tr("重新加载将放弃当前草稿，确认继续？")
              : conflict.value("message").toString();
          dialog->messageLabel_->setText(keepParagraphEndsTogether(message));
          dialog->messageLabel_->setAccessibleName(message);
          confirm->setText(step == 1 ? ui::tr("确认覆盖")
              : step == 2 ? ui::tr("放弃草稿并重新加载") : ui::tr("覆盖外部版本"));
          reload->setVisible(step == 0);
          saveAs->setVisible(step == 0);
          if (diff) diff->setVisible(step == 0);
          dialog->fitToParent();
          cancel->setFocus(Qt::OtherFocusReason);
        };
        QObject::connect(reload, &QPushButton::clicked, dialog, [choose] { choose(2); });
        QObject::connect(confirm, &QPushButton::clicked, dialog, [dialog, feedback, choose, &step, &conflict, &resolve, &current] {
          if (dialog->property("conflictBusy").toBool()) return;
          if (!current()) { dialog->close(); return; }
          if (step == 0) { choose(1); return; }
          dialog->setProperty("conflictBusy", true);
          for (auto* button : dialog->findChildren<QPushButton*>()) button->setEnabled(false);
          // Publish the disabled state before invoking synchronous native I/O.
          QTimer::singleShot(0, dialog, [dialog, feedback, choose, &step, &conflict, &resolve, &current] {
            const QJsonObject result = current() ? resolve(step == 2, conflict.value("conflictToken").toString()) : QJsonObject();
            dialog->setProperty("conflictBusy", false);
            if (!current() || result.value("ok").toBool()) {
              dialog->finish(result.value("ok").toBool() ? (step == 2 ? 3 : 2) : 1);
              return;
            }
            for (auto* button : dialog->findChildren<QPushButton*>()) button->setEnabled(true);
            if (result.value("code").toString() == QStringLiteral("RELOAD_CANCELLED")) {
              choose(0);
            } else if (result.value("code").toString() == QStringLiteral("FILE_CHANGED")) {
              conflict = result;
              choose(0);
            } else {
              feedback->setText(result.value("message").toString());
              feedback->setAccessibleName(feedback->text());
              feedback->show();
              dialog->fitToParent();
            }
          });
        });
        // Unlike discard prompts, clicking outside a conflict is not a choice.
        scrim->onDismiss = [dialog] {
          if (!dialog->property("conflictBusy").toBool() && QApplication::keyboardModifiers() == Qt::NoModifier) {
            // Escape is handled by the dialog; backdrop clicks deliberately do nothing.
            dialog->setFocus(Qt::OtherFocusReason);
          }
        };
        QObject::connect(&stale, &QTimer::timeout, dialog, [dialog, &current] {
          if (!current() && !dialog->property("conflictBusy").toBool()) dialog->close();
        });
        stale.start(40);
        scrim->show(); scrim->raise(); dialog->show(); dialog->raise(); choose(0);
      },
      [&] { stale.stop(); }, current, true);
}

void ModalDialog::holdDimmingForNext(QWidget* parent, int graceMs) {
  QWidget* host = parent ? parent->window() : nullptr;
  if (!host) return;
  for (QWidget* child : host->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly))
    if (auto* scrim = dynamic_cast<Scrim*>(child); scrim && scrim->leaving()) scrim->hold(graceMs);
}

QGraphicsEffect* createSurfaceEffect(QWidget* owner, theme::Elevation level, QPointF from, qreal fromScale) {
  return new SurfaceEffect(owner, level, from, fromScale);
}

void enterSurface(QWidget* widget, QPointF from) {
  if (!widget || !widget->isVisible() || !surfaceMotionEnabled()) return;
  for (QWidget* up = widget; up; up = up->parentWidget())
    if (up->graphicsEffect()) return;
  auto* effect = new SurfaceEffect(widget, theme::Elevation::None, from, 1.0, false);
  widget->setGraphicsEffect(effect);
  QPointer<QWidget> owner(widget);
  QObject::connect(effect->animation(), &QVariantAnimation::finished, widget, [owner, effect] {
    if (owner && owner->graphicsEffect() == effect) owner->setGraphicsEffect(nullptr);
  }, Qt::QueuedConnection);
  effect->play(0.0, 1.0);
}

void leaveSurface(QWidget* widget, QPointF to, theme::Elevation level, qreal toScale) {
  if (!widget || widget->isWindow() || !widget->parentWidget() || !widget->isVisible() || !surfaceMotionEnabled()) return;
  spawnSurfaceGhost(widget, widget->parentWidget(), widget->geometry(), to, level, toScale, true);
}

QScrollArea* makeVerticalScrollArea(QWidget* parent, const char* objectName, bool noFocus) {
  auto* scroll = new QScrollArea(parent);
  if (objectName) scroll->setObjectName(QString::fromLatin1(objectName));
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  if (noFocus) scroll->setFocusPolicy(Qt::NoFocus);
  return scroll;
}

QToolButton* makeIconButton(QWidget* parent, const QString& name, int size, int iconSize, bool setTooltip) {
  auto* button = new QToolButton(parent);
  if (!name.isEmpty()) {
    button->setAccessibleName(name);
    if (setTooltip) button->setToolTip(name);
  }
  button->setIconSize(QSize(iconSize, iconSize));
  button->setFixedSize(size, size);
  button->setCursor(Qt::PointingHandCursor);
  return button;
}

QString applySidebarPanelChrome(QWidget* panel, const char* objectName, bool floating, bool embedded) {
  hairline::set(panel, embedded ? 0 : floating ? int(theme::HairlineAll) : int(theme::HairlineRight),
                floating ? theme::radiusCard() : 0);
  const QString id = QString::fromLatin1(objectName);
  if (embedded) return QStringLiteral("#%1 { background: transparent; border: 0; }").arg(id);
  if (floating) {
    return QStringLiteral("#%1 { background: %2; border: 1px solid transparent; border-radius: %3px; }")
        .arg(id, theme::raised().name())
        .arg(theme::radiusCard());
  }
  return QStringLiteral("#%1 { background: %2; border: 0; border-right: 1px solid transparent; border-radius: 0; }")
      .arg(id, theme::bg().name());
}

QIcon chromeStrokeIcon(const QString& body, const QColor& colour, int extent) {
  const QString svg = QStringLiteral(
                          "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 %3 %3' width='%3' height='%3'"
                          " fill='none' stroke='%1' stroke-width='1.5' stroke-linecap='round'"
                          " stroke-linejoin='round'>%2</svg>")
                          .arg((colour.isValid() ? colour : theme::muted()).name(), body).arg(extent);
  return QIcon(new StrokeIconEngine(svg.toUtf8()));
}

QString chromeToolButtonStyle(bool iconOnly) {
  QString css = QStringLiteral(
                    "QToolButton { border: 0; border-radius: 8px; background: transparent; color: %1;"
                    "  padding: 0 8px; height: 32px; font-size: 13px; }"
                    "QToolButton:hover { background: %4; color: %2; }"
                    "QToolButton:pressed { background: %5; }"
                    "QToolButton:checked { background: %5; color: %2; }"
                    "QToolButton:disabled { color: %3; }"
                    "QToolButton:focus { outline: 0; }")
                    .arg(theme::muted().name(), theme::text().name(), theme::faint().name(),
                         theme::rgbaCss(theme::hover()), theme::rgbaCss(theme::pressed()));
  if (iconOnly) css += QStringLiteral("QToolButton { padding: 0; }");
  return css;
}

QString chromeGhostButtonStyle(const QString& selector, int radius, const QColor& hoverBg,
                               const QString& extraDecls) {
  return QStringLiteral(
             "%1 { border: 0; border-radius: %2px; background: transparent;%4 }"
             "%1:hover:enabled { background: %3; }"
             "%1:focus { outline: 0; }")
      .arg(selector)
      .arg(radius)
      .arg(theme::rgbaCss(hoverBg.isValid() ? hoverBg : theme::hover()), extraDecls);
}

namespace {
std::function<bool(const QUrl&)>& urlOpener() {
  static std::function<bool(const QUrl&)> opener;
  return opener;
}
}  // namespace

void setUrlOpenerForTesting(std::function<bool(const QUrl&)> opener) { urlOpener() = std::move(opener); }

namespace {
void explainUnopenedUrl(QWidget* parent, const QUrl& url) {
  const QString link = url.toString();
  const int answer = ModalDialog::ask(parent, ui::tr("无法打开链接"),
      ui::tr("未能打开链接，可复制后在浏览器打开：") +
          QStringLiteral("\n") + link,
      ui::tr("复制链接"), ui::tr("取消"));
  if (answer == 2 && QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(link);
}

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
// On Linux, QDesktopServices::openUrl reports success as soon as xdg-open
// starts, even when xdg-open then finds no browser and exits with an error,
// so the copy offer never appeared (0.2.10). Run xdg-open here and judge by
// its exit code instead. Some setups keep xdg-open running until the browser
// closes; an error reported that late is not about opening and stays quiet.
bool openWithXdgOpen(QWidget* parent, const QUrl& url) {
  const QString program = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
  if (program.isEmpty()) return false;
  // No parent: a QProcess deleted at quit kills its child, and an xdg-open
  // still waiting on the browser would take the browser with it.
  auto* process = new QProcess;
  process->setProgram(program);
  process->setArguments({url.toString(QUrl::FullyEncoded)});
  process->setStandardOutputFile(QProcess::nullDevice());
  process->setStandardErrorFile(QProcess::nullDevice());
  QPointer<QWidget> owner(parent);
  auto started = std::make_shared<QElapsedTimer>();
  auto reported = std::make_shared<bool>(false);
  auto report = [owner, url, reported] {
    if (*reported) return;
    *reported = true;
    QWidget* host = owner ? owner.data() : QApplication::activeWindow();
    QTimer::singleShot(0, qApp, [host = QPointer<QWidget>(host), url] { explainUnopenedUrl(host, url); });
  };
  QObject::connect(process, &QProcess::finished, process,
      [process, started, report](int code, QProcess::ExitStatus status) {
        if ((status != QProcess::NormalExit || code != 0) && started->elapsed() < 15000) report();
        process->deleteLater();
      });
  QObject::connect(process, &QProcess::errorOccurred, process, [process, report](QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) return;
    report();
    process->deleteLater();
  });
  started->start();
  process->start();
  return true;
}
#endif
}  // namespace

bool openUrlOrExplain(QWidget* parent, const QUrl& url) {
  if (!urlOpener()) {
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    // Inside a Flatpak or Snap sandbox the portal opens links; leave that to Qt.
    if (qEnvironmentVariableIsEmpty("FLATPAK_ID") && qEnvironmentVariableIsEmpty("SNAP") && openWithXdgOpen(parent, url))
      return true;
#endif
  }
  const bool opened = urlOpener() ? urlOpener()(url) : QDesktopServices::openUrl(url);
  if (opened) return true;
  explainUnopenedUrl(parent, url);
  return false;
}

void Toolbar::refreshShortcutHints() {
  searchButton_->setToolTip(withShortcut(ui::tr("查找"), shortcuts::Action::Find));
  outlineButton_->setToolTip(withShortcut(ui::tr("侧边栏"), shortcuts::Action::ToggleSidebar));
  settingsButton_->setToolTip(withShortcut(ui::tr("设置"), shortcuts::Action::Settings));
  openButton_->setToolTip(withShortcut(openButton_->accessibleName(), shortcuts::Action::Open));
  saveButton_->setToolTip(withShortcut(saveButton_->accessibleName(), shortcuts::Action::Save));
  backlinksButton_->setToolTip(withShortcut(ui::tr("查看反向链接"), shortcuts::Action::Backlinks));
}
