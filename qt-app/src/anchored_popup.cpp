#include "anchored_popup.h"

#include <QApplication>
#include <QDateTime>
#include <QGraphicsDropShadowEffect>
#include <QMouseEvent>
#include <QPainterPath>
#include <QRegion>
#include <QScreen>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include "hairline.h"
#include "motion.h"
#include "theme.h"

#if defined(Q_OS_LINUX) && __has_include(<qpa/qplatformnativeinterface.h>)
#include <qpa/qplatformnativeinterface.h>
#define VELLORA_ASK_COMPOSITOR 1
#endif

namespace {
constexpr int kShadowX = 24;
constexpr int kShadowTop = 16;
constexpr int kShadowBottom = 32;
constexpr int kWindowEdge = theme::kSpaceSm;

// X11 without a compositor paints transparent pixels black. Mask the card
// and turn off its shadow in that case.
bool windowsComposite(const QWidget* widget) {
#ifdef VELLORA_ASK_COMPOSITOR
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return true;
  QPlatformNativeInterface* native = QGuiApplication::platformNativeInterface();
  QScreen* screen = widget->screen();
  if (!native || !screen) return true;
  return native->nativeResourceForScreen(QByteArrayLiteral("compositingenabled"), screen) != nullptr;
#else
  Q_UNUSED(widget);
  return true;
#endif
}
}  // namespace

AnchoredPopup::AnchoredPopup(QWidget* parent, const QString& prefix, int preferredWidth, int leftInset)
    : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
      preferredWidth_(preferredWidth) {
  setObjectName(prefix + QStringLiteral("Popup"));
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_NoSystemBackground);
  setFocusPolicy(Qt::StrongFocus);
  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(kShadowX, kShadowTop, kShadowX, kShadowBottom);
  outer->setSpacing(0);
  card_ = new QFrame(this);
  card_->setObjectName(prefix + QStringLiteral("Card"));
  card_->setAttribute(Qt::WA_StyledBackground);
  auto* shadow = new QGraphicsDropShadowEffect(card_);
  shadow->setBlurRadius(32);
  shadow->setOffset(0, 8);
  card_->setGraphicsEffect(shadow);
  outer->addWidget(card_);

  auto* layout = new QVBoxLayout(card_);
  layout->setContentsMargins(leftInset, 0, 0, 0);
  layout->setSpacing(0);
  scroll_ = new QScrollArea(card_);
  scroll_->setObjectName(prefix + QStringLiteral("Scroll"));
  scroll_->setWidgetResizable(true);
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setFocusPolicy(Qt::NoFocus);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_->viewport()->setAutoFillBackground(false);
  layout->addWidget(scroll_, 1);

  // Move the window itself so the shadow effect cannot leave a stale highlight.
  entrance_ = new motion::SpringAnimation(this, motion::kMorph);
  connect(entrance_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    const qreal t = value.toReal();
    setWindowOpacity(qBound<qreal>(0, t, 1));
    entranceLift_ = qRound(4 * (1 - t));
    move(placed_.x(), placed_.y() - entranceLift_);
  });
  connect(entrance_, &QVariantAnimation::finished, this, [this] {
    setWindowOpacity(1.0);
    entranceLift_ = 0;
    move(placed_);
    update();
  });
}

void AnchoredPopup::applyCardTheme(const QString& extraCss) {
  const QString contentName = scroll_->widget() ? scroll_->widget()->objectName() : QString();
  card_->setStyleSheet(
      QStringLiteral("#%1 { background: %2; border: 1px solid transparent; border-radius: %3px; }"
                     "QScrollArea#%4, QWidget#%5 { background: transparent; border: 0; }"
                     "QScrollArea#%4 > QWidget { background: transparent; }"
                     "QScrollArea::corner { background: transparent; border: 0; }")
          .arg(card_->objectName(), theme::popover().name(), QString::number(theme::radiusCard()),
               scroll_->objectName(), contentName) +
      extraCss + theme::verticalScrollBarCss(true) +
      QStringLiteral("QScrollArea#%1 QScrollBar:vertical { margin: %2px 0 %2px 0; }")
          .arg(scroll_->objectName()).arg(theme::radiusCard() - kCardBorder));
  hairline::set(card_, theme::HairlineAll, theme::radiusCard());
  if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(card_->graphicsEffect()))
    shadow->setColor(theme::popoverShadowColor());
}

void AnchoredPopup::showAt(QWidget* anchor) {
  anchor_ = anchor;
  anchorPressAt_ = -1;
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
    entrance_->animate(0.0, 1.0);
  }
}

void AnchoredPopup::reposition() {
  if (!anchor_) return;
  QWidget* host = anchor_->window();
  if (!host) return;
  QRect bounds(host->mapToGlobal(QPoint(0, 0)), host->size());
  if (QScreen* screen = host->screen()) {
    const QRect visible = bounds.intersected(screen->availableGeometry());
    if (!visible.isEmpty()) bounds = visible;
  }
  const QPoint below = anchor_->mapToGlobal(QPoint(0, anchor_->height()));
  const int width = qMin(preferredWidth_, qMax(180, bounds.width() - 2 * kWindowEdge));
  const int top = below.y() + 6;
  const int height = cardHeight(width, bounds.bottom() - kWindowEdge - top);
  const int left = qBound(bounds.left() + kWindowEdge, below.x(),
                          qMax(bounds.left() + kWindowEdge, bounds.right() - kWindowEdge - width));
  placed_ = QPoint(left - kShadowX, top - kShadowTop);
  setGeometry(placed_.x(), placed_.y() - entranceLift_, width + 2 * kShadowX, height + kShadowTop + kShadowBottom);
  afterPositioned();
}

void AnchoredPopup::dismiss() {
  if (isVisible()) close();
}

bool AnchoredPopup::takeClosedByAnchorPress() {
  const bool recent = anchorPressAt_ >= 0 && QDateTime::currentMSecsSinceEpoch() - anchorPressAt_ < 400;
  anchorPressAt_ = -1;
  return recent;
}

void AnchoredPopup::mousePressEvent(QMouseEvent* event) {
  const QPoint global = event->globalPosition().toPoint();
  if (cardGeometry().contains(global)) return QWidget::mousePressEvent(event);
  if (anchor_ && QRect(anchor_->mapToGlobal(QPoint(0, 0)), anchor_->size()).contains(global))
    anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
  dismiss();
}

bool AnchoredPopup::eventFilter(QObject* watched, QEvent* event) {
  switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
      auto* widget = qobject_cast<QWidget*>(watched);
      if (!widget || !isVisible() || widget->window() == this) break;
      if (anchor_ && (widget == anchor_ || anchor_->isAncestorOf(widget)))
        anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
      dismiss();
      break;
    }
    case QEvent::Move:
    case QEvent::Resize:
      if (isVisible() && watched_.contains(qobject_cast<QWidget*>(watched)))
        QTimer::singleShot(0, this, [this] { if (isVisible()) reposition(); });
      break;
    case QEvent::Hide:
      if (watched_.contains(qobject_cast<QWidget*>(watched))) QTimer::singleShot(0, this, &AnchoredPopup::dismiss);
      break;
    default:
      break;
  }
  return QWidget::eventFilter(watched, event);
}

void AnchoredPopup::updateMask() {
  const bool composite = windowsComposite(this);
  if (QGraphicsEffect* shadow = card_->graphicsEffect()) shadow->setEnabled(composite);
  if (composite) return clearMask();
  QPainterPath path;
  path.addRoundedRect(QRectF(rect().adjusted(kShadowX, kShadowTop, -kShadowX, -kShadowBottom)),
                      theme::radiusCard(), theme::radiusCard());
  setMask(QRegion(path.toFillPolygon().toPolygon()));
}

void AnchoredPopup::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateMask();
}

void AnchoredPopup::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  updateMask();
  watched_.clear();
  for (QWidget* widget = anchor_; widget; widget = widget->parentWidget()) {
    watched_.append(widget);
    if (widget->isWindow()) break;
  }
  qApp->installEventFilter(this);
  emit visibilityChanged(true);
}

void AnchoredPopup::hideEvent(QHideEvent* event) {
  QWidget::hideEvent(event);
  entrance_->stop();
  entranceLift_ = 0;
  setWindowOpacity(1.0);
  watched_.clear();
  qApp->removeEventFilter(this);
  emit visibilityChanged(false);
}
