#pragma once

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#ifdef Q_OS_WIN
#include <QProcess>
#include <qt_windows.h>
#endif

namespace test_helpers {
// A junction needs no special privilege on Windows. Verify the fixture really
// is a link before exercising a path that must not follow it.
inline QString makeDirLink(const QString& link, const QString& target) {
#ifdef Q_OS_WIN
  auto literal = [](QString value) { return "'" + value.replace("'", "''") + "'"; };
  const QString command = "$ErrorActionPreference='Stop'; New-Item -ItemType Junction -Path "
      + literal(QDir::toNativeSeparators(link)) + " -Target " + literal(QDir::toNativeSeparators(target))
      + " | Out-Null";
  const QByteArray encoded(reinterpret_cast<const char*>(command.utf16()), command.size() * 2);
  QProcess process;
  process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
    args->flags |= CREATE_NO_WINDOW;
  });
  const QString powershell = QDir(qEnvironmentVariable("SystemRoot"))
      .filePath("System32/WindowsPowerShell/v1.0/powershell.exe");
  process.start(powershell, {"-NoProfile", "-NonInteractive", "-EncodedCommand", QString::fromLatin1(encoded.toBase64())});
  if (!process.waitForStarted(5000)) return process.errorString();
  if (!process.waitForFinished(10000)) {
    process.kill();
    process.waitForFinished(5000);
    return "Junction creation timed out";
  }
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    return "Junction creation failed: " + QString::fromLocal8Bit(process.readAllStandardError());
  const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()));
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    return "Fixture directory is not a reparse point";
#else
  if (!QFile::link(target, link)) return "Cannot create the fixture symlink";
  if (!QFileInfo(link).isSymLink()) return "Fixture directory is not a symlink";
#endif
  return {};
}

inline bool removeDirLink(const QString& link) {
#ifdef Q_OS_WIN
  if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(link).utf16()))) return true;
  qWarning() << "Cannot remove test junction" << link << GetLastError();
#else
  if (QFile::remove(link)) return true;
  qWarning() << "Cannot remove test symlink" << link;
#endif
  return false;
}
}  // namespace test_helpers
