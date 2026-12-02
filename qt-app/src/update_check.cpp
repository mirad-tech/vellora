#include "update_check.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>

#include "ui_text.h"

namespace update_check {

namespace {

const QString kReleasesPrefix = QStringLiteral("https://github.com/mirad-tech/vellora/releases/");

// "1.2.3-beta" -> numbers "1.2.3", suffix "-beta".
bool split(const QString& text, QString* numbers, QString* suffix) {
  static const QRegularExpression pattern(
      QStringLiteral("^\\s*[vV]?(\\d+(?:\\.\\d+)*)([-+].*)?\\s*$"));
  const QRegularExpressionMatch match = pattern.match(text);
  if (!match.hasMatch()) return false;
  if (numbers) *numbers = match.captured(1);
  if (suffix) *suffix = match.captured(2);
  return true;
}

}  // namespace

QUrl latestReleaseApi() {
  return QUrl(QStringLiteral("https://api.github.com/repos/mirad-tech/vellora/releases/latest"));
}

QUrl releasesPage() { return QUrl(kReleasesPrefix.chopped(1)); }

bool isProjectDownload(const QUrl& url) {
  return url.isValid() && url.scheme() == QStringLiteral("https") && url.userInfo().isEmpty() &&
         url.toString().startsWith(kReleasesPrefix + QStringLiteral("download/")) &&
         !url.path().contains(QStringLiteral(".."));
}

QVector<int> parseVersion(const QString& text) {
  QString numbers;
  if (!split(text, &numbers, nullptr)) return {};
  QVector<int> parts;
  for (const QString& part : numbers.split(QLatin1Char('.'))) {
    bool ok = false;
    const int value = part.toInt(&ok);
    if (!ok) return {};
    parts.append(value);
  }
  return parts;
}

int compareVersions(const QString& a, const QString& b) {
  QVector<int> left = parseVersion(a);
  QVector<int> right = parseVersion(b);
  if (left.isEmpty() || right.isEmpty()) return 0;
  const int size = qMax(left.size(), right.size());
  left.resize(size, 0);
  right.resize(size, 0);
  for (int i = 0; i < size; ++i) {
    if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
  }
  // Build metadata ("+...") does not order; a pre-release ("-...") precedes.
  QString leftSuffix, rightSuffix;
  split(a, nullptr, &leftSuffix);
  split(b, nullptr, &rightSuffix);
  const bool leftPre = leftSuffix.startsWith(QLatin1Char('-'));
  const bool rightPre = rightSuffix.startsWith(QLatin1Char('-'));
  if (leftPre != rightPre) return leftPre ? -1 : 1;
  return 0;
}

Result interpret(const QByteArray& json, const QString& currentVersion) {
  Result result;
  const QJsonDocument document = QJsonDocument::fromJson(json);
  const QJsonObject release = document.object();
  const QString tag = release.value(QStringLiteral("tag_name")).toString();
  if (!document.isObject() || parseVersion(tag).isEmpty()) {
    result.error = ui::tr("无法识别最新版本信息。");
    return result;
  }
  QString numbers, suffix;
  split(tag, &numbers, &suffix);
  result.version = numbers + suffix;
  // Only ever open the project's own release pages.
  const QUrl page(release.value(QStringLiteral("html_url")).toString());
  result.page = page.isValid() && page.toString().startsWith(kReleasesPrefix) ? page : releasesPage();
  result.status = compareVersions(tag, currentVersion) > 0 ? Result::Status::NewVersion
                                                           : Result::Status::UpToDate;
  static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
  for (const QJsonValue& value : release.value(QStringLiteral("assets")).toArray()) {
    const QJsonObject object = value.toObject();
    Asset asset;
    asset.name = object.value(QStringLiteral("name")).toString();
    asset.url = QUrl(object.value(QStringLiteral("browser_download_url")).toString());
    asset.size = object.value(QStringLiteral("size")).toInteger();
    const QString digest = object.value(QStringLiteral("digest")).toString().toLower();
    if (!digest.startsWith(QStringLiteral("sha256:"))) continue;
    asset.sha256 = digest.mid(7).toLatin1();
    if (asset.name.isEmpty() || asset.size <= 0 || !isProjectDownload(asset.url) ||
        !hex.match(QString::fromLatin1(asset.sha256)).hasMatch())
      continue;
    result.assets.append(asset);
  }
  return result;
}

Checker::Checker(QObject* parent) : QObject(parent), network_(new QNetworkAccessManager(this)) {}

void Checker::check(const QString& currentVersion) {
  if (reply_) return;
  QNetworkRequest request(latestReleaseApi());
  request.setRawHeader("Accept", "application/vnd.github+json");
  request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("Vellora/%1").arg(currentVersion));
  request.setTransferTimeout(15000);
  QNetworkReply* reply = network_->get(request);
  reply_ = reply;
  connect(reply, &QNetworkReply::finished, this, [this, reply, currentVersion] {
    reply->deleteLater();
    reply_.clear();
    Result result;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() == QNetworkReply::NoError && status == 200) {
      result = interpret(reply->readAll(), currentVersion);
    } else if (status == 403 || status == 429) {
      result.error = ui::tr("GitHub 暂时限制了查询次数，请稍后再试。");
    } else if (status == 404) {
      result.error = ui::tr("还没有找到已发布的版本。");
    } else {
      result.error = ui::tr("无法连接到 GitHub，请检查网络后重试。");
    }
    emit finished(result);
  });
}

}  // namespace update_check
