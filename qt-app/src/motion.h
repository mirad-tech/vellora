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

// Every surface comes and goes at --cds-dur-base with --cds-ease-out.
constexpr int kSurfaceMotionMs = theme::kDurBase;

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

inline QEasingCurve surfaceEasing() { return theme::easeOut(); }

namespace motion_detail {

// The pop-up menu's card: opaque and square to its window (a top-level
// pop-up is only see-through where a compositor runs), with a hairline and no
// shadow, so it looks the same on every platform. It comes in from the
// pointer: one that opens below it drops down a little, one that opens above
// it rises, fading in as it goes.
class MenuDecor final : public QObject {
 public:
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
      // Qt has put the menu against the point it opens from, flipped above
      // or to its left where the screen runs out; the card is the window.
      home_ = menu_->pos();
      const bool up = menu_->geometry().bottom() < QCursor::pos().y();
      if (surfaceMotionEnabled()) {
        rise_ = up ? 6 : -6;
        menu_->setWindowOpacity(0.0);
        menu_->move(home_ + QPoint(0, rise_));
        animation_.start();
      }
    } else if (event->type() == QEvent::Hide && animation_.state() == QAbstractAnimation::Running) {
      animation_.stop();
      menu_->setWindowOpacity(1.0);
      menu_->move(home_);
    } else if (event->type() == QEvent::Paint && !busy_) {
      // The menu's own painting, then its hairline on top.
      busy_ = true;
      watched->event(event);
      busy_ = false;
      QPainter painter(menu_);
      theme::paintHairline(painter, QRectF(menu_->rect()), theme::HairlineAll, 0, theme::borderStrong());
      return true;
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  QMenu* menu_;
  QVariantAnimation animation_;
  QPoint home_;
  int rise_ = 0;
  bool busy_ = false;
};

}  // namespace motion_detail

// Every pop-up menu: the app's popover card, coming in from the point that
// opened it. Frameless and without the system's drop shadow (Windows and
// macOS add one to pop-up windows otherwise), so nothing differs by platform.
inline void styleMenu(QMenu* menu) {
  if (!menu) return;
  menu->setWindowFlag(Qt::FramelessWindowHint, true);
  menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
  menu->setStyleSheet(theme::menuCss());
  new motion_detail::MenuDecor(menu);
}
