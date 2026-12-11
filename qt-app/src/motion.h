// Motion shared by every surface in the app, and the pop-up menus' card.
// Header-only, so every target that shows a menu has it without chrome.cpp.
#pragma once

#include <QApplication>
#include <QCursor>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QMenu>
#include <QPainter>
#include <QVariant>
#include <QVariantAnimation>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "theme.h"

// The search box's 200 ms ease-out: every surface comes and goes at it.
constexpr int kSurfaceMotionMs = 200;

// Off when the system asks for reduced motion.
inline bool surfaceMotionEnabled() {
#ifdef VELLORA_CHROME_UI_TEST_HOOKS
  const QVariant override = qApp->property("velloraTestSurfaceMotion");
  if (override.isValid()) return override.toBool();
#endif
#ifdef Q_OS_WIN
  BOOL enabled = TRUE;
  if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) return enabled;
#endif
  return true;
}

inline QEasingCurve surfaceEasing() {
  QEasingCurve curve(QEasingCurve::BezierSpline);
  curve.addCubicBezierSegment(QPointF(.165, .84), QPointF(.44, 1), QPointF(1, 1));
  return curve;
}

namespace motion_detail {

// The pop-up menu's card: a transparent margin round it holds a small soft
// shadow, painted the way the settings selects paint theirs, so every pop-up
// sits at the same height. It comes in from the pointer: one that opens below
// it drops down a little, one that opens above it rises, fading in as it goes.
class MenuDecor final : public QObject {
 public:
  static constexpr int kShadow = 10;  // transparent margin for the shadow

  explicit MenuDecor(QMenu* menu) : QObject(menu), menu_(menu), animation_(this) {
    animation_.setObjectName(QStringLiteral("menuEnterAnimation"));
    animation_.setDuration(kSurfaceMotionMs);
    animation_.setEasingCurve(surfaceEasing());
    animation_.setStartValue(0.0);
    animation_.setEndValue(1.0);
    connect(&animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      const qreal progress = value.toReal();
      menu_->setWindowOpacity(progress);
      menu_->move(home_ + QPoint(0, qRound(rise_ * (1 - progress))));
    });
    menu->installEventFilter(this);
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched != menu_) return QObject::eventFilter(watched, event);
    if (event->type() == QEvent::Show) {
      // The card, not the window with its shadow margin, starts where the
      // menu was asked to open.
      home_ = menu_->pos() - QPoint(kShadow, kShadow);
      menu_->move(home_);
      if (surfaceMotionEnabled()) {
        rise_ = menu_->geometry().center().y() >= QCursor::pos().y() ? -6 : 6;
        menu_->setWindowOpacity(0.0);
        menu_->move(home_ + QPoint(0, rise_));
        animation_.start();
      }
    } else if (event->type() == QEvent::Hide && animation_.state() == QAbstractAnimation::Running) {
      animation_.stop();
      menu_->setWindowOpacity(1.0);
    } else if (event->type() == QEvent::Paint) {
      // Under the menu's own painting: faint stacked layers, offset down.
      QPainter painter(menu_);
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(Qt::NoPen);
      painter.setBrush(QColor(0, 0, 0, theme::isDark() ? 16 : 6));
      const QRectF card = QRectF(menu_->rect()).adjusted(kShadow, kShadow, -kShadow, -kShadow);
      for (int i = 1; i <= 6; ++i) {
        const qreal spread = i * 1.25;
        painter.drawRoundedRect(card.adjusted(-spread * 0.6, -spread * 0.2, spread * 0.6, spread), 8 + spread, 8 + spread);
      }
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  QMenu* menu_;
  QVariantAnimation animation_;
  QPoint home_;
  int rise_ = 0;
};

}  // namespace motion_detail

// Every pop-up menu: the app's menu card with rounded corners and a small
// popover shadow, coming in from the point that opened it.
inline void styleMenu(QMenu* menu) {
  if (!menu) return;
  // A see-through frameless window, so the corners outside the radius show
  // what is behind, and the system's own (larger) shadow is left off.
  menu->setWindowFlag(Qt::FramelessWindowHint, true);
  menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
  menu->setAttribute(Qt::WA_TranslucentBackground, true);
  menu->setStyleSheet(theme::menuCss() +
                      QStringLiteral("QMenu { margin: %1px; }").arg(motion_detail::MenuDecor::kShadow));
  new motion_detail::MenuDecor(menu);
}
