#pragma once

#include <QDateTime>
#include <QMap>
#include <QSettings>
#include <QString>
#include <QVector>

#include <memory>

// Where Vellora keeps its settings. An installed copy uses the per-user store
// (the registry on Windows). A copy whose folder holds portable.txt keeps them
// in Vellora.ini beside the program instead, so nothing is left on the machine
// and the settings travel with the folder.
namespace app_settings {

// Decides the store once, at startup. When the marker is present but the
// folder cannot be written (Program Files, a write-protected stick), settings
// stay in the per-user store rather than being silently lost.
void configure(const QString& applicationDir);

bool isPortable();
// Empty unless portable.
QString iniPath();

std::unique_ptr<QSettings> open();

// In portable mode a folder on the program's drive is stored relative to the
// program folder, so it still opens after the stick gets another drive letter.
// Paths on other drives or shares, and every path outside portable mode, are
// stored as written.
QString storePath(const QString& path);
QString resolvePath(const QString& stored);

// Saves a folder under `key` as written and, in portable mode, also relative to
// the program under `key` + "Relative" when it is on the program's drive.
void saveFolder(QSettings& settings, const QString& key, const QString& path);
// The relative spelling while it still names a folder (the stick got another
// letter), otherwise the one as written (the program moved on its drive).
QString loadFolder(const QSettings& settings, const QString& key);

// Where open() keeps the settings, for the About section: the Vellora.ini
// path in portable mode, otherwise the per-user store's location (a registry
// key on Windows, a .conf file elsewhere).
QString storageLocation();

// Settings dialog choices. Every default reproduces Vellora before the
// dialog existed: system theme, top bar always shown, system UI language and
// no network access at startup.
enum class ThemeChoice { System, Light, Dark };
enum class LanguageChoice { System, Chinese, English };
// Document text size; Standard is the designed 16 px body.
enum class TextSize { Small, Standard, Large, Larger };
// Widest the reading column grows; Standard is the designed 800 px.
enum class ReadingWidth { Narrow, Standard, Wide };

// Automatic saving. AfterPause saves once typing has stopped for
// autoSaveDelaySeconds; OnLeave saves when Vellora loses focus or another
// document is opened.
enum class AutoSave { Off, AfterPause, OnLeave };
inline constexpr int kDefaultDelaySeconds = 3;
inline const QVector<int> kAutoSaveDelays{1, kDefaultDelaySeconds, 10};
// When the open file is changed by another program. With unsaved edits
// Vellora always asks, whatever the choice.
enum class ExternalChange { Ask, Reload };
// The view a document opens in.
enum class DefaultView { Document, Source, Remember };
// Where a document opened with a plain click goes. CurrentTab replaces the
// shown tab unless it has unsaved changes or is pinned; NewTab always opens
// another tab (a document already open in a tab is shown there instead).
enum class OpenTarget { CurrentTab, NewTab };
// Export as PDF: paper size and page margins.
enum class ExportPaper { A4, Letter };
enum class ExportMargin { Narrow, Standard, Wide };
// Document body line height; Standard is the designed 28 px at 16 px text.
enum class LineSpacing { Compact, Standard, Relaxed };
// Width of a tab character in the source view, in spaces.
enum class SourceTabWidth { Two, Four };
// Pixel density of an exported PNG.
enum class PngScale { One, Two, Three };

// Scale applied to document and source text for `size`.
qreal textScale(TextSize size);
// Widest reading column, in pixels, for `width`.
int readingWidthPixels(ReadingWidth width);
// Page margin of an exported PDF, in millimetres.
qreal exportMarginMillimeters(ExportMargin margin);
// Multiple of the designed 28 px body line for `spacing`.
qreal lineSpacingFactor(LineSpacing spacing);
int sourceTabSpaces(SourceTabWidth width);
qreal pngScaleFactor(PngScale scale);

struct Preferences {
  ThemeChoice theme = ThemeChoice::System;
  TextSize textSize = TextSize::Standard;
  ReadingWidth readingWidth = ReadingWidth::Standard;
  bool autoHideToolbar = false;
  LanguageChoice language = LanguageChoice::System;
  bool restoreLastFile = false;
  // Remember per-file reading positions across sessions (document and source separately).
  bool rememberReadingPosition = true;
  bool checkUpdatesAtStartup = false;
  // Download http(s) images a document names. Off: nothing is requested.
  bool showNetworkImages = false;
  AutoSave autoSave = AutoSave::AfterPause;
  int autoSaveDelaySeconds = kDefaultDelaySeconds;
  ExternalChange externalChange = ExternalChange::Ask;
  bool keepHistory = true;
  DefaultView defaultView = DefaultView::Document;
  OpenTarget openTarget = OpenTarget::CurrentTab;
  // Off: deleting from the file panel removes permanently (after asking).
  bool moveToTrash = true;
  // Ask before an entry dragged in the file panel moves. Off: it moves at once.
  bool confirmMove = true;
  // Shortcut changes only: action id -> combination ("" = none). See shortcuts.h.
  QMap<QString, QString> shortcuts;
  // Export defaults. Off: an exported HTML file links its local images by
  // relative path instead of carrying them.
  ExportPaper exportPaper = ExportPaper::A4;
  ExportMargin exportMargin = ExportMargin::Standard;
  bool exportEmbedImages = true;
  // A dark-theme HTML export prints in the light theme. Off: it prints dark.
  bool exportPrintLight = true;
  LineSpacing lineSpacing = LineSpacing::Standard;
  // Chinese paragraphs start with two full-width spaces of indent (display only).
  bool chineseIndent = true;
  SourceTabWidth sourceTabWidth = SourceTabWidth::Two;
  // Off: long source lines scroll sideways instead of wrapping.
  bool sourceWrap = true;
  PngScale pngScale = PngScale::Two;

  bool operator==(const Preferences& other) const {
    return theme == other.theme && textSize == other.textSize && readingWidth == other.readingWidth &&
           autoHideToolbar == other.autoHideToolbar && language == other.language &&
           restoreLastFile == other.restoreLastFile &&
           rememberReadingPosition == other.rememberReadingPosition &&
           checkUpdatesAtStartup == other.checkUpdatesAtStartup &&
           showNetworkImages == other.showNetworkImages && autoSave == other.autoSave &&
           autoSaveDelaySeconds == other.autoSaveDelaySeconds && externalChange == other.externalChange &&
           keepHistory == other.keepHistory &&
           defaultView == other.defaultView && openTarget == other.openTarget && moveToTrash == other.moveToTrash &&
           confirmMove == other.confirmMove &&
           shortcuts == other.shortcuts && exportPaper == other.exportPaper &&
           exportMargin == other.exportMargin && exportEmbedImages == other.exportEmbedImages &&
           exportPrintLight == other.exportPrintLight && lineSpacing == other.lineSpacing &&
           chineseIndent == other.chineseIndent && sourceTabWidth == other.sourceTabWidth &&
           sourceWrap == other.sourceWrap && pngScale == other.pngScale;
  }
  bool operator!=(const Preferences& other) const { return !(*this == other); }
};

// Unknown or missing values read as the defaults.
Preferences loadPreferences(const QSettings& settings);
// Writes every choice; a default is stored by removing its key, so a reset
// leaves the store as it was before any choice was made.
void savePreferences(QSettings& settings, const Preferences& preferences);

// The document open when Vellora last closed, kept only while
// restoreLastFile is on. Empty when none is stored.
QString loadLastFile(const QSettings& settings);
void saveLastFile(QSettings& settings, const QString& path);
// The documents open in tabs, in order, and which were pinned; kept and
// restored with the last file (Settings > Restore last file).
struct OpenTab {
  QString path;
  bool pinned = false;
};
QVector<OpenTab> loadOpenTabs(QSettings& settings);
void saveOpenTabs(QSettings& settings, const QVector<OpenTab>& tabs);

// The view the last document was in (DefaultView::Remember): true = source.
bool loadLastViewSource(const QSettings& settings);
void saveLastViewSource(QSettings& settings, bool source);

// Maximum number of recently read files whose positions are kept.
inline constexpr int kMaxReadingPositions = 100;

// Per-file reading anchors without storing document body text. Document mode
// and source mode are tracked independently; relative paths follow portable
// mode via saveFolder()/loadFile().
struct ReadingPosition {
  QString path;
  bool hasDocument = false;
  int docHeading = -1;
  QString docHeadingHash;      // Non-reversible SHA-256 prefix of heading id
  int docHeadingStart = -1;    // Old heading position, in rendered UTF-16 units
  int docSegment = -1;
  qreal docSegmentFraction = 0.0;
  int docCharOffset = -1;      // Visible top-line UTF-16 offset in DocumentView
  qreal docRatio = -1.0;       // Fallback overall scroll ratio [0, 1]

  bool hasSource = false;
  int sourceOffset = -1;       // Visible top-line UTF-16 offset in SourceView
  QString sourceHeadingHash;
  int sourceHeadingStart = -1; // Normalized-LF source offset, independent of the rendered view
  qreal sourceRatio = -1.0;    // Fallback overall scroll ratio [0, 1]

  qint64 updatedAt = 0;        // UTC msecs since epoch for LRU eviction

  bool hasAny() const { return hasDocument || hasSource; }
};

QVector<ReadingPosition> loadReadingPositions(QSettings& settings);
void saveReadingPositions(QSettings& settings, QVector<ReadingPosition> positions);

// The last completed update check that confirmed `currentVersion` is up to
// date. Stored as UTC ISO-8601 under updates/lastCheckedAt along with
// updates/lastCheckedVersion, so an upgrade starts fresh until checked.
QDateTime loadLastUpdateCheck(const QSettings& settings, const QString& currentVersion);
void saveLastUpdateCheck(QSettings& settings, const QDateTime& when, const QString& version);

}  // namespace app_settings
