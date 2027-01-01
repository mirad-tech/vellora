#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

class QObject;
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
  // Global soft limit: evicts only non-latest snapshots (large snapshots first).
  // Keeping each document's latest recovery point is allowed to exceed this soft
  // limit so older documents are never silently wiped to zero.
  qint64 maxTotalBytes = 256 * 1024 * 1024;
  // Per-snapshot hard cap.
  qint64 maxSnapshotBytes = 16 * 1024 * 1024;
  // Threshold above which snapshots use slower auto-save cadence and priority
  // global/per-file thinning.
  qint64 largeSnapshotBytes = 2 * 1024 * 1024;
  qint64 autoSaveMinIntervalMs = 60LL * 1000;
  qint64 largeAutoSaveMinIntervalMs = 5LL * 60LL * 1000;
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

// How the snapshot's content itself reached disk. Pass `AutoSave` only for a
// version that an auto-save wrote (and an auto-save is now replacing): only
// those may be coalesced by the throttle. A version written by a manual save,
// opened, reloaded or changed outside the app is always `Manual`.
enum class SaveKind {
  Manual,
  AutoSave,
};

enum class RecordStatus {
  Recorded,
  Deduplicated,
  Throttled,
  TooLarge,
  Failed,
};

inline bool isRecordSuccess(RecordStatus status) {
  return status == RecordStatus::Recorded || status == RecordStatus::Deduplicated ||
         status == RecordStatus::Throttled;
}

// Saves `markdown` as a private local snapshot for `path` (keyed by path hash;
// never persists the absolute path) through the ordered background writer and
// waits for the write to finish. Preserves empty snapshots, deduplicates against
// the latest snapshot, writes atomically, and enforces per-file tiered retention
// and asynchronous global soft/hard quotas. For `SaveKind::AutoSave`, repeated
// auto-saves within the minimum interval (1 min, or 5 min for >= 2 MiB) keep
// the first recovery point in the window.
RecordStatus recordWithStatus(const QString& path, const QString& markdown, SaveKind kind = SaveKind::Manual);

// Returns true iff `isRecordSuccess(recordWithStatus(...))`.
bool record(const QString& path, const QString& markdown, SaveKind kind = SaveKind::Manual);

// Enqueues a snapshot write onto the ordered background writer without blocking
// the caller. To receive completion, supply a live context on the calling
// thread and a callback. Destroying the context disconnects the callback.
void recordAsync(const QString& path, const QString& markdown, SaveKind kind = SaveKind::Manual,
                 QObject* context = nullptr, std::function<void(RecordStatus)> onFinished = {});

// Returns the currently effective limits (including test overrides).
Limits currentLimits();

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

// Waits for all queued/in-flight background snapshot writes to finish (and
// cancels any non-essential global quota prune so shutdown stays fast).
void flushPendingWrites();

// Waits for all queued/in-flight background writes and global quota pruning
// tasks to finish.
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
