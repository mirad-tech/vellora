// The wiki link index of the open folder: which notes it holds, which wiki
// links each one has, and which note a link means.
//
// Files are listed and read through the core (bridge::wikiList/wikiRead) on a
// worker thread, so a folder of thousands of notes never blocks the window.
// Changes Vellora makes itself (save, create, rename, move, delete) update one
// entry at once; changes made by other programs are found by refresh(), which
// compares modification times and sizes and reads only what changed.
//
// Resolution (documented for users too): a link names a note by its file name
// without .md/.markdown, compared without case. With several files of that
// name, one in the linking note's own folder wins, then the one with the
// shortest path inside the open folder (fewest folders, then fewest
// characters, then alphabetical). A link may name folders too ([[a/b]]); then
// only files whose path ends that way match.
#pragma once

#include <QFuture>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVector>

struct WikiLinkRef {
  int id = -1;
  int line = 0;
  int column = 0;
  QString note;
  QString heading;
  QString alias;
  QString display;
  QString context;
  int contextStart = 0;
  int contextLength = 0;
};

struct WikiNote {
  QString path;  // '/' separators, no \\?\ prefix
  QString name;  // file name without its extension
  double modifiedAt = 0;
  qint64 size = -1;
  QVector<WikiLinkRef> links;
  QStringList headings;
};

struct WikiBacklink {
  QString path;
  QString name;
  WikiLinkRef link;
};

struct WikiCandidate {
  QString name;
  QString path;
  // Folder inside the open folder, for telling same-named notes apart.
  QString folder;
  // What to write between [[ and ]] so the link means this note from the
  // document being edited: its name, or its path when the name means another.
  QString target;
};

class WikiIndex : public QObject {
  Q_OBJECT
 public:
  explicit WikiIndex(QObject* parent = nullptr);
  ~WikiIndex() override;

  static QString normalizedPath(QString path);
  static QString noteName(const QString& path);
  static QVector<WikiLinkRef> linksFrom(const QJsonObject& scan);
  // `note` of a label (`note#heading`) and its heading.
  static QPair<QString, QString> splitLabel(const QString& label);

  // Indexes the folder in the background; an empty root clears the index.
  void setRoot(const QString& root);
  QString root() const { return root_; }
  bool ready() const { return ready_; }
  bool building() const { return building_; }
  bool truncated() const { return truncated_; }
  int noteCount() const { return int(notes_.size()); }
  bool contains(const QString& path) const;
  bool isInside(const QString& path) const;

  // The note `note` means when written in `fromPath`, or empty.
  QString resolve(const QString& note, const QString& fromPath) const;
  // The shortest text that means `path` from `fromPath`: its name, or its
  // path inside the folder (without extension) when the name means another.
  QString targetFor(const QString& path, const QString& fromPath) const;
  QVector<WikiBacklink> backlinks(const QString& path) const;
  QVector<WikiCandidate> completions(const QString& query, const QString& fromPath, int limit = 50) const;
  QStringList headings(const QString& path) const;
  const WikiNote* note(const QString& path) const;
  QStringList paths() const;

  // The index as it would be once `moves` (old path -> new path, files or
  // folders) happened: for working out what a renamed note's links become.
  // Nothing on disk is read.
  void copyFrom(const WikiIndex& other);
  void applyMoves(const QVector<QPair<QString, QString>>& moves);
  // The new path of `path` after `moves`, or `path` itself.
  static QString movedPath(const QString& path, const QVector<QPair<QString, QString>>& moves);

  // Re-reads one file now (after Vellora wrote or created it).
  void updateFile(const QString& path);
  // A file or a folder is gone.
  void removePath(const QString& path);
  // Looks for changes made elsewhere, in the background.
  void refresh();
  // Tests: waits until the background work has finished.
  bool waitForIdle(int timeoutMs = 10000);

 signals:
  void changed();

 private:
  struct Scan {
    quint64 generation = 0;
    bool full = false;
    bool truncated = false;
    QString root;
    QVector<WikiNote> notes;
    QStringList removed;
  };
  static WikiNote readNote(const QString& path);
  static Scan scanFolder(quint64 generation, const QString& root, QHash<QString, QPair<double, qint64>> known);
  QString key(const QString& path) const;
  QString relative(const QString& keyedPath) const;
  void put(WikiNote note);
  void drop(const QString& keyed);
  void start(bool full);
  void finished(const Scan& scan);

  QString root_;
  QString rootKey_;
  QHash<QString, WikiNote> notes_;
  QHash<QString, QStringList> byName_;
  quint64 generation_ = 0;
  bool ready_ = false;
  bool building_ = false;
  bool truncated_ = false;
  bool refreshQueued_ = false;
};
