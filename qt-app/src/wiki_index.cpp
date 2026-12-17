#include "wiki_index.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMutex>
#include <QRegularExpression>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <tuple>
#include <utility>

#if defined(Q_OS_MACOS)
#include <unistd.h>
#endif

#include "bridge.h"

namespace {

QString stripExtension(const QString& name) {
  for (const QLatin1String extension : {QLatin1String(".markdown"), QLatin1String(".md")}) {
    if (name.endsWith(extension, Qt::CaseInsensitive)) return name.left(name.size() - extension.size());
  }
  return name;
}

bool hasMarkdownExtension(const QString& name) {
  return name.endsWith(QLatin1String(".md"), Qt::CaseInsensitive) ||
         name.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive);
}

QString folderOf(const QString& path) {
  const int slash = path.lastIndexOf(QLatin1Char('/'));
  return slash > 0 ? path.left(slash) : QString();
}

// Lower is better; -1 when `query` does not match `text` at all. A prefix
// beats a match inside the name, which beats the letters in order with gaps.
int fuzzyScore(const QString& text, const QString& query) {
  if (query.isEmpty()) return 0;
  const int at = text.indexOf(query);
  if (at == 0) return 0;
  if (at > 0) {
    const QChar before = text.at(at - 1);
    return before.isSpace() || before == QLatin1Char('-') || before == QLatin1Char('_') ||
                   before == QLatin1Char('/') ? 1 : 2;
  }
  int position = 0, gaps = 0, last = -1;
  for (const QChar c : query) {
    const int found = text.indexOf(c, position);
    if (found < 0) return -1;
    if (last >= 0 && found != last + 1) ++gaps;
    last = found;
    position = found + 1;
  }
  return 10 + gaps;
}

// A name or path in the one form the index keeps. On macOS that is composed
// (NFC): APFS keeps a name in the form it was written in, Qt writes names
// decomposed (NFD) and HFS+ forces NFD, so the file system gives back
// decomposed names, while QFile::decodeName, the file dialogs and typed text
// give them composed. Both spellings open the same file there. This assumes
// local APFS or HFS+ volumes, as QFile::decodeName does; volumes that do not
// normalize (NFS, some FUSE file systems) are the exception. Linux and
// Windows tell the two spellings apart, so they are kept as written.
QString composedName(QString text) {
#if defined(Q_OS_MACOS)
  return text.normalized(QString::NormalizationForm_C);
#else
  return text;
#endif
}

}  // namespace

WikiIndex::WikiIndex(QObject* parent) : QObject(parent) {}

// The worker owns copies of everything it reads; it ends on its own, and its
// result is dropped once the index is gone (the continuation's context).
// Cancelling makes it stop listing and reading early.
WikiIndex::~WikiIndex() { cancelScan(); }

void WikiIndex::cancelScan() {
  if (cancel_) cancel_->store(true);
  cancel_.reset();
}

QString WikiIndex::normalizedPath(QString path) {
  if (path.startsWith(QLatin1String("\\\\?\\UNC\\"))) path = QStringLiteral("\\\\") + path.mid(8);
  else if (path.startsWith(QLatin1String("\\\\?\\"))) path = path.mid(4);
  if (path.isEmpty()) return {};
  // Composed on macOS, whichever spelling reached here (the core's listing
  // and canonical paths report the stored, decomposed one): root, note paths,
  // keys and every caller's path then agree.
  return QDir::cleanPath(QDir::fromNativeSeparators(composedName(std::move(path))));
}

bool WikiIndex::caseSensitiveAt(const QString& path) {
#if defined(Q_OS_WIN)
  Q_UNUSED(path);
  return false;
#elif defined(Q_OS_MACOS)
  // Asked of the volume, through the nearest folder that exists: APFS and HFS+
  // are usually case-insensitive, but either can be formatted case-sensitive.
  QString folder = normalizedPath(path);
  while (!folder.isEmpty() && !QFileInfo(folder).isDir()) {
    const QString parent = QFileInfo(folder).path();
    if (parent == folder) break;
    folder = parent;
  }
  if (folder.isEmpty()) return false;
  static QMutex mutex;
  static QHash<QString, bool> known;
  QMutexLocker lock(&mutex);
  const auto found = known.constFind(folder);
  if (found != known.cend()) return found.value();
  const long answer = ::pathconf(QFile::encodeName(folder).constData(), _PC_CASE_SENSITIVE);
  const bool sensitive = answer == 1;
  if (known.size() > 256) known.clear();
  known.insert(folder, sensitive);
  return sensitive;
#else
  Q_UNUSED(path);
  return true;
#endif
}

QString WikiIndex::keyFor(const QString& normal, bool caseSensitive) {
  return caseSensitive ? normal : normal.toCaseFolded();
}

QString WikiIndex::pathKey(const QString& path) {
  const QString normal = normalizedPath(path);
  if (normal.isEmpty()) return {};
  return keyFor(normal, caseSensitiveAt(normal));
}

bool WikiIndex::samePath(const QString& a, const QString& b) {
  const QString left = pathKey(a);
  return !left.isEmpty() && left == pathKey(b);
}

bool WikiIndex::isWithin(const QString& path, const QString& root) {
  const QString pathKeyed = pathKey(path);
  const QString rootKeyed = pathKey(root);
  if (pathKeyed.isEmpty() || rootKeyed.isEmpty()) return false;
  if (pathKeyed == rootKeyed) return true;
  const QString prefix = rootKeyed.endsWith(QLatin1Char('/')) ? rootKeyed : rootKeyed + QLatin1Char('/');
  return pathKeyed.startsWith(prefix);
}

QString WikiIndex::headingSlug(const QString& text) {
  // The outline's rule (MainWindow::refreshOutline), so [[note#slug]] finds
  // the heading the same way the outline names it.
  QString id = text.normalized(QString::NormalizationForm_KC).toLower().trimmed();
  static const QRegularExpression kept(QStringLiteral("[^\\p{L}\\p{N}\\s_-]"));
  static const QRegularExpression spaces(QStringLiteral("\\s+"));
  static const QRegularExpression dashes(QStringLiteral("-+"));
  id.remove(kept);
  id.replace(spaces, QStringLiteral("-"));
  id.replace(dashes, QStringLiteral("-"));
  if (id.startsWith(QLatin1Char('-'))) id.remove(0, 1);
  if (id.endsWith(QLatin1Char('-'))) id.chop(1);
  return id.isEmpty() ? QStringLiteral("heading") : id;
}

QString WikiIndex::noteName(const QString& path) {
  const QString normal = normalizedPath(path);
  return stripExtension(normal.mid(normal.lastIndexOf(QLatin1Char('/')) + 1));
}

QPair<QString, QString> WikiIndex::splitLabel(const QString& label) {
  const int hash = label.indexOf(QLatin1Char('#'));
  if (hash < 0) return {label.trimmed(), QString()};
  return {label.left(hash).trimmed(), label.mid(hash + 1).trimmed()};
}

QVector<WikiLinkRef> WikiIndex::linksFrom(const QJsonObject& scan) {
  QVector<WikiLinkRef> links;
  const QJsonArray values = scan.value(QStringLiteral("links")).toArray();
  links.reserve(values.size());
  for (const auto& value : values) {
    const QJsonObject item = value.toObject();
    WikiLinkRef link;
    link.id = item.value(QStringLiteral("id")).toInteger(-1);
    link.line = item.value(QStringLiteral("line")).toInt();
    link.column = item.value(QStringLiteral("column")).toInt();
    link.note = item.value(QStringLiteral("note")).toString();
    link.heading = item.value(QStringLiteral("heading")).toString();
    link.alias = item.value(QStringLiteral("alias")).toString();
    link.display = item.value(QStringLiteral("display")).toString();
    link.context = item.value(QStringLiteral("context")).toString();
    link.contextStart = item.value(QStringLiteral("contextStart")).toInt();
    link.contextLength = item.value(QStringLiteral("contextLength")).toInt();
    links.append(link);
  }
  return links;
}

// Inside the open folder: its volume's rule. Elsewhere: the path's own.
QString WikiIndex::key(const QString& path) const {
  const QString normal = normalizedPath(path);
  if (normal.isEmpty()) return {};
  if (!rootPrefix_.isEmpty() && keyFor(normal, caseSensitive_).startsWith(rootPrefix_))
    return keyFor(normal, caseSensitive_);
  return pathKey(normal);
}

QString WikiIndex::relative(const QString& keyedPath) const {
  if (!rootPrefix_.isEmpty() && keyedPath.startsWith(rootPrefix_)) return keyedPath.mid(rootPrefix_.size());
  return keyedPath;
}

QString WikiIndex::inside(const QString& normal) const {
  if (rootPrefix_.isEmpty() || !keyFor(normal, caseSensitive_).startsWith(rootPrefix_)) return {};
  // The unfolded root's length: case folding can change it (ß -> ss).
  return normal.mid(root_.endsWith(QLatin1Char('/')) ? root_.size() : root_.size() + 1);
}

void WikiIndex::setRootPath(const QString& normal) {
  root_ = normal;
  caseSensitive_ = normal.isEmpty() ? true : caseSensitiveAt(normal);
  rootKey_ = normal.isEmpty() ? QString() : keyFor(normal, caseSensitive_);
  rootPrefix_ = rootKey_.isEmpty() || rootKey_.endsWith(QLatin1Char('/')) ? rootKey_ : rootKey_ + QLatin1Char('/');
}

bool WikiIndex::contains(const QString& path) const { return notes_.contains(key(path)); }

bool WikiIndex::isInside(const QString& path) const {
  return !rootPrefix_.isEmpty() && key(path).startsWith(rootPrefix_);
}

const WikiNote* WikiIndex::note(const QString& path) const {
  const auto found = notes_.constFind(key(path));
  return found == notes_.cend() ? nullptr : &found.value();
}

QStringList WikiIndex::paths() const {
  QStringList result;
  for (const WikiNote& note : notes_) result << note.path;
  result.sort();
  return result;
}

QStringList WikiIndex::headings(const QString& path) const {
  const WikiNote* found = note(path);
  if (!found) return {};
  // Read when asked ([[note# completion), not for every note while indexing;
  // the last note's stay until it changes. Failed reads are never cached.
  const QString k = key(found->path);
  if (headingsCache_.key != k || headingsCache_.modifiedAt != found->modifiedAt ||
      headingsCache_.size != found->size) {
    const QJsonObject read = bridge::wikiHeadings(found->path);
    if (!read.value(QStringLiteral("ok")).toBool()) return {};
    QStringList headings;
    for (const auto& heading : read.value(QStringLiteral("headings")).toArray()) headings << heading.toString();
    headingsCache_ = {k, found->modifiedAt, found->size, headings};
  }
  return headingsCache_.headings;
}

void WikiIndex::put(WikiNote note) {
  const QString k = key(note.path);
  drop(k);
  if (headingsCache_.key == k) headingsCache_ = HeadingsCache();
  byName_[note.name.toCaseFolded()].append(k);
  notes_.insert(k, std::move(note));
  ++revision_;
}

void WikiIndex::touch(const QString& keyed) {
  if (building_ && !keyed.isEmpty()) touchedDuringScan_.insert(keyed);
}

void WikiIndex::drop(const QString& keyed) {
  if (headingsCache_.key == keyed) headingsCache_ = HeadingsCache();
  const auto found = notes_.find(keyed);
  if (found == notes_.end()) return;
  const QString name = found->name.toCaseFolded();
  auto names = byName_.find(name);
  if (names != byName_.end()) {
    names->removeAll(keyed);
    if (names->isEmpty()) byName_.erase(names);
  }
  notes_.erase(found);
  ++revision_;
}

QString WikiIndex::resolve(const QString& note, const QString& fromPath) const {
  // Note names come from normalized paths: the link is read in their form.
  QString written = composedName(note.trimmed());
  written.replace(QLatin1Char('\\'), QLatin1Char('/'));
  while (written.startsWith(QLatin1String("./"))) written.remove(0, 2);
  while (written.startsWith(QLatin1Char('/'))) written.remove(0, 1);
  const bool withExtension = hasMarkdownExtension(written);
  const QString extension = withExtension ? written.mid(written.lastIndexOf(QLatin1Char('.'))).toCaseFolded() : QString();
  const QString wanted = stripExtension(written).toCaseFolded();
  if (wanted.isEmpty()) return {};
  const int slash = wanted.lastIndexOf(QLatin1Char('/'));
  const QStringList keys = byName_.value(wanted.mid(slash + 1));
  if (keys.isEmpty()) return {};
  const QString fromFolder = folderOf(key(fromPath));
  QString best;
  // A file with the extension the link names comes first; then the folder,
  // depth, length and folded path; then a spelling matching exactly and the
  // exact path, so the result never depends on listing order.
  std::tuple<bool, bool, int, int, QString, bool, QString> bestRank;
  for (const QString& k : keys) {
    const QString& foundPath = notes_.constFind(k)->path;
    const QString exact = inside(foundPath).isEmpty() ? foundPath : inside(foundPath);
    const QString rel = stripExtension(relative(k)).toCaseFolded();
    if (slash >= 0 && rel != wanted && !rel.endsWith(QLatin1Char('/') + wanted)) continue;
    const bool otherExtension = withExtension && !exact.toCaseFolded().endsWith(extension);
    const QString exactStem = stripExtension(exact);
    const bool spelled = exact == written || exact.endsWith(QLatin1Char('/') + written) || exactStem == written ||
                         exactStem.endsWith(QLatin1Char('/') + written);
    const auto rank = std::make_tuple(otherExtension, folderOf(k) != fromFolder, int(rel.count(QLatin1Char('/'))),
                                      int(rel.size()), rel, !spelled, exact);
    if (best.isEmpty() || rank < bestRank) {
      best = k;
      bestRank = rank;
    }
  }
  return best.isEmpty() ? QString() : notes_.value(best).path;
}

QString WikiIndex::targetFor(const QString& path, const QString& fromPath) const {
  const QString k = key(path);
  const WikiNote* found = note(path);
  const QString name = found ? found->name : noteName(path);
  if (key(resolve(name, fromPath)) == k) return name;
  const QString normal = normalizedPath(found ? found->path : path);
  const QString rel = inside(normal);
  if (rel.isEmpty()) return name;
  const QString stem = stripExtension(rel);
  if (key(resolve(stem, fromPath)) == k) return stem;
  // a.md beside a.markdown (or Note.md beside note.md): only the whole path
  // with its extension still tells them apart.
  return rel;
}

QVector<WikiBacklink> WikiIndex::backlinks(const QString& path) const {
  QVector<WikiBacklink> result;
  const QString target = key(path);
  if (target.isEmpty()) return result;
  const WikiNote* targetNote = note(path);
  const QString targetName = (targetNote ? targetNote->name : noteName(path)).toCaseFolded();
  for (auto it = notes_.cbegin(); it != notes_.cend(); ++it) {
    if (it.key() == target) continue;
    // Most links name another note: check the name before resolving.
    for (const WikiLinkRef& link : it->links) {
      if (link.note.isEmpty()) continue;
      QString written = composedName(link.note.trimmed());
      written.replace(QLatin1Char('\\'), QLatin1Char('/'));
      if (stripExtension(written.mid(written.lastIndexOf(QLatin1Char('/')) + 1)).toCaseFolded() != targetName) continue;
      if (key(resolve(link.note, it->path)) == target) result.append({it->path, it->name, link});
    }
  }
  std::sort(result.begin(), result.end(), [](const WikiBacklink& a, const WikiBacklink& b) {
    const int byName = QString::localeAwareCompare(a.name, b.name);
    if (byName != 0) return byName < 0;
    if (a.path != b.path) return a.path < b.path;
    return a.link.line < b.link.line;
  });
  return result;
}

QVector<WikiCandidate> WikiIndex::completions(const QString& query, const QString& fromPath, int limit) const {
  QString wanted = composedName(query.trimmed()).toCaseFolded();
  wanted.replace(QLatin1Char('\\'), QLatin1Char('/'));
  const bool byPath = wanted.contains(QLatin1Char('/'));
  const QString fromKey = key(fromPath);
  const QString fromFolder = folderOf(fromKey);
  struct Ranked {
    int score;
    bool otherFolder;
    int length;
    QString name;
    QString k;
  };
  QVector<Ranked> ranked;
  for (auto it = notes_.cbegin(); it != notes_.cend(); ++it) {
    if (it.key() == fromKey) continue;
    const QString text = byPath ? stripExtension(relative(it.key())).toCaseFolded() : it->name.toCaseFolded();
    const int score = fuzzyScore(text, wanted);
    if (score < 0) continue;
    ranked.append({score, folderOf(it.key()) != fromFolder, int(it->name.size()), it->name, it.key()});
  }
  std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
    return std::tie(a.score, a.otherFolder, a.length, a.name, a.k) <
           std::tie(b.score, b.otherFolder, b.length, b.name, b.k);
  });
  QVector<WikiCandidate> result;
  for (const Ranked& item : ranked) {
    if (result.size() >= limit) break;
    const WikiNote& found = notes_[item.k];
    const QString normal = normalizedPath(found.path);
    QString folder = folderOf(inside(normal));
    result.append({found.name, found.path, folder, targetFor(found.path, fromPath)});
  }
  return result;
}

WikiNote WikiIndex::readNote(const QString& path) {
  WikiNote note;
  const QJsonObject read = bridge::wikiRead(path);
  if (!read.value(QStringLiteral("ok")).toBool()) return note;
  note.path = normalizedPath(read.value(QStringLiteral("path")).toString(path));
  note.name = noteName(note.path);
  note.modifiedAt = read.value(QStringLiteral("modifiedAt")).toDouble();
  note.size = qint64(read.value(QStringLiteral("size")).toDouble(-1));
  note.links = linksFrom(read);
  return note;
}

WikiIndex::Scan WikiIndex::scanFolder(quint64 generation, const QString& root, bool caseSensitive,
                                      QHash<QString, QPair<double, qint64>> known,
                                      std::shared_ptr<std::atomic_bool> cancel) {
  Scan scan;
  scan.generation = generation;
  scan.full = known.isEmpty();
  const auto cancelled = [&cancel] { return cancel && cancel->load(); };
  if (cancelled()) return scan;
  const QJsonObject listing = bridge::wikiList(root);
  if (cancelled()) return scan;
  if (!listing.value(QStringLiteral("ok")).toBool()) {
    // The folder is gone: everything that was in it is too.
    scan.root = normalizedPath(root);
    scan.removed = known.keys();
    return scan;
  }
  scan.root = normalizedPath(listing.value(QStringLiteral("root")).toString(root));
  scan.truncated = listing.value(QStringLiteral("truncated")).toBool();
  for (const auto& value : listing.value(QStringLiteral("files")).toArray()) {
    // A newer folder or a closed window: what is left is not wanted.
    if (cancelled()) return scan;
    const QJsonObject file = value.toObject();
    const QString path = normalizedPath(file.value(QStringLiteral("path")).toString());
    const double modified = file.value(QStringLiteral("modifiedAt")).toDouble();
    const qint64 size = qint64(file.value(QStringLiteral("size")).toDouble(-1));
    const QString k = keyFor(path, caseSensitive);
    const auto previous = known.constFind(k);
    if (previous != known.cend()) {
      const bool same = previous->first == modified && previous->second == size;
      known.erase(previous);
      if (same) continue;
    }
    WikiNote note = readNote(path);
    if (!note.path.isEmpty()) scan.notes.append(std::move(note));
  }
  scan.removed = known.keys();
  return scan;
}

void WikiIndex::setRoot(const QString& root) {
  QString normal = normalizedPath(root);
  if (!normal.isEmpty()) {
    // Match the core's canonical form immediately, before the first scan
    // finishes, so symlinks / junctions / 8.3 short paths agree with isInside().
    const QString canonical = normalizedPath(QFileInfo(normal).canonicalFilePath());
    if (!canonical.isEmpty()) normal = canonical;
  }
  if (normal == root_ && (ready_ || building_)) return;
  // The old folder's scan stops; its result is dropped by generation anyway.
  cancelScan();
  setRootPath(normal);
  ++generation_;
  ++revision_;
  notes_.clear();
  byName_.clear();
  headingsCache_ = HeadingsCache();
  touchedDuringScan_.clear();
  ready_ = false;
  truncated_ = false;
  refreshQueued_ = false;
  emit changed();
  if (root_.isEmpty()) return;
  start(true);
}

void WikiIndex::start(bool full) {
  if (root_.isEmpty()) return;
  if (building_) {
    refreshQueued_ = true;
    return;
  }
  QHash<QString, QPair<double, qint64>> known;
  if (!full) {
    for (auto it = notes_.cbegin(); it != notes_.cend(); ++it) known.insert(it.key(), {it->modifiedAt, it->size});
    // An empty folder has nothing to compare: list it as a first build.
  }
  building_ = true;
  touchedDuringScan_.clear();
  const quint64 generation = generation_;
  const QString root = root_;
  const bool caseSensitive = caseSensitive_;
  if (!cancel_) cancel_ = std::make_shared<std::atomic_bool>(false);
  std::shared_ptr<std::atomic_bool> cancel = cancel_;
  // A continuation rather than a QFutureWatcher: no helper object stays
  // parented to the window between scans.
  QtConcurrent::run([generation, root, caseSensitive, known, cancel] {
    return scanFolder(generation, root, caseSensitive, known, cancel);
  }).then(this, [this](const Scan& scan) { finished(scan); });
}

void WikiIndex::finished(const Scan& scan) {
  building_ = false;
  // Entries the window changed while the scan ran keep the window's version;
  // a follow-up scan compares them with the disk again.
  const QSet<QString> touched = std::exchange(touchedDuringScan_, QSet<QString>());
  if (scan.generation == generation_) {
    const quint64 before = revision_;
    const bool wasReady = ready_;
    const bool wasTruncated = truncated_;
    const QString oldRoot = root_;
    QVector<WikiNote> kept;
    if (scan.full) {
      for (const QString& k : touched)
        if (const auto found = notes_.constFind(k); found != notes_.cend()) kept.append(found.value());
      notes_.clear();
      byName_.clear();
      headingsCache_ = HeadingsCache();
    }
    // The core reports the folder with links resolved; documents opened from
    // it report the same form.
    if (!scan.root.isEmpty() && scan.root != root_) setRootPath(scan.root);
    for (const QString& gone : scan.removed)
      if (!touched.contains(gone)) drop(gone);
    for (const WikiNote& note : scan.notes)
      if (!touched.contains(key(note.path))) put(note);
    for (WikiNote& note : kept) put(std::move(note));
    truncated_ = scan.truncated;
    ready_ = true;
    if (!touched.isEmpty()) refreshQueued_ = true;
    // Any readiness, truncation or root change invalidates cached rename plans.
    if ((!wasReady || truncated_ != wasTruncated || root_ != oldRoot) && revision_ == before) ++revision_;
    // A refresh that found nothing new changes nothing anyone shows.
    if (scan.full || !wasReady || revision_ != before || truncated_ != wasTruncated || root_ != oldRoot)
      emit changed();
  }
  if (std::exchange(refreshQueued_, false) || scan.generation != generation_) start(!ready_);
}

void WikiIndex::refresh() {
  if (root_.isEmpty()) return;
  start(!ready_ && !building_);
}

void WikiIndex::copyFrom(const WikiIndex& other) {
  root_ = other.root_;
  rootKey_ = other.rootKey_;
  rootPrefix_ = other.rootPrefix_;
  caseSensitive_ = other.caseSensitive_;
  ++revision_;
  notes_ = other.notes_;
  byName_ = other.byName_;
  headingsCache_ = HeadingsCache();
  ready_ = other.ready_;
  truncated_ = other.truncated_;
}

QString WikiIndex::movedPath(const QString& path, const QVector<QPair<QString, QString>>& moves) {
  const QString normal = normalizedPath(path);
  if (normal.isEmpty()) return normal;
  const QString normalKey = pathKey(normal);
  for (const auto& move : moves) {
    const QString from = normalizedPath(move.first);
    const QString to = normalizedPath(move.second);
    const QString fromKey = pathKey(from);
    if (fromKey.isEmpty()) continue;
    if (normalKey == fromKey) return to;
    if (normalKey.startsWith(fromKey + QLatin1Char('/'))) return to + normal.mid(from.size());
  }
  return normal;
}

void WikiIndex::applyMoves(const QVector<QPair<QString, QString>>& moves) {
  QVector<WikiNote> moved;
  const QStringList keys = notes_.keys();
  for (const QString& k : keys) {
    const QString to = movedPath(notes_.value(k).path, moves);
    if (key(to) == k && to == notes_.value(k).path) continue;
    WikiNote note = notes_.value(k);
    touch(k);
    touch(key(to));
    drop(k);
    note.path = to;
    note.name = noteName(to);
    moved.append(std::move(note));
  }
  for (WikiNote& note : moved) put(std::move(note));
  if (!moved.isEmpty()) emit changed();
}

void WikiIndex::updateFile(const QString& path) {
  if (root_.isEmpty() || path.isEmpty() || !isInside(path)) return;
  WikiNote note = readNote(path);
  touch(key(path));
  if (note.path.isEmpty()) {
    drop(key(path));
  } else {
    touch(key(note.path));
    put(std::move(note));
  }
  emit changed();
}

void WikiIndex::removePath(const QString& path) {
  const QString gone = key(path);
  if (gone.isEmpty()) return;
  const QString prefix = gone + QLatin1Char('/');
  const QStringList keys = notes_.keys();
  bool removed = false;
  for (const QString& k : keys) {
    if (k == gone || k.startsWith(prefix)) {
      touch(k);
      drop(k);
      removed = true;
    }
  }
  if (removed) emit changed();
}

bool WikiIndex::waitForIdle(int timeoutMs) {
  QElapsedTimer clock;
  clock.start();
  while (building_ && clock.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return !building_;
}
