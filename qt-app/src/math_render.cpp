#include "math_render.h"

#include <QHash>
#include <QPainter>
#include <memory>

#ifndef BUILD_QT
#define BUILD_QT
#endif
#include "latex.h"
#include "platform/qt/graphic_qt.h"
#include "render.h"
#include "core/formula.h"
#include "ui_text.h"

namespace math_render {
namespace {

constexpr int kMaxLength = 8000;
constexpr int kMaxDepth = 48;
constexpr int kCacheLimit = 512;

struct Entry {
  std::shared_ptr<tex::TeXRender> render;
  Metrics metrics;
};

QHash<QString, Entry>& cache() {
  static QHash<QString, Entry> entries;
  return entries;
}

bool ensureInitialized() {
  static int state = 0;  // 0 untried, 1 ready, -1 failed
  if (state == 0) {
    try {
      tex::LaTeX::init(":/microtex");
      state = 1;
    } catch (...) {
      state = -1;
    }
  }
  return state == 1;
}

const QHash<QChar, QString>& greek() {
  static const QHash<QChar, QString> table = [] {
    QHash<QChar, QString> map;
    const char* lower[] = {"alpha", "beta",  "gamma", "delta", "epsilon", "zeta",  "eta",     "theta",
                           "iota",  "kappa", "lambda", "mu",   "nu",      "xi",    "omicron", "pi",
                           "rho",   "varsigma", "sigma", "tau", "upsilon", "phi",  "chi",     "psi",
                           "omega"};
    for (int i = 0; i < 25; ++i) map.insert(QChar(0x03B1 + i), QStringLiteral("\\") + QLatin1String(lower[i]));
    map.insert(QChar(0x03BF), QStringLiteral("o"));  // \omicron is not a command
    const char* upper[] = {"A", "B", "Gamma", "Delta", "E", "Z", "H", "Theta", "I", "K", "Lambda", "M", "N",
                           "Xi", "O", "Pi", "P", "", "Sigma", "T", "Upsilon", "Phi", "X", "Psi", "Omega"};
    for (int i = 0; i < 25; ++i) {
      if (!*upper[i]) continue;
      const QString name = QLatin1String(upper[i]);
      map.insert(QChar(0x0391 + i), name.size() == 1 ? name : QStringLiteral("\\") + name);
    }
    return map;
  }();
  return table;
}

QString cacheKey(const QString& tex, bool display, qreal pixelSize) {
  return QString::number(display) + QLatin1Char('|') + QString::number(pixelSize, 'f', 2) + QLatin1Char('|') + tex;
}

}  // namespace

QString normalized(const QString& source, QString* error) {
  const auto fail = [&](const QString& why) {
    if (error) *error = why;
    return QString();
  };
  const QString tex = source.trimmed();
  if (tex.isEmpty()) return fail(ui::tr("公式为空"));
  if (tex.size() > kMaxLength) return fail(ui::tr("公式太长"));
  // Commands that define commands are global state in the renderer and can
  // recurse without end; one document must not change how another renders.
  static const char* defining[] = {"\\newcommand", "\\renewcommand", "\\def", "\\newenvironment",
                                   "\\renewenvironment", "\\DeclareMathOperator"};
  for (const char* command : defining) {
    const QString name = QLatin1String(command);
    for (int at = tex.indexOf(name); at >= 0; at = tex.indexOf(name, at + 1)) {
      const int end = at + name.size();
      if (end >= tex.size() || !tex.at(end).isLetter()) return fail(ui::tr("公式里不支持自定义命令"));
    }
  }
  int depth = 0, deepest = 0;
  QString out;
  out.reserve(tex.size());
  for (int i = 0; i < tex.size(); ++i) {
    const QChar c = tex.at(i);
    if (c == QLatin1Char('\\') && i + 1 < tex.size()) {
      out += c;
      out += tex.at(++i);
      continue;
    }
    if (c == QLatin1Char('{')) deepest = qMax(deepest, ++depth);
    else if (c == QLatin1Char('}')) --depth;
    const auto letter = greek().constFind(c);
    if (letter != greek().cend()) {
      out += letter.value();
      // `\alpha x` must not become `\alphax`.
      if (letter.value().startsWith(QLatin1Char('\\')) && i + 1 < tex.size() && tex.at(i + 1).isLetter())
        out += QLatin1Char(' ');
    } else {
      out += c;
    }
  }
  if (deepest > kMaxDepth) return fail(ui::tr("公式嵌套太深"));
  return out;
}

static Entry& entryFor(const QString& source, bool display, qreal pixelSize) {
  auto& entries = cache();
  const QString key = cacheKey(source, display, pixelSize);
  auto found = entries.find(key);
  if (found != entries.end()) return found.value();
  if (entries.size() >= kCacheLimit) entries.clear();
  Entry entry;
  QString error;
  const QString tex = normalized(source, &error);
  if (tex.isEmpty()) {
    entry.metrics.error = error;
  } else if (!ensureInitialized()) {
    entry.metrics.error = ui::tr("公式渲染器不可用");
  } else {
    try {
      tex::Formula formula(tex.toStdWString(), true);
      tex::TeXRenderBuilder builder;
      std::shared_ptr<tex::TeXRender> render(builder.setStyle(display ? tex::TexStyle::display : tex::TexStyle::text)
                                                 .setTextSize(float(pixelSize))
                                                 .setForeground(tex::black)
                                                 .build(formula));
      if (render) {
        Metrics metrics;
        const qreal height = render->getHeight();
        metrics.width = render->getWidth();
        metrics.depth = render->getDepth();
        metrics.ascent = height - metrics.depth;
        if (metrics.width > kMaxExtent || height > kMaxExtent || metrics.width < 0 || height < 0) {
          entry.metrics.error = ui::tr("公式太大");
        } else {
          metrics.ok = true;
          entry.metrics = metrics;
          entry.render = std::move(render);
        }
      } else {
        entry.metrics.error = ui::tr("公式有误");
      }
    } catch (const std::exception&) {
      entry.metrics.error = ui::tr("公式有误");
    } catch (...) {
      entry.metrics.error = ui::tr("公式有误");
    }
  }
  return entries.insert(key, entry).value();
}

Metrics measure(const QString& tex, bool display, qreal pixelSize) {
  return entryFor(tex, display, pixelSize).metrics;
}

void paint(QPainter* painter, const QPointF& origin, const QString& tex, bool display, qreal pixelSize,
           const QColor& color) {
  Entry& entry = entryFor(tex, display, pixelSize);
  if (!entry.metrics.ok || !entry.render) return;
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setRenderHint(QPainter::TextAntialiasing, true);
  const QRgb rgba = color.rgba();
  entry.render->setForeground(tex::argb(qAlpha(rgba), qRed(rgba), qGreen(rgba), qBlue(rgba)));
  tex::Graphics2D_qt graphics(painter);
  try {
    entry.render->draw(graphics, qRound(origin.x()), qRound(origin.y() - entry.metrics.ascent));
  } catch (...) {
  }
  painter->restore();
}

}  // namespace math_render
