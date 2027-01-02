// Claims the per-user single-instance endpoint (main.cpp). Kept apart from
// main() so the stale-endpoint recovery can be tested without a second process.
#pragma once

#include <functional>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace single_instance {

enum class Claim { Listening, Forwarded, Failed };

#ifdef Q_OS_UNIX
// True when `dir` is a real directory (not a symlink) owned by this user that
// nobody else can write to, so no other user can plant or replace a socket in it.
inline bool privateDirectory(const QString& dir) {
  struct stat info {};
  if (dir.isEmpty() || ::lstat(QFile::encodeName(dir).constData(), &info) != 0) return false;
  return S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() && (info.st_mode & 022) == 0;
}

// True only for a socket file owned by this user: a launch never writes the
// path it was asked to open to an endpoint someone else put there.
inline bool ownedSocket(const QString& path) {
  struct stat info {};
  if (::lstat(QFile::encodeName(path).constData(), &info) != 0) return false;
  return S_ISSOCK(info.st_mode) && info.st_uid == ::geteuid();
}

// A per-user directory for the endpoint: $XDG_RUNTIME_DIR (or Qt's private
// runtime fallback) on Linux, the per-user $TMPDIR on macOS; when neither is
// private, a 0700 "vellora-<uid>" directory under the temp path. Empty when no
// private directory can be had.
inline QString privateEndpointDirectory(const QString& preferred, const QString& tempRoot) {
  if (privateDirectory(preferred)) return QDir::cleanPath(preferred);
  if (tempRoot.isEmpty()) return {};
  const QString fallback = QDir(tempRoot).filePath(QStringLiteral("vellora-%1").arg(::geteuid()));
  if (::mkdir(QFile::encodeName(fallback).constData(), 0700) != 0 && errno != EEXIST) return {};
  return privateDirectory(fallback) ? fallback : QString();
}
inline bool fitsUnixSocketPath(const QString& path) {
  constexpr qsizetype kLimit = static_cast<qsizetype>(sizeof(sockaddr_un::sun_path)) - 1;
  return !path.isEmpty() && QFile::encodeName(path).size() <= kLimit;
}
#endif

// The full endpoint for `name`. On Windows a named pipe's name is already
// per-session; on Unix a bare name would land in the shared temp directory,
// so the socket goes into a private per-user directory instead. Empty when
// none is available: the launch then runs without a single-instance endpoint.
inline QString endpointName(const QString& name) {
#ifdef Q_OS_UNIX
#ifdef Q_OS_MACOS
  const QString preferred = QDir::tempPath();
#else
  QString preferred = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
  // Inside Flatpak each instance sees its own runtime directory; the app's
  // shared one ($XDG_RUNTIME_DIR/app/<id>) is what all its instances see.
  const QString flatpak = qEnvironmentVariable("FLATPAK_ID");
  if (!flatpak.isEmpty() && !preferred.isEmpty()) {
    const QString shared = QDir(preferred).filePath(QStringLiteral("app/") + flatpak);
    if (privateDirectory(shared)) preferred = shared;
  }
#endif
  const QString dir = privateEndpointDirectory(preferred, QDir::tempPath());
  const QString path = dir.isEmpty() ? QString() : QDir(dir).filePath(name);
  if (fitsUnixSocketPath(path)) return path;
  // Fall back to a short 0700 per-user directory under /tmp when a deep
  // runtime/temp path exceeds sockaddr_un::sun_path (104 bytes on macOS).
  const QString shortDir = privateEndpointDirectory(QString(), QStringLiteral("/tmp"));
  const QString shortPath = shortDir.isEmpty() ? QString() : QDir(shortDir).filePath(name);
  return fitsUnixSocketPath(shortPath) ? shortPath : QString();
#else
  return name;
#endif
}

// True when connecting to `endpoint` cannot hand the request to another user.
inline bool mayForwardTo(const QString& endpoint) {
#ifdef Q_OS_UNIX
  return !endpoint.isEmpty() && ownedSocket(endpoint);
#else
  return !endpoint.isEmpty();
#endif
}

// What a launch asks for: the first Markdown file among the arguments and
// whether to open it in source mode. Arguments after "--" are always paths; a
// leading '-' otherwise marks an option unless that file exists, so a note
// named "-draft.md" still opens from the command line or a file association.
struct LaunchRequest {
  QString path;
  bool source = false;
};

inline LaunchRequest parseLaunchArguments(const QStringList& args, const std::function<bool(const QString&)>& isMarkdown) {
  LaunchRequest request;
  bool optionsEnded = false;
  for (int i = 1; i < args.size(); ++i) {
    const QString& argument = args.at(i);
    if (!optionsEnded) {
      if (argument == QStringLiteral("--")) { optionsEnded = true; continue; }
      if (argument == QStringLiteral("--source") || argument == QStringLiteral("--source-mode")) {
        request.source = true;
        continue;
      }
      if (argument.startsWith('-') && !QFileInfo(argument).isFile()) continue;
    }
    if (request.path.isEmpty() && isMarkdown(argument)) request.path = QFileInfo(argument).absoluteFilePath();
  }
  return request;
}

// True when a running instance accepts a connection on `name`.
inline bool endpointAlive(const QString& name, int timeoutMs = 250) {
  QLocalSocket probe;
  probe.connectToServer(name);
  if (!probe.waitForConnected(timeoutMs)) return false;
  probe.abort();
  return true;
}

// Listens on `name`, or hands the launch to the instance already there through
// `forward`. On Unix a crashed or killed instance leaves its socket file behind:
// listen() then fails with AddressInUseError although nobody answers. Only once
// a connection attempt confirms that no instance is listening is the stale
// endpoint removed and listening tried again; a live endpoint is never removed.
inline Claim claim(QLocalServer& server, const QString& name, const std::function<bool()>& forward) {
  if (server.listen(name)) return Claim::Listening;
  // A concurrent launch may have won the race.
  if (forward && forward()) return Claim::Forwarded;
  if (server.serverError() != QAbstractSocket::AddressInUseError) return Claim::Failed;
  if (!endpointAlive(name)) {
    QLocalServer::removeServer(name);
    if (server.listen(name)) return Claim::Listening;
  }
  // Either the existing instance was busy/starting, or another launch recovered
  // the endpoint first: try forwarding once more.
  return forward && forward() ? Claim::Forwarded : Claim::Failed;
}

}  // namespace single_instance
