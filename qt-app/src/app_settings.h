#pragma once

#include <QSettings>
#include <QString>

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

// Scale applied to document and source text for `size`.
qreal textScale(TextSize size);
// Widest reading column, in pixels, for `width`.
int readingWidthPixels(ReadingWidth width);

struct Preferences {
  ThemeChoice theme = ThemeChoice::System;
  TextSize textSize = TextSize::Standard;
  ReadingWidth readingWidth = ReadingWidth::Standard;
  bool autoHideToolbar = false;
  LanguageChoice language = LanguageChoice::System;
  bool restoreLastFile = false;
  bool checkUpdatesAtStartup = false;
  // Download http(s) images a document names. Off: nothing is requested.
  bool showNetworkImages = false;

  bool operator==(const Preferences& other) const {
    return theme == other.theme && textSize == other.textSize && readingWidth == other.readingWidth &&
           autoHideToolbar == other.autoHideToolbar && language == other.language &&
           restoreLastFile == other.restoreLastFile && checkUpdatesAtStartup == other.checkUpdatesAtStartup &&
           showNetworkImages == other.showNetworkImages;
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

}  // namespace app_settings
