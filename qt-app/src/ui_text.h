// User-visible text. The Simplified Chinese source text is the key and the
// Chinese UI; translations/vellora_en.ts holds the English, which is installed
// only when the system's UI language is not Chinese (see ui_language.h).
// One context keeps a term translated the same way everywhere, and
// tools/check_translations.py checks that every string here has an English one.
#pragma once

#include <QCoreApplication>
#include <QString>

namespace ui {

inline constexpr char kContext[] = "Vellora";

// `n` >= 0 replaces %n and picks the English plural form.
inline QString tr(const char* source, int n = -1) {
  return QCoreApplication::translate(kContext, source, nullptr, n);
}

// Text that names where deleted files go: the Recycle Bin on Windows, the
// Trash elsewhere. Chinese says 回收站 on both.
inline QString trTrash(const char* source) {
#ifdef Q_OS_WIN
  return QCoreApplication::translate(kContext, source, "recycle-bin");
#else
  return QCoreApplication::translate(kContext, source, "trash");
#endif
}

// The same words where a row has a fixed width: Chinese stays as it is, and
// English takes a short form ("全部替换" -> "All") so both languages keep one
// layout. The full English is the control's tooltip.
inline QString trShort(const char* source) {
  return QCoreApplication::translate(kContext, source, "short");
}

// Same Chinese source text translated differently by UI context (e.g.
// "关闭" is "Off" in settings and "Close" in the tab menu).
inline QString trWith(const char* source, const char* disambiguation) {
  return QCoreApplication::translate(kContext, source, disambiguation);
}

// A byte count for people: "512 B", "1.5 KB", "2.25 MB" (1024-based, the same
// in every language). `fineSmallKb` gives two decimals below 10 KB ("1.50 KB"),
// as the document statistics show it. A negative count keeps its sign.
inline QString formatByteSize(qint64 bytes, bool fineSmallKb = false) {
  const qint64 size = bytes < 0 ? -bytes : bytes;
  QString text;
  if (size < 1024) {
    text = QStringLiteral("%1 B").arg(size);
  } else if (size < 1024 * 1024) {
    const double kb = size / 1024.0;
    text = QStringLiteral("%1 KB").arg(kb, 0, 'f', fineSmallKb && kb < 10.0 ? 2 : 1);
  } else {
    text = QStringLiteral("%1 MB").arg(size / (1024.0 * 1024.0), 0, 'f', 2);
  }
  return bytes < 0 ? QLatin1Char('-') + text : text;
}

}  // namespace ui
