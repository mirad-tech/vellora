#include "app_update.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>

#include <cstdio>

#include "app_settings.h"
#include "ui_language.h"
#include "ui_text.h"

namespace app_update {

Kind currentKind() {
#ifdef VELLORA_ENABLE_TEST_HOOKS
  const QString forced = qEnvironmentVariable("VELLORA_UPDATE_KIND");
  if (forced == QStringLiteral("installer")) return Kind::WindowsInstaller;
  if (forced == QStringLiteral("appimage")) return Kind::AppImage;
  if (forced == QStringLiteral("none")) return Kind::None;
#endif
#ifdef Q_OS_WIN
  // The installer leaves vellora-install.ini beside the program; the portable
  // zip has portable.txt and no marker.
  if (app_settings::isPortable()) return Kind::None;
  const QString marker = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("vellora-install.ini"));
  return QFileInfo::exists(marker) ? Kind::WindowsInstaller : Kind::None;
#else
  const QString image = qEnvironmentVariable("APPIMAGE");
  return !image.isEmpty() && QFileInfo(image).isFile() ? Kind::AppImage : Kind::None;
#endif
}

QString appImageArch() {
  const QString arch = QSysInfo::currentCpuArchitecture();
  if (arch == QStringLiteral("x86_64")) return arch;
  if (arch == QStringLiteral("arm64") || arch == QStringLiteral("aarch64")) return QStringLiteral("aarch64");
  return {};
}

QString windowsInstallerArch() {
  return QSysInfo::buildCpuArchitecture() == QStringLiteral("arm64") ? QStringLiteral("arm64")
                                                                    : QStringLiteral("x86_64");
}

QString updateArch(Kind kind) {
  if (kind == Kind::WindowsInstaller) return windowsInstallerArch();
  if (kind == Kind::AppImage) return appImageArch();
  return {};
}

std::optional<update_check::Asset> pickAsset(const QVector<update_check::Asset>& assets,
                                             const QString& version, Kind kind, const QString& arch) {
  QString wanted;
  if (kind == Kind::WindowsInstaller)
    wanted = arch == QStringLiteral("arm64") ? QStringLiteral("Vellora-Setup-%1-arm64.exe").arg(version)
                                             : QStringLiteral("Vellora-Setup-%1.exe").arg(version);
  else if (kind == Kind::AppImage && !arch.isEmpty())
    wanted = QStringLiteral("Vellora-%1-%2.AppImage").arg(version, arch);
  if (wanted.isEmpty()) return std::nullopt;
  for (const auto& asset : assets)
    if (asset.name == wanted) return asset;
  return std::nullopt;
}

QString downloadPath(Kind kind, const update_check::Asset& asset) {
  if (kind == Kind::AppImage) {
    const QFileInfo image(qEnvironmentVariable("APPIMAGE"));
    return image.absoluteDir().filePath(QStringLiteral(".") + asset.name + QStringLiteral(".download"));
  }
  // A fresh name each time: no other file that happens to be at a fixed path
  // is ever reused or run.
  const QString unique = QString::fromLatin1(QUuid::createUuid().toRfc4122().toHex().left(12));
  return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
      .filePath(QStringLiteral("vellora-update-%1-%2").arg(unique, asset.name));
}

void removeLeftovers(Kind kind) {
  auto removeMatching = [](const QString& dir, const QString& pattern) {
    if (dir.isEmpty()) return;
    const QDir directory(dir);
    for (const QString& name : directory.entryList({pattern}, QDir::Files | QDir::Hidden | QDir::NoSymLinks))
      QFile::remove(directory.filePath(name));
  };
  // A Setup that already ran (or never did) and its unfinished download.
  removeMatching(QStandardPaths::writableLocation(QStandardPaths::TempLocation), QStringLiteral("vellora-update-*"));
  if (kind == Kind::AppImage) {
    const QFileInfo image(qEnvironmentVariable("APPIMAGE"));
    removeMatching(image.absolutePath(), QStringLiteral(".Vellora-*.AppImage.download"));
    removeMatching(image.absolutePath(), QStringLiteral(".Vellora-*.AppImage.download.part"));
  }
}

bool fileMatches(const QString& path, const QByteArray& sha256) {
  if (sha256.size() != 64) return false;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return false;
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file)) return false;
  return hash.result().toHex() == sha256.toLower();
}

Downloader::Downloader(QObject* parent) : QObject(parent) {}

Downloader::~Downloader() { cancel(); }

void Downloader::cancel() {
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
    reply_->deleteLater();
    reply_.clear();
  }
  if (file_) {
    file_->close();
    file_->remove();
    file_.reset();
  }
  hash_.reset();
}

void Downloader::fail(const QString& reason) {
  cancel();
  emit finished(false, reason);
}

void Downloader::start(const update_check::Asset& asset, const QString& target) {
  cancel();
  if (!update_check::isProjectDownload(asset.url) || asset.sha256.size() != 64) {
    emit finished(false, ui::tr("这个版本没有可校验的安装文件。"));
    return;
  }
  asset_ = asset;
  target_ = target;
  written_ = 0;
  file_ = std::make_unique<QFile>(target + QStringLiteral(".part"));
  if (!file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    file_.reset();
    emit finished(false, ui::tr("无法写入下载文件：%1").arg(QDir::toNativeSeparators(target)));
    return;
  }
  hash_ = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
  if (!network_) network_ = new QNetworkAccessManager(this);
  // GitHub redirects release downloads to its file host; never to http.
  QNetworkReply* reply = network_->get(
      update_check::makeRequest(asset.url, 30000, QCoreApplication::applicationVersion()));
  reply_ = reply;
  auto appendChunk = [this](const QByteArray& chunk, const QString& overflowErr, const QString& writeErr) {
    if (chunk.isEmpty()) return true;
    written_ += chunk.size();
    if (written_ > asset_.size) { fail(overflowErr); return false; }
    if (file_->write(chunk) != chunk.size()) { fail(writeErr); return false; }
    hash_->addData(chunk);
    return true;
  };
  connect(reply, &QNetworkReply::readyRead, this, [this, reply, appendChunk] {
    appendChunk(reply->readAll(), ui::tr("下载的文件大小不对，已停止。"), ui::tr("磁盘空间不足或无法写入。"));
  });
  connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64) {
    emit progress(asset_.size > 0 ? int(qBound<qint64>(qint64(0), received * 100 / asset_.size, qint64(100))) : 0);
  });
  connect(reply, &QNetworkReply::finished, this, [this, reply, appendChunk] {
    if (reply_ != reply) return;
    const QString writeErr = ui::tr("下载失败，请稍后重试。");
    if (!appendChunk(reply->readAll(), writeErr, writeErr)) return;
    const bool networkOk = reply->error() == QNetworkReply::NoError;
    reply->deleteLater();
    reply_.clear();
    if (!networkOk) { fail(ui::tr("下载失败，请检查网络后重试。")); return; }
    if (written_ != asset_.size || hash_->result().toHex() != asset_.sha256) {
      fail(ui::tr("下载的文件校验不一致，已删除。"));
      return;
    }
    file_->close();
    QFile::remove(target_);
    if (!file_->rename(target_)) { fail(ui::tr("无法保存下载文件。")); return; }
    file_.reset();
    hash_.reset();
    emit finished(true, target_);
  });
}

QString install(Kind kind, const QString& downloaded, const QByteArray& sha256) {
  if (!QFileInfo(downloaded).isFile()) return ui::tr("找不到已下载的更新文件。");
  if (sha256.size() != 64) return ui::tr("这个版本没有可校验的安装文件。");
  // Checked again now: hours may have passed since the download.
  if (!fileMatches(downloaded, sha256)) {
    QFile::remove(downloaded);
    return ui::tr("下载的文件校验不一致，已删除。");
  }
  if (kind == Kind::WindowsInstaller) {
    const QString lang = ui_language::tag(ui_language::applied());
    if (!QProcess::startDetached(downloaded, {QStringLiteral("/S"), QStringLiteral("/UPDATE"),
                                              QStringLiteral("/LANG=") + lang}))
      return ui::tr("无法启动安装程序。");
    return {};
  }
  if (kind == Kind::AppImage) {
    const QString image = qEnvironmentVariable("APPIMAGE");
    if (image.isEmpty()) return ui::tr("找不到正在运行的 AppImage。");
    QFile file(downloaded);
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                             QFileDevice::ReadGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther |
                             QFileDevice::ExeOther))
      return ui::tr("无法设置 AppImage 的执行权限。");
    // One rename on the same file system: the running copy keeps its open
    // file, and the path never holds a half-written AppImage.
    if (std::rename(QFile::encodeName(downloaded).constData(), QFile::encodeName(image).constData()) != 0)
      return ui::tr("无法替换 AppImage：%1").arg(QDir::toNativeSeparators(image));
    // Start it clean: the old copy's mount point (APPDIR) goes away with it.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString appDir = environment.value(QStringLiteral("APPDIR"));
    for (const QString& name : {QStringLiteral("APPDIR"), QStringLiteral("APPIMAGE"), QStringLiteral("ARGV0"),
                                QStringLiteral("OWD")})
      environment.remove(name);
    if (!appDir.isEmpty()) {
      for (const QString& name : environment.keys()) {
        if (!environment.value(name).contains(appDir)) continue;
        QStringList kept;
        for (const QString& part : environment.value(name).split(QLatin1Char(':')))
          if (!part.contains(appDir)) kept.append(part);
        if (kept.isEmpty()) environment.remove(name);
        else environment.insert(name, kept.join(QLatin1Char(':')));
      }
    }
    // Start it once this copy has exited, or the new one would hand its
    // window over to this closing one (single instance).
    QProcess process;
    process.setProgram(QStringLiteral("/bin/sh"));
    process.setArguments({QStringLiteral("-c"),
                          QStringLiteral("i=0; while kill -0 \"$1\" 2>/dev/null && [ $i -lt 150 ]; do "
                                         "sleep 0.1; i=$((i+1)); done; exec \"$2\""),
                          QStringLiteral("vellora-update"), QString::number(QCoreApplication::applicationPid()),
                          image});
    process.setProcessEnvironment(environment);
    if (!process.startDetached()) return ui::tr("已更新，但无法重新打开 Vellora。");
    return {};
  }
  return ui::tr("这个版本无法在应用内更新。");
}

}  // namespace app_update
