#pragma once

#include <QDir>
#include <qt_windows.h>
#include <string>

// Expand one existing path. Callers decide how to handle missing ancestors.
inline QString windowsLongPath(const QString& path) {
  const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
  const DWORD size = GetLongPathNameW(native.c_str(), nullptr, 0);
  if (!size) return {};
  std::wstring buffer(size, L'\0');
  const DWORD written = GetLongPathNameW(native.c_str(), buffer.data(), size);
  if (!written || written >= size) return {};
  return QString::fromWCharArray(buffer.data(), written);
}
