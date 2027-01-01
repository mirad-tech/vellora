#include "revisions.h"

#include <QApplication>
#include <QCloseEvent>
#include <QColor>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QFuture>
#include <QFutureWatcher>
#include <QPromise>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QList>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QStringList>
#include <QStringView>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QTextFormat>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <QWaitCondition>
#include <QWidget>
#include <QtConcurrent/QtConcurrentRun>
#include <QtGlobal>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include "app_settings.h"
#include "chrome.h"
#include "file_tree_panel.h"
#include "theme.h"
#include "ui_text.h"

namespace revisions {
namespace {

constexpr int kBucketHashLen = 32;
constexpr int kContentHashLen = 32;
constexpr int kTimestampHexLen = 16;
constexpr int kSeqHexLen = 4;
constexpr int kRevisionIdLen = kTimestampHexLen + 1 + kSeqHexLen + 1 + kContentHashLen;
constexpr int kMaxCachedBuckets = 64;
constexpr int kGlobalPruneWriteInterval = 16;
constexpr int kMaxPendingWriteCount = 64;
constexpr qint64 kMaxPendingWriteBytes = 96 * 1024 * 1024;
constexpr QLatin1StringView kMetaFileName(".meta");
constexpr qint64 kMaxMetaFileBytes = 64 * 1024;

// Tiered (GFS-style) retention thresholds relative to newest snapshot timestamp.
constexpr int kTier0KeepCount = 10;
constexpr qint64 kMinuteMs = 60LL * 1000;
constexpr qint64 kFiveMinMs = 5LL * kMinuteMs;
constexpr qint64 kFifteenMinMs = 15LL * kMinuteMs;
constexpr qint64 kHourMs = 60LL * kMinuteMs;
constexpr qint64 kTwoHoursMs = 2LL * kHourMs;
constexpr qint64 kSixHoursMs = 6LL * kHourMs;
constexpr qint64 kDayMs = 24LL * kHourMs;
constexpr qint64 kThreeDaysMs = 3LL * kDayMs;
constexpr qint64 kSevenDaysMs = 7LL * kDayMs;
constexpr qint64 kThirtyDaysMs = 30LL * kDayMs;

// Dialog in-memory LRU cache caps and small-diff fast-path threshold.
constexpr int kMaxDialogCacheEntries = 16;
constexpr qsizetype kMaxDialogCacheChars = 16 * 1024 * 1024;
constexpr qsizetype kSyncDiffFastPathChars = 32 * 1024;

// Hard budgets for bounded line diff and UI rendering to keep latency and peak memory small.
constexpr qsizetype kMaxDiffInputChars = 2 * 1024 * 1024;
constexpr int kMaxSplitLines = 20000;
constexpr int kMaxDiffSpan = 8000;
constexpr int kMaxMyersDistance = 600;
constexpr int kMaxOutputLines = 4000;
constexpr int kFoldContextLines = 3;
constexpr qsizetype kMaxDisplayLineChars = 2048;
constexpr qsizetype kMaxPreviewChars = 512 * 1024;
constexpr qsizetype kMaxPreviewLineChars = 8192;

struct ParsedRevision {
  QString id;
  QString fileName;
  QString contentHash;
  qint64 savedAtMs = 0;
  quint16 seq = 0;
  qint64 byteSize = 0;
};

struct BucketCache {
  QString latestId;
  QString latestHash;
  qint64 latestBytes = -1;
  qint64 latestSavedAtMs = 0;
  quint16 latestSeq = 0;
  bool latestIsAutoSave = false;
  bool metaWritten = false;
  int count = 0;
  qint64 totalBytes = 0;
  quint64 touchOrder = 0;
};

struct WriteTask {
  quint64 rootGeneration = 0;
  qint64 approxBytes = 0;
  QString normalizedKey;
  QString bucket;
  QString markdown;
  SaveKind kind = SaveKind::Manual;
  QPromise<RecordStatus> completion;
};

struct StoreState {
  // Producers and destructive operations take this before mutex. The writer
  // never takes it, so a clear/rename can drain writes across condition waits
  // and directory scans without admitting another write halfway through.
  QMutex mutationMutex;
  QMutex mutex;
  QWaitCondition bgStateChanged;
  QThreadPool bgPool;
  QString rootOverride;
  std::optional<Limits> limitsOverride;
  std::function<QString(QWidget*, const QString&)> saveTargetPicker;
  QHash<QString, BucketCache> buckets;
  quint64 touchCounter = 0;
  int writesSinceGlobalPrune = 0;
  qint64 bytesSinceGlobalPrune = 0;
  QList<std::shared_ptr<WriteTask>> writeQueue;
  qint64 pendingWriteBytes = 0;
  std::shared_ptr<WriteTask> activeWrite;
  quint64 writeRootGeneration = 0;
  bool bgWorkerRunning = false;
  bool bgPruneRunning = false;
  bool bgPrunePending = false;
  bool shuttingDown = false;
  std::atomic<quint64> bgPruneGeneration{0};
  QString pendingPruneRoot;
  Limits pendingPruneLimits;
  QString pendingPruneProtectedPath;
#ifdef VELLORA_CONFLICT_TEST_HOOKS
  std::unique_ptr<QTemporaryDir> testTempRoot;
#endif

  StoreState() { bgPool.setMaxThreadCount(1); }
  ~StoreState() {
    {
      QMutexLocker lock(&mutex);
      shuttingDown = true;
      bgPruneGeneration.fetch_add(1, std::memory_order_release);
      bgPrunePending = false;
      while (bgWorkerRunning || !writeQueue.isEmpty() || activeWrite || bgPruneRunning) {
        bgStateChanged.wait(&mutex);
      }
    }
    bgPool.waitForDone();
  }
};

StoreState& state() {
  static StoreState s;
  return s;
}

Limits effectiveLimitsLocked(const StoreState& s) {
  Limits limits = s.limitsOverride.value_or(Limits{});
  limits.maxPerFile = qMax(1, limits.maxPerFile);
  limits.maxBytesPerFile = qMax<qint64>(0, limits.maxBytesPerFile);
  limits.maxTotalBytes = qMax<qint64>(0, limits.maxTotalBytes);
  limits.maxSnapshotBytes = qMax<qint64>(0, limits.maxSnapshotBytes);
  limits.largeSnapshotBytes = qMax<qint64>(1, limits.largeSnapshotBytes);
  limits.autoSaveMinIntervalMs = qMax<qint64>(0, limits.autoSaveMinIntervalMs);
  limits.largeAutoSaveMinIntervalMs = qMax(limits.autoSaveMinIntervalMs, limits.largeAutoSaveMinIntervalMs);
  return limits;
}

QString effectiveRootLocked(StoreState& s) {
  if (!s.rootOverride.isEmpty()) return QDir::cleanPath(s.rootOverride);
  if (app_settings::isPortable()) {
    const QString ini = app_settings::iniPath();
    if (!ini.isEmpty()) {
      return QDir(QFileInfo(ini).absolutePath()).filePath(QStringLiteral("revisions"));
    }
  }
#ifdef VELLORA_CONFLICT_TEST_HOOKS
  // Test builds never touch the real per-user data directory unless explicitly
  // configured in portable mode or overridden via setRootOverrideForTesting().
  if (!s.testTempRoot || !s.testTempRoot->isValid()) {
    s.testTempRoot = std::make_unique<QTemporaryDir>();
  }
  if (s.testTempRoot->isValid()) {
    return QDir(s.testTempRoot->path()).filePath(QStringLiteral("revisions"));
  }
#endif
  QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
  if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".vellora"));
  return QDir(base).filePath(QStringLiteral("revisions"));
}

void tightenDirPermissions(const QString& dirPath) {
#ifndef Q_OS_WIN
  QFile::setPermissions(dirPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#else
  Q_UNUSED(dirPath);
#endif
}

void tightenFilePermissions(const QString& filePath) {
#ifndef Q_OS_WIN
  QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#else
  Q_UNUSED(filePath);
#endif
}

bool ensurePrivateDir(const QString& dirPath) {
  QDir dir(dirPath);
  if (dir.exists()) return true;
  if (!QDir().mkpath(dirPath)) return false;
  tightenDirPermissions(dirPath);
  return true;
}

QString canonicalizeLongestExistingPrefix(const QString& normal) {
  if (normal.isEmpty()) return {};
  const QString direct = FileTreePanel::canonicalExisting(normal);
  if (!direct.isEmpty()) return direct;
  QString prefix = normal;
  QString rest;
  while (true) {
    const qsizetype slash = prefix.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0) break;
    if (slash == 2 && prefix.size() >= 3 && prefix.at(1) == QLatin1Char(':')) {
      rest.prepend(prefix.mid(slash));
      prefix = prefix.left(3);
      const QString resolved = FileTreePanel::canonicalExisting(prefix);
      if (!resolved.isEmpty()) {
        QString base = resolved;
        if (base.endsWith(QLatin1Char('/')) && rest.startsWith(QLatin1Char('/'))) base.chop(1);
        return FileTreePanel::normalizedPath(base + rest);
      }
      break;
    }
    rest.prepend(prefix.mid(slash));
    prefix = prefix.left(slash);
    const QString resolved = FileTreePanel::canonicalExisting(prefix);
    if (!resolved.isEmpty()) {
      QString base = resolved;
      if (base.endsWith(QLatin1Char('/')) && rest.startsWith(QLatin1Char('/'))) base.chop(1);
      return FileTreePanel::normalizedPath(base + rest);
    }
  }
  return FileTreePanel::expandedPath(normal);
}

QString normalizedForKey(const QString& path) {
  if (path.trimmed().isEmpty()) return {};
  QString normal = FileTreePanel::normalizedPath(path);
  if (normal.isEmpty()) return {};
  normal = canonicalizeLongestExistingPrefix(normal);
  if (app_settings::isPortable()) {
    const QString stored = app_settings::storePath(normal);
    if (!stored.isEmpty() && QDir::isRelativePath(stored)) {
      normal = QDir::cleanPath(stored);
    }
  }
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
  return normal.toCaseFolded();
#else
  return normal;
#endif
}

QString normalizedDirKey(const QString& dirPath) {
  QString key = normalizedForKey(dirPath);
  if (key.isEmpty()) return {};
  const bool isWindowsDriveRoot = key.size() == 3 && key.at(1) == QLatin1Char(':') && key.at(2) == QLatin1Char('/');
  while (key.size() > 1 && key.endsWith(QLatin1Char('/')) && !isWindowsDriveRoot) {
    key.chop(1);
    if (key.size() == 3 && key.at(1) == QLatin1Char(':') && key.at(2) == QLatin1Char('/')) break;
  }
  return key;
}

QString bucketHashForNormalizedKey(const QString& normalizedKey) {
  if (normalizedKey.isEmpty()) return {};
  const QByteArray digest = QCryptographicHash::hash(normalizedKey.toUtf8(), QCryptographicHash::Sha256).toHex();
  return QString::fromLatin1(digest.left(kBucketHashLen));
}

QString joinNormalizedKey(const QString& dirKey, const QString& rel) {
  if (dirKey.isEmpty() || dirKey == QLatin1String(".")) return rel;
  if (dirKey.endsWith(QLatin1Char('/'))) return dirKey + rel;
  return dirKey + QLatin1Char('/') + rel;
}

bool writeAtomicUtf8(const QString& targetPath, const QByteArray& bytes);

// Index only hashes of parent directories. On a move, recover relative
// names from the actual files at their new location, never from storage.
bool writeBucketMeta(const QString& bucketDir, const QString& fullKey) {
  if (bucketDir.isEmpty() || fullKey.isEmpty()) return false;
  QByteArray payload;
  for (qsizetype pos = fullKey.indexOf('/'); pos >= 0; pos = fullKey.indexOf('/', pos + 1)) {
    if (pos == 0 || (pos == 2 && fullKey.at(1) == ':')) continue;
    payload += bucketHashForNormalizedKey(fullKey.left(pos)).toLatin1() + '\n';
  }
  const QString metaPath = QDir(bucketDir).filePath(QString(kMetaFileName));
  if (!writeAtomicUtf8(metaPath, payload)) return false;
  tightenFilePermissions(metaPath);
  return true;
}

struct BucketMeta {
  bool exists = false;
  QList<QByteArray> ancestors;
};

BucketMeta readBucketMeta(const QString& bucketDir) {
  BucketMeta out;
  const QString metaPath = QDir(bucketDir).filePath(QString(kMetaFileName));
  const QFileInfo info(metaPath);
  if (!info.exists() || !info.isFile() || info.isSymLink() || info.size() < 0 || info.size() > kMaxMetaFileBytes) {
    return out;
  }
  if (info.size() == 0) {
    out.exists = true;
    return out;
  }
  QFile file(metaPath);
  if (!file.open(QIODevice::ReadOnly)) return out;
  const QByteArray raw = file.read(kMaxMetaFileBytes + 1);
  if (raw.size() > kMaxMetaFileBytes) return out;
  out.exists = true;
  const QList<QByteArray> lines = raw.split('\n');
  out.ancestors.reserve(lines.size());
  for (const QByteArray& line : lines) {
    const QByteArray trimmed = line.trimmed();
    if (trimmed.size() == kBucketHashLen) out.ancestors.push_back(trimmed);
  }
  return out;
}

bool isLowerHex(QStringView view) {
  for (QChar ch : view) {
    const ushort u = ch.unicode();
    const bool ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f');
    if (!ok) return false;
  }
  return !view.isEmpty();
}

bool isValidBucketName(const QString& bucket) {
  return bucket.size() == kBucketHashLen && isLowerHex(bucket);
}

bool safeRoot(const QString& root) {
  if (root.isEmpty()) return false;
  const QFileInfo base(QDir::cleanPath(root));
  return base.exists() && base.isDir() && !base.isSymLink() && !base.isJunction();
}

bool safeBucket(const QString& root, const QString& bucket) {
  if (root.isEmpty() || bucket.isEmpty()) return false;
  const QFileInfo base(QDir::cleanPath(root));
  const QFileInfo child(QDir(root).filePath(bucket));
  return !base.isSymLink() && !base.isJunction() && !child.isSymLink() && !child.isJunction();
}

bool isValidRevisionId(const QString& id) {
  if (id.size() != kRevisionIdLen) return false;
  if (id.at(kTimestampHexLen) != QLatin1Char('-') ||
      id.at(kTimestampHexLen + 1 + kSeqHexLen) != QLatin1Char('-')) {
    return false;
  }
  const QStringView view(id);
  return isLowerHex(view.mid(0, kTimestampHexLen)) &&
         isLowerHex(view.mid(kTimestampHexLen + 1, kSeqHexLen)) &&
         isLowerHex(view.mid(kTimestampHexLen + 1 + kSeqHexLen + 1, kContentHashLen));
}

QString hashFromRevisionId(const QString& id) {
  return id.mid(kTimestampHexLen + 1 + kSeqHexLen + 1, kContentHashLen);
}

QString contentHashHex(const QByteArray& bytes) {
  return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(kContentHashLen));
}

std::optional<ParsedRevision> parseRevisionFile(const QFileInfo& info) {
  const QString name = info.fileName();
  if (!name.endsWith(QLatin1String(".rev"))) return std::nullopt;
  const QString id = name.left(name.size() - 4);
  if (!isValidRevisionId(id)) return std::nullopt;
  bool okTs = false;
  bool okSeq = false;
  const quint64 ts = id.mid(0, kTimestampHexLen).toULongLong(&okTs, 16);
  const quint16 seq = static_cast<quint16>(id.mid(kTimestampHexLen + 1, kSeqHexLen).toUInt(&okSeq, 16));
  if (!okTs || !okSeq) return std::nullopt;
  ParsedRevision rev;
  rev.id = id;
  rev.fileName = name;
  rev.contentHash = hashFromRevisionId(id);
  rev.savedAtMs = static_cast<qint64>(ts);
  rev.seq = seq;
  rev.byteSize = qMax<qint64>(0, info.size());
  return rev;
}

QString makeRevisionId(qint64 savedAtMs, quint16 seq, const QString& contentHash) {
  const quint64 ts = savedAtMs > 0 ? static_cast<quint64>(savedAtMs) : 0ULL;
  return QString::number(ts, 16).rightJustified(kTimestampHexLen, QLatin1Char('0')) + QLatin1Char('-') +
         QString::number(seq, 16).rightJustified(kSeqHexLen, QLatin1Char('0')) + QLatin1Char('-') + contentHash;
}

QVector<ParsedRevision> scanBucketDir(const QString& bucketDir, const std::function<bool()>& isCancelled = {}) {
  QVector<ParsedRevision> items;
  QDir dir(bucketDir);
  if (!dir.exists()) return items;
  const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.rev")}, QDir::Files | QDir::NoSymLinks);
  items.reserve(files.size());
  for (const QFileInfo& info : files) {
    if (isCancelled && isCancelled()) return {};
    if (auto parsed = parseRevisionFile(info)) {
      items.push_back(std::move(*parsed));
    }
  }
  std::sort(items.begin(), items.end(), [](const ParsedRevision& a, const ParsedRevision& b) {
    if (a.savedAtMs != b.savedAtMs) return a.savedAtMs > b.savedAtMs;
    if (a.seq != b.seq) return a.seq > b.seq;
    return a.id > b.id;
  });
  return items;
}

BucketCache cacheFromItems(const QVector<ParsedRevision>& items, quint64 touchOrder) {
  BucketCache cache;
  cache.touchOrder = touchOrder;
  cache.count = static_cast<int>(items.size());
  for (const ParsedRevision& item : items) cache.totalBytes += item.byteSize;
  if (!items.isEmpty()) {
    const ParsedRevision& newest = items.first();
    cache.latestId = newest.id;
    cache.latestHash = newest.contentHash;
    cache.latestBytes = newest.byteSize;
    cache.latestSavedAtMs = newest.savedAtMs;
    cache.latestSeq = newest.seq;
  }
  return cache;
}

void evictCacheIfFullLocked(StoreState& s) {
  while (s.buckets.size() >= kMaxCachedBuckets) {
    auto oldest = s.buckets.begin();
    for (auto it = s.buckets.begin(); it != s.buckets.end(); ++it) {
      if (it.value().touchOrder < oldest.value().touchOrder) oldest = it;
    }
    if (oldest == s.buckets.end()) break;
    s.buckets.erase(oldest);
  }
}

struct RetentionSlot {
  int tier = 0;
  qint64 slot = 0;
  bool operator==(const RetentionSlot& other) const { return tier == other.tier && slot == other.slot; }
};

size_t qHash(const RetentionSlot& key, size_t seed = 0) {
  return qHashMulti(seed, key.tier, key.slot);
}

RetentionSlot retentionSlotForPass(int pass, qint64 savedAtMs, qint64 ageMs) {
  if (pass == 0) {
    if (ageMs < kFiveMinMs) return {1, savedAtMs / kMinuteMs};
    if (ageMs < kHourMs) return {2, savedAtMs / kFiveMinMs};
    if (ageMs < kDayMs) return {3, savedAtMs / kHourMs};
    if (ageMs < kThirtyDaysMs) return {4, savedAtMs / kDayMs};
    return {5, savedAtMs / kSevenDaysMs};
  }
  // Progressive coarsening passes use relative age buckets so wall-clock
  // boundaries never cause unpredictable thinning of large snapshots.
  if (pass == 1) {
    if (ageMs < kHourMs) return {1, ageMs / kFifteenMinMs};
    if (ageMs < kDayMs) return {2, ageMs / kTwoHoursMs};
    if (ageMs < kThirtyDaysMs) return {3, ageMs / kDayMs};
    return {4, ageMs / kSevenDaysMs};
  }
  if (pass == 2) {
    if (ageMs < kDayMs) return {1, ageMs / kSixHoursMs};
    if (ageMs < kSevenDaysMs) return {2, ageMs / kDayMs};
    if (ageMs < kThirtyDaysMs) return {3, ageMs / kThreeDaysMs};
    return {4, ageMs / kSevenDaysMs};
  }
  if (ageMs < kSevenDaysMs) return {1, ageMs / kDayMs};
  if (ageMs < kThirtyDaysMs) return {2, ageMs / kSevenDaysMs};
  return {3, ageMs / kThirtyDaysMs};
}

void pruneBucket(const QString& bucketDir, const Limits& limits, const QString& protectedId,
                 QVector<ParsedRevision>& items) {
  if (items.isEmpty()) return;
  qint64 totalBytes = 0;
  for (const ParsedRevision& item : items) totalBytes += item.byteSize;
  const int n = static_cast<int>(items.size());
  if (n <= limits.maxPerFile && totalBytes <= limits.maxBytesPerFile) return;

  // `items` is sorted newest-first. When a document is constrained by
  // `maxBytesPerFile` (e.g. multi-megabyte snapshots), keeping a fixed 10 fine-
  // grained recent snapshots would exhaust the byte budget and wipe older
  // hourly/daily checkpoints. Scale Tier 0 to the effective byte capacity and
  // progressively coarsen recent time buckets before ever evicting the oldest
  // sparse checkpoints.
  const qint64 newestMs = items.first().savedAtMs;
  const qint64 avgBytes = totalBytes / qMax(1, n);
  const qint64 anchorBytes = qMax(avgBytes, items.first().byteSize);
  const qint64 byteCap = (anchorBytes > 0 && limits.maxBytesPerFile > 0)
                             ? qMax<qint64>(1, limits.maxBytesPerFile / anchorBytes)
                             : limits.maxPerFile;
  const int effectiveCapacity = static_cast<int>(qMin<qint64>(limits.maxPerFile, byteCap));
  const int baseTier0 =
      (effectiveCapacity >= 20) ? kTier0KeepCount : qBound(2, effectiveCapacity / 3, kTier0KeepCount);

  std::vector<bool> removed(static_cast<size_t>(n), false);
  std::vector<bool> unremovable(static_cast<size_t>(n), false);
  int liveCount = n;

  for (int pass = 0; pass < 4 && (liveCount > limits.maxPerFile || totalBytes > limits.maxBytesPerFile); ++pass) {
    // The newest pair may be the saved version and draft from one reload.
    const int passTier0Keep = (pass == 0) ? baseTier0 : 2;

    QSet<RetentionSlot> seenSlots;
    QHash<RetentionSlot, int> slotCounts;
    std::vector<RetentionSlot> itemSlot(static_cast<size_t>(n));
    std::vector<bool> isRepresentative(static_cast<size_t>(n), false);

    int liveRank = 0;
    for (int i = 0; i < n; ++i) {
      const size_t idx = static_cast<size_t>(i);
      if (removed[idx]) continue;
      const qint64 ageMs = qMax<qint64>(0, newestMs - items.at(i).savedAtMs);
      if (liveRank < passTier0Keep) {
        isRepresentative[idx] = true;
        if (pass == 0) {
          if (ageMs < kFiveMinMs) {
            const RetentionSlot s{1, items.at(i).savedAtMs / kMinuteMs};
            itemSlot[idx] = s;
            seenSlots.insert(s);
            slotCounts[s] += 1;
          } else {
            itemSlot[idx] = {0, i};
          }
        } else {
          const RetentionSlot s = retentionSlotForPass(pass, items.at(i).savedAtMs, ageMs);
          itemSlot[idx] = s;
          seenSlots.insert(s);
          slotCounts[s] += 1;
        }
        ++liveRank;
        continue;
      }
      const RetentionSlot s = retentionSlotForPass(pass, items.at(i).savedAtMs, ageMs);
      itemSlot[idx] = s;
      slotCounts[s] += 1;
      if (!seenSlots.contains(s)) {
        seenSlots.insert(s);
        isRepresentative[idx] = true;
      }
      ++liveRank;
    }

    // Evict in-bucket redundant snapshots for this pass, thinning the densest
    // buckets first and breaking ties by oldest snapshot first.
    while (liveCount > limits.maxPerFile || totalBytes > limits.maxBytesPerFile) {
      int victim = -1;
      int victimDensity = -1;
      for (int i = 0; i < n; ++i) {
        const size_t idx = static_cast<size_t>(i);
        if (removed[idx] || unremovable[idx] || isRepresentative[idx]) continue;
        if (items.at(i).id == protectedId) continue;
        const int density = slotCounts.value(itemSlot[idx], 1);
        if (victim < 0 || density > victimDensity ||
            (density == victimDensity &&
             (items.at(i).savedAtMs < items.at(victim).savedAtMs ||
              (items.at(i).savedAtMs == items.at(victim).savedAtMs &&
               (items.at(i).seq < items.at(victim).seq ||
                (items.at(i).seq == items.at(victim).seq && i > victim)))))) {
          victim = i;
          victimDensity = density;
        }
      }
      if (victim < 0) break;
      const QString filePath = QDir(bucketDir).filePath(items.at(victim).fileName);
      if (QFile::remove(filePath) || !QFileInfo::exists(filePath)) {
        const size_t idx = static_cast<size_t>(victim);
        removed[idx] = true;
        --liveCount;
        totalBytes -= items.at(victim).byteSize;
        slotCounts[itemSlot[idx]] = qMax(0, slotCounts.value(itemSlot[idx]) - 1);
      } else {
        unremovable[static_cast<size_t>(victim)] = true;
      }
    }
  }

  // Fallback: only if still over quota after progressive time coarsening,
  // evict the oldest remaining snapshots while always keeping `protectedId`.
  if (liveCount > limits.maxPerFile || totalBytes > limits.maxBytesPerFile) {
    for (int i = n - 1; i >= 0; --i) {
      if (liveCount <= limits.maxPerFile && totalBytes <= limits.maxBytesPerFile) break;
      const size_t idx = static_cast<size_t>(i);
      if (removed[idx] || unremovable[idx]) continue;
      if (items.at(i).id == protectedId) continue;
      const QString filePath = QDir(bucketDir).filePath(items.at(i).fileName);
      if (QFile::remove(filePath) || !QFileInfo::exists(filePath)) {
        removed[idx] = true;
        --liveCount;
        totalBytes -= items.at(i).byteSize;
      } else {
        unremovable[idx] = true;
      }
    }
  }

  QVector<ParsedRevision> kept;
  kept.reserve(liveCount);
  for (int i = 0; i < n; ++i) {
    if (!removed[static_cast<size_t>(i)]) kept.push_back(std::move(items[i]));
  }
  items = std::move(kept);
}

struct GlobalItem {
  QString bucketHash;
  QString filePath;
  qint64 savedAtMs = 0;
  quint16 seq = 0;
  qint64 byteSize = 0;
};

struct WalkDir {
  QString absPath;
  QString relPrefix;
};

bool bucketHasValidRevision(const QString& bucketDir) {
  QDir dir(bucketDir);
  if (!dir.exists()) return false;
  const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.rev")}, QDir::Files | QDir::NoSymLinks);
  for (const QFileInfo& fi : files) {
    if (parseRevisionFile(fi)) return true;
  }
  return false;
}

QStringList collectMatchingLegacyBuckets(const QString& dirPath, const QString& dirKey,
                                         QSet<QString> legacyCandidates, bool stopOnFirst) {
  QStringList matched;
  if (legacyCandidates.isEmpty() || dirKey.isEmpty()) return matched;
  const QFileInfo dirInfo(QDir::cleanPath(dirPath));
  if (dirInfo.isSymLink() || dirInfo.isJunction() || !dirInfo.exists() || !dirInfo.isDir()) return matched;

  QVector<WalkDir> pending;
  pending.push_back({dirInfo.absoluteFilePath(), QString()});
  while (!pending.isEmpty() && !legacyCandidates.isEmpty()) {
    const WalkDir cur = pending.takeLast();
    const QFileInfoList children = QDir(cur.absPath).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden, QDir::NoSort);
    for (const QFileInfo& child : children) {
      if (child.isSymLink() || child.isJunction()) continue;
      QString name = child.fileName();
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
      name = name.toCaseFolded();
#endif
      const QString rel = cur.relPrefix.isEmpty() ? name : (cur.relPrefix + QLatin1Char('/') + name);
      if (child.isDir()) {
        pending.push_back({child.absoluteFilePath(), rel});
      } else {
        const QString bucket = bucketHashForNormalizedKey(joinNormalizedKey(dirKey, rel));
        if (legacyCandidates.remove(bucket)) {
          matched.push_back(bucket);
          if (stopOnFirst) return matched;
        }
      }
    }
  }
  return matched;
}

void removeMetaAndEmptyBucketDir(const QString& rootDir, const QString& bucket) {
  if (!safeBucket(rootDir, bucket)) return;
  const QString bucketDir = QDir(rootDir).filePath(bucket);
  QDir dir(bucketDir);
  if (!dir.exists()) return;
  if (bucketHasValidRevision(bucketDir)) return;
  const QString metaPath = dir.filePath(QString(kMetaFileName));
  if (QFileInfo::exists(metaPath)) QFile::remove(metaPath);
  QDir(rootDir).rmdir(bucket);
}

bool isNormalizedKeyUnderDir(const QString& key, const QString& dirKey) {
  if (key.isEmpty() || dirKey.isEmpty()) return false;
  if (dirKey.endsWith(QLatin1Char('/'))) return key.startsWith(dirKey);
  return key.size() > dirKey.size() && key.startsWith(dirKey) && key.at(dirKey.size()) == QLatin1Char('/');
}

// Runs off-thread without holding `state().mutex`, aborting promptly if
// `isCancelled()` flips (e.g. clearAll / mutation / new write / test override / shutdown).
QSet<QString> pruneGlobalOffThread(const QString& rootDir, const Limits& limits,
                                          const QString& protectedFilePath,
                                          const std::function<bool()>& isCancelled) {
  QSet<QString> touchedBuckets;
  if (!safeRoot(rootDir) || isCancelled()) return touchedBuckets;
  QDir root(rootDir);
  QVector<GlobalItem> items;
  qint64 grandTotal = 0;
  const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QFileInfo& sub : subdirs) {
    if (isCancelled()) return touchedBuckets;
    const QString bucket = sub.fileName();
    if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
    const QDir dir(sub.absoluteFilePath());
    const auto bucketItems = scanBucketDir(sub.absoluteFilePath(), isCancelled);
    for (int i = 0; i < static_cast<int>(bucketItems.size()); ++i) {
      const ParsedRevision& parsed = bucketItems.at(i);
      grandTotal += parsed.byteSize;
      if (i == 0) continue;  // Each file's latest recovery point is exempt.
      GlobalItem item;
      item.bucketHash = bucket;
      item.filePath = dir.filePath(parsed.fileName);
      item.savedAtMs = parsed.savedAtMs;
      item.seq = parsed.seq;
      item.byteSize = parsed.byteSize;
      items.push_back(std::move(item));
    }
  }
  if (grandTotal <= limits.maxTotalBytes || isCancelled()) return touchedBuckets;

  auto sortLargeThenOldest = [&limits](const GlobalItem& a, const GlobalItem& b) {
    const bool aLarge = a.byteSize >= limits.largeSnapshotBytes;
    const bool bLarge = b.byteSize >= limits.largeSnapshotBytes;
    if (aLarge != bLarge) return aLarge;
    if (a.savedAtMs != b.savedAtMs) return a.savedAtMs < b.savedAtMs;
    if (a.seq != b.seq) return a.seq < b.seq;
    return a.filePath < b.filePath;
  };

  std::sort(items.begin(), items.end(), sortLargeThenOldest);
  for (const GlobalItem& item : std::as_const(items)) {
    if (grandTotal <= limits.maxTotalBytes || isCancelled()) break;
    if (!protectedFilePath.isEmpty() && FileTreePanel::samePath(item.filePath, protectedFilePath)) continue;
    if (QFile::remove(item.filePath) || !QFileInfo::exists(item.filePath)) {
      grandTotal -= item.byteSize;
      touchedBuckets.insert(item.bucketHash);
    }
  }
  return touchedBuckets;
}

void deliverTaskCallback(const std::shared_ptr<WriteTask>& task, RecordStatus status) {
  task->completion.addResult(status);
  task->completion.finish();
}

void deliverTaskCallbacks(QList<std::shared_ptr<WriteTask>>& tasks, RecordStatus status) {
  for (auto& task : tasks) {
    deliverTaskCallback(task, status);
  }
  tasks.clear();
}

RecordStatus executeWriteTask(StoreState& s, const WriteTask& task) {
  Limits limits;
  QString rootDir;
  {
    QMutexLocker lock(&s.mutex);
    if (task.rootGeneration != s.writeRootGeneration) return RecordStatus::Failed;
    limits = effectiveLimitsLocked(s);
    rootDir = effectiveRootLocked(s);
  }

  if (task.bucket.isEmpty() || !safeBucket(rootDir, task.bucket)) return RecordStatus::Failed;
  const qint64 maxAllowedBytes = qMin(limits.maxSnapshotBytes, limits.maxBytesPerFile);
  if (task.markdown.size() > maxAllowedBytes) return RecordStatus::TooLarge;

  // Perform UTF-8 encoding and SHA-256 hashing off-thread without holding `s.mutex`.
  const QByteArray bytes = task.markdown.toUtf8();
  const qint64 byteSize = bytes.size();
  if (byteSize > maxAllowedBytes) return RecordStatus::TooLarge;
  const QString contentHash = contentHashHex(bytes);
  const QString bucketDir = QDir(rootDir).filePath(task.bucket);

  // Check in-memory bucket cache first; fall back to an off-lock directory scan
  // only when the bucket is cold or externally modified.
  BucketCache bc;
  bool haveCache = false;
  {
    QMutexLocker lock(&s.mutex);
    if (task.rootGeneration != s.writeRootGeneration || effectiveRootLocked(s) != rootDir) {
      return RecordStatus::Failed;
    }
    auto cached = s.buckets.find(task.bucket);
    if (cached != s.buckets.end()) {
      cached.value().touchOrder = ++s.touchCounter;
      bc = cached.value();
      haveCache = true;
    }
  }

  if (haveCache && !bc.latestId.isEmpty()) {
    const QString latestPath = QDir(bucketDir).filePath(bc.latestId + QLatin1String(".rev"));
    if (!QFileInfo::exists(latestPath)) {
      haveCache = false;
      QMutexLocker lock(&s.mutex);
      if (task.rootGeneration == s.writeRootGeneration) s.buckets.remove(task.bucket);
    }
  }

  if (!haveCache) {
    const QVector<ParsedRevision> scanned = scanBucketDir(bucketDir);
    const QFileInfo metaInfo(QDir(bucketDir).filePath(QString(kMetaFileName)));
    bc = cacheFromItems(scanned, 0);
    bc.metaWritten = metaInfo.exists() && metaInfo.isFile() && !metaInfo.isSymLink();
  }

  // Deduplicate against the latest snapshot.
  if (!bc.latestId.isEmpty() && bc.latestHash == contentHash && bc.latestBytes == byteSize) {
    bool metaWritten = bc.metaWritten;
    if (!metaWritten && !task.normalizedKey.isEmpty()) {
      const QFileInfo metaInfo(QDir(bucketDir).filePath(QString(kMetaFileName)));
      metaWritten = (metaInfo.exists() && metaInfo.isFile() && !metaInfo.isSymLink()) ||
                    writeBucketMeta(bucketDir, task.normalizedKey);
    }
    QMutexLocker lock(&s.mutex);
    if (task.rootGeneration == s.writeRootGeneration && effectiveRootLocked(s) == rootDir) {
      if (!s.buckets.contains(task.bucket)) evictCacheIfFullLocked(s);
      bc.metaWritten = metaWritten;
      bc.touchOrder = ++s.touchCounter;
      s.buckets.insert(task.bucket, bc);
    }
    return RecordStatus::Deduplicated;
  }

  qint64 savedAtMs = QDateTime::currentMSecsSinceEpoch();
  if (savedAtMs < 0) savedAtMs = 0;
  const QString prevLatestId = bc.latestId;
  const qint64 prevLatestSavedAtMs = bc.latestSavedAtMs;
  const bool isLarge = byteSize >= limits.largeSnapshotBytes;

  // Anchor auto-save coalescing to an actual recovery point. For large
  // documents (>= 2 MiB), enforce the longer interval across consecutive saves
  // to avoid heavy write amplification. `kind` describes the version being
  // recorded, so a version a manual save produced never reaches this branch.
  if (task.kind == SaveKind::AutoSave && !prevLatestId.isEmpty() && savedAtMs >= prevLatestSavedAtMs) {
    const qint64 minInterval = isLarge ? limits.largeAutoSaveMinIntervalMs : limits.autoSaveMinIntervalMs;
    const bool throttled = isLarge
                               ? (savedAtMs - prevLatestSavedAtMs < minInterval)
                               : (bc.latestIsAutoSave && savedAtMs - prevLatestSavedAtMs < minInterval);
    if (throttled) {
      QMutexLocker lock(&s.mutex);
      if (task.rootGeneration == s.writeRootGeneration && effectiveRootLocked(s) == rootDir &&
          !s.buckets.contains(task.bucket)) {
        evictCacheIfFullLocked(s);
        bc.touchOrder = ++s.touchCounter;
        s.buckets.insert(task.bucket, bc);
      }
      return RecordStatus::Throttled;
    }
  }

  quint16 seq = 0;
  if (!prevLatestId.isEmpty() && savedAtMs <= prevLatestSavedAtMs) {
    savedAtMs = prevLatestSavedAtMs;
    if (bc.latestSeq < 0xFFFFu) {
      seq = static_cast<quint16>(bc.latestSeq + 1u);
    } else {
      ++savedAtMs;
      seq = 0;
    }
  }

  if (!ensurePrivateDir(rootDir) || !ensurePrivateDir(bucketDir)) return RecordStatus::Failed;

  const QString id = makeRevisionId(savedAtMs, seq, contentHash);
  const QString filePath = QDir(bucketDir).filePath(id + QLatin1String(".rev"));
  if (!writeAtomicUtf8(filePath, bytes)) return RecordStatus::Failed;
  tightenFilePermissions(filePath);

  bool metaWritten = bc.metaWritten;
  if (!metaWritten && !task.normalizedKey.isEmpty()) {
    metaWritten = writeBucketMeta(bucketDir, task.normalizedKey);
  }

  bc.latestId = id;
  bc.latestHash = contentHash;
  bc.latestBytes = byteSize;
  bc.latestSavedAtMs = savedAtMs;
  bc.latestSeq = seq;
  bc.latestIsAutoSave = (task.kind == SaveKind::AutoSave);
  bc.metaWritten = metaWritten;
  bc.count += 1;
  bc.totalBytes += byteSize;

  if (bc.count > limits.maxPerFile || bc.totalBytes > limits.maxBytesPerFile) {
    QVector<ParsedRevision> items = scanBucketDir(bucketDir);
    pruneBucket(bucketDir, limits, id, items);
    bc = cacheFromItems(items, 0);
    bc.latestIsAutoSave = (task.kind == SaveKind::AutoSave && bc.latestId == id);
    bc.metaWritten = metaWritten;
  }

  {
    QMutexLocker lock(&s.mutex);
    if (task.rootGeneration == s.writeRootGeneration && effectiveRootLocked(s) == rootDir) {
      if (!s.buckets.contains(task.bucket)) evictCacheIfFullLocked(s);
      bc.touchOrder = ++s.touchCounter;
      s.buckets.insert(task.bucket, bc);

      s.writesSinceGlobalPrune += 1;
      s.bytesSinceGlobalPrune += byteSize;
      const qint64 globalByteTrigger = qMax<qint64>(1, limits.maxTotalBytes / 16);
      const bool needGlobalPrune =
          s.writesSinceGlobalPrune >= kGlobalPruneWriteInterval || s.bytesSinceGlobalPrune >= globalByteTrigger;
      if (needGlobalPrune && !s.shuttingDown) {
        s.writesSinceGlobalPrune = 0;
        s.bytesSinceGlobalPrune = 0;
        s.pendingPruneRoot = rootDir;
        s.pendingPruneLimits = limits;
        s.pendingPruneProtectedPath = filePath;
        s.bgPrunePending = true;
      }
    }
  }

  return RecordStatus::Recorded;
}

void ensureBackgroundWorkerLocked(StoreState& s) {
  if (s.bgWorkerRunning) return;
  if (s.writeQueue.isEmpty() && (!s.bgPrunePending || s.shuttingDown)) return;
  s.bgWorkerRunning = true;
  s.bgPool.start([] {
    StoreState& st = state();
    for (;;) {
      std::shared_ptr<WriteTask> task;
      bool runPrune = false;
      QString rootDir;
      Limits limits;
      QString protectedPath;
      quint64 pruneGen = 0;
      {
        QMutexLocker lock(&st.mutex);
        if (!st.writeQueue.isEmpty()) {
          task = st.writeQueue.takeFirst();
          st.pendingWriteBytes = qMax<qint64>(0, st.pendingWriteBytes - task->approxBytes);
          st.activeWrite = task;
        } else if (st.bgPrunePending && !st.shuttingDown) {
          st.bgPrunePending = false;
          st.bgPruneRunning = true;
          runPrune = true;
          rootDir = st.pendingPruneRoot;
          limits = st.pendingPruneLimits;
          protectedPath = st.pendingPruneProtectedPath;
          pruneGen = st.bgPruneGeneration.load(std::memory_order_acquire);
        } else {
          st.bgWorkerRunning = false;
          st.bgStateChanged.wakeAll();
          return;
        }
      }

      if (task) {
        const RecordStatus status = executeWriteTask(st, *task);
        {
          QMutexLocker lock(&st.mutex);
          st.activeWrite.reset();
          st.bgStateChanged.wakeAll();
        }
        deliverTaskCallback(task, status);
        continue;
      }

      if (runPrune) {
        const auto touched = pruneGlobalOffThread(
            rootDir, limits, protectedPath,
            [&st, pruneGen] { return st.bgPruneGeneration.load(std::memory_order_acquire) != pruneGen; });
        {
          QMutexLocker lock(&st.mutex);
          if (!touched.isEmpty() && effectiveRootLocked(st) == rootDir) {
            for (const auto& bucket : touched) st.buckets.remove(bucket);
          }
          st.bgPruneRunning = false;
          st.bgStateChanged.wakeAll();
        }
      }
    }
  });
}

void preemptPruneForWriteLocked(StoreState& s) {
  if (s.bgPruneRunning) {
    s.bgPruneGeneration.fetch_add(1, std::memory_order_release);
    if (!s.shuttingDown) s.bgPrunePending = true;
  }
}

void scheduleGlobalPruneLocked(StoreState& s, const QString& rootDir, const Limits& limits,
                               const QString& protectedFilePath) {
  if (s.shuttingDown) return;
  s.pendingPruneRoot = rootDir;
  s.pendingPruneLimits = limits;
  s.pendingPruneProtectedPath = protectedFilePath;
  s.bgPrunePending = true;
  ensureBackgroundWorkerLocked(s);
}

bool hasPendingWriteForBucketLocked(const StoreState& s, const QString& bucket) {
  if (s.activeWrite && s.activeWrite->bucket == bucket) return true;
  for (const auto& t : s.writeQueue) {
    if (t->bucket == bucket) return true;
  }
  return false;
}

void waitPendingWritesForBucketLocked(StoreState& s, const QString& bucket) {
  while (hasPendingWriteForBucketLocked(s, bucket)) {
    preemptPruneForWriteLocked(s);
    ensureBackgroundWorkerLocked(s);
    s.bgStateChanged.wait(&s.mutex);
  }
}

void waitPendingWritesLocked(StoreState& s) {
  while (!s.writeQueue.isEmpty() || s.activeWrite) {
    preemptPruneForWriteLocked(s);
    ensureBackgroundWorkerLocked(s);
    s.bgStateChanged.wait(&s.mutex);
  }
}

void waitBackgroundTasksLocked(StoreState& s) {
  while (!s.writeQueue.isEmpty() || s.activeWrite || s.bgPruneRunning || s.bgPrunePending) {
    ensureBackgroundWorkerLocked(s);
    s.bgStateChanged.wait(&s.mutex);
  }
}

void cancelQueuedWritesForBucketLocked(StoreState& s, const QString& bucket,
                                       QList<std::shared_ptr<WriteTask>>& cancelledOut) {
  for (qsizetype i = s.writeQueue.size() - 1; i >= 0; --i) {
    if (s.writeQueue.at(i)->bucket == bucket) {
      auto task = s.writeQueue.takeAt(i);
      s.pendingWriteBytes = qMax<qint64>(0, s.pendingWriteBytes - task->approxBytes);
      cancelledOut.push_back(std::move(task));
    }
  }
}

void cancelAllQueuedAndWaitLocked(StoreState& s, QList<std::shared_ptr<WriteTask>>& cancelledOut) {
  ++s.writeRootGeneration;
  s.bgPruneGeneration.fetch_add(1, std::memory_order_release);
  s.bgPrunePending = false;
  while (!s.writeQueue.isEmpty()) {
    auto task = s.writeQueue.takeFirst();
    cancelledOut.push_back(std::move(task));
  }
  s.pendingWriteBytes = 0;
  s.bgStateChanged.wakeAll();
  while (s.activeWrite || s.bgPruneRunning) {
    s.bgStateChanged.wait(&s.mutex);
  }
}

struct BackgroundPrunePause {
  bool resume = false;
  QString protectedPath;
};

// Cancels an active global prune immediately instead of waiting for a full scan,
// then resumes it asynchronously once the mutation releases storage.
BackgroundPrunePause pauseBackgroundPruneLocked(StoreState& s) {
  BackgroundPrunePause paused;
  if (!s.bgPruneRunning && !s.bgPrunePending) return paused;
  paused.resume = true;
  paused.protectedPath = s.pendingPruneProtectedPath;
  s.bgPruneGeneration.fetch_add(1, std::memory_order_release);
  s.bgPrunePending = false;
  while (s.bgPruneRunning) {
    s.bgStateChanged.wait(&s.mutex);
  }
  return paused;
}

void resumeBackgroundPruneLocked(StoreState& s, const BackgroundPrunePause& paused,
                                 const QString& rootDir, const Limits& limits) {
  if (!paused.resume) return;
  scheduleGlobalPruneLocked(s, rootDir, limits, paused.protectedPath);
}

bool clearBucketDir(const QString& rootDir, const QString& bucket) {
  if (!safeBucket(rootDir, bucket)) return false;
  const QString bucketDir = QDir(rootDir).filePath(bucket);
  QDir dir(bucketDir);
  if (!dir.exists()) return true;
  bool ok = true;
  const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.rev")}, QDir::Files | QDir::NoSymLinks);
  for (const QFileInfo& fi : files) {
    if (!parseRevisionFile(fi)) continue;
    if (!QFile::remove(fi.absoluteFilePath())) ok = false;
  }
  if (ok) {
    const QString metaPath = dir.filePath(QString(kMetaFileName));
    if (QFileInfo::exists(metaPath)) {
      QFile::remove(metaPath);
    }
    QDir(rootDir).rmdir(bucket);
  }
  return ok;
}

bool moveOrCopyFile(const QString& fromPath, const QString& toPath) {
  if (QFile::rename(fromPath, toPath)) return true;
  if (!QFile::copy(fromPath, toPath)) return false;
  tightenFilePermissions(toPath);
  QFile::remove(fromPath);
  return true;
}

bool rekeyBucketLocked(StoreState& s, const QString& rootDir, const Limits& limits, const QString& oldBucket,
                       const QString& newBucket, const QString& newFullKey) {
  if (oldBucket.isEmpty() || newBucket.isEmpty()) return false;
  if (!safeBucket(rootDir, oldBucket) || !safeBucket(rootDir, newBucket)) return false;

  const QString oldDirPath = QDir(rootDir).filePath(oldBucket);
  const QString newDirPath = QDir(rootDir).filePath(newBucket);
  QDir oldDir(oldDirPath);
  if (!oldDir.exists()) {
    s.buckets.remove(oldBucket);
    return true;
  }

  if (oldBucket == newBucket) {
    if (!newFullKey.isEmpty()) writeBucketMeta(newDirPath, newFullKey);
    s.buckets.remove(oldBucket);
    return true;
  }

  const QVector<ParsedRevision> oldItems = scanBucketDir(oldDirPath);
  if (oldItems.isEmpty()) {
    removeMetaAndEmptyBucketDir(rootDir, oldBucket);
    s.buckets.remove(oldBucket);
    return true;
  }

  bool ok = true;
  if (!QDir(newDirPath).exists() && QDir(rootDir).rename(oldBucket, newBucket)) {
    if (!newFullKey.isEmpty()) writeBucketMeta(newDirPath, newFullKey);
  } else {
    if (!ensurePrivateDir(rootDir) || !ensurePrivateDir(newDirPath)) return false;
    for (const ParsedRevision& rev : oldItems) {
      const QString src = oldDir.filePath(rev.fileName);
      const QString dst = QDir(newDirPath).filePath(rev.fileName);
      if (QFileInfo::exists(dst)) {
        if (!QFile::remove(src)) ok = false;
      } else if (!moveOrCopyFile(src, dst)) {
        ok = false;
      }
    }
    removeMetaAndEmptyBucketDir(rootDir, oldBucket);
    QVector<ParsedRevision> merged = scanBucketDir(newDirPath);
    if (!merged.isEmpty()) {
      pruneBucket(newDirPath, limits, merged.first().id, merged);
    }
    if (!newFullKey.isEmpty()) writeBucketMeta(newDirPath, newFullKey);
  }

  s.buckets.remove(oldBucket);
  s.buckets.remove(newBucket);
  return ok;
}

bool writeAtomicUtf8(const QString& targetPath, const QByteArray& bytes) {
  const QString parentDir = QFileInfo(targetPath).absolutePath();
  if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) return false;
  QSaveFile file(targetPath);
  if (!file.open(QIODevice::WriteOnly)) return false;
  if (!bytes.isEmpty() && file.write(bytes) != bytes.size()) {
    file.cancelWriting();
    return false;
  }
  return file.commit();
}

bool isSameTargetFile(const QString& a, const QString& b) {
  if (FileTreePanel::samePath(a, b)) return true;
  const QString ca = FileTreePanel::canonicalExisting(FileTreePanel::normalizedPath(a));
  const QString cb = FileTreePanel::canonicalExisting(FileTreePanel::normalizedPath(b));
  return !ca.isEmpty() && !cb.isEmpty() && FileTreePanel::samePath(ca, cb);
}

// ---------------------------------------------------------------- Bounded line diff

struct SplitLinesResult {
  QVector<QString> lines;
  bool capped = false;
};

SplitLinesResult splitLinesBounded(const QString& text, int maxLines) {
  SplitLinesResult out;
  if (text.isEmpty() || maxLines <= 0) return out;
  const qsizetype len = text.size();
  qsizetype start = 0;
  for (qsizetype i = 0; i < len; ++i) {
    const QChar c = text.at(i);
    if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
      if (static_cast<int>(out.lines.size()) >= maxLines) {
        out.capped = true;
        return out;
      }
      out.lines.push_back(text.mid(start, i - start));
      if (c == QLatin1Char('\r') && i + 1 < len && text.at(i + 1) == QLatin1Char('\n')) ++i;
      start = i + 1;
    }
  }
  if (start < len) {
    if (static_cast<int>(out.lines.size()) >= maxLines) {
      out.capped = true;
    } else {
      out.lines.push_back(text.mid(start));
    }
  }
  return out;
}

int countLinesFast(const QString& text) {
  if (text.isEmpty()) return 0;
  int count = 0;
  const qsizetype len = text.size();
  qsizetype start = 0;
  for (qsizetype i = 0; i < len; ++i) {
    const QChar c = text.at(i);
    if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
      ++count;
      if (c == QLatin1Char('\r') && i + 1 < len && text.at(i + 1) == QLatin1Char('\n')) ++i;
      start = i + 1;
    }
  }
  if (start < len) ++count;
  return count;
}

// Runs Myers shortest edit script bounded by `maxD`. Returns false when the
// edit distance exceeds `maxD` so the caller can degrade cleanly.
bool myersBounded(const QVector<QString>& a, int aStart, int n,
                  const QVector<QString>& b, int bStart, int m,
                  int maxD, QVector<DiffLine>& middleOut) {
  if (n == 0) {
    middleOut.reserve(m);
    for (int j = 0; j < m; ++j) {
      middleOut.push_back({DiffLine::Kind::Added, 0, bStart + j + 1, b.at(bStart + j)});
    }
    return true;
  }
  if (m == 0) {
    middleOut.reserve(n);
    for (int i = 0; i < n; ++i) {
      middleOut.push_back({DiffLine::Kind::Removed, aStart + i + 1, 0, a.at(aStart + i)});
    }
    return true;
  }

  const int limitD = qMin(maxD, n + m);
  const int offset = limitD;
  std::vector<int> v(static_cast<size_t>(2 * limitD + 1), -1);
  std::vector<std::vector<int>> trace;
  trace.reserve(static_cast<size_t>(limitD + 1));

  // d = 0
  int x0 = 0;
  while (x0 < n && x0 < m && a.at(aStart + x0) == b.at(bStart + x0)) ++x0;
  v[static_cast<size_t>(offset)] = x0;
  trace.push_back({x0});

  int foundD = (x0 == n && x0 == m) ? 0 : -1;
  for (int d = 1; d <= limitD && foundD < 0; ++d) {
    std::vector<int> snap(static_cast<size_t>(d + 1), -1);
    for (int k = -d; k <= d; k += 2) {
      const int downVal = (k < d) ? v[static_cast<size_t>(k + 1 + offset)] : -1;
      const int rightVal = (k > -d) ? v[static_cast<size_t>(k - 1 + offset)] : -1;
      const bool canDown = (downVal >= 0) && (downVal - k <= m);
      const bool canRight = (rightVal >= 0) && (rightVal + 1 <= n);
      if (!canDown && !canRight) {
        v[static_cast<size_t>(k + offset)] = -1;
        continue;
      }
      const bool down = canDown && (!canRight || rightVal < downVal);
      int x = down ? downVal : (rightVal + 1);
      int y = x - k;
      while (x < n && y < m && a.at(aStart + x) == b.at(bStart + y)) {
        ++x;
        ++y;
      }
      v[static_cast<size_t>(k + offset)] = x;
      snap[static_cast<size_t>((k + d) / 2)] = x;
      if (x == n && y == m) {
        foundD = d;
        break;
      }
    }
    trace.push_back(std::move(snap));
  }

  if (foundD < 0) return false;

  // Backtrack from (n, m) to (0, 0).
  QVector<DiffLine> reversed;
  reversed.reserve(n + m);
  int x = n;
  int y = m;
  for (int d = foundD; d >= 1; --d) {
    const int k = x - y;
    const auto& prev = trace[static_cast<size_t>(d - 1)];
    auto getPrev = [&](int diag) -> int {
      const int idx = (diag + (d - 1)) / 2;
      if (idx < 0 || idx >= static_cast<int>(prev.size())) return -1;
      return prev[static_cast<size_t>(idx)];
    };
    const int downVal = (k < d) ? getPrev(k + 1) : -1;
    const int rightVal = (k > -d) ? getPrev(k - 1) : -1;
    const bool canDown = (downVal >= 0) && (downVal - k <= m);
    const bool canRight = (rightVal >= 0) && (rightVal + 1 <= n);
    if (!canDown && !canRight) return false;
    const bool down = canDown && (!canRight || rightVal < downVal);
    const int prevX = down ? downVal : rightVal;
    const int prevY = down ? (downVal - (k + 1)) : (rightVal - (k - 1));
    const int midX = down ? prevX : (prevX + 1);
    const int midY = down ? (prevY + 1) : prevY;

    while (x > midX && y > midY) {
      --x;
      --y;
      reversed.push_back({DiffLine::Kind::Context, aStart + x + 1, bStart + y + 1, a.at(aStart + x)});
    }
    if (down) {
      --y;
      reversed.push_back({DiffLine::Kind::Added, 0, bStart + y + 1, b.at(bStart + y)});
    } else {
      --x;
      reversed.push_back({DiffLine::Kind::Removed, aStart + x + 1, 0, a.at(aStart + x)});
    }
  }
  while (x > 0 && y > 0) {
    --x;
    --y;
    reversed.push_back({DiffLine::Kind::Context, aStart + x + 1, bStart + y + 1, a.at(aStart + x)});
  }
  if (x != 0 || y != 0) return false;

  std::reverse(reversed.begin(), reversed.end());
  middleOut = std::move(reversed);
  return true;
}

// Collapses long unchanged spans when an exact diff has more lines than
// `kMaxOutputLines`, and hard-caps the remaining lines if still oversized.
void capOrFoldDiffLines(DiffResult& result) {
  if (static_cast<int>(result.lines.size()) <= kMaxOutputLines) return;

  const int total = static_cast<int>(result.lines.size());
  std::vector<bool> keep(static_cast<size_t>(total), false);
  bool anyChange = false;
  for (int i = 0; i < total; ++i) {
    if (result.lines.at(i).kind != DiffLine::Kind::Context) {
      anyChange = true;
      const int lo = qMax(0, i - kFoldContextLines);
      const int hi = qMin(total - 1, i + kFoldContextLines);
      for (int k = lo; k <= hi; ++k) keep[static_cast<size_t>(k)] = true;
    }
  }

  QVector<DiffLine> compact;
  compact.reserve(qMin(total, kMaxOutputLines + 1));
  if (!anyChange) {
    const int limit = qMin(total, kMaxOutputLines);
    for (int i = 0; i < limit; ++i) compact.push_back(result.lines.at(i));
    if (total > kMaxOutputLines) {
      compact.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
      result.truncated = true;
    }
    result.lines = std::move(compact);
    return;
  }

  bool inGap = false;
  for (int i = 0; i < total; ++i) {
    if (keep[static_cast<size_t>(i)]) {
      inGap = false;
      if (static_cast<int>(compact.size()) >= kMaxOutputLines) {
        result.truncated = true;
        break;
      }
      compact.push_back(result.lines.at(i));
    } else if (!inGap) {
      inGap = true;
      if (static_cast<int>(compact.size()) < kMaxOutputLines) {
        compact.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
      }
    }
  }
  result.lines = std::move(compact);
}

void buildDegradedRange(const QVector<QString>& a, int prefix, int aMidLen,
                        const QVector<QString>& b, int bMidLen, int suffix,
                        DiffResult& result) {
  result.truncated = true;
  result.removed = aMidLen;
  result.added = bMidLen;

  const int preShow = qMin(prefix, kFoldContextLines);
  const int preStart = prefix - preShow;
  if (preStart > 0) {
    result.lines.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
  }
  for (int i = preStart; i < prefix; ++i) {
    result.lines.push_back({DiffLine::Kind::Context, i + 1, i + 1, a.at(i)});
  }

  const int budget = qMax(2, kMaxOutputLines - static_cast<int>(result.lines.size()) - kFoldContextLines - 2);
  const int halfBudget = budget / 2;
  int remShow = qMin(aMidLen, halfBudget);
  int addShow = qMin(bMidLen, budget - remShow);
  if (remShow < aMidLen && addShow == bMidLen) {
    remShow = qMin(aMidLen, budget - addShow);
  } else if (addShow < bMidLen && remShow == aMidLen) {
    addShow = qMin(bMidLen, budget - remShow);
  }

  for (int i = 0; i < remShow; ++i) {
    result.lines.push_back({DiffLine::Kind::Removed, prefix + i + 1, 0, a.at(prefix + i)});
  }
  if (remShow < aMidLen) {
    result.lines.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
  }
  for (int j = 0; j < addShow; ++j) {
    result.lines.push_back({DiffLine::Kind::Added, 0, prefix + j + 1, b.at(prefix + j)});
  }
  if (addShow < bMidLen) {
    result.lines.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
  }

  const int sufShow = qMin(suffix, kFoldContextLines);
  const int aSufStart = static_cast<int>(a.size()) - suffix;
  const int bSufStart = static_cast<int>(b.size()) - suffix;
  for (int i = 0; i < sufShow; ++i) {
    result.lines.push_back({DiffLine::Kind::Context, aSufStart + i + 1, bSufStart + i + 1, a.at(aSufStart + i)});
  }
  if (sufShow < suffix) {
    result.lines.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
  }
}

// ---------------------------------------------------------------- UI helpers

QString formatByteSize(qint64 bytes) {
  if (bytes <= 0) return QStringLiteral("0 B");
  if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
  if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
  return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 2);
}

QString formatTimestamp(qint64 ms) {
  return QDateTime::fromMSecsSinceEpoch(ms).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString suggestedSavePath(const QString& originalPath, qint64 savedAtMs) {
  const QFileInfo info(originalPath);
  QString base = info.completeBaseName();
  if (base.isEmpty()) base = QStringLiteral("document");
  QString suffix = info.suffix();
  if (suffix.isEmpty()) suffix = QStringLiteral("md");
  const QString stamp =
      QDateTime::fromMSecsSinceEpoch(savedAtMs).toLocalTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
  QString dir = info.absolutePath();
  if (dir.isEmpty()) dir = QDir::homePath();
  return QDir(dir).filePath(QStringLiteral("%1-%2.%3").arg(base, stamp, suffix));
}

QString diffSummaryText(const DiffResult& diff) {
  if (diff.identical) return ui::tr("与当前版本一致");
  if (diff.lineEndingOnly) return ui::tr("仅换行符不同");
  return ui::tr("+%1 / -%2 行").arg(diff.added).arg(diff.removed);
}

QString conflictSummaryText(const DiffResult& diff) {
  if (diff.identical) return ui::tr("内容无变化");
  if (diff.lineEndingOnly) return ui::tr("仅换行符不同");
  return ui::tr("+%1 / -%2 行").arg(diff.added).arg(diff.removed);
}

QColor diffAddedBg() { return theme::successBg(); }
QColor diffAddedFg() { return theme::successText(); }
QColor diffRemovedBg() { return theme::diffRemovedBg(); }
QColor diffRemovedFg() { return theme::diffRemovedText(); }

QString sharedDialogCss() {
  const QString cardRadius = QString::number(theme::radiusControl());
  const QString rowRadius = QString::number(theme::radiusRow());
  const QString border = theme::rgbaCss(theme::border());

  const QString surfaceCss =
      QStringLiteral(
          "QDialog { background: %1; color: %2; }"
          "QLabel { color: %2; background: transparent; }"
          "QLabel[muted=\"true\"] { color: %3; }"
          "QSplitter::handle { background: %4; width: 1px; }")
          .arg(theme::bg().name(), theme::text().name(), theme::muted().name(), border);

  const QString listAndEditorCss =
      QStringLiteral(
          "QListWidget {"
          "  background: %1; color: %2; border: 1px solid %3; border-radius: %4px; padding: 4px; outline: none;"
          "}"
          "QListWidget::item { border-radius: %5px; padding: 8px 12px; margin: 2px 0; color: %2; }"
          "QListWidget::item:hover { background: %6; }"
          "QListWidget::item:selected { background: %7; color: %2; }"
          "QPlainTextEdit {"
          "  background: %1; color: %2; border: 1px solid %3; border-radius: %4px; padding: 8px 12px;"
          "  selection-background-color: %8; selection-color: %2;"
          "}"
          "QPlainTextEdit[diffView=\"true\"] { color: %9; }")
          .arg(theme::surface().name(), theme::text().name(), border, cardRadius, rowRadius,
               theme::rgbaCss(theme::hover()), theme::rgbaCss(theme::pressed()), theme::selectionBg().name(),
               theme::muted().name());

  return surfaceCss + listAndEditorCss + theme::dialogControlsCss() + theme::verticalScrollBarCss(true) +
         theme::horizontalScrollBarCss();
}

// Clips huge single lines (e.g. embedded Base64 data URIs) for display so
// QPlainTextEdit layout stays responsive without altering the stored text.
QString clipDisplayLine(const QString& line, qsizetype maxChars, bool& clipped) {
  if (line.size() <= maxChars) return line;
  clipped = true;
  const qsizetype omitted = line.size() - maxChars;
  return line.left(maxChars) + QStringLiteral(" ... ") + ui::tr("[已省略 %1 字符]").arg(omitted);
}

int firstChangedDiffIndex(const DiffResult& diff) {
  for (int i = 0; i < static_cast<int>(diff.lines.size()); ++i) {
    const auto kind = diff.lines.at(i).kind;
    if (kind == DiffLine::Kind::Added || kind == DiffLine::Kind::Removed) return i;
  }
  return -1;
}

void scrollDiffToFirstChange(QPlainTextEdit* edit, const DiffResult& diff) {
  if (!edit) return;
  const int first = firstChangedDiffIndex(diff);
  if (first < 0) return;
  const QTextBlock block = edit->document()->findBlockByNumber(first);
  if (block.isValid()) {
    QTextCursor cursor(block);
    edit->setTextCursor(cursor);
  }
  // Place the first changed line near the top of the viewport with brief context.
  const int targetTop = qMax(0, first - 2);
  if (auto* bar = edit->verticalScrollBar()) {
    bar->setValue(qBound(bar->minimum(), targetTop, bar->maximum()));
  }
}

bool applyDiffToEditor(QPlainTextEdit* edit, const DiffResult& diff, bool jumpToFirstChange = true) {
  edit->setUndoRedoEnabled(false);
  edit->setLineWrapMode(QPlainTextEdit::NoWrap);
  edit->setFont(theme::monoFont(13));
  edit->setPlaceholderText(QString());

  int maxLine = 0;
  for (const DiffLine& line : diff.lines) {
    maxLine = qMax(maxLine, qMax(line.beforeLine, line.afterLine));
  }
  const int numWidth = qMax(2, static_cast<int>(QString::number(maxLine).size()));
  const QString blankNum(numWidth, QLatin1Char(' '));

  bool anyLineClipped = false;
  QString text;
  qsizetype approxChars = 0;
  for (const DiffLine& line : diff.lines) {
    approxChars += qMin(line.text.size(), kMaxDisplayLineChars + 32) + numWidth * 2 + 6;
  }
  text.reserve(approxChars);

  for (qsizetype i = 0; i < diff.lines.size(); ++i) {
    if (i > 0) text += QLatin1Char('\n');
    const DiffLine& line = diff.lines.at(i);
    if (line.kind == DiffLine::Kind::Context && line.beforeLine == 0 && line.afterLine == 0) {
      text += blankNum + QLatin1Char(' ') + blankNum + QLatin1String("   ") + line.text;
      continue;
    }
    const QString leftNum = line.beforeLine > 0 ? QString::number(line.beforeLine).rightJustified(numWidth) : blankNum;
    const QString rightNum = line.afterLine > 0 ? QString::number(line.afterLine).rightJustified(numWidth) : blankNum;
    const QChar sign = line.kind == DiffLine::Kind::Added     ? QLatin1Char('+')
                       : line.kind == DiffLine::Kind::Removed ? QLatin1Char('-')
                                                              : QLatin1Char(' ');
    text += leftNum + QLatin1Char(' ') + rightNum + QLatin1Char(' ') + sign + QLatin1Char(' ') +
            clipDisplayLine(line.text, kMaxDisplayLineChars, anyLineClipped);
  }

  edit->setPlainText(text);

  // Context lines use the widget's muted text colour; only changed/ellipsis lines
  // allocate ExtraSelection entries to keep memory and paint overhead low.
  QList<QTextEdit::ExtraSelection> selections;
  const QColor addBg = diffAddedBg();
  const QColor addFg = diffAddedFg();
  const QColor remBg = diffRemovedBg();
  const QColor remFg = diffRemovedFg();
  const QColor faintFg = theme::faintText();

  QTextBlock block = edit->document()->begin();
  for (qsizetype i = 0; i < diff.lines.size() && block.isValid(); ++i, block = block.next()) {
    const DiffLine& line = diff.lines.at(i);
    if (line.kind == DiffLine::Kind::Context && (line.beforeLine != 0 || line.afterLine != 0)) {
      continue;
    }
    QTextEdit::ExtraSelection sel;
    QTextCursor cursor(block);
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    sel.cursor = cursor;
    sel.format.setProperty(QTextFormat::FullWidthSelection, true);
    if (line.kind == DiffLine::Kind::Added) {
      sel.format.setBackground(addBg);
      sel.format.setForeground(addFg);
    } else if (line.kind == DiffLine::Kind::Removed) {
      sel.format.setBackground(remBg);
      sel.format.setForeground(remFg);
    } else {
      sel.format.setForeground(faintFg);
    }
    selections.push_back(std::move(sel));
  }
  edit->setExtraSelections(selections);
  if (jumpToFirstChange) {
    scrollDiffToFirstChange(edit, diff);
  }
  return anyLineClipped;
}

bool applyPreviewToEditor(QPlainTextEdit* edit, const QString& content) {
  edit->setUndoRedoEnabled(false);
  edit->setFont(theme::monoFont(13));
  if (content.isEmpty()) {
    edit->clear();
    edit->setPlaceholderText(ui::tr("（空文件）"));
    return false;
  }
  edit->setPlaceholderText(QString());

  bool clipped = false;
  const qsizetype limit = qMin(content.size(), kMaxPreviewChars);
  if (limit < content.size()) clipped = true;

  // Clip individual huge lines (e.g. Base64 data URIs) while preserving normal text verbatim.
  QString out;
  out.reserve(limit + 64);
  qsizetype lineStart = 0;
  for (qsizetype i = 0; i < limit; ++i) {
    const QChar c = content.at(i);
    if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
      const qsizetype lineLen = i - lineStart;
      if (lineLen > kMaxPreviewLineChars) {
        out += clipDisplayLine(content.mid(lineStart, lineLen), kMaxPreviewLineChars, clipped);
      } else {
        out += QStringView(content).mid(lineStart, lineLen);
      }
      out += c;
      if (c == QLatin1Char('\r') && i + 1 < limit && content.at(i + 1) == QLatin1Char('\n')) {
        out += content.at(++i);
      }
      lineStart = i + 1;
    }
  }
  if (lineStart < limit) {
    const qsizetype lineLen = limit - lineStart;
    if (lineLen > kMaxPreviewLineChars) {
      out += clipDisplayLine(content.mid(lineStart, lineLen), kMaxPreviewLineChars, clipped);
    } else {
      out += QStringView(content).mid(lineStart, lineLen);
    }
  }
  if (limit < content.size()) {
    out += QLatin1Char('\n') + ui::tr("…（预览已截断，恢复/另存保留完整内容）");
  }
  edit->setPlainText(out);
  return clipped;
}

QPushButton* makeDialogButton(const QString& text, QWidget* parent, const char* objectName,
                              bool primary = false, bool destructive = false) {
  auto* button = new QPushButton(text, parent);
  if (objectName) button->setObjectName(QString::fromLatin1(objectName));
  button->setFixedHeight(theme::controlHeight());
  button->setCursor(Qt::PointingHandCursor);
  button->setFont(theme::uiFont(13, QFont::Medium));
  if (primary) button->setProperty("primary", true);
  if (destructive) button->setProperty("destructive", true);
  return button;
}

void centerOnParent(QDialog* dialog, QWidget* parent) {
  if (!parent) return;
  QWidget* host = parent->window();
  if (!host || !host->isVisible()) return;
  const QRect hostRect = host->frameGeometry();
  dialog->move(hostRect.center() - QPoint(dialog->width() / 2, dialog->height() / 2));
}

// ---------------------------------------------------------------- Standalone diff dialog

class DiffDialog final : public QDialog {
 public:
  DiffDialog(QWidget* parent, const QString& before, const QString& after) : QDialog(parent) {
    const bool useAsync = (before.size() + after.size()) > kSyncDiffFastPathChars;
    QFuture<DiffResult> pendingFuture;
    if (useAsync) {
      // Launch background diff immediately so it runs in parallel with UI construction.
      pendingFuture = QtConcurrent::run([before, after] { return computeDiff(before, after); });
    } else {
      diff_ = computeDiff(before, after);
      diffLoaded_ = true;
    }

    setObjectName(QStringLiteral("revisionDiffDialog"));
    setWindowTitle(ui::tr("版本差异"));
    setModal(true);
    setMinimumSize(640, 420);
    resize(840, 560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg);
    root->setSpacing(theme::kSpaceMd);

    auto* header = new QHBoxLayout;
    header->setSpacing(theme::kSpaceSm);
    legendBefore_ = new QLabel(ui::tr("− 磁盘版本"), this);
    legendBefore_->setFont(theme::fontCaption(QFont::Medium));
    legendAfter_ = new QLabel(ui::tr("+ 本地草稿"), this);
    legendAfter_->setFont(theme::fontCaption(QFont::Medium));
    statsLabel_ = new QLabel(diffLoaded_ ? conflictSummaryText(diff_) : ui::tr("正在计算差异…"), this);
    statsLabel_->setObjectName(QStringLiteral("diffStatsLabel"));
    statsLabel_->setProperty("muted", true);
    statsLabel_->setFont(theme::fontCaption(QFont::Medium));
    header->addWidget(legendBefore_);
    header->addWidget(legendAfter_);
    header->addStretch(1);
    header->addWidget(statsLabel_);
    root->addLayout(header);

    degradedBanner_ = new QLabel(this);
    degradedBanner_->setObjectName(QStringLiteral("diffDegradedBanner"));
    degradedBanner_->setProperty("banner", true);
    degradedBanner_->setWordWrap(true);
    degradedBanner_->setFont(theme::uiFont(12));
    degradedBanner_->setVisible(false);
    root->addWidget(degradedBanner_);

    diffView_ = new QPlainTextEdit(this);
    diffView_->setObjectName(QStringLiteral("diffView"));
    diffView_->setProperty("diffView", true);
    diffView_->setReadOnly(true);
    if (!diffLoaded_) diffView_->setPlaceholderText(ui::tr("正在计算差异…"));
    root->addWidget(diffView_, 1);

    auto* footer = new QHBoxLayout;
    footer->addStretch(1);
    auto* closeButton = makeDialogButton(ui::trWith("关闭", "dialog"), this, "diffCloseButton", true);
    closeButton->setDefault(true);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    footer->addWidget(closeButton);
    root->addLayout(footer);

    applyTheme(diffLoaded_);
    theme::onColorSchemeChanged(this, [this] { applyTheme(false); });
    theme::onWindowActivityChanged(this, [this] { setStyleSheet(sharedDialogCss()); });
    centerOnParent(this, parent);

    if (useAsync) {
      // Child QFutureWatcher auto-disconnects if the dialog is destroyed before completion.
      auto* watcher = new QFutureWatcher<DiffResult>(this);
      connect(watcher, &QFutureWatcher<DiffResult>::finished, this, [this, watcher] {
        QFuture<DiffResult> future = watcher->future();
        DiffResult computed = (future.isValid() && future.resultCount() > 0) ? future.takeResult() : DiffResult{};
        watcher->deleteLater();
        diff_ = std::move(computed);
        diffLoaded_ = true;
        statsLabel_->setText(conflictSummaryText(diff_));
        renderDiff(true);
        if (isVisible() && initialScrollPending_) {
          initialScrollPending_ = false;
          QTimer::singleShot(0, this, [this] {
            if (diffLoaded_) scrollDiffToFirstChange(diffView_, diff_);
          });
        }
      });
      watcher->setFuture(pendingFuture);
    }
  }

 protected:
  void showEvent(QShowEvent* event) override {
    QDialog::showEvent(event);
    if (initialScrollPending_ && diffLoaded_) {
      initialScrollPending_ = false;
      QTimer::singleShot(0, this, [this] {
        if (diffLoaded_) scrollDiffToFirstChange(diffView_, diff_);
      });
    }
  }

 private:
  void renderDiff(bool initial) {
    const int savedScroll = diffView_->verticalScrollBar() ? diffView_->verticalScrollBar()->value() : 0;
    const bool lineClipped = applyDiffToEditor(diffView_, diff_, initial);
    if (!initial && diffView_->verticalScrollBar()) {
      diffView_->verticalScrollBar()->setValue(savedScroll);
    }
    if (diff_.lines.isEmpty()) {
      diffView_->setPlaceholderText(ui::tr("（空文件）"));
    }
    if (diff_.truncated) {
      degradedBanner_->setText(ui::tr("差异较多，已精简展示"));
      degradedBanner_->setVisible(true);
    } else if (lineClipped) {
      degradedBanner_->setText(ui::tr("部分超长行已省略"));
      degradedBanner_->setVisible(true);
    } else {
      degradedBanner_->setVisible(false);
    }
  }

  void applyTheme(bool initial = false) {
    setStyleSheet(sharedDialogCss());
    legendBefore_->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: %2; border-radius: %3px; padding: 4px 8px; }")
            .arg(diffRemovedFg().name(), theme::rgbaCss(diffRemovedBg()))
            .arg(theme::radiusBadge()));
    legendAfter_->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: %2; border-radius: %3px; padding: 4px 8px; }")
            .arg(diffAddedFg().name(), theme::rgbaCss(diffAddedBg()))
            .arg(theme::radiusBadge()));
    if (diffLoaded_) {
      renderDiff(initial);
    } else {
      diffView_->setFont(theme::monoFont(13));
    }
  }

  DiffResult diff_;
  bool diffLoaded_ = false;
  bool initialScrollPending_ = true;
  QLabel* legendBefore_ = nullptr;
  QLabel* legendAfter_ = nullptr;
  QLabel* statsLabel_ = nullptr;
  QLabel* degradedBanner_ = nullptr;
  QPlainTextEdit* diffView_ = nullptr;
};

// ---------------------------------------------------------------- Revision history dialog

class HistoryDialog final : public QDialog {
 public:
  HistoryDialog(QWidget* parent, const QString& path, const QString& current, std::optional<QString> lastSaved)
      : QDialog(parent), path_(path), current_(current), lastSaved_(std::move(lastSaved)), currentBytes_(current.toUtf8().size()),
        currentLines_(countLinesFast(current)) {
    // Start listing & preloading the newest snapshot off-thread immediately so
    // disk I/O and diff computation overlap with widget/theme construction.
    QFuture<InitialLoadResult> initialFuture = QtConcurrent::run([path = path_, current = current_] {
      InitialLoadResult res;
      res.entries = list(path);
      if (!res.entries.isEmpty()) {
        res.firstId = res.entries.first().id;
        res.firstBody = read(path, res.firstId);
        if (res.firstBody) {
          res.firstDiff = computeDiff(*res.firstBody, current);
        }
      }
      return res;
    });

    setObjectName(QStringLiteral("revisionHistoryDialog"));
    setWindowTitle(ui::tr("历史版本"));
    setModal(true);
    setMinimumSize(680, 440);
    resize(960, 620);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg);
    root->setSpacing(theme::kSpaceMd);

    // Top bar: file name + count + view mode toggle
    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(theme::kSpaceMd);
    const QString displayName = QFileInfo(path_).fileName();
    auto* titleLabel = new QLabel(displayName.isEmpty() ? ui::tr("未命名文档") : displayName, this);
    titleLabel->setTextFormat(Qt::PlainText);
    titleLabel->setFont(theme::fontTitle());
    countLabel_ = new QLabel(this);
    countLabel_->setProperty("muted", true);
    countLabel_->setFont(theme::fontCaption());
    topBar->addWidget(titleLabel);
    topBar->addWidget(countLabel_);
    topBar->addStretch(1);

    auto* segmentTrack = new QFrame(this);
    segmentTrack->setProperty("segmentTrack", true);
    auto* segLayout = new QHBoxLayout(segmentTrack);
    segLayout->setContentsMargins(2, 2, 2, 2);
    segLayout->setSpacing(2);
    diffTab_ = new QPushButton(ui::tr("差异对比"), segmentTrack);
    diffTab_->setObjectName(QStringLiteral("revisionDiffTab"));
    diffTab_->setProperty("segment", true);
    diffTab_->setFixedHeight(28);
    diffTab_->setCursor(Qt::PointingHandCursor);
    diffTab_->setFont(theme::fontControl(QFont::Medium));
    previewTab_ = new QPushButton(ui::tr("全文预览"), segmentTrack);
    previewTab_->setObjectName(QStringLiteral("revisionPreviewTab"));
    previewTab_->setProperty("segment", true);
    previewTab_->setFixedHeight(28);
    previewTab_->setCursor(Qt::PointingHandCursor);
    previewTab_->setFont(theme::fontControl(QFont::Medium));
    segLayout->addWidget(diffTab_);
    segLayout->addWidget(previewTab_);
    topBar->addWidget(segmentTrack);
    root->addLayout(topBar);

    // Main split view
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto* leftPane = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 0, theme::kSpaceSm, 0);
    leftLayout->setSpacing(theme::kSpaceSm);

    listWidget_ = new QListWidget(leftPane);
    listWidget_->setObjectName(QStringLiteral("revisionList"));
    listWidget_->setFont(theme::fontControl());
    listWidget_->setSelectionMode(QAbstractItemView::SingleSelection);
    listWidget_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    leftLayout->addWidget(listWidget_, 1);

    // Keep destructive clear action visually restrained to reduce accidental clicks.
    clearButton_ = makeDialogButton(ui::tr("清理历史"), leftPane, "revisionClearButton", false, false);
    clearButton_->setProperty("ghostDanger", true);
    leftLayout->addWidget(clearButton_, 0, Qt::AlignLeft);
    leftPane->setMinimumWidth(208);

    auto* rightPane = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(theme::kSpaceSm, 0, 0, 0);
    rightLayout->setSpacing(theme::kSpaceSm);

    auto* detailHeader = new QFormLayout;
    detailHeader->setContentsMargins(0, 0, 0, 0);
    detailHeader->setRowWrapPolicy(QFormLayout::WrapLongRows);
    detailHeader->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    detailHeader->setHorizontalSpacing(theme::kSpaceSm);
    detailHeader->setVerticalSpacing(theme::kSpaceXs);
    detailHeader->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    detailHeader->setFormAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    detailTitle_ = new QLabel(rightPane);
    detailTitle_->setFont(theme::fontControl(QFont::Medium));
    legendHistory_ = new QLabel(ui::tr("− 历史版本"), rightPane);
    legendHistory_->setObjectName(QStringLiteral("revisionLegendHistory"));
    legendHistory_->setFont(theme::fontCaption(QFont::Medium));
    legendCurrent_ = new QLabel(ui::tr("+ 当前版本"), rightPane);
    legendCurrent_->setObjectName(QStringLiteral("revisionLegendCurrent"));
    legendCurrent_->setFont(theme::fontCaption(QFont::Medium));
    statsLabel_ = new QLabel(rightPane);
    statsLabel_->setObjectName(QStringLiteral("revisionStatsLabel"));
    statsLabel_->setProperty("muted", true);
    statsLabel_->setFont(theme::fontCaption(QFont::Medium));

    auto* detailMeta = new QHBoxLayout;
    detailMeta->setContentsMargins(0, 0, 0, 0);
    detailMeta->setSpacing(theme::kSpaceSm);
    detailMeta->addWidget(legendHistory_);
    detailMeta->addWidget(legendCurrent_);
    detailMeta->addStretch(1);
    detailMeta->addWidget(statsLabel_);
    detailHeader->addRow(detailTitle_, detailMeta);
    rightLayout->addLayout(detailHeader);

    degradedBanner_ = new QLabel(rightPane);
    degradedBanner_->setObjectName(QStringLiteral("revisionDegradedBanner"));
    degradedBanner_->setProperty("banner", true);
    degradedBanner_->setWordWrap(true);
    degradedBanner_->setFont(theme::uiFont(12));
    degradedBanner_->setVisible(false);
    rightLayout->addWidget(degradedBanner_);

    stack_ = new QStackedWidget(rightPane);
    diffView_ = new QPlainTextEdit(stack_);
    diffView_->setObjectName(QStringLiteral("revisionDiffView"));
    diffView_->setProperty("diffView", true);
    diffView_->setReadOnly(true);
    previewView_ = new QPlainTextEdit(stack_);
    previewView_->setObjectName(QStringLiteral("revisionPreviewView"));
    previewView_->setReadOnly(true);
    previewView_->setUndoRedoEnabled(false);
    previewView_->setFont(theme::monoFont(13));
    stack_->addWidget(diffView_);
    stack_->addWidget(previewView_);
    rightLayout->addWidget(stack_, 1);

    splitter->addWidget(leftPane);
    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({240, 680});
    root->addWidget(splitter, 1);

    // Bottom action bar
    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    saveAsButton_ = makeDialogButton(ui::tr("另存为…"), this, "revisionSaveAsButton");
    statusFeedback_ = new QLabel(this);
    statusFeedback_->setProperty("muted", true);
    statusFeedback_->setFont(theme::uiFont(12));
    closeButton_ = makeDialogButton(ui::trWith("关闭", "dialog"), this, "revisionCloseButton");
    restoreButton_ = makeDialogButton(ui::tr("恢复为草稿"), this, "revisionRestoreButton", true);
    footer->addWidget(saveAsButton_);
    footer->addWidget(statusFeedback_, 1);
    footer->addWidget(closeButton_);
    footer->addWidget(restoreButton_);
    root->addLayout(footer);

    connect(diffTab_, &QPushButton::clicked, this, [this] { setViewMode(0); });
    connect(previewTab_, &QPushButton::clicked, this, [this] { setViewMode(1); });
    connect(listWidget_, &QListWidget::currentRowChanged, this, [this](int row) { selectRow(row); });
    connect(clearButton_, &QPushButton::clicked, this, [this] { confirmAndClear(); });
    connect(saveAsButton_, &QPushButton::clicked, this, [this] { saveSelectedAs(); });
    connect(restoreButton_, &QPushButton::clicked, this, [this] { confirmAndRestore(); });
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::reject);

    // Apply theme before loading entries so diff rendering happens once.
    setViewMode(0);
    applyTheme();
    startInitialLoad(std::move(initialFuture));
    theme::onColorSchemeChanged(this, [this] { applyTheme(); });
    theme::onWindowActivityChanged(this, [this] { setStyleSheet(sharedDialogCss()); });
    centerOnParent(this, parent);
  }

  std::optional<QString> restoredContent() const { return restored_; }

 protected:
  void showEvent(QShowEvent* event) override {
    QDialog::showEvent(event);
    if (initialScrollPending_ && hasValidDiff_ && diffRendered_) {
      initialScrollPending_ = false;
      QTimer::singleShot(0, this, [this] {
        if (stack_->currentIndex() == 0 && hasValidDiff_ && diffRendered_) {
          scrollDiffToFirstChange(diffView_, currentDiff_);
        }
      });
    }
  }

  void closeEvent(QCloseEvent* event) override {
    // Avoid tearing down this dialog while a nested ModalCard prompt is active.
    for (auto* card : findChildren<ModalCard*>()) {
      if (card->isVisible()) {
        card->close();
        event->ignore();
        return;
      }
    }
    QDialog::closeEvent(event);
  }

  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Escape) {
      for (auto* card : findChildren<ModalCard*>()) {
        if (card->isVisible()) {
          card->close();
          event->accept();
          return;
        }
      }
    }
    QDialog::keyPressEvent(event);
  }

 private:
  void applyTheme() {
    setStyleSheet(sharedDialogCss());
    if (legendHistory_) {
      legendHistory_->setStyleSheet(
          QStringLiteral("QLabel { color: %1; background: %2; border-radius: %3px; padding: 4px 8px; }")
              .arg(diffRemovedFg().name(), theme::rgbaCss(diffRemovedBg()))
              .arg(theme::radiusBadge()));
    }
    if (legendCurrent_) {
      legendCurrent_->setStyleSheet(
          QStringLiteral("QLabel { color: %1; background: %2; border-radius: %3px; padding: 4px 8px; }")
              .arg(diffAddedFg().name(), theme::rgbaCss(diffAddedBg()))
              .arg(theme::radiusBadge()));
    }
    previewView_->setFont(theme::monoFont(13));
    if (hasValidDiff_ && diffRendered_) {
      const int savedScroll = diffView_->verticalScrollBar() ? diffView_->verticalScrollBar()->value() : 0;
      diffLineClipped_ = applyDiffToEditor(diffView_, currentDiff_, false);
      if (diffView_->verticalScrollBar()) diffView_->verticalScrollBar()->setValue(savedScroll);
      updateBanner();
    } else {
      diffView_->setFont(theme::monoFont(13));
    }
  }

  void updateBanner() {
    if (stack_->currentIndex() == 0) {
      if (hasValidDiff_ && currentDiff_.truncated) {
        degradedBanner_->setText(ui::tr("差异较多，已精简展示"));
        degradedBanner_->setVisible(true);
      } else if (hasValidDiff_ && diffLineClipped_) {
        degradedBanner_->setText(ui::tr("超长行已省略，恢复/另存保留完整内容"));
        degradedBanner_->setVisible(true);
      } else {
        degradedBanner_->setVisible(false);
      }
    } else {
      if (previewClipped_) {
        degradedBanner_->setText(ui::tr("预览已精简，恢复/另存保留完整内容"));
        degradedBanner_->setVisible(true);
      } else {
        degradedBanner_->setVisible(false);
      }
    }
  }

  struct CachedRevision {
    QString content;
    DiffResult diff;
    qsizetype approxChars = 0;
    quint64 touchOrder = 0;
  };

  struct InitialLoadResult {
    QVector<Entry> entries;
    QString firstId;
    std::optional<QString> firstBody;
    DiffResult firstDiff;
  };

  struct RevisionLoadResult {
    quint64 requestId = 0;
    QString id;
    std::optional<QString> body;
    DiffResult diff;
  };

  static qsizetype estimateCacheChars(const QString& content, const DiffResult& diff) {
    qsizetype total = content.size();
    for (const DiffLine& line : diff.lines) total += line.text.size();
    return total;
  }

  CachedRevision* findCache(const QString& id) {
    auto it = revisionCache_.find(id);
    if (it == revisionCache_.end()) return nullptr;
    it.value().touchOrder = ++cacheTouchCounter_;
    return &it.value();
  }

  void putCache(const QString& id, const QString& content, const DiffResult& diff) {
    if (id.isEmpty()) return;
    const qsizetype chars = estimateCacheChars(content, diff);
    if (chars > kMaxDialogCacheChars) return;
    if (auto existing = revisionCache_.find(id); existing != revisionCache_.end()) {
      cachedChars_ = qMax<qsizetype>(0, cachedChars_ - existing.value().approxChars);
      revisionCache_.erase(existing);
    }
    while (!revisionCache_.isEmpty() &&
           (revisionCache_.size() >= kMaxDialogCacheEntries || cachedChars_ + chars > kMaxDialogCacheChars)) {
      auto oldest = revisionCache_.begin();
      for (auto it = revisionCache_.begin(); it != revisionCache_.end(); ++it) {
        if (it.value().touchOrder < oldest.value().touchOrder) oldest = it;
      }
      if (oldest == revisionCache_.end()) break;
      cachedChars_ = qMax<qsizetype>(0, cachedChars_ - oldest.value().approxChars);
      revisionCache_.erase(oldest);
    }
    CachedRevision entry;
    entry.content = content;
    entry.diff = diff;
    entry.approxChars = chars;
    entry.touchOrder = ++cacheTouchCounter_;
    cachedChars_ += chars;
    revisionCache_.insert(id, std::move(entry));
  }

  void ensureDiffRendered() {
    if (diffRendered_ || !hasValidDiff_) return;
    diffLineClipped_ = applyDiffToEditor(diffView_, currentDiff_, true);
    if (currentDiff_.lines.isEmpty()) {
      diffView_->setPlaceholderText(ui::tr("（空文件）"));
    }
    diffRendered_ = true;
    if (isVisible()) {
      initialScrollPending_ = false;
      QTimer::singleShot(0, this, [this] {
        if (stack_->currentIndex() == 0 && hasValidDiff_ && diffRendered_) {
          scrollDiffToFirstChange(diffView_, currentDiff_);
        }
      });
    }
  }

  void ensurePreviewRendered() {
    if (previewLoaded_) return;
    if (loadingEntries_ || loadingRevision_) {
      previewView_->clear();
      previewView_->setPlaceholderText(ui::tr("正在加载历史版本…"));
      previewClipped_ = false;
      return;
    }
    if (selectedEntry_) {
      if (!selectedContent_) {
        previewView_->clear();
        previewView_->setPlaceholderText(ui::tr("快照不存在或无法读取"));
        previewClipped_ = false;
      } else {
        previewClipped_ = applyPreviewToEditor(previewView_, *selectedContent_);
      }
    } else {
      previewClipped_ = applyPreviewToEditor(previewView_, current_);
    }
    previewLoaded_ = true;
  }

  void setViewMode(int index) {
    stack_->setCurrentIndex(index);
    diffTab_->setProperty("active", index == 0);
    previewTab_->setProperty("active", index == 1);
    repolish(diffTab_);
    repolish(previewTab_);
    const bool showDiffLegend = index == 0 && selectedEntry_.has_value();
    if (legendHistory_) legendHistory_->setVisible(showDiffLegend);
    if (legendCurrent_) legendCurrent_->setVisible(showDiffLegend);
    if (index == 0) {
      ensureDiffRendered();
    } else {
      ensurePreviewRendered();
    }
    updateBanner();
  }

  void populateListWidget(int defaultRow) {
    listWidget_->blockSignals(true);
    listWidget_->clear();

    auto* currentItem = new QListWidgetItem(
        ui::tr("当前版本") + QLatin1Char('\n') +
            ui::tr("正在编辑的内容 · %1").arg(currentBytes_ == 0 ? ui::tr("空文件") : formatByteSize(currentBytes_)),
        listWidget_);
    currentItem->setData(Qt::UserRole, QString());
    // The open tab owns the baseline. It stays available even when local
    // snapshots are disabled or cleared, and never counts against quotas.
    if (lastSaved_) new QListWidgetItem(ui::tr("最后保存的版本"), listWidget_);

    for (const Entry& entry : entries_) {
      const QString sizeText = entry.byteSize == 0 ? ui::tr("空文件") : formatByteSize(entry.byteSize);
      auto* item = new QListWidgetItem(formatTimestamp(entry.savedAtMs) + QLatin1Char('\n') + sizeText, listWidget_);
      item->setData(Qt::UserRole, entry.id);
    }
    listWidget_->setCurrentRow(defaultRow);
    listWidget_->blockSignals(false);

    if (entries_.isEmpty()) {
      countLabel_->setText(ui::tr("暂无历史版本"));
    } else {
      countLabel_->setText(ui::tr("共 %n 个历史版本", static_cast<int>(entries_.size())));
    }
    clearButton_->setEnabled(!entries_.isEmpty());
  }

  void startInitialLoad(QFuture<InitialLoadResult> future) {
    const quint64 reqId = ++requestId_;
    loadingEntries_ = true;
    loadingRevision_ = false;
    entries_.clear();
    revisionCache_.clear();
    cachedChars_ = 0;
    selectedContent_.reset();
    selectedEntry_.reset();
    currentDiff_ = {};
    hasValidDiff_ = false;
    diffRendered_ = false;
    diffLineClipped_ = false;
    previewLoaded_ = false;
    previewClipped_ = false;
    statusFeedback_->clear();

    listWidget_->blockSignals(true);
    listWidget_->clear();
    listWidget_->blockSignals(false);
    countLabel_->setText(ui::tr("正在加载…"));
    detailTitle_->setText(ui::tr("正在加载…"));
    statsLabel_->clear();
    diffView_->clear();
    diffView_->setExtraSelections({});
    diffView_->setPlaceholderText(ui::tr("正在加载历史版本…"));
    previewView_->clear();
    previewView_->setPlaceholderText(ui::tr("正在加载历史版本…"));
    clearButton_->setEnabled(false);
    restoreButton_->setEnabled(false);
    saveAsButton_->setEnabled(false);
    updateBanner();

    auto* watcher = new QFutureWatcher<InitialLoadResult>(this);
    connect(watcher, &QFutureWatcher<InitialLoadResult>::finished, this, [this, watcher, reqId] {
      QFuture<InitialLoadResult> f = watcher->future();
      InitialLoadResult res = (f.isValid() && f.resultCount() > 0) ? f.takeResult() : InitialLoadResult{};
      watcher->deleteLater();
      if (reqId != requestId_) return;
      loadingEntries_ = false;
      entries_ = std::move(res.entries);
      if (!res.firstId.isEmpty() && res.firstBody.has_value()) {
        putCache(res.firstId, *res.firstBody, res.firstDiff);
      }
      const int defaultRow = int(lastSaved_.has_value()) + int(!entries_.isEmpty());
      populateListWidget(defaultRow);
      if (!entries_.isEmpty() && !res.firstBody.has_value()) {
        // First snapshot disappeared or was unreadable; surface error immediately without re-reading.
        ++requestId_;
        selectedEntry_ = entries_.first();
        detailTitle_->setText(formatTimestamp(selectedEntry_->savedAtMs));
        statsLabel_->setText(ui::tr("无法读取"));
        diffView_->setPlaceholderText(ui::tr("该历史快照已不存在或无法读取。"));
        previewView_->setPlaceholderText(ui::tr("该历史快照已不存在或无法读取。"));
        updateBanner();
        restoreButton_->setEnabled(false);
        saveAsButton_->setEnabled(false);
        return;
      }
      selectRow(defaultRow);
    });
    watcher->setFuture(future);
  }

  void applyLoadedRevision(QString body, DiffResult diff) {
    loadingRevision_ = false;
    selectedContent_ = std::move(body);
    currentDiff_ = std::move(diff);
    hasValidDiff_ = true;
    statsLabel_->setText(diffSummaryText(currentDiff_));
    // Populate only the currently visible tab; the other populates lazily on click.
    if (stack_->currentIndex() == 0) {
      ensureDiffRendered();
    } else {
      ensurePreviewRendered();
    }
    updateBanner();
    restoreButton_->setEnabled(true);
    saveAsButton_->setEnabled(true);
  }

  void selectRow(int row) {
    const quint64 reqId = ++requestId_;
    loadingEntries_ = false;
    loadingRevision_ = false;
    statusFeedback_->clear();
    selectedContent_.reset();
    selectedEntry_.reset();
    currentDiff_ = {};
    hasValidDiff_ = false;
    diffRendered_ = false;
    diffLineClipped_ = false;
    previewLoaded_ = false;
    previewClipped_ = false;
    // Release previous view buffers before loading the newly selected revision.
    diffView_->clear();
    diffView_->setExtraSelections({});
    previewView_->clear();

    const bool savedRow = lastSaved_ && row == 1;
    const int index = row - 1 - int(lastSaved_.has_value());
    if (!savedRow && (index < 0 || index >= entries_.size())) {
      detailTitle_->setText(ui::tr("当前版本"));
      statsLabel_->setText(ui::tr("%n 行", currentLines_));
      if (legendHistory_) legendHistory_->setVisible(false);
      if (legendCurrent_) legendCurrent_->setVisible(false);
      diffView_->setPlaceholderText(entries_.isEmpty()
                                        ? ui::tr("暂无历史版本")
                                        : ui::tr("选择左侧版本查看差异"));
      if (stack_->currentIndex() == 1) {
        ensurePreviewRendered();
      }
      updateBanner();
      restoreButton_->setEnabled(false);
      saveAsButton_->setEnabled(false);
      return;
    }

    selectedEntry_ = savedRow ? Entry{QStringLiteral("baseline"), QDateTime::currentMSecsSinceEpoch(), 0}
                              : entries_.at(index);
    const Entry& entry = *selectedEntry_;
    detailTitle_->setText(savedRow ? ui::tr("最后保存的版本") : formatTimestamp(entry.savedAtMs));

    if (auto* cached = findCache(entry.id)) {
      applyLoadedRevision(cached->content, cached->diff);
      return;
    }

    // Async on-demand read + diff off the UI thread; keep list & close responsive.
    loadingRevision_ = true;
    statsLabel_->setText(ui::tr("正在加载…"));
    diffView_->setPlaceholderText(ui::tr("正在加载历史版本…"));
    previewView_->setPlaceholderText(ui::tr("正在加载历史版本…"));
    updateBanner();
    restoreButton_->setEnabled(false);
    saveAsButton_->setEnabled(false);

    const QString path = path_;
    const QString id = entry.id;
    const QString current = current_;
    auto* watcher = new QFutureWatcher<RevisionLoadResult>(this);
    connect(watcher, &QFutureWatcher<RevisionLoadResult>::finished, this, [this, watcher] {
      QFuture<RevisionLoadResult> future = watcher->future();
      RevisionLoadResult res =
          (future.isValid() && future.resultCount() > 0) ? future.takeResult() : RevisionLoadResult{};
      watcher->deleteLater();
      if (res.requestId != requestId_) return;
      loadingRevision_ = false;
      if (!res.body) {
        statsLabel_->setText(ui::tr("无法读取"));
        diffView_->setPlaceholderText(ui::tr("该历史快照已不存在或无法读取。"));
        previewView_->setPlaceholderText(ui::tr("该历史快照已不存在或无法读取。"));
        updateBanner();
        restoreButton_->setEnabled(false);
        saveAsButton_->setEnabled(false);
        return;
      }
      putCache(res.id, *res.body, res.diff);
      applyLoadedRevision(std::move(*res.body), std::move(res.diff));
    });
    watcher->setFuture(QtConcurrent::run([reqId, path, id, current, baseline = savedRow ? lastSaved_ : std::nullopt] {
      RevisionLoadResult res;
      res.requestId = reqId;
      res.id = id;
      res.body = baseline ? baseline : read(path, id);
      if (res.body) {
        res.diff = computeDiff(*res.body, current);
      }
      return res;
    }));
  }

  void confirmAndRestore() {
    if (!selectedContent_ || !selectedEntry_) return;
    const QString message = selectedEntry_->id == QStringLiteral("baseline")
        ? ui::tr("要用最后保存的版本替换当前草稿吗？不会立即写入磁盘。")
        : ui::tr("用 %1 的快照替换当前草稿（不直接写入磁盘）。")
              .arg(formatTimestamp(selectedEntry_->savedAtMs));
    if (ModalDialog::ask(this, ui::tr("恢复为草稿"), message, ui::tr("确认恢复"), ui::tr("取消")) != 2) return;
    restored_ = *selectedContent_;
    accept();
  }

  void saveSelectedAs() {
    if (!selectedContent_ || !selectedEntry_) return;
    const QString suggested = suggestedSavePath(path_, selectedEntry_->savedAtMs);
    QString target;
    std::function<QString(QWidget*, const QString&)> picker;
    {
      QMutexLocker lock(&state().mutex);
      picker = state().saveTargetPicker;
    }
    if (picker) {
      target = picker(this, suggested);
    } else {
      QFileDialog dialog(this, ui::tr("另存历史版本"), suggested, ui::tr("Markdown 文件 (*.md *.markdown)"));
      dialog.setAcceptMode(QFileDialog::AcceptSave);
      dialog.setFileMode(QFileDialog::AnyFile);
      dialog.setDefaultSuffix(QStringLiteral("md"));
      dialog.setOption(QFileDialog::DontConfirmOverwrite, true);
#ifdef Q_OS_LINUX
      dialog.resize(dialog.size().expandedTo(QSize(760, 480)));
#endif
      if (dialog.exec() == QDialog::Accepted) target = dialog.selectedFiles().value(0);
    }
    if (target.isEmpty()) return;

    const QString targetAbs = QFileInfo(path_).absoluteDir().absoluteFilePath(target);
    if (!path_.isEmpty() && isSameTargetFile(targetAbs, path_)) {
      ModalDialog::ask(this, ui::tr("无法覆盖原文件"),
                       ui::tr("不能覆盖当前原文件，请选择新文件名。"),
                       ui::tr("知道了"), QString());
      return;
    }

    if (QFileInfo::exists(targetAbs)) {
      const QString msg = ui::tr("“%1”已存在，是否覆盖？").arg(QFileInfo(targetAbs).fileName());
      if (ModalDialog::ask(this, ui::tr("覆盖现有文件"), msg, ui::tr("覆盖"), ui::tr("取消"), true) != 2) return;
    }

    if (!writeAtomicUtf8(targetAbs, selectedContent_->toUtf8())) {
      ModalDialog::ask(this, ui::tr("另存失败"),
                       ui::tr("无法写入目标文件，请检查路径和写入权限。"),
                       ui::tr("知道了"), QString());
      return;
    }

    statusFeedback_->setText(ui::tr("已另存为“%1”").arg(QFileInfo(targetAbs).fileName()));
  }

  void confirmAndClear() {
    if (entries_.isEmpty()) return;
    if (ModalDialog::ask(this, ui::tr("清理历史"),
                         ui::tr("清空此文档的全部本机历史，无法撤销。"),
                         ui::tr("确认清理"), ui::tr("取消"), true) != 2) {
      return;
    }
    if (!clear(path_)) {
      statusFeedback_->setText(ui::tr("部分历史版本无法清除，请检查文件权限。"));
      return;
    }
    ++requestId_;
    loadingEntries_ = false;
    loadingRevision_ = false;
    entries_.clear();
    revisionCache_.clear();
    cachedChars_ = 0;
    populateListWidget(0);
    selectRow(0);
  }

  QString path_;
  QString current_;
  std::optional<QString> lastSaved_;
  qint64 currentBytes_ = 0;
  int currentLines_ = 0;
  QVector<Entry> entries_;
  QHash<QString, CachedRevision> revisionCache_;
  qsizetype cachedChars_ = 0;
  quint64 cacheTouchCounter_ = 0;
  quint64 requestId_ = 0;
  bool loadingEntries_ = false;
  bool loadingRevision_ = false;
  std::optional<Entry> selectedEntry_;
  std::optional<QString> selectedContent_;
  DiffResult currentDiff_;
  bool hasValidDiff_ = false;
  bool diffRendered_ = false;
  bool diffLineClipped_ = false;
  bool initialScrollPending_ = true;
  bool previewLoaded_ = false;
  bool previewClipped_ = false;
  std::optional<QString> restored_;

  QLabel* countLabel_ = nullptr;
  QPushButton* diffTab_ = nullptr;
  QPushButton* previewTab_ = nullptr;
  QListWidget* listWidget_ = nullptr;
  QPushButton* clearButton_ = nullptr;
  QLabel* detailTitle_ = nullptr;
  QLabel* legendHistory_ = nullptr;
  QLabel* legendCurrent_ = nullptr;
  QLabel* statsLabel_ = nullptr;
  QLabel* degradedBanner_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  QPlainTextEdit* diffView_ = nullptr;
  QPlainTextEdit* previewView_ = nullptr;
  QPushButton* saveAsButton_ = nullptr;
  QLabel* statusFeedback_ = nullptr;
  QPushButton* closeButton_ = nullptr;
  QPushButton* restoreButton_ = nullptr;
};

}  // namespace

// ---------------------------------------------------------------- Public API

QString storageRoot() {
  QMutexLocker lock(&state().mutex);
  return effectiveRootLocked(state());
}

Limits currentLimits() {
  QMutexLocker lock(&state().mutex);
  return effectiveLimitsLocked(state());
}

static QFuture<RecordStatus> enqueueWrite(const QString& path, const QString& markdown, SaveKind kind) {
  const auto ready = [](RecordStatus status) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    return QtFuture::makeReadyValueFuture(status);
#else
    return QtFuture::makeReadyFuture(status);
#endif
  };
  const QString normalizedKey = normalizedForKey(path);
  const QString bucket = bucketHashForNormalizedKey(normalizedKey);
  if (bucket.isEmpty()) return ready(RecordStatus::Failed);

  std::shared_ptr<WriteTask> task;
  QMutexLocker mutation(&state().mutationMutex);
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    if (s.shuttingDown) return ready(RecordStatus::Failed);
    const Limits limits = effectiveLimitsLocked(s);
    const qint64 maxAllowedBytes = qMin(limits.maxSnapshotBytes, limits.maxBytesPerFile);
    if (markdown.size() > maxAllowedBytes) return ready(RecordStatus::TooLarge);

    if (kind == SaveKind::AutoSave && limits.autoSaveMinIntervalMs > 0) {
      for (qsizetype i = s.writeQueue.size() - 1; i >= 0; --i) {
        const auto& queued = s.writeQueue.at(i);
        if (queued->bucket == bucket) {
          if (queued->kind == SaveKind::AutoSave) return ready(RecordStatus::Throttled);
          break;
        }
      }
    }

    const qint64 approxBytes = static_cast<qint64>(markdown.size()) * 2;
    if (s.writeQueue.size() >= kMaxPendingWriteCount || s.pendingWriteBytes + approxBytes > kMaxPendingWriteBytes)
      return ready(RecordStatus::Failed);

    task = std::make_shared<WriteTask>();
    task->completion.start();
    task->rootGeneration = s.writeRootGeneration;
    task->approxBytes = approxBytes;
    task->normalizedKey = normalizedKey;
    task->bucket = bucket;
    task->markdown = markdown;
    task->kind = kind;
    s.pendingWriteBytes += approxBytes;
    s.writeQueue.push_back(task);
    preemptPruneForWriteLocked(s);
    ensureBackgroundWorkerLocked(s);
  }
  return task->completion.future();
}

void recordAsync(const QString& path, const QString& markdown, SaveKind kind, QObject* context,
                 std::function<void(RecordStatus)> onFinished) {
  const auto future = enqueueWrite(path, markdown, kind);
  if (!context || !onFinished) return;
  auto* watcher = new QFutureWatcher<RecordStatus>(context);
  QObject::connect(watcher, &QFutureWatcher<RecordStatus>::finished, context,
                   [watcher, done = std::move(onFinished)] {
    watcher->deleteLater();
    done(watcher->result());
  });
  watcher->setFuture(future);
}

RecordStatus recordWithStatus(const QString& path, const QString& markdown, SaveKind kind) {
  return enqueueWrite(path, markdown, kind).result();
}

bool record(const QString& path, const QString& markdown, SaveKind kind) {
  return isRecordSuccess(recordWithStatus(path, markdown, kind));
}

void flushPendingWrites() {
  StoreState& s = state();
  QMutexLocker mutation(&s.mutationMutex);
  QMutexLocker lock(&s.mutex);
  s.bgPruneGeneration.fetch_add(1, std::memory_order_release);
  s.bgPrunePending = false;
  waitPendingWritesLocked(s);
  // The last write may itself have scheduled a prune.
  s.bgPruneGeneration.fetch_add(1, std::memory_order_release);
  s.bgPrunePending = false;
  lock.unlock();
  s.bgPool.waitForDone();
}

void flushBackgroundTasks() {
  StoreState& s = state();
  QMutexLocker lock(&s.mutex);
  waitBackgroundTasksLocked(s);
}

QVector<Entry> list(const QString& path) {
  const QString bucket = bucketHashForNormalizedKey(normalizedForKey(path));
  if (bucket.isEmpty()) return {};
  QString bucketDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesForBucketLocked(s, bucket);
    const QString root = effectiveRootLocked(s);
    if (!safeBucket(root, bucket)) return {};
    bucketDir = QDir(root).filePath(bucket);
  }
  const QVector<ParsedRevision> items = scanBucketDir(bucketDir);
  QVector<Entry> entries;
  entries.reserve(items.size());
  for (const ParsedRevision& item : items) {
    entries.push_back({item.id, item.savedAtMs, item.byteSize});
  }
  return entries;
}

std::optional<QString> read(const QString& path, const QString& id) {
  if (!isValidRevisionId(id)) return std::nullopt;
  const QString bucket = bucketHashForNormalizedKey(normalizedForKey(path));
  if (bucket.isEmpty()) return std::nullopt;
  QString filePath;
  qint64 maxBytes = 0;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesForBucketLocked(s, bucket);
    maxBytes = effectiveLimitsLocked(s).maxSnapshotBytes;
    const QString root = effectiveRootLocked(s);
    if (!safeBucket(root, bucket)) return std::nullopt;
    filePath = QDir(QDir(root).filePath(bucket)).filePath(id + QLatin1String(".rev"));
  }
  QFile file(filePath);
  const QFileInfo info(filePath);
  if (!info.isFile() || info.isSymLink() || !file.open(QIODevice::ReadOnly)) return std::nullopt;
  if (file.size() > maxBytes) return std::nullopt;

  // Bounded read (+1 sentinel byte) guards against files growing past the cap.
  const QByteArray data = file.read(maxBytes + 1);
  if (data.size() > maxBytes) return std::nullopt;
  if (contentHashHex(data) != hashFromRevisionId(id)) return std::nullopt;

  QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom | QStringDecoder::Flag::Stateless);
  const QString text = utf8(data);
  if (utf8.hasError()) return std::nullopt;
  return text;
}

bool clear(const QString& path) {
  QMutexLocker mutation(&state().mutationMutex);
  const QString bucket = bucketHashForNormalizedKey(normalizedForKey(path));
  if (bucket.isEmpty()) return false;
  QList<std::shared_ptr<WriteTask>> cancelled;
  bool ok = false;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelQueuedWritesForBucketLocked(s, bucket, cancelled);
    s.bgStateChanged.wakeAll();
    while (s.activeWrite && s.activeWrite->bucket == bucket) {
      s.bgStateChanged.wait(&s.mutex);
    }
    const QString rootDir = effectiveRootLocked(s);
    if (!safeBucket(rootDir, bucket)) {
      ok = false;
    } else {
      const QString bucketDir = QDir(rootDir).filePath(bucket);
      if (!QDir(bucketDir).exists()) {
        s.buckets.remove(bucket);
        ok = true;
      } else {
        const Limits limits = effectiveLimitsLocked(s);
        const BackgroundPrunePause paused = pauseBackgroundPruneLocked(s);
        s.buckets.remove(bucket);
        ok = clearBucketDir(rootDir, bucket);
        resumeBackgroundPruneLocked(s, paused, rootDir, limits);
      }
    }
  }
  deliverTaskCallbacks(cancelled, RecordStatus::Failed);
  return ok;
}

bool hasAny() {
  QString rootDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesLocked(s);
    rootDir = effectiveRootLocked(s);
  }
  if (!safeRoot(rootDir)) return false;
  QDir root(rootDir);
  const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QFileInfo& sub : subdirs) {
    const QString bucket = sub.fileName();
    if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
    if (bucketHasValidRevision(sub.absoluteFilePath())) return true;
  }
  return false;
}

bool hasHistory(const QString& path, bool directory) {
  if (path.trimmed().isEmpty()) return false;
  const QFileInfo pathInfo(QDir::cleanPath(path));
  if (pathInfo.isSymLink() || pathInfo.isJunction()) return false;

  if (!directory) {
    const QString bucket = bucketHashForNormalizedKey(normalizedForKey(path));
    if (bucket.isEmpty()) return false;
    QString bucketDir;
    {
      QMutexLocker lock(&state().mutex);
      StoreState& s = state();
      waitPendingWritesForBucketLocked(s, bucket);
      const QString rootDir = effectiveRootLocked(s);
      if (!safeBucket(rootDir, bucket)) return false;
      bucketDir = QDir(rootDir).filePath(bucket);
      if (auto it = s.buckets.constFind(bucket); it != s.buckets.constEnd() && !it.value().latestId.isEmpty()) {
        if (QFileInfo::exists(QDir(bucketDir).filePath(it.value().latestId + QLatin1String(".rev")))) {
          return true;
        }
      }
    }
    return bucketHasValidRevision(bucketDir);
  }

  const QString dirKey = normalizedDirKey(path);
  if (dirKey.isEmpty()) return false;
  QString rootDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesLocked(s);
    rootDir = effectiveRootLocked(s);
  }
  if (!safeRoot(rootDir)) return false;

  const QByteArray dirTag = bucketHashForNormalizedKey(dirKey).toLatin1();
  QSet<QString> legacyCandidates;
  QDir root(rootDir);
  const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QFileInfo& sub : subdirs) {
    const QString bucket = sub.fileName();
    if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
    const BucketMeta meta = readBucketMeta(sub.absoluteFilePath());
    if (meta.exists) {
      if (meta.ancestors.contains(dirTag) && bucketHasValidRevision(sub.absoluteFilePath())) return true;
    } else if (bucketHasValidRevision(sub.absoluteFilePath())) {
      legacyCandidates.insert(bucket);
    }
  }
  if (legacyCandidates.isEmpty()) return false;
  return !collectMatchingLegacyBuckets(path, dirKey, std::move(legacyCandidates), true).isEmpty();
}

QStringList legacyBucketsForDirectory(const QString& dirPath) {
  if (dirPath.trimmed().isEmpty()) return {};
  const QFileInfo dirInfo(QDir::cleanPath(dirPath));
  if (dirInfo.isSymLink() || dirInfo.isJunction() || !dirInfo.exists() || !dirInfo.isDir()) return {};
  const QString dirKey = normalizedDirKey(dirPath);
  if (dirKey.isEmpty()) return {};

  QString rootDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesLocked(s);
    rootDir = effectiveRootLocked(s);
  }
  if (!safeRoot(rootDir)) return {};

  QSet<QString> legacyCandidates;
  QDir root(rootDir);
  const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QFileInfo& sub : subdirs) {
    const QString bucket = sub.fileName();
    if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
    if (!readBucketMeta(sub.absoluteFilePath()).exists && bucketHasValidRevision(sub.absoluteFilePath())) {
      legacyCandidates.insert(bucket);
    }
  }
  if (legacyCandidates.isEmpty()) return {};
  return collectMatchingLegacyBuckets(dirPath, dirKey, std::move(legacyCandidates), false);
}

bool clearAll() {
  QMutexLocker mutation(&state().mutationMutex);
  QList<std::shared_ptr<WriteTask>> cancelled;
  bool ok = true;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelAllQueuedAndWaitLocked(s, cancelled);
    s.buckets.clear();
    s.writesSinceGlobalPrune = 0;
    s.bytesSinceGlobalPrune = 0;
    const QString rootDir = effectiveRootLocked(s);
    const QFileInfo rootInfo(QDir::cleanPath(rootDir));
    if (rootInfo.isSymLink() || rootInfo.isJunction()) {
      ok = false;
    } else if (rootInfo.exists() && rootInfo.isDir()) {
      QDir root(rootDir);
      const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
      for (const QFileInfo& sub : subdirs) {
        const QString bucket = sub.fileName();
        if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
        if (!clearBucketDir(rootDir, bucket)) ok = false;
      }
    }
  }
  deliverTaskCallbacks(cancelled, RecordStatus::Failed);
  return ok;
}

bool rekey(const QString& oldPath, const QString& newPath) {
  QMutexLocker mutation(&state().mutationMutex);
  const QString newKey = normalizedForKey(newPath);
  const QString oldBucket = bucketHashForNormalizedKey(normalizedForKey(oldPath));
  const QString newBucket = bucketHashForNormalizedKey(newKey);
  if (oldBucket.isEmpty() || newBucket.isEmpty()) return false;
  QMutexLocker lock(&state().mutex);
  StoreState& s = state();
  waitPendingWritesForBucketLocked(s, oldBucket);
  if (newBucket != oldBucket) waitPendingWritesForBucketLocked(s, newBucket);
  const QString rootDir = effectiveRootLocked(s);
  if (!safeBucket(rootDir, oldBucket) || !safeBucket(rootDir, newBucket)) return false;
  if (!QDir(QDir(rootDir).filePath(oldBucket)).exists()) {
    s.buckets.remove(oldBucket);
    return true;
  }
  const Limits limits = effectiveLimitsLocked(s);
  const BackgroundPrunePause paused = pauseBackgroundPruneLocked(s);
  const bool ok = rekeyBucketLocked(s, rootDir, limits, oldBucket, newBucket, newKey);
  resumeBackgroundPruneLocked(s, paused, rootDir, limits);
  return ok;
}

int clearForDirectory(const QString& dirPath, const QStringList& legacyBuckets) {
  QMutexLocker mutation(&state().mutationMutex);
  const QFileInfo dirInfo(QDir::cleanPath(dirPath));
  if (dirInfo.isSymLink() || dirInfo.isJunction()) return 0;
  const QString dirKey = normalizedDirKey(dirPath);
  if (dirKey.isEmpty() && legacyBuckets.isEmpty()) return 0;

  QSet<QString> toClear;
  for (const QString& bucket : legacyBuckets) {
    if (isValidBucketName(bucket)) toClear.insert(bucket);
  }

  QList<std::shared_ptr<WriteTask>> cancelled;
  auto cancelMatchingWritesLocked = [&](StoreState& s) {
    for (qsizetype i = s.writeQueue.size() - 1; i >= 0; --i) {
      const auto& t = s.writeQueue.at(i);
      if (isNormalizedKeyUnderDir(t->normalizedKey, dirKey) || toClear.contains(t->bucket)) {
        auto removed = s.writeQueue.takeAt(i);
        s.pendingWriteBytes = qMax<qint64>(0, s.pendingWriteBytes - removed->approxBytes);
        cancelled.push_back(std::move(removed));
      }
    }
    s.bgStateChanged.wakeAll();
    while (s.activeWrite &&
           (isNormalizedKeyUnderDir(s.activeWrite->normalizedKey, dirKey) || toClear.contains(s.activeWrite->bucket))) {
      s.bgStateChanged.wait(&s.mutex);
    }
  };

  QString rootDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelMatchingWritesLocked(s);
    rootDir = effectiveRootLocked(s);
  }
  if (!safeRoot(rootDir)) {
    deliverTaskCallbacks(cancelled, RecordStatus::Failed);
    return 0;
  }

  const bool scanLiveLegacy = legacyBuckets.isEmpty() && !dirKey.isEmpty() && dirInfo.exists() && dirInfo.isDir();
  QSet<QString> legacyCandidates;
  if (!dirKey.isEmpty()) {
    const QByteArray tag = bucketHashForNormalizedKey(dirKey).toLatin1();
    QDir root(rootDir);
    const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo& sub : subdirs) {
      const QString bucket = sub.fileName();
      if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
      const BucketMeta meta = readBucketMeta(sub.absoluteFilePath());
      if (meta.exists) {
        if (meta.ancestors.contains(tag)) toClear.insert(bucket);
      } else if (scanLiveLegacy && bucketHasValidRevision(sub.absoluteFilePath())) {
        legacyCandidates.insert(bucket);
      }
    }
  }
  if (!legacyCandidates.isEmpty()) {
    const QStringList matched = collectMatchingLegacyBuckets(dirPath, dirKey, std::move(legacyCandidates), false);
    for (const QString& bucket : matched) toClear.insert(bucket);
  }
  if (toClear.isEmpty()) {
    deliverTaskCallbacks(cancelled, RecordStatus::Failed);
    return 0;
  }

  int cleared = 0;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelMatchingWritesLocked(s);
    if (effectiveRootLocked(s) == rootDir) {
      const Limits limits = effectiveLimitsLocked(s);
      const BackgroundPrunePause paused = pauseBackgroundPruneLocked(s);
      for (const QString& bucket : toClear) {
        if (!QDir(QDir(rootDir).filePath(bucket)).exists()) continue;
        s.buckets.remove(bucket);
        if (clearBucketDir(rootDir, bucket)) ++cleared;
      }
      resumeBackgroundPruneLocked(s, paused, rootDir, limits);
    }
  }
  deliverTaskCallbacks(cancelled, RecordStatus::Failed);
  return cleared;
}

int rekeyForDirectory(const QString& oldDir, const QString& newDir) {
  QMutexLocker mutation(&state().mutationMutex);
  const QFileInfo oldDirInfo(QDir::cleanPath(oldDir));
  const QFileInfo newDirInfo(QDir::cleanPath(newDir));
  if (oldDirInfo.isSymLink() || oldDirInfo.isJunction() || newDirInfo.isSymLink() || newDirInfo.isJunction() ||
      !newDirInfo.exists() || !newDirInfo.isDir()) {
    return 0;
  }
  const QString oldDirKey = normalizedDirKey(oldDir);
  const QString newDirKey = normalizedDirKey(newDir);
  if (oldDirKey.isEmpty() || newDirKey.isEmpty() || oldDirKey == newDirKey) return 0;

  QString rootDir;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    waitPendingWritesLocked(s);
    rootDir = effectiveRootLocked(s);
  }
  if (!safeRoot(rootDir)) return 0;

  const QByteArray tag = bucketHashForNormalizedKey(oldDirKey).toLatin1();
  QSet<QByteArray> branches;
  QSet<QString> matches;
  QSet<QString> legacyCandidates;
  QDir root(rootDir);
  const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QFileInfo& sub : subdirs) {
    const QString bucket = sub.fileName();
    if (!isValidBucketName(bucket) || sub.isSymLink() || sub.isJunction()) continue;
    const BucketMeta meta = readBucketMeta(sub.absoluteFilePath());
    if (meta.exists) {
      if (!meta.ancestors.contains(tag)) continue;
      matches.insert(bucket);
      for (const QByteArray& ancestor : meta.ancestors) branches.insert(ancestor);
    } else if (bucketHasValidRevision(sub.absoluteFilePath())) {
      legacyCandidates.insert(bucket);
    }
  }
  if (matches.isEmpty() && legacyCandidates.isEmpty()) return 0;

  struct PendingRekey {
    QString oldBucket;
    QString newBucket;
    QString newKey;
  };
  QVector<PendingRekey> toMove;
  QVector<WalkDir> pending;
  pending.push_back({newDirInfo.absoluteFilePath(), QString()});
  while (!pending.isEmpty() && (!matches.isEmpty() || !legacyCandidates.isEmpty())) {
    const WalkDir cur = pending.takeLast();
    const QFileInfoList children = QDir(cur.absPath).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden, QDir::NoSort);
    for (const QFileInfo& child : children) {
      if (child.isSymLink() || child.isJunction()) continue;
      QString name = child.fileName();
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
      name = name.toCaseFolded();
#endif
      const QString rel = cur.relPrefix.isEmpty() ? name : (cur.relPrefix + QLatin1Char('/') + name);
      const QString oldBucket = bucketHashForNormalizedKey(joinNormalizedKey(oldDirKey, rel));
      if (child.isDir()) {
        if (!legacyCandidates.isEmpty() || branches.contains(oldBucket.toLatin1())) {
          pending.push_back({child.absoluteFilePath(), rel});
        }
      } else {
        const bool hitMeta = matches.remove(oldBucket);
        const bool hitLegacy = !hitMeta && legacyCandidates.remove(oldBucket);
        if (hitMeta || hitLegacy) {
          const QString key = joinNormalizedKey(newDirKey, rel);
          toMove.push_back({oldBucket, bucketHashForNormalizedKey(key), key});
          if (matches.isEmpty() && legacyCandidates.isEmpty()) break;
        }
      }
    }
  }
  if (toMove.isEmpty()) return 0;

  QMutexLocker lock(&state().mutex);
  StoreState& s = state();
  waitPendingWritesLocked(s);
  if (effectiveRootLocked(s) != rootDir) return 0;
  const Limits limits = effectiveLimitsLocked(s);
  const BackgroundPrunePause paused = pauseBackgroundPruneLocked(s);
  int moved = 0;
  for (const PendingRekey& item : toMove) {
    if (!QDir(QDir(rootDir).filePath(item.oldBucket)).exists()) continue;
    if (rekeyBucketLocked(s, rootDir, limits, item.oldBucket, item.newBucket, item.newKey)) ++moved;
  }
  resumeBackgroundPruneLocked(s, paused, rootDir, limits);
  return moved;
}

DiffResult computeDiff(const QString& before, const QString& after) {
  DiffResult result;
  if (before == after) {
    result.identical = true;
    const bool oversized = before.size() > kMaxDiffInputChars;
    const QString view = oversized ? before.left(kMaxDiffInputChars / 4) : before;
    const SplitLinesResult split = splitLinesBounded(view, kMaxOutputLines);
    result.lines.reserve(split.lines.size() + (oversized || split.capped ? 1 : 0));
    for (int i = 0; i < static_cast<int>(split.lines.size()); ++i) {
      result.lines.push_back({DiffLine::Kind::Context, i + 1, i + 1, split.lines.at(i)});
    }
    if (oversized || split.capped) {
      result.truncated = true;
      result.lines.push_back({DiffLine::Kind::Context, 0, 0, QStringLiteral("...")});
    }
    return result;
  }

  // Oversized input hard guard: avoid splitting multi-megabyte payloads in full.
  if (before.size() > kMaxDiffInputChars || after.size() > kMaxDiffInputChars) {
    const SplitLinesResult aSample = splitLinesBounded(before.left(kMaxDiffInputChars / 4), kMaxOutputLines);
    const SplitLinesResult bSample = splitLinesBounded(after.left(kMaxDiffInputChars / 4), kMaxOutputLines);
    int prefix = 0;
    const int minSample = static_cast<int>(qMin(aSample.lines.size(), bSample.lines.size()));
    const int safePrefixLimit = qMax(0, minSample - 1);
    while (prefix < safePrefixLimit && aSample.lines.at(prefix) == bSample.lines.at(prefix)) ++prefix;
    const int totalA = countLinesFast(before);
    const int totalB = countLinesFast(after);
    buildDegradedRange(aSample.lines, prefix, qMax(0, static_cast<int>(aSample.lines.size()) - prefix), bSample.lines,
                       qMax(0, static_cast<int>(bSample.lines.size()) - prefix), 0, result);
    result.removed = qMax(0, totalA - prefix);
    result.added = qMax(0, totalB - prefix);
    return result;
  }

  const SplitLinesResult aSplit = splitLinesBounded(before, kMaxSplitLines);
  const SplitLinesResult bSplit = splitLinesBounded(after, kMaxSplitLines);

  // Guard against newline-dense texts (e.g. hundreds of thousands of short/empty lines).
  if (aSplit.capped || bSplit.capped) {
    int prefix = 0;
    const int minSample = static_cast<int>(qMin(aSplit.lines.size(), bSplit.lines.size()));
    const int safePrefixLimit = qMax(0, minSample - 1);
    while (prefix < safePrefixLimit && aSplit.lines.at(prefix) == bSplit.lines.at(prefix)) ++prefix;
    const int totalA = countLinesFast(before);
    const int totalB = countLinesFast(after);
    buildDegradedRange(aSplit.lines, prefix, qMax(0, static_cast<int>(aSplit.lines.size()) - prefix), bSplit.lines,
                       qMax(0, static_cast<int>(bSplit.lines.size()) - prefix), 0, result);
    result.removed = qMax(0, totalA - prefix);
    result.added = qMax(0, totalB - prefix);
    return result;
  }

  const QVector<QString>& a = aSplit.lines;
  const QVector<QString>& b = bSplit.lines;

  int prefix = 0;
  const int minLen = static_cast<int>(qMin(a.size(), b.size()));
  while (prefix < minLen && a.at(prefix) == b.at(prefix)) ++prefix;

  int suffix = 0;
  const int maxSuffix = minLen - prefix;
  while (suffix < maxSuffix && a.at(a.size() - 1 - suffix) == b.at(b.size() - 1 - suffix)) ++suffix;

  const int aMidLen = static_cast<int>(a.size()) - prefix - suffix;
  const int bMidLen = static_cast<int>(b.size()) - prefix - suffix;

  if (aMidLen == 0 && bMidLen == 0) {
    result.lineEndingOnly = true;
    result.lines.reserve(a.size());
    for (int i = 0; i < static_cast<int>(a.size()); ++i) {
      result.lines.push_back({DiffLine::Kind::Context, i + 1, i + 1, a.at(i)});
    }
    capOrFoldDiffLines(result);
    return result;
  }

  QVector<DiffLine> middle;
  const bool withinSpan = (aMidLen + bMidLen) <= kMaxDiffSpan;
  if (!withinSpan || !myersBounded(a, prefix, aMidLen, b, prefix, bMidLen, kMaxMyersDistance, middle)) {
    buildDegradedRange(a, prefix, aMidLen, b, bMidLen, suffix, result);
    return result;
  }

  result.lines.reserve(prefix + static_cast<int>(middle.size()) + suffix);
  for (int i = 0; i < prefix; ++i) {
    result.lines.push_back({DiffLine::Kind::Context, i + 1, i + 1, a.at(i)});
  }
  for (DiffLine& line : middle) {
    if (line.kind == DiffLine::Kind::Added) ++result.added;
    else if (line.kind == DiffLine::Kind::Removed) ++result.removed;
    result.lines.push_back(std::move(line));
  }
  const int aSufStart = static_cast<int>(a.size()) - suffix;
  const int bSufStart = static_cast<int>(b.size()) - suffix;
  for (int i = 0; i < suffix; ++i) {
    result.lines.push_back({DiffLine::Kind::Context, aSufStart + i + 1, bSufStart + i + 1, a.at(aSufStart + i)});
  }

  capOrFoldDiffLines(result);
  return result;
}

std::optional<QString> browse(QWidget* parent, const QString& path, const QString& current,
                              std::optional<QString> lastSaved) {
  HistoryDialog dialog(parent, path, current, std::move(lastSaved));
  if (dialog.exec() == QDialog::Accepted) return dialog.restoredContent();
  return std::nullopt;
}

void showDiff(QWidget* parent, const QString& before, const QString& after) {
  DiffDialog dialog(parent, before, after);
  dialog.exec();
}

void setRootOverrideForTesting(const QString& directory) {
  QMutexLocker mutation(&state().mutationMutex);
  QList<std::shared_ptr<WriteTask>> cancelled;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelAllQueuedAndWaitLocked(s, cancelled);
    s.rootOverride = directory;
    s.buckets.clear();
    s.writesSinceGlobalPrune = 0;
    s.bytesSinceGlobalPrune = 0;
  }
  deliverTaskCallbacks(cancelled, RecordStatus::Failed);
}

void setLimitsForTesting(std::optional<Limits> limits) {
  QMutexLocker mutation(&state().mutationMutex);
  QList<std::shared_ptr<WriteTask>> cancelled;
  {
    QMutexLocker lock(&state().mutex);
    StoreState& s = state();
    cancelAllQueuedAndWaitLocked(s, cancelled);
    s.limitsOverride = limits;
    s.buckets.clear();
    s.writesSinceGlobalPrune = 0;
    s.bytesSinceGlobalPrune = 0;
  }
  deliverTaskCallbacks(cancelled, RecordStatus::Failed);
}

void setSaveTargetPickerForTesting(std::function<QString(QWidget* parent, const QString& suggestedPath)> picker) {
  QMutexLocker lock(&state().mutex);
  state().saveTargetPicker = std::move(picker);
}

}  // namespace revisions
