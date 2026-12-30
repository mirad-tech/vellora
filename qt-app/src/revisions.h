#pragma once

#include <QString>
#include <QVector>

#include <functional>
#include <optional>

class QWidget;

namespace revisions {

struct Entry {
  QString id;
  qint64 savedAtMs = 0;
  qint64 byteSize = 0;
};

struct Limits {
  int maxPerFile = 50;
  qint64 maxBytesPerFile = 16 * 1024 * 1024;
  qint64 maxTotalBytes = 128 * 1024 * 1024;
  qint64 maxSnapshotBytes = 4 * 1024 * 1024;
};

struct DiffLine {
  enum class Kind { Context, Added, Removed };
  Kind kind = Kind::Context;
  int beforeLine = 0;  // 1-based line number in `before`, 0 for Added
  int afterLine = 0;   // 1-based line number in `after`, 0 for Removed
  QString text;
};

struct DiffResult {
  QVector<DiffLine> lines;
  int added = 0;
  int removed = 0;
  bool truncated = false;
  bool identical = false;
  bool lineEndingOnly = false;
};

// Saves `markdown` as a private local snapshot for `path` (keyed by path hash;
// never persists the absolute path). Preserves empty snapshots, deduplicates
// against the latest snapshot, writes atomically, and enforces per-file and
// global quotas. Returns true on success or deduplicated no-op; false if `path`
// is empty, the snapshot exceeds limits, or writing fails.
bool record(const QString& path, const QString& markdown);

// Lists snapshot metadata for `path`, newest first, without reading bodies.
QVector<Entry> list(const QString& path);

// Reads one snapshot body on demand. Returns an engaged empty QString for a
// recorded empty snapshot, or nullopt if missing or unreadable.
std::optional<QString> read(const QString& path, const QString& id);

// Removes all local snapshots for `path`.
bool clear(const QString& path);

// Private snapshot storage root (portable folder or per-user data directory).
QString storageRoot();

// Bounded line diff (Myers O(ND) with prefix/suffix trimming and hard budgets).
// Sets `truncated = true` when falling back on oversized or heavily diverged text.
DiffResult computeDiff(const QString& before, const QString& after);

// Shows the revision history dialog for `path` against `current`.
// Returns the chosen snapshot text only after confirmation to restore as draft.
std::optional<QString> browse(QWidget* parent, const QString& path, const QString& current);

// Shows a standalone red/green line diff dialog (`before`: disk, `after`: draft).
void showDiff(QWidget* parent, const QString& before, const QString& after);

// Tests only: overrides storage root, quotas, or the Save As path picker.
// Passing an empty string / nullopt / empty function restores defaults.
void setRootOverrideForTesting(const QString& directory);
void setLimitsForTesting(std::optional<Limits> limits);
void setSaveTargetPickerForTesting(std::function<QString(QWidget* parent, const QString& suggestedPath)> picker);

}  // namespace revisions
