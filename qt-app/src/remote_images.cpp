#include "remote_images.h"

#include <QCoreApplication>
#include <QHostInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QScopeGuard>
#include <QUrl>

#include <limits>

namespace remote_images {

namespace {
bool g_enabled = false;
}

bool isRemote(const QString& source) {
  const QString trimmed = source.trimmed();
  return trimmed.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) ||
         trimmed.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

bool enabled() { return g_enabled; }

void setEnabled(bool on) {
  // Turned off: drop what was downloaded, so layout no longer sizes images
  // from it and nothing of it is shown.
  if (on != g_enabled) Store::instance().reset();
  g_enabled = on;
}

bool isLocalAddress(const QHostAddress& original) {
  QHostAddress address = original;
  if (address.protocol() == QAbstractSocket::IPv6Protocol) {
    bool mapped = false;
    const quint32 v4 = address.toIPv4Address(&mapped);
    if (mapped) address = QHostAddress(v4);
  }
  if (address.isNull() || address.isLoopback() || address.isLinkLocal() || address.isSiteLocal() ||
      address.isUniqueLocalUnicast() || address.isPrivateUse() || address.isMulticast() || address.isBroadcast())
    return true;
  if (address.protocol() == QAbstractSocket::IPv4Protocol) {
    const quint32 ip = address.toIPv4Address();
    if ((ip >> 24) == 0) return true;                       // 0.0.0.0/8 ("this network")
    if ((ip & 0xFFC00000u) == 0x64400000u) return true;     // 100.64.0.0/10 (shared/CGNAT)
    if ((ip & 0xFFFFFF00u) == 0xC0000000u) return true;     // 192.0.0.0/24 (IETF protocol)
    if ((ip & 0xFFFE0000u) == 0xC6120000u) return true;     // 198.18.0.0/15 (benchmarking)
    if ((ip & 0xF0000000u) == 0xF0000000u) return true;     // 240.0.0.0/4 (reserved)
  } else if (address.protocol() == QAbstractSocket::IPv6Protocol) {
    if (address == QHostAddress(QHostAddress::AnyIPv6)) return true;
    const Q_IPV6ADDR b = address.toIPv6Address();
    // IPv4-compatible (::/96), IPv4-translated (::ffff:0:0:0/96), NAT64
    // (64:ff9b::/96, 64:ff9b:1::/48), Teredo (2001::/32), 6to4 (2002::/16).
    bool zeroPrefix96 = true;
    for (int i = 0; i < 12; ++i) zeroPrefix96 = zeroPrefix96 && (b[i] == 0);
    if (zeroPrefix96) return true;
    bool v4Translated = b[8] == 0xFF && b[9] == 0xFF && b[10] == 0 && b[11] == 0;
    for (int i = 0; i < 8; ++i) v4Translated = v4Translated && (b[i] == 0);
    if (v4Translated) return true;
    if (b[0] == 0x00 && b[1] == 0x64 && b[2] == 0xFF && b[3] == 0x9B) {
      if (b[4] == 0 && b[5] == 1) return true;  // 64:ff9b:1::/48 (local-use NAT64)
      bool nat64WellKnown = true;
      for (int i = 4; i < 12; ++i) nat64WellKnown = nat64WellKnown && (b[i] == 0);
      if (nat64WellKnown) return true;          // 64:ff9b::/96 (well-known NAT64)
    }
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00) return true;  // Teredo
    if (b[0] == 0x20 && b[1] == 0x02) return true;                                  // 6to4
  }
  return false;
}

Store& Store::instance() {
  static Store* store = new Store;
  return *store;
}

Store::Store() : QObject(QCoreApplication::instance()) {}

void Store::reset() {
  cache_.clear();
  lastUse_.clear();
  failed_.clear();
  total_ = 0;
}

QByteArray Store::bytes(const QString& url) {
  if (!g_enabled) return {};
  const QString key = url.trimmed();
  const auto found = cache_.constFind(key);
  if (found != cache_.cend()) {
    lastUse_.insert(key, ++useClock_);
    return found.value();
  }
  if (isRemote(key) && !pending_.contains(key) && !failed_.contains(key)) request(key);
  return {};
}

void Store::insert(const QString& url, const QByteArray& data) {
  if (const auto old = cache_.constFind(url); old != cache_.cend()) total_ -= old.value().size();
  cache_.insert(url, data);
  lastUse_.insert(url, ++useClock_);
  total_ += data.size();
  // Past the limit, drop the images used longest ago; the new one stays.
  while (total_ > cacheLimit_ && cache_.size() > 1) {
    QString oldest;
    quint64 oldestUse = std::numeric_limits<quint64>::max();
    for (auto it = lastUse_.cbegin(); it != lastUse_.cend(); ++it) {
      if (it.key() != url && it.value() < oldestUse) {
        oldest = it.key();
        oldestUse = it.value();
      }
    }
    if (oldest.isEmpty()) break;
    total_ -= cache_.take(oldest).size();
    lastUse_.remove(oldest);
  }
}

#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
void Store::setBytesForTest(const QString& url, const QByteArray& data) {
  insert(url.trimmed(), data);
  emit loaded(url.trimmed());
}
#endif

bool Store::blocked(const QHostAddress& address) const {
#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
  if (allowedForTest_.contains(address)) return false;
#endif
  return isLocalAddress(address);
}

namespace {
// The host as DNS sees it: lower case, without the root's trailing dot.
QString hostOf(const QUrl& address) {
  QString host = address.host().toLower();
  while (host.endsWith(QLatin1Char('.'))) host.chop(1);
  return host;
}
}  // namespace

Store::HostCheck Store::quickCheck(const QUrl& address) const {
  const QString host = hostOf(address);
  if (host.isEmpty() || host == QStringLiteral("localhost") || host.endsWith(QStringLiteral(".localhost")))
    return HostCheck::Refused;
  const QHostAddress literal(host);
  if (literal.isNull()) return HostCheck::NeedsLookup;
  return blocked(literal) ? HostCheck::Refused : HostCheck::Allowed;
}

void Store::checkHost(const QUrl& address, const std::function<void(bool)>& done) {
  const HostCheck quick = quickCheck(address);
  if (quick != HostCheck::NeedsLookup) {
    done(quick == HostCheck::Allowed);
    return;
  }
  const QString host = hostOf(address);
  // A name is resolved first and refused when any of its addresses is local.
  // The answer lands in Qt's host cache, which the request's own connection
  // then uses.
  QPointer<Store> self(this);
  QHostInfo::lookupHost(host, this, [self, done](const QHostInfo& info) {
    if (!self) return;
    bool ok = info.error() == QHostInfo::NoError && !info.addresses().isEmpty();
    for (const QHostAddress& resolved : info.addresses()) ok = ok && !self->blocked(resolved);
    done(ok);
  });
}

void Store::request(const QString& url) {
  const QUrl address(url);
  const HostCheck quick = address.isValid() ? quickCheck(address) : HostCheck::Refused;
  if (quick == HostCheck::Refused) {
    failed_.insert(url);
    return;
  }
  if (quick == HostCheck::Allowed) {
    start(url, address);
    return;
  }
  pending_.insert(url);
  checkHost(address, [this, url, address](bool allowed) {
    if (allowed && g_enabled) {
      start(url, address);
      return;
    }
    pending_.remove(url);
    if (g_enabled) failed_.insert(url);
    emit settled(url);
  });
}

void Store::start(const QString& url, const QUrl& address) {
  if (!network_) network_ = new QNetworkAccessManager(this);
  QNetworkRequest request(address);
  // Every redirect is checked here: never https -> http, and never to a local
  // address (the same check as the first request).
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::UserVerifiedRedirectPolicy);
  request.setMaximumRedirectsAllowed(5);
  request.setTransferTimeout(20000);
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("Vellora/%1").arg(QCoreApplication::applicationVersion()));
  request.setRawHeader("Accept", "image/*");
  pending_.insert(url);
  QPointer<QNetworkReply> reply = network_->get(request);
  auto tooLarge = [reply](qint64 received, qint64 total) {
    if (reply && (received > kMaxImageBytes || total > kMaxImageBytes)) reply->abort();
  };
  connect(reply, &QNetworkReply::downloadProgress, this, tooLarge);
  connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl& target) {
    if (!reply) return;
    const QString from = reply->url().scheme().toLower();
    const QString to = target.scheme().toLower();
    if ((to != QStringLiteral("https") && to != QStringLiteral("http")) ||
        (from == QStringLiteral("https") && to != QStringLiteral("https"))) {
      reply->abort();
      return;
    }
    checkHost(target, [reply](bool allowed) {
      if (!reply || reply->isFinished()) return;
      if (allowed && g_enabled) emit reply->redirectAllowed();
      else reply->abort();
    });
  });
  connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
    pending_.remove(url);
    const auto notify = qScopeGuard([this, url] { emit settled(url); });
    if (!reply) return;
    reply->deleteLater();
    // The option may have been turned off while this was downloading.
    if (!g_enabled) return;
    const QUrl finalUrl = reply->url();
    const QString scheme = finalUrl.scheme().toLower();
    const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
    if (data.isEmpty() || data.size() > kMaxImageBytes || (scheme != "http" && scheme != "https")) {
      failed_.insert(url);
      return;
    }
    insert(url, data);
    emit loaded(url);
  });
}

}  // namespace remote_images
