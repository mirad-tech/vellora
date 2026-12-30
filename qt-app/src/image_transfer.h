// Native image embed & extract workflow for Markdown documents.
// Scans real Markdown/HTML image references through the Rust bridge (never
// touching code blocks/spans, math, comments, or frontmatter), lets the user
// select individual, multiple, or all eligible images with live UTF-8 size
// estimation, and returns the updated Markdown or std::nullopt on cancel / no-op.
#pragma once

#include <functional>
#include <optional>

#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

class QWidget;

namespace image_transfer {

struct PreparedEmbeddedImage {
  QString alt;
  QString dataUri;
  QString sha256Hex;
  QSize naturalSize;
  qint64 binaryBytes = 0;
};

std::optional<QString> run(QWidget* parent, const QString& path, const QString& markdown, bool embed);

// Opens a system file picker for local raster images (PNG/JPEG/GIF/WebP/BMP),
// validates magic bytes, pixel dimensions and size budgets, and returns Base64
// payloads ready to insert at the cursor.
QVector<PreparedEmbeddedImage> pickAndPrepareLocalImages(
    QWidget* parent, const QString& documentPath, qint64 currentUtf8Bytes);

// Formats prepared images as Markdown image lines for source insertion.
QString formatEmbeddedMarkdown(const QVector<PreparedEmbeddedImage>& images, const QString& lineEnding);

// Test hook to override the system file dialog in automated regressions.
void setFilePickerForTesting(std::function<QStringList(QWidget* parent, const QString& startDir)> picker);

}  // namespace image_transfer
