// Network images: http(s) images a document names, shown only when the user
// turned on "show network images" (off by default). Nothing is requested
// while it is off. Downloads are size-limited, kept in memory for this run,
// and never written to disk or passed to the file-based image checks.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QString>

#include <functional>

class QNetworkAccessManager;
class QUrl;

namespace remote_images {

// True for an http:// or https:// address.
bool isRemote(const QString& source);

bool enabled();
void setEnabled(bool on);

// Largest single image and total kept in memory; past the total, the images
// used longest ago are dropped (and downloaded again if they are needed).
constexpr qint64 kMaxImageBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxCacheBytes = 64 * 1024 * 1024;

// True for an address a document must not make Vellora request: this machine,
// the local network (private, link-local, shared/CGNAT, unique-local), and
// unspecified, multicast or broadcast addresses, IPv4-mapped forms included.
bool isLocalAddress(const QHostAddress& address);

class Store : public QObject {
  Q_OBJECT
 public:
  static Store& instance();

  // The downloaded bytes, or empty. While enabled, an address not tried yet
  // starts downloading and loaded() follows once it arrives.
  QByteArray bytes(const QString& url);
  bool pending(const QString& url) const { return pending_.contains(url.trimmed()); }
  // Forget failures and cached images (the option was turned on or off).
  void reset();

#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
  void setBytesForTest(const QString& url, const QByteArray& data);
  // Lets the tests' own local servers answer; empty restores the default.
  void setAllowedLocalAddressesForTest(const QSet<QHostAddress>& addresses) { allowedForTest_ = addresses; }
  void setCacheLimitForTest(qint64 bytes) { cacheLimit_ = bytes > 0 ? bytes : kMaxCacheBytes; }
  bool cachedForTest(const QString& url) const { return cache_.contains(url.trimmed()); }
  bool failedForTest(const QString& url) const { return failed_.contains(url.trimmed()); }
#endif

 signals:
  void loaded(const QString& url);
  void settled(const QString& url);

 private:
  Store();
  void request(const QString& url);
  void start(const QString& url, const QUrl& address);
  // Calls `done(true)` once `address`'s host is known to be no local address
  // (after a DNS lookup for a name), `done(false)` otherwise.
  enum class HostCheck { Allowed, Refused, NeedsLookup };
  // Decides from the address alone when it can: "localhost" names and
  // literal IP addresses.
  HostCheck quickCheck(const QUrl& address) const;
  void checkHost(const QUrl& address, const std::function<void(bool)>& done);
  bool blocked(const QHostAddress& address) const;
  void insert(const QString& url, const QByteArray& data);

  QNetworkAccessManager* network_ = nullptr;
  QHash<QString, QByteArray> cache_;
  // Last use of each cached image, for dropping the oldest first.
  QHash<QString, quint64> lastUse_;
  quint64 useClock_ = 0;
  QSet<QString> pending_;
  QSet<QString> failed_;
  qint64 total_ = 0;
  qint64 cacheLimit_ = kMaxCacheBytes;
#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
  QSet<QHostAddress> allowedForTest_;
#endif
};

}  // namespace remote_images
