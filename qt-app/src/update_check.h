// Asks GitHub for the newest Vellora release and compares it with this build.
// Only reads https://api.github.com/repos/mirad-tech/vellora/releases/latest;
// nothing is downloaded or installed. Nothing runs unless the user presses
// "check for updates" or turned on the check at startup (off by default).
#pragma once

#include <QByteArray>
#include <QNetworkRequest>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;

namespace update_check {

// The page shown when a release has none.
QUrl releasesPage();
// Request with Vellora's User-Agent, transfer timeout and safe redirect policy.
QNetworkRequest makeRequest(const QUrl& url, int timeoutMs, const QString& version);

// "v1.2.3", "1.2.3" or "V1.2" as numbers {1, 2, 3}; empty when the text is not
// a dotted version. A pre-release suffix ("-beta.1", "+build") is ignored here.
QVector<int> parseVersion(const QString& text);
// -1, 0 or 1 as `a` is older than, equal to or newer than `b`. Missing parts
// count as 0 (1.2 == 1.2.0). On equal numbers a pre-release ("1.2.0-rc1") is
// older than the release. Unparseable versions compare equal.
int compareVersions(const QString& a, const QString& b);

// A file attached to a release, as GitHub lists it.
struct Asset {
  QString name;
  // Only an address under the project's release downloads.
  QUrl url;
  qint64 size = 0;
  // GitHub's SHA-256 of the file ("sha256:..." in the API), lower-case hex.
  QByteArray sha256;
};

// True for https://github.com/mirad-tech/vellora/releases/download/...
bool isProjectDownload(const QUrl& url);

struct Result {
  enum class Status { UpToDate, NewVersion, Error };
  Status status = Status::Error;
  // The newest release's version without its "v", for NewVersion and UpToDate.
  QString version;
  // Its release page; only a page under the project's GitHub releases.
  QUrl page;
  // Why the check failed, already in the UI language.
  QString error;
  // The release's files that carry a SHA-256 and live under the project's
  // release downloads; others are left out.
  QVector<Asset> assets;
};

// Interprets a releases/latest response for the running `currentVersion`.
Result interpret(const QByteArray& json, const QString& currentVersion);

// One check at a time; finished() is emitted once per check().
class Checker : public QObject {
  Q_OBJECT
 public:
  explicit Checker(QObject* parent = nullptr);
  void check(const QString& currentVersion);
  bool isRunning() const { return !reply_.isNull(); }

 signals:
  void finished(const update_check::Result& result);

 private:
  QNetworkAccessManager* network_ = nullptr;
  QPointer<QNetworkReply> reply_;
};

}  // namespace update_check
