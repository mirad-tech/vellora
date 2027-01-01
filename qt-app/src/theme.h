// Design tokens lifted from the legacy stylesheet (:root in src/styles.css) so
// the native shell renders the same warm-grey surface, spacing and motion.
#pragma once

#include <QColor>
#include <QEasingCurve>
#include <QList>
#include <QMargins>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <cmath>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMetaObject>
#include <QPalette>
#include <QString>
#include <QStringList>
#include <QStyleHints>
#include <QVariant>
#include <QtGlobal>

namespace theme {

// The user's theme choice (Settings > Theme). System follows the platform's
// colour scheme, which is the behaviour before the setting existed.
enum class Mode { System = 0, Light = 1, Dark = 2 };

inline QVariant appProperty(const char* name) {
  return QGuiApplication::instance() ? QGuiApplication::instance()->property(name) : QVariant();
}

inline void setAppProperty(const char* name, const QVariant& value) {
  if (QGuiApplication::instance()) QGuiApplication::instance()->setProperty(name, value);
}

inline Mode mode() {
  const int value = appProperty("velloraThemeMode").toInt();
  return value == 1 ? Mode::Light : value == 2 ? Mode::Dark : Mode::System;
}

// While a ThemeScope lives, isDark() returns its value whatever the app's
// theme: an export lays out and paints consistently without touching the
// user's choice. Only for synchronous work on the current thread.
inline int& forcedDarkOverride() {
  thread_local int state = -1;  // -1: follow theme, 0: light, 1: dark
  return state;
}

class ThemeScope {
 public:
  explicit ThemeScope(bool dark) : previous_(forcedDarkOverride()) { forcedDarkOverride() = dark ? 1 : 0; }
  ~ThemeScope() { forcedDarkOverride() = previous_; }
  ThemeScope(const ThemeScope&) = delete;
  ThemeScope& operator=(const ThemeScope&) = delete;

 private:
  int previous_;
};

class LightScope : public ThemeScope {
 public:
  LightScope() : ThemeScope(false) {}
};

inline bool isDark() {
  if (QGuiApplication::instance() == nullptr) return false;
  if (forcedDarkOverride() >= 0) return forcedDarkOverride() == 1;
#ifdef VELLORA_THEME_TEST_HOOKS
  const QVariant override = QGuiApplication::instance()->property("velloraTestDark");
  if (override.isValid()) return override.toBool();
#endif
  if (mode() != Mode::System) return mode() == Mode::Dark;
  const QStyleHints* hints = QGuiApplication::styleHints();
  return hints != nullptr && hints->colorScheme() == Qt::ColorScheme::Dark;
}

// Applies a theme choice. Every themed widget already re-styles itself on
// QStyleHints::colorSchemeChanged, so that signal is emitted with the effective
// scheme: the same path a system light/dark switch takes. The request is also
// passed to Qt, so platforms that support it theme their native parts too.
inline void setMode(Mode next) {
  auto* app = QGuiApplication::instance();
  QStyleHints* hints = QGuiApplication::styleHints();
  if (app == nullptr || hints == nullptr) return;
  // Choosing System when nothing else was chosen changes nothing at all.
  if (mode() == next) return;
  app->setProperty("velloraThemeMode", static_cast<int>(next));
  hints->setColorScheme(next == Mode::Light  ? Qt::ColorScheme::Light
                        : next == Mode::Dark ? Qt::ColorScheme::Dark
                                             : Qt::ColorScheme::Unknown);
  const Qt::ColorScheme effective = isDark() ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
  QMetaObject::invokeMethod(hints, "colorSchemeChanged", Qt::DirectConnection,
                            Q_ARG(Qt::ColorScheme, effective));
}

inline QColor pick(const QColor& light, const QColor& dark) {
  return isDark() ? dark : light;
}

inline QString rgbaCss(const QColor& colour) {
  return QStringLiteral("rgba(%1,%2,%3,%4)")
      .arg(colour.red())
      .arg(colour.green())
      .arg(colour.blue())
      .arg(QString::number(colour.alphaF(), 'f', 3));
}

// ---------------------------------------------------------------- Colours
// Values from the open-claude-ui teardown of the CDS tokens (cds-theme.css,
// gray ramp gray-0 ... gray-900). Light first, dark second.
//   bg()       --cds-surface-0: window, toolbar, sidebar   (gray-20 / gray-900)
//   surface()  --cds-surface-1: the document canvas        (gray-10 / gray-850)
//   raised()   --cds-surface-2: cards, panels, dialogs     (gray-0  / gray-830)
//   popover()  --cds-surface-popover: menus, select lists  (gray-0  / gray-750)
inline QColor bg() { return pick(QColor("#f9f9f7"), QColor("#0b0b0b")); }
inline QColor surface() { return pick(QColor("#fcfcfb"), QColor("#151515")); }
inline QColor raised() { return pick(QColor("#ffffff"), QColor("#1a1a19")); }
inline QColor popover() { return pick(QColor("#ffffff"), QColor("#2c2c2a")); }
// Neutral text scale: --cds-text-primary / -secondary / -muted. text() is also
// the primary (near-black) control fill, so it keeps Vellora's own values.
inline QColor text() { return pick(QColor("#0b0b0b"), QColor("#ededeb")); }
inline QColor muted() { return pick(QColor("#52514e"), QColor("#c3c2b7")); }
inline QColor faint() { return pick(QColor("#898781"), QColor("#898781")); }
// faint() when it is text (hints, placeholders, captions): at least 4.5:1
// against every surface it sits on, hover fills and dark popovers included.
inline QColor faintText() { return pick(QColor("#6b6964"), QColor("#9a9892")); }
inline QColor disabled() { return pick(QColor("#b6b5b2"), QColor("#5c5b57")); }

// ---------------------------------------------------------------- Accent roles
// Vellora's accent scheme, kept in one place so a later switch is a token
// change only: near-black primary controls (text() / primaryHover()), a warm
// selection and warm search hits, and the blue accent for links only.
inline QColor primaryHover() { return pick(QColor("#2c2c2a"), QColor("#d8d8d4")); }
// Window-inactive desaturation (CDS [data-window-active=false]): while none of
// Vellora's windows is active, primary fills turn gray-450 (hover gray-400) in
// both themes, so the app reads as in the background. Offscreen test runs
// have no active window at all and count as active.
inline bool windowActive() {
  const QVariant forced = appProperty("velloraTestWindowInactive");
  if (forced.isValid()) return !forced.toBool();
  if (QGuiApplication::instance() == nullptr) return true;
  const QString platform = QGuiApplication::platformName();
  if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal")) return true;
  return QGuiApplication::applicationState() == Qt::ApplicationActive;
}
inline QColor primaryFill() { return windowActive() ? text() : QColor("#7b7974"); }
inline QColor primaryFillHover() { return windowActive() ? primaryHover() : QColor("#898781"); }
// The primary fill for a style sheet selector, appended after its own rules.
inline QString primaryFillCss(const QString& selector) {
  return QStringLiteral("%1 { background: %2; border-color: %2; } %1:hover { background: %3; }")
      .arg(selector, primaryFill().name(), primaryFillHover().name());
}
inline QColor accent() { return pick(QColor("#184f95"), QColor("#6cb0f5")); }
inline QColor linkUnderline() { return pick(QColor("#86b6ef"), QColor("#3b6ea5")); }
// Kept for tests that prove it is never drawn: Vellora paints no focus ring,
// outline or focus border anywhere (see AppStyle).
inline QColor focusRing() { return pick(QColor("#2a78d6"), QColor("#5aa3f0")); }
// GitHub alert colours for callouts: note, tip, important, warning, caution (1 to 5).
inline QColor callout(int kind) {
  static constexpr QRgb kTable[6][2] = {
      {0x52514e, 0xc3c2b7}, {0x0969da, 0x4493f8}, {0x1a7f37, 0x3fb950},
      {0x8250df, 0xab7df8}, {0x9a6700, 0xd29922}, {0xd1242f, 0xf85149},
  };
  const auto& pair = kTable[kind >= 1 && kind <= 5 ? kind : 0];
  return pick(QColor(pair[0]), QColor(pair[1]));
}
inline QColor codeBg() { return pick(QColor("#f3f3f0"), QColor("#20201f")); }
// Vellora-specific warm selection, not an official Claude brand token. Search hits
// deliberately retain their separate hit()/searchCurrentBg() colours.
inline QColor selectionBg() { return pick(QColor("#e8d8c8"), QColor("#4a3b2e")); }
inline QColor selectionText() { return text(); }
inline QPalette selectionPalette(QPalette palette, const QColor& bg = selectionBg(),
                                 const QColor& fg = selectionText()) {
  palette.setColor(QPalette::Highlight, bg);
  palette.setColor(QPalette::HighlightedText, fg);
  return palette;
}
inline QColor searchCurrentBg() { return pick(QColor("#9a4f35"), QColor("#a84f32")); }
inline QColor searchCurrentText() { return QColor("#ffffff"); }
inline QColor hit() { return pick(QColor("#f3e6bd"), QColor("#594a21")); }
inline QColor danger() { return pick(QColor("#bd503f"), QColor("#e57363")); }
inline QColor dangerText() { return pick(QColor("#a33125"), QColor("#f08070")); }
inline QColor dangerBg() { return pick(QColor("#faeeeb"), QColor("#3b2220")); }
inline QColor dangerBgHover() { return pick(QColor("#f5dfd9"), QColor("#4b2b28")); }
// Semantic status tokens (success, warning, diff) used by banners, updates, and diff views.
inline QColor success() { return pick(QColor("#1a7f37"), QColor("#3fb950")); }
inline QColor successText() { return pick(QColor("#14532d"), QColor("#86efac")); }
inline QColor successBg() { return pick(QColor(26, 127, 55, 26), QColor(63, 185, 80, 44)); }
inline QColor warning() { return pick(QColor("#9a6700"), QColor("#d29922")); }
inline QColor warningText() { return pick(QColor("#7a5612"), QColor("#e5c47a")); }
inline QColor warningBg() { return pick(QColor("#faf3df"), QColor("#2d2719")); }
inline QColor diffRemovedText() { return pick(QColor("#88131d"), QColor("#fca5a5")); }
inline QColor diffRemovedBg() { return pick(QColor(209, 36, 47, 28), QColor(248, 81, 73, 44)); }
inline QColor popoverShadowColor() { return pick(QColor(11, 11, 11, 32), QColor(0, 0, 0, 128)); }

// The --cds-alpha-* ramp: the primary ink (gray-900 light, gray-0 dark) at a
// fixed opacity, so lines and fills sit on any surface.
inline QColor inkAlpha(int lightAlpha, int darkAlpha) {
  return pick(QColor(11, 11, 11, lightAlpha), QColor(255, 255, 255, darkAlpha));
}
inline QColor border() { return inkAlpha(26, 26); }         // alpha-2, 10 %
inline QColor borderStrong() { return inkAlpha(51, 51); }   // alpha-3, 20 %
inline QColor hover() { return inkAlpha(13, 13); }          // alpha-1, fill-ghost-hover
inline QColor pressed() { return inkAlpha(26, 26); }        // alpha-2, fill-ghost-selected
// Secondary buttons: a borderless fill (CdsButton secondary).
inline QColor secondaryFill() { return pick(QColor(0, 0, 0, 15), QColor(255, 255, 255, 26)); }
inline QColor secondaryFillHover() { return pick(QColor(0, 0, 0, 26), QColor(255, 255, 255, 38)); }
// Segmented control: --cds-segmented-track / -thumb.
inline QColor segmentedTrack() { return pick(QColor(0, 0, 0, 15), QColor(255, 255, 255, 20)); }
inline QColor segmentedThumb() { return popover(); }
inline QColor scrollbarThumb() { return borderStrong(); }
inline QColor scrollbarThumbHover() { return inkAlpha(89, 89); }
inline QColor codeScrollTrack() { return inkAlpha(16, 16); }
inline QColor codeScrollThumb() { return inkAlpha(70, 70); }
// The dialog backdrop: black at 40 %, as the confirmation dialog's bg-black/40.
inline QColor scrim() { return QColor(0, 0, 0, 102); }

// ---------------------------------------------------------------- Spacing (strict 4/8pt scale)
// Every layout margin, padding, and gap derives from this 7-step scale.
constexpr int kSpaceXs = 4;
constexpr int kSpaceSm = 8;
constexpr int kSpaceMd = 12;
constexpr int kSpaceLg = 16;
constexpr int kSpaceXl = 24;
constexpr int kSpace2Xl = 32;
constexpr int kSpace3Xl = 48;

// ---------------------------------------------------------------- Geometry
// Device-independent pixels, the same on every platform.
constexpr int radiusBadge() { return 4; }     // badges, tags, diff pills, close hits
constexpr int radiusRow() { return 6; }       // --cds-radius--xs: rows inside menus and lists
constexpr int radiusControl() { return 8; }   // --cds-radius: buttons, selects, segments
// Every menu: pop-up and context menus, the settings selects' option lists.
// One radius for all of them on every platform, the control radius.
constexpr int menuRadius() { return radiusControl(); }
constexpr int radiusCard() { return 12; }     // --cds-panel-radius: cards and floating panels
constexpr int radiusInput() { return 12; }    // search and filter fields (aligned to 4/8pt scale)
constexpr int radiusDialog() { return 16; }   // --cds-radius-dialog
constexpr int controlHeight() { return 32; }  // --cds-h-control
constexpr int compactControlHeight() { return 24; }
constexpr int rowHeight() { return 32; }
constexpr int iconSize() { return 16; }
constexpr int iconGrid() { return 20; }

// A hairline (--cds-ring-hairline, Claude 2.0's 0.5 px border-0.5): exactly
// one device pixel, so 1 px at 100 %, 0.5 px at 200 %, 0.8 px at 125 %.
inline qreal hairlineWidth(qreal devicePixelRatio) {
  return devicePixelRatio > 1.0 ? 1.0 / devicePixelRatio : 1.0;
}
// From the painter's own scale to device pixels where it has one: a widget
// painted through a graphics effect's picture (or rendered into a scaled
// image) can report a device ratio of 1 while its painter maps one logical
// pixel to 1.5 device pixels, and a 1px pen there was two soft columns.
inline qreal hairlineWidth(const QPainter& painter) {
  if (painter.isActive()) {
    const QTransform& t = painter.deviceTransform();
    if (t.type() <= QTransform::TxScale && qFuzzyCompare(qAbs(t.m11()), qAbs(t.m22())) && qAbs(t.m11()) > 1.0 + 1e-6)
      return hairlineWidth(qAbs(t.m11()));
  }
  return hairlineWidth(painter.device() ? painter.device()->devicePixelRatioF() : 1.0);
}
// `rect` (in the painter's coordinates) with its edges on whole device
// pixels, so a fill or a line along it is crisp at any scale (150 % puts an
// odd logical edge, or a child widget's offset, on half a device pixel).
// `inward` moves each edge inside the rectangle, for an edge that must stay
// within its widget; otherwise each edge goes to the nearest pixel.
inline QRectF snapToDevice(const QPainter& painter, const QRectF& rect, bool inward = false) {
  if (!painter.isActive() || rect.isEmpty()) return rect;
  const QTransform& t = painter.deviceTransform();
  if (t.type() > QTransform::TxScale || !t.isInvertible()) return rect;
  const QRectF d = t.mapRect(rect);
  constexpr qreal e = 0.01;
  const QRectF s = inward ? QRectF(QPointF(std::ceil(d.left() - e), std::ceil(d.top() - e)),
                                   QPointF(std::floor(d.right() + e), std::floor(d.bottom() + e)))
                          : QRectF(QPointF(std::round(d.left()), std::round(d.top())),
                                   QPointF(std::round(d.right()), std::round(d.bottom())));
  if (s.width() < 1 || s.height() < 1) return rect;
  return t.inverted().mapRect(s);
}
// A horizontal or vertical line moved onto the middle of a device pixel row
// or column, so a one-device-pixel pen covers exactly one.
inline QLineF snapLineToDevice(const QPainter& painter, const QLineF& line) {
  if (!painter.isActive()) return line;
  const QTransform& t = painter.deviceTransform();
  if (t.type() > QTransform::TxScale || !t.isInvertible()) return line;
  QLineF d = t.map(line);
  auto mid = [](qreal v) { return std::floor(v + 0.01) + 0.5; };
  if (qFuzzyCompare(d.y1(), d.y2())) {
    const qreal y = mid(d.y1() - 0.5);
    d.setLine(std::round(d.x1()), y, std::round(d.x2()), y);
  } else if (qFuzzyCompare(d.x1(), d.x2())) {
    const qreal x = mid(d.x1() - 0.5);
    d.setLine(x, std::round(d.y1()), x, std::round(d.y2()));
  } else {
    return line;
  }
  return t.inverted().map(d);
}

// Horizontal and vertical hairlines as one shape to fill: each line a one
// device pixel band on whole device pixels (snapLineToDevice), all of them
// in one winding path, so a pixel two lines cross is filled once. A line
// that is neither horizontal nor vertical is stroked into the path as is.
inline QPainterPath hairlineGridPath(const QPainter& painter, const QList<QLineF>& lines) {
  const qreal w = hairlineWidth(painter);
  QPainterPath path;
  path.setFillRule(Qt::WindingFill);
  for (const QLineF& raw : lines) {
    const QLineF line = snapLineToDevice(painter, raw);
    if (qFuzzyCompare(line.y1(), line.y2())) {
      path.addRect(QRectF(QPointF(qMin(line.x1(), line.x2()), line.y1() - w / 2),
                          QPointF(qMax(line.x1(), line.x2()), line.y1() + w / 2)));
    } else if (qFuzzyCompare(line.x1(), line.x2())) {
      path.addRect(QRectF(QPointF(line.x1() - w / 2, qMin(line.y1(), line.y2())),
                          QPointF(line.x1() + w / 2, qMax(line.y1(), line.y2()))));
    } else {
      QPainterPath single(line.p1());
      single.lineTo(line.p2());
      QPainterPathStroker stroker;
      stroker.setWidth(w);
      stroker.setCapStyle(Qt::FlatCap);
      path.addPath(stroker.createStroke(single));
    }
  }
  return path;
}

enum HairlineSide { HairlineTop = 1, HairlineRight = 2, HairlineBottom = 4, HairlineLeft = 8, HairlineAll = 15 };
// Strokes the inside edge of `outer` (a widget's rectangle): all four sides
// round `radius`, or only the sides asked for, straight. The edges are moved
// in to whole device pixels first, so each side is one crisp device pixel.
inline void paintHairline(QPainter& painter, const QRectF& rect, int sides, qreal radius,
                          const QColor& colour = border()) {
  if (sides == 0 || rect.isEmpty()) return;
  const QRectF outer = snapToDevice(painter, rect, true);
  const qreal w = hairlineWidth(painter);
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(colour, w, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
  const QRectF line = outer.adjusted(w / 2, w / 2, -w / 2, -w / 2);
  if (sides == HairlineAll) {
    if (radius > 0) painter.drawRoundedRect(line, qMax<qreal>(0, radius - w / 2), qMax<qreal>(0, radius - w / 2));
    else painter.drawRect(line);
  } else {
    if (sides & HairlineTop) painter.drawLine(QPointF(outer.left(), line.top()), QPointF(outer.right(), line.top()));
    if (sides & HairlineBottom) painter.drawLine(QPointF(outer.left(), line.bottom()), QPointF(outer.right(), line.bottom()));
    if (sides & HairlineLeft) painter.drawLine(QPointF(line.left(), outer.top()), QPointF(line.left(), outer.bottom()));
    if (sides & HairlineRight) painter.drawLine(QPointF(line.right(), outer.top()), QPointF(line.right(), outer.bottom()));
  }
  painter.restore();
}

// ---------------------------------------------------------------- Card shadow
// The one shadow left in the app: --cds-panel-shadow's --cds-shadow-sm, under
// cards only (dialogs, floating panels, settings cards). Menus, select lists,
// popovers and tooltips have none. Self-painted, so it is the same everywhere.
//   light: 0 1px 2px gray-900/6 %, 0 2px 8px gray-900/8 %
//   dark:  0 1px 2px gray-900/8 %, 0 2px 8px rgba(0,0,0,.24)
struct ShadowLayer {
  qreal offsetY;
  qreal blur;
  QColor color;
};
inline QList<ShadowLayer> cardShadow() {
  return isDark() ? QList<ShadowLayer>{{1, 2, QColor(11, 11, 11, 20)}, {2, 8, QColor(0, 0, 0, 61)}}
                  : QList<ShadowLayer>{{1, 2, QColor(11, 11, 11, 15)}, {2, 8, QColor(11, 11, 11, 20)}};
}
// How far the card shadow reaches past the card on each side.
inline QMargins cardShadowMargins() { return QMargins(4, 3, 4, 6); }
// Paints the card shadow under the rounded rectangle `card`: each layer as a
// stack of faint rounded rectangles stepping through its blur, the CSS box
// shadow's soft edge without a blur pass.
inline void paintCardShadow(QPainter& painter, const QRectF& card, qreal radius) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  for (const ShadowLayer& layer : cardShadow()) {
    const int steps = qMax(2, qRound(layer.blur));
    QColor step = layer.color;
    step.setAlphaF(1.0 - std::pow(1.0 - layer.color.alphaF(), 1.0 / steps));
    painter.setBrush(step);
    for (int i = 0; i < steps; ++i) {
      // From blur/2 outside the edge to blur/2 inside it.
      const qreal grow = layer.blur / 2 - (i + 0.5) * layer.blur / steps;
      const QRectF rect = card.translated(0, layer.offsetY).adjusted(-grow, -grow, grow, grow);
      const qreal r = qMax<qreal>(0, radius + grow);
      painter.drawRoundedRect(rect, r, r);
    }
  }
  painter.restore();
}

// How far a surface sits above the page. A card gets the card shadow; every
// other surface (menus, select lists, the settings page) gets none.
enum class Elevation { None, Card };

// ---------------------------------------------------------------- Motion
// --cds-dur-*: snap 120 / base 200 / slow 450 ms.
constexpr int kDurSnap = 120;
constexpr int kDurBase = 200;
constexpr int kDurSlow = 450;
inline QEasingCurve bezier(qreal x1, qreal y1, qreal x2, qreal y2) {
  QEasingCurve curve(QEasingCurve::BezierSpline);
  curve.addCubicBezierSegment(QPointF(x1, y1), QPointF(x2, y2), QPointF(1, 1));
  return curve;
}
inline QEasingCurve easeOut() { return bezier(.165, .84, .44, 1); }      // --cds-ease-out
inline QEasingCurve easeSnap() { return bezier(.32, .72, 0, 1); }        // --cds-ease-snap

// Every pop-up menu in the app (document, source, file tree, export, and
// Qt's own text field menus) on a see-through window. Only the geometry comes
// from here: the card, its menuRadius() corners and hairline, and the items
// (labels, shortcuts, hover rows, separators) are painted by styleMenu()
// (motion.h), the same way on every platform. The 1px transparent border
// keeps the hairline's room; an item's right padding is its inset plus the
// least gap before the shortcut column, which QMenu adds after it.
inline QString menuCss() {
  return QStringLiteral(
             "QMenu { background: transparent; border: 1px solid transparent; border-radius: 0; padding: 4px; color: %1; font-size: 13px; }"
             "QMenu::item { padding: 8px %2px 8px %3px; background: transparent; }"
             "QMenu::separator { height: 1px; background: transparent; margin: 4px 8px; }")
      .arg(text().name())
      .arg(kSpaceMd + kSpaceXl)
      .arg(kSpaceMd);
}

// Shared semantic button, input, combo-box, segmented-control and banner styles
// for native dialogs (Export, History, Diff, Share Card) so every surface shares
// identical interaction states, radii, and 4/8pt padding.
inline QString dialogControlsCss() {
  const QString rCtrl = QString::number(radiusControl());
  const QString rRow = QString::number(radiusRow());
  const QString borderCss = rgbaCss(border());
  const QString borderStrongCss = rgbaCss(borderStrong());
  const QString secFill = rgbaCss(secondaryFill());
  const QString secHover = rgbaCss(secondaryFillHover());
  const QString ghostHover = rgbaCss(hover());
  const QString ghostPressed = rgbaCss(pressed());
  const QString textName = text().name();
  const QString mutedName = muted().name();
  const QString disabledName = disabled().name();
  const QString raisedName = raised().name();
  const QString surfaceName = surface().name();
  const QString primaryName = primaryFill().name();
  const QString primaryHoverName = primaryFillHover().name();

  const QString buttons =
      QStringLiteral(
          "QPushButton { background: %1; color: %2; border: 0; border-radius: %3px; padding: 0 16px;"
          "  font-size: 13px; font-weight: 500; }"
          "QPushButton:hover:enabled { background: %4; }"
          "QPushButton:pressed:enabled { background: %5; }"
          "QPushButton:disabled { color: %6; background: %1; }"
          "QPushButton:focus { outline: 0; }"
          "QPushButton[primary=\"true\"] { background: %7; color: %8; border: 0; }"
          "QPushButton[primary=\"true\"]:hover:enabled { background: %9; }"
          "QPushButton[primary=\"true\"]:pressed:enabled { background: %13; color: %8; }"
          "QPushButton[primary=\"true\"]:disabled { background: %1; color: %6; }"
          "QPushButton[destructive=\"true\"] { background: %10; color: %11; border: 0; }"
          "QPushButton[destructive=\"true\"]:hover:enabled { background: %12; }"
          "QPushButton[destructive=\"true\"]:pressed:enabled { background: %12; }"
          "QPushButton[destructive=\"true\"]:disabled { background: %1; color: %6; }"
          "QPushButton[ghostDanger=\"true\"] { background: transparent; color: %11; border: 0; padding: 0 12px; }"
          "QPushButton[ghostDanger=\"true\"]:hover:enabled { background: %10; }"
          "QPushButton[ghostDanger=\"true\"]:pressed:enabled { background: %12; }"
          "QPushButton[ghostDanger=\"true\"]:disabled { color: %6; background: transparent; }")
          .arg(secFill, textName, rCtrl, secHover, ghostPressed, disabledName, primaryName, raisedName,
               primaryHoverName)
          .arg(dangerBg().name(), dangerText().name(), dangerBgHover().name(), mutedName);

  const QString segments =
      QStringLiteral(
          "QFrame[segmentTrack=\"true\"] { background: %1; border-radius: %2px; }"
          "QPushButton[segment=\"true\"] { background: transparent; color: %3; border: 0; border-radius: %4px;"
          "  padding: 0 12px; font-size: 13px; font-weight: 500; }"
          "QPushButton[segment=\"true\"]:hover:enabled { color: %5; background: %6; }"
          "QPushButton[segment=\"true\"]:pressed:enabled { color: %5; background: %8; }"
          "QPushButton[segment=\"true\"][active=\"true\"]:enabled, QPushButton[segment=\"true\"]:checked:enabled {"
          "  background: %5; color: %7; }")
          .arg(rgbaCss(segmentedTrack()), rCtrl, mutedName, rRow, textName, ghostHover, raisedName, ghostPressed);

  const QString fields =
      QStringLiteral(
          "QLineEdit { background: %1; color: %2; border: 1px solid %3; border-radius: %4px; padding: 0 12px;"
          "  selection-background-color: %5; selection-color: %2; }"
          "QLineEdit:hover:enabled { border-color: %6; }"
          "QLineEdit:focus { outline: 0; }"
          "QLineEdit:disabled { color: %7; background: %8; }"
          "QComboBox { background: %8; color: %2; border: 1px solid %3; border-radius: %4px; padding: 0 8px 0 12px; }"
          "QComboBox::drop-down { border: 0; width: 24px; }"
          "QComboBox:hover:enabled { border-color: %6; }"
          "QComboBox:focus { outline: 0; }"
          "QComboBox QAbstractItemView { background: %9; color: %2; selection-background-color: %10;"
          "  selection-color: %2; border: 1px solid %3; border-radius: %4px; padding: 4px; outline: 0; }"
          "QComboBox QAbstractItemView::item { padding: 4px 8px; border-radius: 4px; }"
          "QCheckBox { color: %2; spacing: 8px; }"
          "QCheckBox::indicator { width: 14px; height: 14px; }"
          "QLabel[banner=\"true\"] { background: %11; color: %12; border: 1px solid %3; border-radius: %4px;"
          "  padding: 8px 12px; }")
          .arg(surfaceName, textName, borderCss, rCtrl, selectionBg().name(), borderStrongCss, disabledName,
               raisedName, popover().name())
          .arg(ghostPressed, warningBg().name(), warningText().name());

  return buttons + segments + fields;
}

inline QString verticalScrollBarCss(bool zeroBorder = false) {
  const QString borderDecl = zeroBorder ? QStringLiteral(" border: 0;") : QString();
  return QStringLiteral(
             "QScrollBar:vertical { width: 10px; background: transparent; margin: 0;%3 }"
             "QScrollBar::handle:vertical { background: %1; margin: 0 1px 0 5px; border-radius: 2px; min-height: 32px; }"
             "QScrollBar::handle:vertical:hover { background: %2; }"
             "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0;%3 background: transparent; }"
             "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent;%3 }")
      .arg(rgbaCss(scrollbarThumb()), rgbaCss(scrollbarThumbHover()), borderDecl);
}

// The horizontal counterpart, for the source view with line wrapping off.
inline QString horizontalScrollBarCss() {
  return QStringLiteral(
             "QScrollBar:horizontal { height: 10px; background: transparent; margin: 0; border: 0; }"
             "QScrollBar::handle:horizontal { background: %1; margin: 5px 0 1px 0; border-radius: 2px; min-width: 32px; }"
             "QScrollBar::handle:horizontal:hover { background: %2; }"
             "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; border: 0; background: transparent; }"
             "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; border: 0; }")
      .arg(rgbaCss(scrollbarThumb()), rgbaCss(scrollbarThumbHover()));
}

template <typename Receiver, typename Slot>
inline void onColorSchemeChanged(Receiver* receiver, Slot&& slot) {
  if (auto* hints = QGuiApplication::styleHints()) {
    QObject::connect(hints, &QStyleHints::colorSchemeChanged, receiver, std::forward<Slot>(slot));
  }
}

// The application becoming active or inactive (primaryFill() changes).
template <typename Receiver, typename Slot>
inline void onWindowActivityChanged(Receiver* receiver, Slot&& slot) {
  if (auto* app = qobject_cast<QGuiApplication*>(QGuiApplication::instance())) {
    QObject::connect(app, &QGuiApplication::applicationStateChanged, receiver, std::forward<Slot>(slot));
  }
}

inline QPalette appPalette(QPalette palette = QPalette()) {
  const bool dark = isDark();
  const QColor window = bg(), base = raised(), fg = text(), dis = disabled();
  const QPair<QPalette::ColorRole, QColor> roles[] = {
      {QPalette::Window, window},
      {QPalette::WindowText, fg},
      {QPalette::Base, base},
      {QPalette::AlternateBase, window},
      {QPalette::Text, fg},
      {QPalette::Button, base},
      {QPalette::ButtonText, fg},
      {QPalette::BrightText, searchCurrentText()},
      {QPalette::PlaceholderText, faintText()},
      {QPalette::ToolTipBase, popover()},
      {QPalette::ToolTipText, fg},
      {QPalette::Link, accent()},
      {QPalette::LinkVisited, accent()},
      {QPalette::Light, dark ? QColor("#32322f") : QColor("#ffffff")},
      {QPalette::Midlight, dark ? QColor("#2c2c29") : QColor("#f3f3f0")},
      {QPalette::Mid, dark ? QColor("#363633") : QColor("#d9d9d5")},
      {QPalette::Dark, dark ? QColor("#2f2f2c") : QColor("#c9c8c4")},
      {QPalette::Shadow, dark ? QColor("#0c0c0b") : QColor("#898781")},
  };
  for (const auto& role : roles) palette.setColor(role.first, role.second);
  for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
    palette.setColor(QPalette::Disabled, role, dis);
  return selectionPalette(palette);
}

constexpr int toolbarHeight() { return 48; }
constexpr int searchWidth() { return 360; }
// Settings > Reading width and Text size, kept on the application like the
// theme mode. Without a choice: the designed 800 px column and 16 px body.
inline int documentMaxWidth() {
  const int width = appProperty("velloraReadingWidth").toInt();
  return width > 0 ? width : 800;
}
inline void setDocumentMaxWidth(int width) { setAppProperty("velloraReadingWidth", width); }
inline qreal textScale() {
  const qreal scale = appProperty("velloraTextScale").toReal();
  return scale > 0 ? scale : 1.0;
}
inline void setTextScale(qreal scale) { setAppProperty("velloraTextScale", scale); }
// A document line box or text size at the chosen text size.
inline qreal scaled(qreal designed) { return designed * textScale(); }
// Settings > Line spacing: a multiple of the designed 28 px body line.
inline qreal lineSpacing() {
  const qreal factor = appProperty("velloraLineSpacing").toReal();
  return factor > 0 ? factor : 1.0;
}
inline void setLineSpacing(qreal factor) { setAppProperty("velloraLineSpacing", factor); }
// The body line box: 28 px at the standard text size and line spacing.
inline qreal bodyLineHeight() { return scaled(28) * lineSpacing(); }
// Settings > Chinese first-line indent. On unless turned off.
inline bool chineseIndent() {
  const QVariant value = appProperty("velloraChineseIndent");
  return !value.isValid() || value.toBool();
}
inline void setChineseIndent(bool on) { setAppProperty("velloraChineseIndent", on); }
inline int documentPaddingInline() { return 32; }

struct ReadingColumn {
  int width;
  int side;
};
inline ReadingColumn readingColumn(int viewportWidth, bool narrow) {
  const int available = qMin(documentMaxWidth(), viewportWidth);
  const int padding = narrow ? 20 : documentPaddingInline();
  const int column = qMax(160, available - padding * 2);
  return {column, qMax(padding, (viewportWidth - column) / 2)};
}

// Font families per platform. Windows keeps the designed Segoe UI / Cascadia
// stack unchanged. Elsewhere the list prefers common open fonts with full CJK
// coverage and ends with the desktop's own font from QFontDatabase, so a system
// without any listed family still renders with its configured default.
// The desktop's configured family (fontconfig / the platform theme), or an
// empty string before a QGuiApplication exists. Empty entries are dropped.
inline QString systemFamily(QFontDatabase::SystemFont type) {
  if (QGuiApplication::instance() == nullptr) return {};
  return QFontDatabase::systemFont(type).family();
}

inline QStringList withoutEmpty(QStringList families) {
  families.removeAll(QString());
  families.removeDuplicates();
  return families;
}

inline QStringList uiFamilies() {
#if defined(Q_OS_WIN)
  // Windows exposes the optical-size family as "Segoe UI Variable Text" to
  // DirectWrite, but Qt's database only knows the base family. Listing the base
  // family first is what keeps the metrics identical to the legacy stylesheet.
  return {QStringLiteral("Segoe UI Variable"), QStringLiteral("Segoe UI Variable Text"),
          QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")};
#elif defined(Q_OS_MACOS)
  return {QStringLiteral(".AppleSystemUIFont"), QStringLiteral("Helvetica Neue"),
          QStringLiteral("PingFang SC"), systemFamily(QFontDatabase::GeneralFont)};
#else
  return {QStringLiteral("Noto Sans"),        QStringLiteral("Noto Sans CJK SC"),
          QStringLiteral("Source Han Sans SC"), QStringLiteral("Cantarell"),
          QStringLiteral("Ubuntu"),           QStringLiteral("DejaVu Sans"),
          QStringLiteral("WenQuanYi Micro Hei"),
          systemFamily(QFontDatabase::GeneralFont)};
#endif
}

inline QStringList monoFamilies() {
#if defined(Q_OS_WIN)
  return {QStringLiteral("Cascadia Code"), QStringLiteral("Consolas"), QStringLiteral("Microsoft YaHei UI")};
#elif defined(Q_OS_MACOS)
  // "SF Mono" isn't a family Qt can find by name, and each miss costs a font
  // alias scan at startup.
  return {QStringLiteral("Menlo"), QStringLiteral("PingFang SC"),
          systemFamily(QFontDatabase::FixedFont)};
#else
  return {QStringLiteral("Cascadia Code"),       QStringLiteral("JetBrains Mono"),
          QStringLiteral("DejaVu Sans Mono"),    QStringLiteral("Noto Sans Mono"),
          QStringLiteral("Liberation Mono"),     QStringLiteral("Noto Sans Mono CJK SC"),
          QStringLiteral("Noto Sans CJK SC"),
          systemFamily(QFontDatabase::FixedFont)};
#endif
}

// The same stacks as CSS font-family values, for style sheets.
inline QString cssFamilies(const QStringList& families) {
  QStringList quoted;
  for (const QString& family : families) {
    if (family.isEmpty()) continue;
    QString escaped = family;
    escaped.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('\''), QLatin1String("\\'"));
    quoted << QLatin1Char('\'') + escaped + QLatin1Char('\'');
  }
  return quoted.join(QStringLiteral(", "));
}

// Text rendering. Full hinting snaps every stem and curve to the pixel grid,
// which steps diagonal and CJK strokes at 100 % scale. Reading text from 14 px
// keeps the designed outline (no hinting). Interface text and smaller reading
// text keep the default hinting: on Windows vertical hinting rendered the same
// pixels, and offscreen tests count exact token colours in that small text.
// Measured on Windows: 16 px body text gains ~6x the edge grey levels and ~45 %
// fewer hard steps, with identical line breaks; 24 px+ headings are unchanged.
// VELLORA_TEXT_RENDERING=legacy restores full hinting everywhere, for
// comparison or as a fallback.
inline bool legacyTextRendering() {
  static const bool legacy =
      qEnvironmentVariable("VELLORA_TEXT_RENDERING").compare(QLatin1String("legacy"), Qt::CaseInsensitive) == 0;
  return legacy;
}

inline QFont::HintingPreference textHinting(bool reading, int pixelSize) {
  if (legacyTextRendering()) return QFont::PreferDefaultHinting;
  return reading && pixelSize >= 14 ? QFont::PreferNoHinting : QFont::PreferDefaultHinting;
}

inline QFont proportionalFont(int pixelSize, int weight, bool reading) {
  QFont font;
  font.setFamilies(withoutEmpty(uiFamilies()));
  font.setPixelSize(pixelSize);
  font.setWeight(static_cast<QFont::Weight>(weight));
  font.setHintingPreference(textHinting(reading, pixelSize));
  return font;
}

// Interface text: toolbar, sidebar, search, dialogs, the application font.
inline QFont uiFont(int pixelSize = 14, int weight = QFont::Normal) {
  return proportionalFont(pixelSize, weight, false);
}

// Refined 5-step UI type scale (sizes, weights, line-heights):
//   PageTitle : 20px / DemiBold / 28px LH
//   Title     : 16px / DemiBold / 24px LH
//   Body      : 14px / Normal or Medium / 20px LH
//   Control   : 13px / Normal or Medium / 20px LH
//   Caption   : 12px / Normal or Medium / 16px LH
inline QFont fontPageTitle() { return uiFont(20, QFont::DemiBold); }
inline QFont fontTitle() { return uiFont(16, QFont::DemiBold); }
inline QFont fontBody(int weight = QFont::Normal) { return uiFont(14, weight); }
inline QFont fontControl(int weight = QFont::Normal) { return uiFont(13, weight); }
inline QFont fontCaption(int weight = QFont::Normal) { return uiFont(12, weight); }

// Document text in the reading view, including painted table cells. Sizes are
// the designed ones; the Text size setting scales them.
inline QFont bodyFont(int pixelSize = 16, int weight = QFont::Normal) {
  QFont font = proportionalFont(pixelSize, weight, true);
  if (textScale() != 1.0) font.setPixelSize(qMax(1, qRound(pixelSize * textScale())));
  return font;
}

// Code in the document and the source view, scaled like bodyFont().
inline QFont monoFont(int pixelSize = 14) {
  QFont font;
  font.setFamilies(withoutEmpty(monoFamilies()));
  font.setPixelSize(qMax(1, qRound(pixelSize * textScale())));
  // Code is read like the document: same rules as bodyFont().
  font.setHintingPreference(textHinting(true, pixelSize));
  return font;
}

}  // namespace theme
