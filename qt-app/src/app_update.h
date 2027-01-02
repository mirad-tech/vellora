// In-app update: downloads the new release's file for this kind of build,
// checks GitHub's SHA-256, then installs it once the user restarts Vellora.
//   Windows installed copy: runs the new Setup silently (/S /UPDATE); it
//     installs over the registered copy and opens Vellora again.
//   Linux AppImage: replaces the running AppImage file and starts it again.
//   Windows portable copy and builds run from a source tree: nothing to
//     install; the release page is opened instead.
// Nothing happens unless the user asks for the update.
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <memory>
#include <optional>

#include "update_check.h"

class QCryptographicHash;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace app_update {

enum class Kind { None, WindowsInstaller, AppImage };

// What this running copy can update itself as.
Kind currentKind();

// The release file this build installs: "Vellora-Setup-<version>.exe" for
// the Windows x64 installer, "Vellora-Setup-<version>-arm64.exe" for the
// Windows ARM64 one (arch "arm64"), "Vellora-<version>-<arch>.AppImage" for
// an AppImage (arch "x86_64" or "aarch64"). Empty when the release has none.
std::optional<update_check::Asset> pickAsset(const QVector<update_check::Asset>& assets,
                                             const QString& version, Kind kind,
                                             const QString& arch);
// The machine's AppImage architecture name, or empty.
QString appImageArch();
// "arm64" for a Windows on Arm build, "x86_64" otherwise: the build's own
// processor type, so an x64 copy emulated on Arm keeps updating as x64.
QString windowsInstallerArch();
// The arch pickAsset needs for this kind of build.
QString updateArch(Kind kind);

// Where a downloaded file waits until it is installed: a new, uniquely named
// file in the temporary folder for Setup, the AppImage's own folder (so it
// can replace it in one step).
QString downloadPath(Kind kind, const update_check::Asset& asset);

// Removes what earlier updates left behind: Setup files already run or never
// run, and unfinished or uninstalled AppImage downloads. Called by the one
// running instance at startup, before it starts any download of its own.
void removeLeftovers(Kind kind);

// True when `path` is a file whose SHA-256 is `sha256` (lowercase hex).
bool fileMatches(const QString& path, const QByteArray& sha256);

class Downloader : public QObject {
  Q_OBJECT
 public:
  explicit Downloader(QObject* parent = nullptr);
  ~Downloader() override;
  void start(const update_check::Asset& asset, const QString& target);
  void cancel();
  bool isRunning() const { return !reply_.isNull(); }

 signals:
  // 0 to 100.
  void progress(int percent);
  // `ok` with the file in place, or the reason it failed (UI language).
  void finished(bool ok, const QString& pathOrError);

 private:
  void fail(const QString& reason);

  QNetworkAccessManager* network_ = nullptr;
  QPointer<QNetworkReply> reply_;
  std::unique_ptr<QFile> file_;
  std::unique_ptr<QCryptographicHash> hash_;
  update_check::Asset asset_;
  QString target_;
  qint64 written_ = 0;
};

// Installs `downloaded` for `kind`. Called as Vellora closes, after everything
// else is saved: the file is checked against `sha256` once more right before it
// runs (and deleted when it no longer matches); Setup is started to wait for
// Vellora; an AppImage is put in place and started again. Returns the reason
// it could not (UI language), or an empty string.
QString install(Kind kind, const QString& downloaded, const QByteArray& sha256);

}  // namespace app_update
