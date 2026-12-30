// Native image insertion & extraction workflow for Markdown documents.
// Scans real Markdown/HTML embedded image references through the Rust bridge
// (never touching code blocks/spans, math, comments, or frontmatter), lets the
// user select individual, multiple, or all eligible images with live UTF-8 size
// estimation, and returns the extraction result or std::nullopt on cancel / no-op.
#pragma once

#include <functional>
#include <optional>

#include <QByteArray>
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

struct ExtractResult {
  struct WrittenFile {
    QString path;
    QByteArray sha256;
  };
  QString content;
  QVector<WrittenFile> writtenFiles;
  QString createdDir;
};

std::optional<ExtractResult> run(QWidget* parent, const QString& documentPath, const QString& markdown);

// Removes files written by an aborted extraction only if unchanged since
// extraction, then removes empty parent directories up to createdDir.
// Returns any paths that could not be removed.
QStringList rollbackExtracted(const ExtractResult& result);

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
