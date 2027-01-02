// Export as HTML and Export as PDF (Ctrl+Shift+E, the document's context menu).
//
// HTML: the Rust engine writes the body (md/src/html.rs); this side styles it
// from the current theme, colours code as the reading view does, draws formulas
// as inline SVG and embeds local images. One self-contained file.
//
// PDF: the reading view's own layout and painting (DocumentView, light theme)
// on A4 or Letter pages through QPdfWriter, with bookmarks for the headings.
//
// Nothing here is created before the user exports. A Job parses on a worker
// thread and does the rest in short steps on the event loop, so the window
// stays responsive for any size. The target is written through a temporary
// file that replaces it only once complete: a failure or a cancel leaves no
// partial file behind.
#pragma once

#include <QByteArray>
#include <QMargins>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QSize>
#include <QTimer>
#include <QString>
#include <QVector>

#include <memory>
#include <optional>

class QWidget;

namespace exporting {

enum class Format { Html = 0, Pdf = 1, Png = 2 };
enum class Paper { A4 = 0, Letter = 1 };

struct Options {
  Paper paper = Paper::A4;
  qreal marginMillimeters = 20;
  // HTML: local images as data: URIs. Off: their paths, relative to the HTML file.
  bool embedImages = true;
  // HTML from a dark theme: printed (or saved as PDF by a browser) in the
  // light theme. Off: printed dark, backgrounds included.
  bool printLight = true;
  // PNG: device pixels per CSS pixel.
  qreal pngScale = 2.0;
};

// "notes.html" / "notes.pdf" beside "notes.md".
QString defaultTarget(const QString& documentPath, Format format);
// Why `target` cannot be written (empty when it can): the wrong extension, or
// the open document itself. The save dialog asks this before it asks whether
// to replace an existing file.
QString targetRefusalFor(Format format, const QString& documentPath, const QString& target);

struct DialogResult {
  Format format = Format::Html;
  Options options;
  QString targetPath;
  bool saveAsDefaults = false;
};

struct DialogGeometry {
  QSize minimumSize;
  QSize size;
  QPoint position;
  bool hasPosition = false;
};

// Computes safe export dialog client minimum size, initial client size, and
// clamped frame top-left position for `availableGeometry`, optional preferred
// center, and window `frameMargins` (title bar + borders). Guarantees the full
// window frame stays within `availableGeometry` without inverted qBound bounds
// on small or high-DPI-scaled screens.
DialogGeometry computeDialogGeometry(const QRect& availableGeometry,
                                     const std::optional<QPoint>& preferredCenter = std::nullopt,
                                     const QMargins& frameMargins = QMargins());

inline constexpr int kMaxPreviewCacheEntries = 10;
inline constexpr qint64 kMaxPreviewCacheBytes = 64LL * 1024 * 1024;

struct PreviewCachePlan {
  bool shouldCache = false;
  bool removeExisting = false;
  int evictCount = 0;
};

// Plans LRU preview-cache insertion under both entry-count and total-byte caps.
// `existingBytesOldestFirst` lists cached entries from oldest to newest.
// Oversized entries set `shouldCache = false` and `evictCount = 0` so unrelated
// entries are preserved, while still setting `removeExisting` when `existingIndex`
// matches a stale entry for the same key.
PreviewCachePlan planPreviewCacheInsert(const QVector<qint64>& existingBytesOldestFirst,
                                        int existingIndex, qint64 incomingBytes,
                                        int maxEntries = kMaxPreviewCacheEntries,
                                        qint64 maxBytes = kMaxPreviewCacheBytes);

// Native export dialog triggered from the unified context-menu "导出…" action.
// Shows a live native preview alongside format options and destination path.
std::optional<DialogResult> chooseOptions(QWidget* parent, const QString& documentPath,
                                          const QString& markdown, const Options& defaults,
                                          Format initialFormat = Format::Html);

class Job : public QObject {
  Q_OBJECT
 public:
  Job(Format format, const QString& markdown, const QString& documentPath, const QString& target,
      const Options& options, QObject* parent = nullptr);
  ~Job() override;

  void start();
  // Stops and removes the temporary file; finished() is not emitted.
  void cancel();
  Format format() const { return format_; }
  QString target() const { return target_; }
  int percent() const { return percent_; }
  bool isRunning() const { return running_; }
  // PDF: pages written so far.
  int pageCount() const;
  // HTML: rejected or unreadable images. PDF/PNG: unavailable network images.
  int skippedImages() const { return skippedImages_; }

 signals:
  void progressChanged(int percent);
  // `error` is a sentence for the user; empty on success.
  void finished(bool ok, const QString& error);

 private:
  struct Html;
  struct RenderPlan;
  struct Pdf;
  struct Png;
  void schedule();
  bool waitForImages(const QSet<QString>& pending);
  void step();
  bool stepHtml();
  bool stepPdf();
  bool stepPng();
  void fail(const QString& message);
  void succeed();
  void setPercent(int percent);
  bool openTarget();
  bool commitTarget(const QByteArray& bytes);

  Format format_;
  QString markdown_;
  QString documentPath_;
  QString target_;
  Options options_;
  int percent_ = 0;
  int skippedImages_ = 0;
  QSet<QString> waitingFor_;
  QTimer imageDeadline_;
  bool imageBudgetExpired_ = false;
  bool running_ = false;
  bool scheduled_ = false;
  std::unique_ptr<Html> html_;
  std::unique_ptr<Pdf> pdf_;
  std::unique_ptr<Png> png_;
  struct Target;
  std::unique_ptr<Target> file_;
};

// A PDF bookmark: `top` is the y of the heading in PDF points from the page's
// bottom edge; `page` counts from 0.
struct Bookmark {
  int level = 1;
  QString title;
  int page = 0;
  qreal top = 0;
};

// Adds the bookmarks to a PDF written by QPdfWriter as an incremental update
// (an outline and a new catalog that points to it). Returns `pdf` unchanged
// when there are none or the file is not laid out as expected.
QByteArray withBookmarks(const QByteArray& pdf, const QVector<Bookmark>& bookmarks);

// Copied or searched text gets the ideographs the document holds, not the
// Kangxi radicals some Chinese fonts share glyphs with, and the letters of a
// ligature ("fi"), not U+FB00-FB06 (an incremental update with corrected
// /ToUnicode maps). Returns `pdf` unchanged when none apply.
QByteArray withUnifiedIdeographs(const QByteArray& pdf);

}  // namespace exporting
