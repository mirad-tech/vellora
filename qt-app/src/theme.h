// Design tokens lifted from the legacy stylesheet (:root in src/styles.css) so
// the native shell renders the same warm-grey surface, spacing and motion.
#pragma once

#include <QColor>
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

inline bool isDark() {
  if (QGuiApplication::instance() == nullptr) return false;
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

inline QColor bg() { return pick(QColor("#f9f9f7"), QColor("#181817")); }
inline QColor surface() { return pick(QColor("#fcfcfb"), QColor("#1e1e1c")); }
inline QColor raised() { return pick(QColor("#ffffff"), QColor("#262624")); }
inline QColor text() { return pick(QColor("#0b0b0b"), QColor("#ededeb")); }
inline QColor muted() { return pick(QColor("#52514e"), QColor("#a3a29e")); }
inline QColor faint() { return pick(QColor("#898781"), QColor("#767570")); }
inline QColor disabled() { return pick(QColor("#b6b5b2"), QColor("#5c5b57")); }
inline QColor primaryHover() { return pick(QColor("#2c2c2a"), QColor("#d8d8d4")); }
inline QColor accent() { return pick(QColor("#184f95"), QColor("#6cb0f5")); }
inline QColor linkUnderline() { return pick(QColor("#86b6ef"), QColor("#3b6ea5")); }
inline QColor focusRing() { return pick(QColor("#2a78d6"), QColor("#5aa3f0")); }
inline QColor codeBg() { return pick(QColor("#f3f3f0"), QColor("#292926")); }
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

inline QColor inkAlpha(int lightAlpha, int darkAlpha) {
  return pick(QColor(11, 11, 11, lightAlpha), QColor(240, 240, 236, darkAlpha));
}
inline QColor border() { return inkAlpha(26, 28); }
inline QColor borderStrong() { return inkAlpha(51, 56); }
inline QColor hover() { return inkAlpha(13, 18); }
inline QColor pressed() { return inkAlpha(23, 30); }
inline QColor scrollbarThumb() { return borderStrong(); }
inline QColor scrollbarThumbHover() { return inkAlpha(89, 97); }
inline QColor codeScrollTrack() { return inkAlpha(16, 20); }
inline QColor codeScrollThumb() { return inkAlpha(70, 76); }
inline QColor scrim() { return pick(QColor(11, 11, 11, 61), QColor(0, 0, 0, 128)); }
inline QColor shadowColor() { return pick(QColor(0, 0, 0, 25), QColor(0, 0, 0, 75)); }
inline QColor modalShadowColor() { return pick(QColor(0, 0, 0, 30), QColor(0, 0, 0, 100)); }
// One layer of a self-drawn menu shadow (menus, select lists): a few of these
// stacked and spread downwards add up to a soft edge.
inline QColor menuShadowLayer() { return pick(QColor(0, 0, 0, 4), QColor(0, 0, 0, 10)); }

// How far a surface sits above the page, one shadow per level so every layer
// reads the same way: the higher it floats, the softer and lower its shadow.
//   Popover:  menus and select lists, right next to what opened them.
//   Floating: panels over the document (search, floating sidebar, notices).
//   Modal:    dialogs over the dimmed window.
enum class Elevation { None, Popover, Floating, Modal };
struct ShadowSpec {
  qreal blur = 0;
  qreal offsetY = 0;
  QColor color;
};
inline ShadowSpec shadow(Elevation level) {
  switch (level) {
    case Elevation::Popover: return {16, 4, pick(QColor(0, 0, 0, 19), QColor(0, 0, 0, 68))};
    case Elevation::Floating: return {24, 8, shadowColor()};
    case Elevation::Modal: return {48, 16, modalShadowColor()};
    case Elevation::None: break;
  }
  return {0, 0, QColor(0, 0, 0, 0)};
}

// Every pop-up menu in the app (document, source, file tree, export): a raised
// card with the hover row, separators and disabled rows in theme colours.
inline QString menuCss() {
  return QStringLiteral(
             "QMenu { background: %1; border: 1px solid %2; border-radius: 8px; padding: 4px; color: %3; font-size: 13px; }"
             "QMenu::item { padding: 6px 24px 6px 12px; border-radius: 6px; background: transparent; }"
             "QMenu::item:selected { background: %4; }"
             "QMenu::item:disabled { color: %5; }"
             "QMenu::item:disabled:selected { background: transparent; }"
             "QMenu::separator { height: 1px; background: %2; margin: 4px 8px; }")
      .arg(raised().name(), rgbaCss(border()), text().name(), rgbaCss(hover()), disabled().name());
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

template <typename Receiver, typename Slot>
inline void onColorSchemeChanged(Receiver* receiver, Slot&& slot) {
  if (auto* hints = QGuiApplication::styleHints()) {
    QObject::connect(hints, &QStyleHints::colorSchemeChanged, receiver, std::forward<Slot>(slot));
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
      {QPalette::PlaceholderText, faint()},
      {QPalette::ToolTipBase, base},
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

inline int radiusControl() { return 8; }
inline int toolbarHeight() { return 52; }
inline int controlHeight() { return 32; }
inline int searchWidth() { return 360; }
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
inline int documentPaddingInline() { return 32; }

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
