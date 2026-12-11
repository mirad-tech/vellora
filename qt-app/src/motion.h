// Motion shared by every surface in the app, and the pop-up menus' card.
// Header-only, so every target that shows a menu has it without chrome.cpp.
#pragma once

#include <QApplication>
#include <QCursor>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QMenu>
#include <QOperatingSystemVersion>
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

// A menu comes in from the pointer: one that opens below it drops down a
// little, one that opens above it rises, fading in as it goes.
class MenuMotion final : public QObject {
 public:
  explicit MenuMotion(QMenu* menu) : QObject(menu), menu_(menu), animation_(this) {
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
    if (watched == menu_ && event->type() == QEvent::Show && surfaceMotionEnabled()) {
      home_ = menu_->pos();
      rise_ = menu_->geometry().center().y() >= QCursor::pos().y() ? -6 : 6;
      menu_->setWindowOpacity(0.0);
      menu_->move(home_ + QPoint(0, rise_));
      animation_.start();
    } else if (watched == menu_ && event->type() == QEvent::Hide &&
               animation_.state() == QAbstractAnimation::Running) {
      animation_.stop();
      menu_->setWindowOpacity(1.0);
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

// Every pop-up menu: the app's menu card with rounded corners and a popover
// shadow, coming in from the point that opened it.
inline void styleMenu(QMenu* menu) {
  if (!menu) return;
  QString css = theme::menuCss();
#ifdef Q_OS_WIN
  // Windows 11 rounds the menu window itself, with the system's soft shadow
  // following the corners, and draws its edge in the menu's line colour.
  if (QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11 &&
      QGuiApplication::platformName() == QStringLiteral("windows")) {
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static const DwmSetWindowAttributeFn setAttr = []() -> DwmSetWindowAttributeFn {
      HMODULE module = GetModuleHandleW(L"dwmapi.dll");
      if (!module) module = LoadLibraryW(L"dwmapi.dll");
      return module ? reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(module, "DwmSetWindowAttribute"))
                    : nullptr;
    }();
    const HWND hwnd = setAttr ? reinterpret_cast<HWND>(menu->winId()) : nullptr;
    constexpr DWORD kCornerPreference = 33, kBorderColour = 34;
    const DWORD round = 2;
    if (hwnd && SUCCEEDED(setAttr(hwnd, kCornerPreference, &round, sizeof(round)))) {
      // The line colour over the menu, as one solid colour.
      const QColor line = theme::border(), card = theme::raised();
      const qreal a = line.alphaF();
      const COLORREF edge = RGB(qRound(line.red() * a + card.red() * (1 - a)),
                                qRound(line.green() * a + card.green() * (1 - a)),
                                qRound(line.blue() * a + card.blue() * (1 - a)));
      setAttr(hwnd, kBorderColour, &edge, sizeof(edge));
      css.replace(QStringLiteral("border: 1px solid"), QStringLiteral("border: 0px solid"));
      css.replace(QStringLiteral("border-radius: 8px; padding: 4px"), QStringLiteral("border-radius: 0; padding: 5px"));
      menu->setStyleSheet(css);
      new motion_detail::MenuMotion(menu);
      return;
    }
  }
#endif
  // Elsewhere the window is see-through and frameless, so the corners outside
  // the radius show what is behind instead of a square edge.
  menu->setWindowFlag(Qt::FramelessWindowHint, true);
  menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
  menu->setAttribute(Qt::WA_TranslucentBackground, true);
  menu->setStyleSheet(css);
  new motion_detail::MenuMotion(menu);
}
