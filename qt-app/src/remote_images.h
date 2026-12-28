// Network images: http(s) images a document names, shown only when the user
// turned on "show network images" (off by default). Nothing is requested
// while it is off. Downloads are size-limited, kept in memory for this run,
// and never written to disk or passed to the file-based image checks.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

class QNetworkAccessManager;

namespace remote_images {

// True for an http:// or https:// address.
bool isRemote(const QString& source);

bool enabled();
void setEnabled(bool on);

// Largest single image and total kept in memory.
constexpr qint64 kMaxImageBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxCacheBytes = 64 * 1024 * 1024;

class Store : public QObject {
  Q_OBJECT
 public:
  static Store& instance();

  // The downloaded bytes, or empty. While enabled, an address not tried yet
  // starts downloading and loaded() follows once it arrives.
  QByteArray bytes(const QString& url);
  bool pending(const QString& url) const { return pending_.contains(url.trimmed()); }
  // Forget failures and cached images (the user turned the option back on).
  void reset();

#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
  void setBytesForTest(const QString& url, const QByteArray& data);
#endif

 signals:
  void loaded(const QString& url);
  void settled(const QString& url);

 private:
  Store();
  void request(const QString& url);

  QNetworkAccessManager* network_ = nullptr;
  QHash<QString, QByteArray> cache_;
  QSet<QString> pending_;
  QSet<QString> failed_;
  qint64 total_ = 0;
};

}  // namespace remote_images
