// Motion shared by every surface in the app, and the pop-up menus' card.
// Header-only, so every target that shows a menu has it without chrome.cpp.
#pragma once

#include <QApplication>
#include <QCursor>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QMenu>
#include <QLibrary>
#include <QPainter>
#include <QScreen>
#include <QVariant>
#include <QVariantAnimation>
#include <cstdlib>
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

// Whether a see-through pop-up window shows what is behind it. X11 with no
// compositing manager (no owner of _NET_WM_CM_S<screen>) draws a translucent
// window's clear parts black, so there the menus keep the plain card with no
// shadow margin. Every other platform composites.
inline bool translucentPopupsSupported() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN) && !defined(Q_OS_ANDROID) && defined(QT_FEATURE_xcb)
#if QT_FEATURE_xcb > 0
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return true;
  auto* x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
  xcb_connection_t* connection = x11 ? x11->connection() : nullptr;
  if (!connection) return true;
  // libxcb is already loaded by Qt's xcb plugin. Resolved at run time, so the
  // build needs neither its headers nor a link to it; the structs below match
  // xcb's wire layouts for the two requests.
  struct Cookie { unsigned int sequence; };
  struct AtomReply { quint8 responseType, pad0; quint16 sequence; quint32 length; quint32 atom; };
  struct OwnerReply { quint8 responseType, pad0; quint16 sequence; quint32 length; quint32 owner; };
  using InternAtom = Cookie (*)(xcb_connection_t*, quint8, quint16, const char*);
  using InternAtomReply = AtomReply* (*)(xcb_connection_t*, Cookie, void**);
  using GetOwner = Cookie (*)(xcb_connection_t*, quint32);
  using GetOwnerReply = OwnerReply* (*)(xcb_connection_t*, Cookie, void**);
  QLibrary xcb(QStringLiteral("xcb"), 1);
  const auto internAtom = reinterpret_cast<InternAtom>(xcb.resolve("xcb_intern_atom"));
  const auto internAtomReply = reinterpret_cast<InternAtomReply>(xcb.resolve("xcb_intern_atom_reply"));
  const auto getOwner = reinterpret_cast<GetOwner>(xcb.resolve("xcb_get_selection_owner"));
  const auto getOwnerReply = reinterpret_cast<GetOwnerReply>(xcb.resolve("xcb_get_selection_owner_reply"));
  if (!internAtom || !internAtomReply || !getOwner || !getOwnerReply) return true;
  // The screen number from DISPLAY (":0.1" is screen 1), else the first.
  int screen = 0;
  const QByteArray display = qgetenv("DISPLAY");
  const int colon = display.lastIndexOf(':');
  const int dot = display.indexOf('.', colon < 0 ? 0 : colon);
  if (colon >= 0 && dot > colon) screen = display.mid(dot + 1).toInt();
  const QByteArray name = "_NET_WM_CM_S" + QByteArray::number(screen);
  AtomReply* atom = internAtomReply(connection, internAtom(connection, 1, quint16(name.size()), name.constData()), nullptr);
  if (!atom) return true;
  const quint32 selection = atom->atom;
  std::free(atom);
  if (!selection) return false;  // never interned: no compositor has run
  OwnerReply* owner = getOwnerReply(connection, getOwner(connection, selection), nullptr);
  if (!owner) return true;
  const bool composited = owner->owner != 0;
  std::free(owner);
  return composited;
#endif
#endif
  return true;
}

namespace motion_detail {

// The pop-up menu's card: a transparent margin round it holds a small soft
// shadow, painted the way the settings selects paint theirs, so every pop-up
// sits at the same height. It comes in from the pointer: one that opens below
// it drops down a little, one that opens above it rises, fading in as it goes.
class MenuDecor final : public QObject {
 public:
  static constexpr int kShadow = 10;  // transparent margin for the shadow

  // `margin` is the shadow margin the menu's window has round its card: 0
  // where translucent windows are not composited.
  MenuDecor(QMenu* menu, int margin) : QObject(menu), menu_(menu), margin_(margin), animation_(this) {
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
      // Qt has put the window, margin and all, against the point it opens
      // from: below and right of it, or flipped above or to its left where
      // the screen runs out. Shift it per axis so the card itself, not its
      // margin, meets that point, then keep the card on the screen.
      const QRect window = menu_->geometry();
      const QPoint from = QCursor::pos();
      const bool up = window.bottom() < from.y();
      const bool left = window.right() < from.x();
      QPoint home = window.topLeft() + QPoint(left ? margin_ : -margin_, up ? margin_ : -margin_);
      if (margin_ > 0) {
        QScreen* screen = QGuiApplication::screenAt(from);
        if (!screen) screen = menu_->screen();
        if (screen) {
          const QRect available = screen->availableGeometry();
          const QRect card(home + QPoint(margin_, margin_), window.size() - QSize(2 * margin_, 2 * margin_));
          int dx = 0, dy = 0;
          if (card.right() > available.right()) dx = available.right() - card.right();
          if (card.left() + dx < available.left()) dx = available.left() - card.left();
          if (card.bottom() > available.bottom()) dy = available.bottom() - card.bottom();
          if (card.top() + dy < available.top()) dy = available.top() - card.top();
          home += QPoint(dx, dy);
        }
      }
      home_ = home;
      menu_->move(home_);
      if (surfaceMotionEnabled()) {
        rise_ = up ? 6 : -6;
        menu_->setWindowOpacity(0.0);
        menu_->move(home_ + QPoint(0, rise_));
        animation_.start();
      }
    } else if (event->type() == QEvent::Hide && animation_.state() == QAbstractAnimation::Running) {
      animation_.stop();
      menu_->setWindowOpacity(1.0);
    } else if (event->type() == QEvent::Paint && margin_ > 0) {
      // Under the menu's own painting: faint stacked layers, offset down.
      QPainter painter(menu_);
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(Qt::NoPen);
      painter.setBrush(theme::menuShadowLayer());
      const QRectF card = QRectF(menu_->rect()).adjusted(margin_, margin_, -margin_, -margin_);
      for (int i = 1; i <= 6; ++i) {
        const qreal spread = i * 1.25;
        painter.drawRoundedRect(card.adjusted(-spread * 0.6, -spread * 0.2, spread * 0.6, spread), 8 + spread, 8 + spread);
      }
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  QMenu* menu_;
  int margin_;
  QVariantAnimation animation_;
  QPoint home_;
  int rise_ = 0;
};

}  // namespace motion_detail

// Every pop-up menu: the app's menu card with rounded corners and a small
// popover shadow, coming in from the point that opened it.
inline void styleMenu(QMenu* menu) {
  if (!menu) return;
  if (!translucentPopupsSupported()) {
    // Plain X11 would show the shadow margin black: the card alone, square
    // to the window, as before the menus drew their own shadow.
    menu->setStyleSheet(theme::menuCss());
    new motion_detail::MenuDecor(menu, 0);
    return;
  }
  // A see-through frameless window, so the corners outside the radius show
  // what is behind, and the system's own (larger) shadow is left off.
  menu->setWindowFlag(Qt::FramelessWindowHint, true);
  menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
  menu->setAttribute(Qt::WA_TranslucentBackground, true);
  menu->setStyleSheet(theme::menuCss() +
                      QStringLiteral("QMenu { margin: %1px; }").arg(motion_detail::MenuDecor::kShadow));
  new motion_detail::MenuDecor(menu, motion_detail::MenuDecor::kShadow);
}
