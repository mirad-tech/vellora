#include "remote_images.h"

#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QScopeGuard>
#include <QUrl>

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
  if (on && !g_enabled) Store::instance().reset();
  g_enabled = on;
}

Store& Store::instance() {
  static Store* store = new Store;
  return *store;
}

Store::Store() : QObject(QCoreApplication::instance()) {}

void Store::reset() {
  cache_.clear();
  failed_.clear();
  total_ = 0;
}

QByteArray Store::bytes(const QString& url) {
  const QString key = url.trimmed();
  const auto found = cache_.constFind(key);
  if (found != cache_.cend()) return found.value();
  if (g_enabled && isRemote(key) && !pending_.contains(key) && !failed_.contains(key)) request(key);
  return {};
}

#ifdef VELLORA_REMOTE_IMAGE_TEST_HOOKS
void Store::setBytesForTest(const QString& url, const QByteArray& data) {
  cache_.insert(url.trimmed(), data);
  emit loaded(url.trimmed());
}
#endif

void Store::request(const QString& url) {
  const QUrl address(url);
  if (!address.isValid() || address.host().isEmpty()) {
    failed_.insert(url);
    return;
  }
  if (!network_) network_ = new QNetworkAccessManager(this);
  QNetworkRequest request(address);
  // Follow redirects only to an address at least as safe (never https -> http).
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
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
    if (data.isEmpty() || data.size() > kMaxImageBytes || (scheme != "http" && scheme != "https") ||
        total_ + data.size() > kMaxCacheBytes) {
      failed_.insert(url);
      return;
    }
    total_ += data.size();
    cache_.insert(url, data);
    emit loaded(url);
  });
}

}  // namespace remote_images
