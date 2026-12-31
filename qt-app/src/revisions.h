#pragma once

#include <QString>
#include <QStringList>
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
  qint64 maxBytesPerFile = 64 * 1024 * 1024;
  qint64 maxTotalBytes = 256 * 1024 * 1024;
  qint64 maxSnapshotBytes = 16 * 1024 * 1024;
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

enum class SaveKind {
  Manual,
  AutoSave,
};

// Saves `markdown` as a private local snapshot for `path` (keyed by path hash;
// never persists the absolute path). Preserves empty snapshots, deduplicates
// against the latest snapshot, writes atomically, and enforces per-file tiered
// retention and asynchronous global quotas. For `SaveKind::AutoSave`, repeated
// auto-saves within 60 seconds keep the first recovery point in the window.
// Returns true on success or a deduplicated/throttled no-op;
// false if `path` is empty, the snapshot exceeds limits, or writing fails.
bool record(const QString& path, const QString& markdown, SaveKind kind = SaveKind::Manual);

// Lists snapshot metadata for `path`, newest first, without reading bodies.
QVector<Entry> list(const QString& path);

// Reads one snapshot body on demand. Returns an engaged empty QString for a
// recorded empty snapshot, or nullopt if missing or unreadable.
std::optional<QString> read(const QString& path, const QString& id);

// Removes all local snapshots for `path`.
bool clear(const QString& path);

// Returns true if any valid local snapshot exists under storageRoot().
bool hasAny();

// Returns true if `path` (or, when `directory` is true, any file inside it,
// including legacy pre-`.meta` buckets) has at least one valid local snapshot.
// Does not follow symlinks or junctions.
bool hasHistory(const QString& path, bool directory);

// Collects legacy (pre-`.meta`) snapshot bucket hashes belonging to files
// currently under `dirPath`, without following symlinks or junctions.
// Returns immediately without scanning `dirPath` when no legacy buckets exist.
QStringList legacyBucketsForDirectory(const QString& dirPath);

// Removes all local snapshot buckets under storageRoot() and clears caches.
bool clearAll();

// Migrates (or merges) snapshots from `oldPath` to `newPath` after a file
// rename or move, updating caches and bucket metadata.
bool rekey(const QString& oldPath, const QString& newPath);

// Removes snapshot buckets belonging to files under `dirPath`, plus any
// pre-collected `legacyBuckets` (e.g. from `legacyBucketsForDirectory()` before
// removing `dirPath` from disk). Returns the number of cleared file buckets.
int clearForDirectory(const QString& dirPath, const QStringList& legacyBuckets = {});

// Migrates snapshot buckets belonging to files under `oldDir` to `newDir`,
// including legacy pre-`.meta` buckets matched by old full-path hashes from the
// moved children (without following symlinks or junctions).
// Returns the number of migrated file buckets.
int rekeyForDirectory(const QString& oldDir, const QString& newDir);

// Waits for any in-flight background quota pruning tasks to finish.
void flushBackgroundTasks();

// Private snapshot storage root (portable folder or per-user data directory).
QString storageRoot();

// Bounded line diff (Myers O(ND) with prefix/suffix trimming and hard budgets).
// Sets `truncated = true` when falling back on oversized or heavily diverged text.
DiffResult computeDiff(const QString& before, const QString& after);

// Shows the revision history dialog for `path` against `current`.
// Returns the chosen snapshot text only after confirmation to restore as draft.
std::optional<QString> browse(QWidget* parent, const QString& path, const QString& current,
                              std::optional<QString> lastSaved = std::nullopt);

// Shows a standalone red/green line diff dialog (`before`: disk, `after`: draft).
void showDiff(QWidget* parent, const QString& before, const QString& after);

// Tests only: overrides storage root, quotas, or the Save As path picker.
// Passing an empty string / nullopt / empty function restores defaults.
void setRootOverrideForTesting(const QString& directory);
void setLimitsForTesting(std::optional<Limits> limits);
void setSaveTargetPickerForTesting(std::function<QString(QWidget* parent, const QString& suggestedPath)> picker);

}  // namespace revisions
