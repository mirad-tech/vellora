// The anchor id of a heading: what the outline, "#id" links and the exported
// HTML and PDF call it. Lower case letters, digits, `_` and `-`, spaces as
// `-`, prefixed "heading-"; a repeated heading gets "-2", "-3", ...
// (md/src/html.rs writes the same ids into exported HTML.)
#pragma once

#include <QHash>
#include <QRegularExpression>
#include <QString>

namespace heading_anchor {

inline QString base(const QString& text) {
  static const QRegularExpression outside(QStringLiteral("[^\\p{L}\\p{N}\\s_-]"));
  static const QRegularExpression spaces(QStringLiteral("\\s+"));
  static const QRegularExpression dashes(QStringLiteral("-+"));
  QString id = text.normalized(QString::NormalizationForm_KC).toLower().trimmed();
  id.remove(outside);
  id.replace(spaces, QStringLiteral("-"));
  id.replace(dashes, QStringLiteral("-"));
  if (id.startsWith('-')) id.remove(0, 1);
  if (id.endsWith('-')) id.chop(1);
  return QStringLiteral("heading-") + (id.isEmpty() ? QStringLiteral("heading") : id);
}

// Ids for the headings of one document, in order.
class Names {
 public:
  QString next(const QString& text) {
    const QString id = base(text);
    const int occurrence = ++seen_[id];
    return occurrence > 1 ? id + QStringLiteral("-%1").arg(occurrence) : id;
  }

 private:
  QHash<QString, int> seen_;
};

}  // namespace heading_anchor
