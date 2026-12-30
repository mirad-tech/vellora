#include "app_settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryFile>

#include <algorithm>
#include <string>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace app_settings {
namespace {

QString programDir;
QString iniFile;

// The full Windows spelling, so relative paths are computed against the same
// long names the file tree reports, never against an 8.3 short path.
QString longPath(const QString& path) {
  const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
#ifdef Q_OS_WIN
  // A short name always contains '~'. Skipping the rest also keeps a share
  // path from touching the network.
  if (!clean.contains(QLatin1Char('~'))) return clean;
  const std::wstring native = QDir::toNativeSeparators(clean).toStdWString();
  const DWORD size = GetLongPathNameW(native.c_str(), nullptr, 0);
  if (size > 0) {
    std::wstring buffer(size, L'\0');
    const DWORD written = GetLongPathNameW(native.c_str(), buffer.data(), size);
    if (written > 0 && written < size) {
      buffer.resize(written);
      return QDir::cleanPath(QDir::fromNativeSeparators(QString::fromStdWString(buffer)));
    }
  }
#endif
  return clean;
}

}  // namespace

void configure(const QString& applicationDir) {
  programDir.clear();
  iniFile.clear();
  if (applicationDir.isEmpty()) return;
  const QString dir = longPath(applicationDir);
  if (!QFileInfo(QDir(dir).filePath(QStringLiteral("portable.txt"))).isFile()) return;
  const QString ini = QDir(dir).filePath(QStringLiteral("Vellora.ini"));
  // ReadWrite creates a missing file without truncating an existing one and
  // fails on a read-only file. QSettings saves through a temporary file in the
  // same folder, so the folder itself must accept new files too.
  QFile probe(ini);
  if (!probe.open(QIODevice::ReadWrite)) return;
  probe.close();
  QTemporaryFile scratch(QDir(dir).filePath(QStringLiteral("Vellora.XXXXXX.tmp")));
  if (!scratch.open()) return;
  programDir = dir;
  iniFile = ini;
}

bool isPortable() { return !iniFile.isEmpty(); }

QString iniPath() { return iniFile; }

std::unique_ptr<QSettings> open() {
  if (iniFile.isEmpty()) return std::make_unique<QSettings>();
  return std::make_unique<QSettings>(iniFile, QSettings::IniFormat);
}

QString storePath(const QString& path) {
  if (programDir.isEmpty() || path.isEmpty()) return path;
  const QString relative = QDir(programDir).relativeFilePath(longPath(path));
  // Another drive or a UNC share has no relative spelling.
  if (!QDir::isRelativePath(relative)) return path;
  return relative.isEmpty() ? QStringLiteral(".") : relative;
}

QString resolvePath(const QString& stored) {
  if (programDir.isEmpty() || stored.isEmpty() || !QDir::isRelativePath(stored)) return stored;
  return QDir::cleanPath(QDir(programDir).filePath(stored));
}

void saveFolder(QSettings& settings, const QString& key, const QString& path) {
  settings.setValue(key, path);
  const QString relativeKey = key + QStringLiteral("Relative");
  const QString relative = storePath(path);
  if (!programDir.isEmpty() && !path.isEmpty() && QDir::isRelativePath(relative)) {
    settings.setValue(relativeKey, relative);
  } else {
    settings.remove(relativeKey);
  }
}

QString loadFolder(const QSettings& settings, const QString& key) {
  const QString relative = settings.value(key + QStringLiteral("Relative")).toString();
  if (!programDir.isEmpty() && !relative.isEmpty() && QDir::isRelativePath(relative)) {
    const QString resolved = resolvePath(relative);
    if (QFileInfo(resolved).isDir()) return resolved;
  }
  // A relative value here was written by an early 0.1.7 build.
  return resolvePath(settings.value(key).toString());
}

QString storageLocation() {
  if (!iniFile.isEmpty()) return QDir::toNativeSeparators(iniFile);
  const QSettings settings;
  QString location = QDir::toNativeSeparators(settings.fileName());
  // The Windows registry: Qt names the key "\HKEY_CURRENT_USER\Software\...";
  // shown as the key itself, without the leading separator.
  if (location.startsWith(QStringLiteral("\\HKEY_"))) location.remove(0, 1);
  return location;
}

namespace {

const QString kThemeKey = QStringLiteral("appearance/theme");
const QString kAutoHideKey = QStringLiteral("toolbar/autoHide");
const QString kLanguageKey = QStringLiteral("ui/language");
const QString kUpdateKey = QStringLiteral("updates/checkAtStartup");
const QString kLastUpdateCheckKey = QStringLiteral("updates/lastCheckedAt");
const QString kLastUpdateCheckVersionKey = QStringLiteral("updates/lastCheckedVersion");
const QString kTextSizeKey = QStringLiteral("appearance/textSize");
const QString kReadingWidthKey = QStringLiteral("appearance/readingWidth");
const QString kRestoreLastFileKey = QStringLiteral("session/restoreLastFile");
const QString kRememberReadingPositionKey = QStringLiteral("reading/rememberPosition");
const QString kReadingPositionsGroup = QStringLiteral("readingPositions");
const QString kLastFileKey = QStringLiteral("session/lastFile");
const QString kNetworkImagesKey = QStringLiteral("appearance/networkImages");
const QString kAutoSaveKey = QStringLiteral("editing/autoSave");
const QString kAutoSaveDelayKey = QStringLiteral("editing/autoSaveDelay");
const QString kExternalChangeKey = QStringLiteral("editing/externalChange");
const QString kKeepHistoryKey = QStringLiteral("editing/keepHistory");
const QString kDefaultViewKey = QStringLiteral("editing/defaultView");
const QString kMoveToTrashKey = QStringLiteral("editing/moveToTrash");
const QString kConfirmMoveKey = QStringLiteral("editing/confirmMove");
const QString kOpenTargetKey = QStringLiteral("editing/openTarget");
const QString kLastViewKey = QStringLiteral("session/lastView");
const QString kShortcutsGroup = QStringLiteral("shortcuts");
const QString kExportPaperKey = QStringLiteral("export/paper");
const QString kExportMarginKey = QStringLiteral("export/margin");
const QString kExportEmbedImagesKey = QStringLiteral("export/embedImages");
const QString kExportPrintLightKey = QStringLiteral("export/printLight");
const QString kLineSpacingKey = QStringLiteral("appearance/lineSpacing");
const QString kChineseIndentKey = QStringLiteral("appearance/chineseIndent");
const QString kSourceTabWidthKey = QStringLiteral("editing/sourceTabWidth");
const QString kSourceWrapKey = QStringLiteral("editing/sourceWrap");
const QString kPngScaleKey = QStringLiteral("export/pngScale");

}  // namespace

qreal textScale(TextSize size) {
  switch (size) {
    case TextSize::Small: return 0.875;   // 14 px body
    case TextSize::Large: return 1.125;   // 18 px
    case TextSize::Larger: return 1.25;   // 20 px
    case TextSize::Standard: break;
  }
  return 1.0;
}

int readingWidthPixels(ReadingWidth width) {
  switch (width) {
    case ReadingWidth::Narrow: return 680;
    case ReadingWidth::Wide: return 1000;
    case ReadingWidth::Standard: break;
  }
  return 800;
}

qreal exportMarginMillimeters(ExportMargin margin) {
  switch (margin) {
    case ExportMargin::Narrow: return 12.7;
    case ExportMargin::Wide: return 25.4;
    case ExportMargin::Standard: break;
  }
  return 20;
}

qreal lineSpacingFactor(LineSpacing spacing) {
  switch (spacing) {
    case LineSpacing::Compact: return 24.0 / 28.0;  // 24 px at 16 px text
    case LineSpacing::Relaxed: return 32.0 / 28.0;  // 32 px
    case LineSpacing::Standard: break;
  }
  return 1.0;
}

int sourceTabSpaces(SourceTabWidth width) { return width == SourceTabWidth::Four ? 4 : 2; }

qreal pngScaleFactor(PngScale scale) {
  switch (scale) {
    case PngScale::One: return 1.0;
    case PngScale::Three: return 3.0;
    case PngScale::Two: break;
  }
  return 2.0;
}

Preferences loadPreferences(const QSettings& settings) {
  Preferences preferences;
  const QString theme = settings.value(kThemeKey).toString();
  if (theme == QStringLiteral("light")) preferences.theme = ThemeChoice::Light;
  else if (theme == QStringLiteral("dark")) preferences.theme = ThemeChoice::Dark;
  const QString language = settings.value(kLanguageKey).toString();
  if (language == QStringLiteral("zh")) preferences.language = LanguageChoice::Chinese;
  else if (language == QStringLiteral("en")) preferences.language = LanguageChoice::English;
  preferences.autoHideToolbar = settings.value(kAutoHideKey, false).toBool();
  preferences.checkUpdatesAtStartup = settings.value(kUpdateKey, false).toBool();
  const QString size = settings.value(kTextSizeKey).toString();
  if (size == QStringLiteral("small")) preferences.textSize = TextSize::Small;
  else if (size == QStringLiteral("large")) preferences.textSize = TextSize::Large;
  else if (size == QStringLiteral("larger")) preferences.textSize = TextSize::Larger;
  const QString width = settings.value(kReadingWidthKey).toString();
  if (width == QStringLiteral("narrow")) preferences.readingWidth = ReadingWidth::Narrow;
  else if (width == QStringLiteral("wide")) preferences.readingWidth = ReadingWidth::Wide;
  preferences.restoreLastFile = settings.value(kRestoreLastFileKey, false).toBool();
  preferences.rememberReadingPosition = settings.value(kRememberReadingPositionKey, true).toBool();
  preferences.showNetworkImages = settings.value(kNetworkImagesKey, false).toBool();
  const QString autoSave = settings.value(kAutoSaveKey).toString();
  if (autoSave == QStringLiteral("off")) preferences.autoSave = AutoSave::Off;
  else if (autoSave == QStringLiteral("leave")) preferences.autoSave = AutoSave::OnLeave;
  const int delay = settings.value(kAutoSaveDelayKey, 3).toInt();
  preferences.autoSaveDelaySeconds = (delay == 1 || delay == 10) ? delay : 3;
  if (settings.value(kExternalChangeKey).toString() == QStringLiteral("reload"))
    preferences.externalChange = ExternalChange::Reload;
  preferences.keepHistory = settings.value(kKeepHistoryKey, true).toBool();
  const QString view = settings.value(kDefaultViewKey).toString();
  if (view == QStringLiteral("source")) preferences.defaultView = DefaultView::Source;
  else if (view == QStringLiteral("last")) preferences.defaultView = DefaultView::Remember;
  if (settings.value(kOpenTargetKey).toString() == QStringLiteral("newTab")) preferences.openTarget = OpenTarget::NewTab;
  preferences.moveToTrash = settings.value(kMoveToTrashKey, true).toBool();
  preferences.confirmMove = settings.value(kConfirmMoveKey, true).toBool();
  if (settings.value(kExportPaperKey).toString() == QStringLiteral("letter")) preferences.exportPaper = ExportPaper::Letter;
  const QString margin = settings.value(kExportMarginKey).toString();
  if (margin == QStringLiteral("narrow")) preferences.exportMargin = ExportMargin::Narrow;
  else if (margin == QStringLiteral("wide")) preferences.exportMargin = ExportMargin::Wide;
  preferences.exportEmbedImages = settings.value(kExportEmbedImagesKey, true).toBool();
  preferences.exportPrintLight = settings.value(kExportPrintLightKey, true).toBool();
  const QString spacing = settings.value(kLineSpacingKey).toString();
  if (spacing == QStringLiteral("compact")) preferences.lineSpacing = LineSpacing::Compact;
  else if (spacing == QStringLiteral("relaxed")) preferences.lineSpacing = LineSpacing::Relaxed;
  preferences.chineseIndent = settings.value(kChineseIndentKey, true).toBool();
  if (settings.value(kSourceTabWidthKey).toInt() == 4) preferences.sourceTabWidth = SourceTabWidth::Four;
  preferences.sourceWrap = settings.value(kSourceWrapKey, true).toBool();
  const int png = settings.value(kPngScaleKey, 2).toInt();
  if (png == 1) preferences.pngScale = PngScale::One;
  else if (png == 3) preferences.pngScale = PngScale::Three;
  // QSettings groups are not const; read the flat keys under "shortcuts/".
  const QString prefix = kShortcutsGroup + QLatin1Char('/');
  for (const QString& key : settings.allKeys()) {
    if (key.startsWith(prefix)) preferences.shortcuts.insert(key.mid(prefix.size()), settings.value(key).toString());
  }
  return preferences;
}

void savePreferences(QSettings& settings, const Preferences& preferences) {
  const Preferences defaults;
  auto store = [&settings](const QString& key, bool isDefault, const QVariant& value) {
    if (isDefault) settings.remove(key);
    else settings.setValue(key, value);
  };
  store(kThemeKey, preferences.theme == defaults.theme,
        preferences.theme == ThemeChoice::Light ? QStringLiteral("light") : QStringLiteral("dark"));
  store(kAutoHideKey, preferences.autoHideToolbar == defaults.autoHideToolbar, true);
  store(kLanguageKey, preferences.language == defaults.language,
        preferences.language == LanguageChoice::Chinese ? QStringLiteral("zh") : QStringLiteral("en"));
  store(kUpdateKey, preferences.checkUpdatesAtStartup == defaults.checkUpdatesAtStartup, true);
  store(kTextSizeKey, preferences.textSize == defaults.textSize,
        preferences.textSize == TextSize::Small   ? QStringLiteral("small")
        : preferences.textSize == TextSize::Large ? QStringLiteral("large")
                                                  : QStringLiteral("larger"));
  store(kReadingWidthKey, preferences.readingWidth == defaults.readingWidth,
        preferences.readingWidth == ReadingWidth::Narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
  store(kRestoreLastFileKey, preferences.restoreLastFile == defaults.restoreLastFile, true);
  store(kRememberReadingPositionKey,
        preferences.rememberReadingPosition == defaults.rememberReadingPosition, false);
  store(kNetworkImagesKey, preferences.showNetworkImages == defaults.showNetworkImages, true);
  store(kAutoSaveKey, preferences.autoSave == defaults.autoSave,
        preferences.autoSave == AutoSave::Off ? QStringLiteral("off")
        : preferences.autoSave == AutoSave::OnLeave ? QStringLiteral("leave")
                                                    : QStringLiteral("pause"));
  store(kAutoSaveDelayKey, preferences.autoSaveDelaySeconds == defaults.autoSaveDelaySeconds,
        preferences.autoSaveDelaySeconds);
  store(kExternalChangeKey, preferences.externalChange == defaults.externalChange, QStringLiteral("reload"));
  store(kKeepHistoryKey, preferences.keepHistory == defaults.keepHistory, false);
  store(kDefaultViewKey, preferences.defaultView == defaults.defaultView,
        preferences.defaultView == DefaultView::Source ? QStringLiteral("source") : QStringLiteral("last"));
  store(kOpenTargetKey, preferences.openTarget == defaults.openTarget, QStringLiteral("newTab"));
  store(kMoveToTrashKey, preferences.moveToTrash == defaults.moveToTrash, false);
  store(kConfirmMoveKey, preferences.confirmMove == defaults.confirmMove, false);
  store(kExportPaperKey, preferences.exportPaper == defaults.exportPaper, QStringLiteral("letter"));
  store(kExportMarginKey, preferences.exportMargin == defaults.exportMargin,
        preferences.exportMargin == ExportMargin::Narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
  store(kExportEmbedImagesKey, preferences.exportEmbedImages == defaults.exportEmbedImages, false);
  store(kExportPrintLightKey, preferences.exportPrintLight == defaults.exportPrintLight, false);
  store(kLineSpacingKey, preferences.lineSpacing == defaults.lineSpacing,
        preferences.lineSpacing == LineSpacing::Compact ? QStringLiteral("compact") : QStringLiteral("relaxed"));
  store(kChineseIndentKey, preferences.chineseIndent == defaults.chineseIndent, false);
  store(kSourceTabWidthKey, preferences.sourceTabWidth == defaults.sourceTabWidth, 4);
  store(kSourceWrapKey, preferences.sourceWrap == defaults.sourceWrap, false);
  store(kPngScaleKey, preferences.pngScale == defaults.pngScale,
        preferences.pngScale == PngScale::One ? 1 : 3);
  settings.remove(kShortcutsGroup);
  for (auto it = preferences.shortcuts.constBegin(); it != preferences.shortcuts.constEnd(); ++it)
    settings.setValue(kShortcutsGroup + QLatin1Char('/') + it.key(), it.value());
  if (preferences.defaultView != DefaultView::Remember) settings.remove(kLastViewKey);
  // Nothing about the open file is kept once the choice is off.
  if (!preferences.restoreLastFile) {
    settings.remove(QStringLiteral("session/tabs"));
    settings.remove(kLastFileKey);
    settings.remove(kLastFileKey + QStringLiteral("Relative"));
  }
  // Turning off reading position memory clears all saved history immediately.
  if (!preferences.rememberReadingPosition) {
    settings.remove(kReadingPositionsGroup);
  }
  settings.sync();
}

namespace {
// Like loadFolder(), for a file: the relative spelling (portable mode) while
// it still names a file, otherwise the absolute one as saved.
QString loadFile(const QSettings& settings, const QString& key) {
  const QString relative = settings.value(key + QStringLiteral("Relative")).toString();
  if (!relative.isEmpty()) {
    const QString resolved = resolvePath(relative);
    if (QFileInfo(resolved).isFile()) return resolved;
  }
  return settings.value(key).toString();
}

bool isMarkdownFile(const QString& path) {
  const QFileInfo info(path);
  const QString suffix = info.suffix().toLower();
  return info.isFile() && (suffix == QStringLiteral("md") || suffix == QStringLiteral("markdown"));
}
}  // namespace

QString loadLastFile(const QSettings& settings) { return loadFile(settings, kLastFileKey); }

void saveLastFile(QSettings& settings, const QString& path) {
  if (path.isEmpty()) {
    settings.remove(kLastFileKey);
    settings.remove(kLastFileKey + QStringLiteral("Relative"));
  } else {
    saveFolder(settings, kLastFileKey, path);
  }
  settings.sync();
}

QVector<OpenTab> loadOpenTabs(QSettings& settings) {
  QVector<OpenTab> tabs;
  const int count = settings.beginReadArray(QStringLiteral("session/tabs"));
  for (int i = 0; i < count; ++i) {
    settings.setArrayIndex(i);
    OpenTab tab;
    tab.path = loadFile(settings, QStringLiteral("path"));
    tab.pinned = settings.value(QStringLiteral("pinned"), false).toBool();
    if (isMarkdownFile(tab.path)) tabs << tab;
  }
  settings.endArray();
  return tabs;
}

void saveOpenTabs(QSettings& settings, const QVector<OpenTab>& tabs) {
  settings.remove(QStringLiteral("session/tabs"));
  if (!tabs.isEmpty()) {
    settings.beginWriteArray(QStringLiteral("session/tabs"), int(tabs.size()));
    for (int i = 0; i < tabs.size(); ++i) {
      settings.setArrayIndex(i);
      saveFolder(settings, QStringLiteral("path"), tabs.at(i).path);
      if (tabs.at(i).pinned) settings.setValue(QStringLiteral("pinned"), true);
    }
    settings.endArray();
  }
  settings.sync();
}

bool loadLastViewSource(const QSettings& settings) {
  return settings.value(kLastViewKey).toString() == QStringLiteral("source");
}

void saveLastViewSource(QSettings& settings, bool source) {
  if (source) settings.setValue(kLastViewKey, QStringLiteral("source"));
  else settings.remove(kLastViewKey);
  settings.sync();
}

namespace {
QString readingPathKey(const QString& path) {
  QString clean = QDir::fromNativeSeparators(path);
#ifdef Q_OS_WIN
  if (clean.startsWith(QStringLiteral("//?/UNC/"), Qt::CaseInsensitive))
    clean = QStringLiteral("//") + clean.mid(8);
  else if (clean.startsWith(QStringLiteral("//?/")))
    clean = clean.mid(4);
#endif
  clean = longPath(clean);
#ifdef Q_OS_WIN
  clean = clean.toCaseFolded();
#endif
  return clean;
}

qreal clampUnitRounded(qreal value) {
  return qRound(qBound<qreal>(0.0, value, 1.0) * 10000.0) / 10000.0;
}
}  // namespace

QVector<ReadingPosition> loadReadingPositions(QSettings& settings) {
  QVector<ReadingPosition> positions;
  const int count = settings.beginReadArray(kReadingPositionsGroup);
  positions.reserve(qMin(count, kMaxReadingPositions));
  for (int i = 0; i < count; ++i) {
    settings.setArrayIndex(i);
    ReadingPosition entry;
    entry.path = loadFile(settings, QStringLiteral("path"));
    if (entry.path.isEmpty()) continue;
    entry.hasDocument = settings.value(QStringLiteral("hasDocument"), false).toBool();
    if (entry.hasDocument) {
      entry.docHeading = qMax(-1, settings.value(QStringLiteral("docHeading"), -1).toInt());
      entry.docHeadingHash = settings.value(QStringLiteral("docHeadingHash")).toString();
      entry.docHeadingStart = settings.value(QStringLiteral("docHeadingStart"), -1).toInt();
      if (entry.docHeadingHash.size() > 32) entry.docHeadingHash.clear();
      entry.docSegment = qMax(-1, settings.value(QStringLiteral("docSegment"), -1).toInt());
      entry.docSegmentFraction = clampUnitRounded(settings.value(QStringLiteral("docSegmentFraction"), 0.0).toDouble());
      entry.docCharOffset = qMax(-1, settings.value(QStringLiteral("docCharOffset"), -1).toInt());
      const double rawRatio = settings.value(QStringLiteral("docRatio"), -1.0).toDouble();
      entry.docRatio = rawRatio >= 0.0 ? clampUnitRounded(rawRatio) : -1.0;
      if (entry.docCharOffset < 0 && entry.docSegment < 0 && entry.docHeading < 0 &&
          entry.docHeadingHash.isEmpty() && entry.docRatio < 0.0) {
        entry.hasDocument = false;
      }
    }
    entry.hasSource = settings.value(QStringLiteral("hasSource"), false).toBool();
    if (entry.hasSource) {
      entry.sourceOffset = qMax(-1, settings.value(QStringLiteral("sourceOffset"), -1).toInt());
      entry.sourceHeadingHash = settings.value(QStringLiteral("sourceHeadingHash")).toString();
      entry.sourceHeadingStart = settings.value(QStringLiteral("sourceHeadingStart"), -1).toInt();
      const double rawRatio = settings.value(QStringLiteral("sourceRatio"), -1.0).toDouble();
      entry.sourceRatio = rawRatio >= 0.0 ? clampUnitRounded(rawRatio) : -1.0;
      if (entry.sourceOffset < 0 && entry.sourceRatio < 0.0) {
        entry.hasSource = false;
      }
    }
    entry.updatedAt = settings.value(QStringLiteral("updatedAt"), 0).toLongLong();
    if (entry.hasAny()) positions.append(std::move(entry));
  }
  settings.endArray();
  std::sort(positions.begin(), positions.end(),
            [](const ReadingPosition& a, const ReadingPosition& b) { return a.updatedAt > b.updatedAt; });
  if (positions.size() > kMaxReadingPositions) positions.resize(kMaxReadingPositions);
  return positions;
}

void saveReadingPositions(QSettings& settings, QVector<ReadingPosition> positions) {
  QHash<QString, int> seen;
  QVector<ReadingPosition> cleaned;
  cleaned.reserve(positions.size());
  for (ReadingPosition& entry : positions) {
    if (entry.path.isEmpty() || !entry.hasAny()) continue;
    if (entry.hasDocument) {
      entry.docHeading = qMax(-1, entry.docHeading);
      if (entry.docHeadingHash.size() > 32) entry.docHeadingHash.clear();
      entry.docSegment = qMax(-1, entry.docSegment);
      entry.docSegmentFraction = clampUnitRounded(entry.docSegmentFraction);
      entry.docCharOffset = qMax(-1, entry.docCharOffset);
      entry.docRatio = entry.docRatio >= 0.0 ? clampUnitRounded(entry.docRatio) : -1.0;
      if (entry.docCharOffset < 0 && entry.docSegment < 0 && entry.docHeading < 0 &&
          entry.docHeadingHash.isEmpty() && entry.docRatio < 0.0) {
        entry.hasDocument = false;
      }
    }
    if (entry.hasSource) {
      entry.sourceOffset = qMax(-1, entry.sourceOffset);
      entry.sourceRatio = entry.sourceRatio >= 0.0 ? clampUnitRounded(entry.sourceRatio) : -1.0;
      if (entry.sourceOffset < 0 && entry.sourceRatio < 0.0) {
        entry.hasSource = false;
      }
    }
    if (!entry.hasAny()) continue;
    const QString key = readingPathKey(entry.path);
    if (key.isEmpty()) continue;
    const auto existing = seen.constFind(key);
    if (existing != seen.cend()) {
      if (entry.updatedAt >= cleaned[*existing].updatedAt) cleaned[*existing] = std::move(entry);
    } else {
      seen.insert(key, int(cleaned.size()));
      cleaned.append(std::move(entry));
    }
  }
  std::sort(cleaned.begin(), cleaned.end(),
            [](const ReadingPosition& a, const ReadingPosition& b) { return a.updatedAt > b.updatedAt; });
  if (cleaned.size() > kMaxReadingPositions) cleaned.resize(kMaxReadingPositions);

  settings.remove(kReadingPositionsGroup);
  if (!cleaned.isEmpty()) {
    settings.beginWriteArray(kReadingPositionsGroup, int(cleaned.size()));
    for (int i = 0; i < cleaned.size(); ++i) {
      const ReadingPosition& entry = cleaned.at(i);
      settings.setArrayIndex(i);
      saveFolder(settings, QStringLiteral("path"), entry.path);
      settings.setValue(QStringLiteral("updatedAt"), entry.updatedAt);
      if (entry.hasDocument) {
        settings.setValue(QStringLiteral("hasDocument"), true);
        if (entry.docHeading >= 0) settings.setValue(QStringLiteral("docHeading"), entry.docHeading);
        if (!entry.docHeadingHash.isEmpty())
          settings.setValue(QStringLiteral("docHeadingHash"), entry.docHeadingHash);
        if (entry.docHeadingStart >= 0)
          settings.setValue(QStringLiteral("docHeadingStart"), entry.docHeadingStart);
        if (entry.docSegment >= 0) {
          settings.setValue(QStringLiteral("docSegment"), entry.docSegment);
          settings.setValue(QStringLiteral("docSegmentFraction"), entry.docSegmentFraction);
        }
        if (entry.docCharOffset >= 0) settings.setValue(QStringLiteral("docCharOffset"), entry.docCharOffset);
        if (entry.docRatio >= 0.0) settings.setValue(QStringLiteral("docRatio"), entry.docRatio);
      }
      if (entry.hasSource) {
        settings.setValue(QStringLiteral("hasSource"), true);
        if (entry.sourceOffset >= 0) settings.setValue(QStringLiteral("sourceOffset"), entry.sourceOffset);
        if (!entry.sourceHeadingHash.isEmpty() && entry.sourceHeadingStart >= 0) {
          settings.setValue(QStringLiteral("sourceHeadingHash"), entry.sourceHeadingHash);
          settings.setValue(QStringLiteral("sourceHeadingStart"), entry.sourceHeadingStart);
        }
        if (entry.sourceRatio >= 0.0) settings.setValue(QStringLiteral("sourceRatio"), entry.sourceRatio);
      }
    }
    settings.endArray();
  }
  settings.sync();
}

void clearReadingPositions(QSettings& settings) {
  settings.remove(kReadingPositionsGroup);
  settings.sync();
}

QDateTime loadLastUpdateCheck(const QSettings& settings, const QString& currentVersion) {
  if (currentVersion.isEmpty()) return {};
  if (settings.value(kLastUpdateCheckVersionKey).toString() != currentVersion) return {};
  const QString raw = settings.value(kLastUpdateCheckKey).toString();
  if (raw.isEmpty()) return {};
  const QDateTime when = QDateTime::fromString(raw, Qt::ISODate);
  return when.isValid() ? when.toUTC() : QDateTime();
}

void saveLastUpdateCheck(QSettings& settings, const QDateTime& when, const QString& version) {
  if (!when.isValid() || version.isEmpty()) {
    settings.remove(kLastUpdateCheckKey);
    settings.remove(kLastUpdateCheckVersionKey);
  } else {
    settings.setValue(kLastUpdateCheckKey, when.toUTC().toString(Qt::ISODate));
    settings.setValue(kLastUpdateCheckVersionKey, version);
  }
  settings.sync();
}

}  // namespace app_settings
