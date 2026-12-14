#include "wiki_index.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>

#include "bridge.h"

namespace {

QString stripExtension(const QString& name) {
  for (const QLatin1String extension : {QLatin1String(".markdown"), QLatin1String(".md")}) {
    if (name.endsWith(extension, Qt::CaseInsensitive)) return name.left(name.size() - extension.size());
  }
  return name;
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

}  // namespace

WikiIndex::WikiIndex(QObject* parent) : QObject(parent) {}

// The worker owns copies of everything it reads; it ends on its own, and its
// result is dropped once the index is gone (the continuation's context).
WikiIndex::~WikiIndex() = default;

QString WikiIndex::normalizedPath(QString path) {
  if (path.startsWith(QLatin1String("\\\\?\\UNC\\"))) path = QStringLiteral("\\\\") + path.mid(8);
  else if (path.startsWith(QLatin1String("\\\\?\\"))) path = path.mid(4);
  if (path.isEmpty()) return {};
  return QDir::cleanPath(QDir::fromNativeSeparators(path));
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
    link.id = item.value(QStringLiteral("id")).toInt(-1);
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

QString WikiIndex::key(const QString& path) const {
  const QString normal = normalizedPath(path);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
  return normal.toCaseFolded();
#else
  return normal;
#endif
}

QString WikiIndex::relative(const QString& keyedPath) const {
  if (!rootKey_.isEmpty() && keyedPath.startsWith(rootKey_ + QLatin1Char('/')))
    return keyedPath.mid(rootKey_.size() + 1);
  return keyedPath;
}

bool WikiIndex::contains(const QString& path) const { return notes_.contains(key(path)); }

bool WikiIndex::isInside(const QString& path) const {
  return !rootKey_.isEmpty() && key(path).startsWith(rootKey_ + QLatin1Char('/'));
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
  return found ? found->headings : QStringList();
}

void WikiIndex::put(WikiNote note) {
  const QString k = key(note.path);
  drop(k);
  byName_[note.name.toCaseFolded()].append(k);
  notes_.insert(k, std::move(note));
}

void WikiIndex::drop(const QString& keyed) {
  const auto found = notes_.find(keyed);
  if (found == notes_.end()) return;
  const QString name = found->name.toCaseFolded();
  auto names = byName_.find(name);
  if (names != byName_.end()) {
    names->removeAll(keyed);
    if (names->isEmpty()) byName_.erase(names);
  }
  notes_.erase(found);
}

QString WikiIndex::resolve(const QString& note, const QString& fromPath) const {
  QString wanted = note.trimmed();
  wanted.replace(QLatin1Char('\\'), QLatin1Char('/'));
  while (wanted.startsWith(QLatin1String("./"))) wanted.remove(0, 2);
  while (wanted.startsWith(QLatin1Char('/'))) wanted.remove(0, 1);
  wanted = stripExtension(wanted).toCaseFolded();
  if (wanted.isEmpty()) return {};
  const int slash = wanted.lastIndexOf(QLatin1Char('/'));
  const QStringList keys = byName_.value(wanted.mid(slash + 1));
  if (keys.isEmpty()) return {};
  const QString fromFolder = folderOf(key(fromPath));
  QString best;
  std::tuple<bool, int, int, QString> bestRank;
  for (const QString& k : keys) {
    const QString rel = stripExtension(relative(k)).toCaseFolded();
    if (slash >= 0 && rel != wanted && !rel.endsWith(QLatin1Char('/') + wanted)) continue;
    const auto rank = std::make_tuple(folderOf(k) != fromFolder, int(rel.count(QLatin1Char('/'))),
                                      int(rel.size()), rel);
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
  const QString rel = isInside(normal) ? stripExtension(normal.mid(root_.size() + 1)) : name;
  return rel;
}

QVector<WikiBacklink> WikiIndex::backlinks(const QString& path) const {
  QVector<WikiBacklink> result;
  const QString target = key(path);
  if (target.isEmpty()) return result;
  for (auto it = notes_.cbegin(); it != notes_.cend(); ++it) {
    if (it.key() == target) continue;
    // Most links name another note: check the name before resolving.
    for (const WikiLinkRef& link : it->links) {
      if (link.note.isEmpty()) continue;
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
  QString wanted = query.trimmed().toCaseFolded();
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
    QString folder = isInside(normal) ? folderOf(normal.mid(root_.size() + 1)) : QString();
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
  for (const auto& heading : read.value(QStringLiteral("headings")).toArray()) note.headings << heading.toString();
  return note;
}

WikiIndex::Scan WikiIndex::scanFolder(quint64 generation, const QString& root,
                                      QHash<QString, QPair<double, qint64>> known) {
  Scan scan;
  scan.generation = generation;
  scan.full = known.isEmpty();
  const QJsonObject listing = bridge::wikiList(root);
  if (!listing.value(QStringLiteral("ok")).toBool()) {
    // The folder is gone: everything that was in it is too.
    scan.root = normalizedPath(root);
    scan.removed = known.keys();
    return scan;
  }
  scan.root = normalizedPath(listing.value(QStringLiteral("root")).toString(root));
  scan.truncated = listing.value(QStringLiteral("truncated")).toBool();
  for (const auto& value : listing.value(QStringLiteral("files")).toArray()) {
    const QJsonObject file = value.toObject();
    const QString path = normalizedPath(file.value(QStringLiteral("path")).toString());
    const double modified = file.value(QStringLiteral("modifiedAt")).toDouble();
    const qint64 size = qint64(file.value(QStringLiteral("size")).toDouble(-1));
    QString k = path;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    k = k.toCaseFolded();
#endif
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
  const QString normal = normalizedPath(root);
  if (normal == root_ && (ready_ || building_)) return;
  root_ = normal;
  rootKey_ = key(normal);
  ++generation_;
  notes_.clear();
  byName_.clear();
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
  const quint64 generation = generation_;
  const QString root = root_;
  // A continuation rather than a QFutureWatcher: no helper object stays
  // parented to the window between scans.
  QtConcurrent::run([generation, root, known] { return scanFolder(generation, root, known); })
      .then(this, [this](const Scan& scan) { finished(scan); });
}

void WikiIndex::finished(const Scan& scan) {
  building_ = false;
  if (scan.generation == generation_) {
    if (scan.full) {
      notes_.clear();
      byName_.clear();
    }
    // The core reports the folder with links resolved; documents opened from
    // it report the same form.
    if (!scan.root.isEmpty()) {
      root_ = scan.root;
      rootKey_ = key(scan.root);
    }
    for (const QString& gone : scan.removed) drop(gone);
    for (const WikiNote& note : scan.notes) put(note);
    truncated_ = scan.truncated;
    ready_ = true;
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
  notes_ = other.notes_;
  byName_ = other.byName_;
  ready_ = other.ready_;
  truncated_ = other.truncated_;
}

QString WikiIndex::movedPath(const QString& path, const QVector<QPair<QString, QString>>& moves) {
  const QString normal = normalizedPath(path);
  for (const auto& move : moves) {
    const QString from = normalizedPath(move.first);
    const QString to = normalizedPath(move.second);
    if (normal.compare(from, Qt::CaseInsensitive) == 0) return to;
    if (normal.startsWith(from + QLatin1Char('/'), Qt::CaseInsensitive)) return to + normal.mid(from.size());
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
    drop(k);
    note.path = to;
    note.name = noteName(to);
    moved.append(std::move(note));
  }
  for (WikiNote& note : moved) put(std::move(note));
}

void WikiIndex::updateFile(const QString& path) {
  if (root_.isEmpty() || path.isEmpty() || !isInside(path)) return;
  WikiNote note = readNote(path);
  if (note.path.isEmpty()) {
    drop(key(path));
  } else {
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
