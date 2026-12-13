// Motion shared by every surface in the app, and the pop-up menus' card.
// Header-only, so every target that shows a menu has it without chrome.cpp.
#pragma once

#include <QAction>
#include <QActionEvent>
#include <QIcon>
#include <QApplication>
#include <QBitmap>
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
#include "ui_text.h"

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
// corners with its hairline along the rounded edge, antialiased, no shadow,
// its edges on whole device pixels. `opaque`: the window cannot be
// see-through and a mask cuts its corners, so the whole window is filled
// first; the antialiased edge pixels inside the mask then blend with the
// popover colour, never with the black an unpainted window shows.
inline void paintMenuCard(QPainter& painter, const QRectF& rect, bool opaque = false) {
  const qreal radius = theme::menuRadius();
  if (opaque) painter.fillRect(rect, theme::popover());
  const QRectF card = theme::snapToDevice(painter, rect, true);
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(theme::popover());
  painter.drawRoundedRect(card, radius, radius);
  painter.restore();
  theme::paintHairline(painter, card, theme::HairlineAll, radius, theme::borderStrong());
}

// The same rounded shape as a window mask, for where windows cannot be
// see-through: a pixel is in when at least half of it is inside the rounded
// rectangle (an aliased fill samples pixel centres), so all four corners
// come out the same.
inline QRegion menuShape(const QRect& rect) {
  if (rect.isEmpty()) return QRegion(rect);
  QBitmap bits(rect.size());
  bits.fill(Qt::color0);
  QPainter painter(&bits);
  painter.setRenderHint(QPainter::Antialiasing, false);
  painter.setPen(Qt::NoPen);
  painter.setBrush(Qt::color1);
  painter.drawRoundedRect(QRectF(QPointF(0, 0), QSizeF(rect.size())), theme::menuRadius(), theme::menuRadius());
  painter.end();
  return QRegion(bits).translated(rect.topLeft());
}

// How far a menu item's label and shortcut sit in from the item's edges, and
// the least room between the two columns (theme::menuCss() reserves it as the
// item's right padding, ahead of the shortcut column QMenu adds).
constexpr int kMenuItemInset = 12;
constexpr int kMenuShortcutGap = 24;

// One item's text as every menu writes it, for the menus Qt builds itself
// (a text field's Undo, Cut, Paste...): no icon (the items are drawn without
// one, and a theme icon would still reserve its column, widening the menu),
// no mnemonic marker (Qt's Chinese catalogue writes a trailing "(&U)" whose
// width QMenu would still measure), and the app's wording ("撤销", where
// that catalogue says "撤消"). Done to the action itself, before the menu
// measures it, so Qt's menus come out as wide as the app's own.
inline void normalizeMenuAction(QAction* action) {
  if (!action || action->isSeparator()) return;
  if (!action->icon().isNull()) action->setIcon(QIcon());
  const QString text = action->text();
  const qsizetype tab = text.indexOf(u'\t');
  QString label = tab >= 0 ? text.left(tab) : text;
  if (const qsizetype open = label.lastIndexOf(QStringLiteral("(&")); open > 0 && label.endsWith(u')') &&
      label.size() - open == 4) {
    label.truncate(open);
    label = label.trimmed();
  }
  // "撤消" is Qt's catalogue's word, matched and never shown (see
  // tools/check_translations.py); what replaces it is the app's own "Undo".
  label.replace(QStringLiteral("撤消"), ui::tr("撤销"));
  const QString normalized = tab >= 0 ? label + text.mid(tab) : label;
  if (normalized != text) action->setText(normalized);
}

// One menu's items, drawn the same way for every menu: the label left-aligned
// at the item's inset, its shortcut right-aligned at the item's far inset (so
// every shortcut ends on one column), no mnemonic underline, the hover or
// keyboard row on a theme::radiusRow() rounded fill, separators as a hairline.
inline void paintMenuItems(QPainter& painter, QMenu* menu) {
  painter.save();
  painter.setFont(menu->font());
  const QAction* active = menu->activeAction();
  for (QAction* action : menu->actions()) {
    if (!action->isVisible()) continue;
    const QRect item = menu->actionGeometry(action);
    if (item.isEmpty()) continue;
    if (action->isSeparator()) {
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(QPen(theme::border(), theme::hairlineWidth(painter), Qt::SolidLine, Qt::FlatCap));
      const qreal y = item.top() + item.height() / 2.0;
      painter.drawLine(theme::snapLineToDevice(painter, QLineF(item.left() + 8, y, item.right() + 1 - 8, y)));
      continue;
    }
    const bool enabled = action->isEnabled();
    if (action == active && enabled) {
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(Qt::NoPen);
      painter.setBrush(theme::hover());
      painter.drawRoundedRect(theme::snapToDevice(painter, QRectF(item)), theme::radiusRow(), theme::radiusRow());
    }
    QString label = action->text();
    QString keys;
    const qsizetype tab = label.indexOf(u'\t');
    if (tab >= 0) {
      keys = label.mid(tab + 1);
      label.truncate(tab);
    } else if (action->isShortcutVisibleInContextMenu() && !action->shortcut().isEmpty()) {
      keys = action->shortcut().toString(QKeySequence::NativeText);
    }
    // Qt's Chinese catalogue writes mnemonics as a trailing "(&U)"; with the
    // underline hidden that would read "撤消(U)", so drop the whole marker.
    if (const qsizetype open = label.lastIndexOf(QStringLiteral("(&")); open > 0 && label.endsWith(u')') &&
        label.size() - open == 4) {
      label.truncate(open);
      label = label.trimmed();
    }
    const int flags = Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic;
    const QRect text = item.adjusted(kMenuItemInset, 0, -kMenuItemInset, 0);
    painter.setPen(enabled ? theme::text() : theme::disabled());
    painter.drawText(text, flags | Qt::AlignLeft, label);
    if (!keys.isEmpty()) painter.drawText(text, flags | Qt::AlignRight, keys);
    if (action->menu()) {
      // A submenu: a small chevron in the shortcut column.
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setPen(QPen(enabled ? theme::muted() : theme::disabled(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      const QPointF tip(text.right() - 1.0, item.top() + item.height() / 2.0);
      const QPointF points[3] = {tip + QPointF(-3.5, -4), tip, tip + QPointF(-3.5, 4)};
      painter.drawPolyline(points, 3);
    }
  }
  painter.restore();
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
    if (event->type() == QEvent::ActionAdded || event->type() == QEvent::ActionChanged) {
      // Idempotent, so the change it makes (another ActionChanged) stops here.
      normalizeMenuAction(static_cast<QActionEvent*>(event)->action());
    } else if (event->type() == QEvent::Show) {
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
      // The whole menu is drawn here, card and items, in place of the
      // style's menu painting, so every menu (the app's and Qt's own) lays
      // its labels and shortcuts out the same way.
      QPainter painter(menu_);
      paintMenuCard(painter, QRectF(menu_->rect()), masked_);
      paintMenuItems(painter, menu_);
      return true;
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

// A tooltip's window: kept square by Windows 11 (the card has its own
// corners) and, where it cannot be see-through, cut to the card's shape.
class TipDecor final : public QObject {
 public:
  TipDecor(QWidget* tip, bool masked) : QObject(tip), tip_(tip), masked_(masked) { tip->installEventFilter(this); }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched == tip_) {
#ifdef Q_OS_WIN
      if (event->type() == QEvent::Show) keepWindowSquare(tip_->internalWinId());
#endif
      if (event->type() == QEvent::Resize && masked_) tip_->setMask(menuShape(tip_->rect()));
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  QWidget* tip_;
  bool masked_;
};

}  // namespace motion_detail

// A tooltip window (Qt's QTipLabel): the same card as a menu, theme::menuRadius()
// round with a hairline, frameless and without the system's border, shadow or
// corners. Its card is painted by AppStyle (PE_PanelTipLabel). Once, before
// its window exists.
inline void styleTooltip(QWidget* tip) {
  if (!tip || tip->property("velloraTooltipCard").isValid() || tip->testAttribute(Qt::WA_WState_Created)) return;
  tip->setProperty("velloraTooltipCard", true);
  const bool translucent = translucentPopupsSupported();
  tip->overrideWindowFlags(tip->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
  if (translucent) tip->setAttribute(Qt::WA_TranslucentBackground, true);
  new motion_detail::TipDecor(tip, !translucent);
}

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
  for (QAction* action : menu->actions()) motion_detail::normalizeMenuAction(action);
  new motion_detail::MenuDecor(menu, !translucent);
  if (!translucent && !menu->size().isEmpty()) menu->setMask(motion_detail::menuShape(menu->rect()));
}
