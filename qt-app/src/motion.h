// Motion shared by every surface in the app, and the pop-up menus' card.
// Header-only, so every target that shows a menu has it without chrome.cpp.
#pragma once

#include <QApplication>
#include <QCursor>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QLibrary>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QVariant>
#include <QVariantAnimation>
#include <cstdlib>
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

// Whether a see-through pop-up window shows what is behind it. X11 with no
// compositing manager (no owner of _NET_WM_CM_S<screen>) draws a translucent
// window's clear parts black; there the menus are cut to their rounded shape
// with a window mask instead. Every other platform composites.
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

// The menu card filling `rect`: the popover surface round theme::menuRadius()
// corners with its hairline along the rounded edge, antialiased, no shadow.
inline void paintMenuCard(QPainter& painter, const QRectF& rect) {
  const qreal radius = theme::menuRadius();
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(theme::popover());
  painter.drawRoundedRect(rect, radius, radius);
  painter.restore();
  theme::paintHairline(painter, rect, theme::HairlineAll, radius, theme::borderStrong());
}

// The same rounded shape as a window mask, for where windows cannot be
// see-through (aliased, but still round).
inline QRegion menuShape(const QRect& rect) {
  QPainterPath path;
  path.addRoundedRect(QRectF(rect), theme::menuRadius(), theme::menuRadius());
  return QRegion(path.toFillPolygon().toPolygon());
}

#ifdef Q_OS_WIN
// Windows 11 may round some pop-up windows itself; the card has its own
// corners, so the window stays square (DWMWA_WINDOW_CORNER_PREFERENCE =
// DWMWCP_DONOTROUND). Resolved at run time: older Windows lacks it and
// ignores the attribute.
inline void keepWindowSquare(WId id) {
  if (!id) return;
  using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static const SetAttribute set = [] {
    const HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    return dwm ? reinterpret_cast<SetAttribute>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")))
               : SetAttribute(nullptr);
  }();
  if (!set) return;
  const DWORD doNotRound = 1;  // DWMWCP_DONOTROUND
  set(reinterpret_cast<HWND>(id), 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &doNotRound, sizeof doNotRound);
}
#endif

// The pop-up menu's card: the window is see-through and the card fills it,
// rounded to theme::menuRadius() with a hairline and no shadow, so only the
// corner pixels are clear and it looks the same on every platform. It comes
// in from the pointer: one that opens below it drops down a little, one that
// opens above it rises, fading in as it goes.
class MenuDecor final : public QObject {
 public:
  // `masked`: the window cannot be see-through, so a mask cuts the corners.
  MenuDecor(QMenu* menu, bool masked) : QObject(menu), menu_(menu), masked_(masked), animation_(this) {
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
#ifdef Q_OS_WIN
      // Created by now (only its handle is read, nothing is made native).
      keepWindowSquare(menu_->internalWinId());
#endif
      // Qt has put the menu against the point it opens from, flipped above
      // or to its left where the screen runs out; the card is the window,
      // with no margin round it, so it lines up as Qt placed it.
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
    } else if (event->type() == QEvent::Resize && masked_) {
      menu_->setMask(menuShape(menu_->rect()));
    } else if (event->type() == QEvent::Paint) {
      // The card under the menu's own painting (its style sheet background
      // is transparent; its items sit inside the padding).
      QPainter painter(menu_);
      paintMenuCard(painter, QRectF(menu_->rect()));
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  QMenu* menu_;
  bool masked_;
  QVariantAnimation animation_;
  QPoint home_;
  int rise_ = 0;
};

}  // namespace motion_detail

// Every pop-up menu: the app's popover card with theme::menuRadius()
// corners, coming in from the point that opened it. Frameless, see-through
// round its corners and without the system's drop shadow (Windows and macOS
// add one to pop-up windows otherwise), so nothing differs by platform.
// Menus the app makes call it; AppStyle::polish calls it for every other
// QMenu (Qt's own text field menus). Once per menu, before its window exists.
inline void styleMenu(QMenu* menu) {
  if (!menu || menu->property("velloraMenuRadius").isValid()) return;
  menu->setProperty("velloraMenuRadius", theme::menuRadius());
  const bool created = menu->testAttribute(Qt::WA_WState_Created);
  const bool translucent = !created && translucentPopupsSupported();
  if (!created)
    menu->overrideWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
  if (translucent) menu->setAttribute(Qt::WA_TranslucentBackground, true);
  menu->setStyleSheet(theme::menuCss());
  new motion_detail::MenuDecor(menu, !translucent);
  if (!translucent && !menu->size().isEmpty()) menu->setMask(motion_detail::menuShape(menu->rect()));
}
