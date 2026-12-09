#include "math_render.h"

#include <QHash>
#include <QPainter>
#include <QRegularExpression>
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
  std::shared_ptr<tex::TeXRender> tag;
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


bool isLetterAt(const QString& s, int i) {
  return i < s.size() && ((s.at(i) >= QLatin1Char('a') && s.at(i) <= QLatin1Char('z')) ||
                          (s.at(i) >= QLatin1Char('A') && s.at(i) <= QLatin1Char('Z')));
}

// Index just past the command at `at` (a backslash): `\name` or `\x`.
int commandEnd(const QString& s, int at) {
  int end = at + 1;
  if (end >= s.size()) return end;
  if (!isLetterAt(s, end)) return end + 1;
  while (isLetterAt(s, end)) ++end;
  return end;
}

// Index of the `}` matching the `{` at `open`, or -1.
int matchingBrace(const QString& s, int open) {
  int depth = 0;
  for (int i = open; i < s.size(); ++i) {
    const QChar c = s.at(i);
    if (c == QLatin1Char('\\')) { i = commandEnd(s, i) - 1; continue; }
    if (c == QLatin1Char('{')) ++depth;
    else if (c == QLatin1Char('}') && --depth == 0) return i;
  }
  return -1;
}

// `\color{red} x + y` colors the rest of its group in LaTeX; MicroTeX only
// honors it in array column specs. Rewrite it as `\textcolor{red}{x + y}`,
// the group ending at its closing brace, `&`, `\\`, `\end`, `\right` or
// `\middle`.
QString rewriteColor(const QString& s) {
  QString out;
  out.reserve(s.size() + 16);
  int i = 0;
  while (i < s.size()) {
    if (s.at(i) != QLatin1Char('\\')) { out += s.at(i++); continue; }
    const int nameEnd = commandEnd(s, i);
    if (s.mid(i, nameEnd - i) != QLatin1String("\\color")) { out += s.mid(i, nameEnd - i); i = nameEnd; continue; }
    int open = nameEnd;
    while (open < s.size() && s.at(open).isSpace()) ++open;
    const int close = open < s.size() && s.at(open) == QLatin1Char('{') ? matchingBrace(s, open) : -1;
    if (close < 0) { out += s.mid(i, nameEnd - i); i = nameEnd; continue; }
    int end = close + 1, depth = 0;
    while (end < s.size()) {
      const QChar c = s.at(end);
      if (c == QLatin1Char('\\')) {
        const int next = commandEnd(s, end);
        const QString name = s.mid(end, next - end);
        if (depth == 0 && (name == QLatin1String("\\\\") || name == QLatin1String("\\end") ||
                           name == QLatin1String("\\right") || name == QLatin1String("\\middle") ||
                           name == QLatin1String("\\cr")))
          break;
        end = next;
        continue;
      }
      if (c == QLatin1Char('{')) ++depth;
      else if (c == QLatin1Char('}') && depth-- == 0) break;
      else if (c == QLatin1Char('&') && depth == 0) break;
      ++end;
    }
    const QString rest = s.mid(close + 1, end - close - 1);
    if (rest.trimmed().isEmpty()) {  // `>{\color{red}}c` in a column spec
      out += s.mid(i, close + 1 - i);
    } else {
      out += QStringLiteral("\\textcolor") + s.mid(open, close + 1 - open) + QLatin1Char('{') + rewriteColor(rest) +
             QLatin1Char('}');
    }
    i = end;
  }
  return out;
}

// Takes `\tag{...}` / `\tag*{...}` out of the formula (the first one names the
// tag) and drops `\notag` and `\nonumber`. Returns the tag as TeX to draw, or
// an empty string.
QString takeTag(QString& s) {
  QString tag;
  QString out;
  out.reserve(s.size());
  int i = 0;
  while (i < s.size()) {
    if (s.at(i) != QLatin1Char('\\')) { out += s.at(i++); continue; }
    const int nameEnd = commandEnd(s, i);
    const QString name = s.mid(i, nameEnd - i);
    if (name == QLatin1String("\\notag") || name == QLatin1String("\\nonumber")) { i = nameEnd; continue; }
    if (name == QLatin1String("\\tag")) {
      int open = nameEnd;
      const bool starred = open < s.size() && s.at(open) == QLatin1Char('*');
      if (starred) ++open;
      while (open < s.size() && s.at(open).isSpace()) ++open;
      const int close = open < s.size() && s.at(open) == QLatin1Char('{') ? matchingBrace(s, open) : -1;
      if (close >= 0) {
        if (tag.isEmpty()) {
          const QString text = s.mid(open + 1, close - open - 1).trimmed();
          if (!text.isEmpty()) {
            // `\text{2.1}` spaces the period like a sentence; plain labels stay upright math.
            static const QRegularExpression plain(QStringLiteral("^[0-9A-Za-z.]+$"));
            const QString label = plain.match(text).hasMatch() ? QStringLiteral("\\mathrm{") + text + QLatin1Char('}')
                                                               : QStringLiteral("\\text{") + text + QLatin1Char('}');
            tag = starred ? label : QStringLiteral("(") + label + QStringLiteral(")");
          }
        }
        i = close + 1;
        continue;
      }
    }
    out += name;
    i = nameEnd;
  }
  s = out;
  return tag;
}

std::shared_ptr<tex::TeXRender> layout(const QString& tex, bool display, qreal pixelSize) {
  tex::Formula formula(tex.toStdWString(), true);
  tex::TeXRenderBuilder builder;
  return std::shared_ptr<tex::TeXRender>(builder.setStyle(display ? tex::TexStyle::display : tex::TexStyle::text)
                                             .setTextSize(float(pixelSize))
                                             .setForeground(tex::black)
                                             .build(formula));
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
  return rewriteColor(out);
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
      QString body = tex;
      const QString tagTex = takeTag(body);
      std::shared_ptr<tex::TeXRender> render;
      if (!body.trimmed().isEmpty()) render = layout(body, display, pixelSize);
      std::shared_ptr<tex::TeXRender> tag;
      if (!tagTex.isEmpty()) tag = layout(tagTex, display, pixelSize);
      if (render || tag) {
        Metrics metrics;
        if (render) {
          metrics.width = render->getWidth();
          metrics.depth = render->getDepth();
          metrics.ascent = render->getHeight() - metrics.depth;
        }
        if (tag) {
          metrics.tagWidth = tag->getWidth();
          metrics.tagGap = render ? pixelSize : 0;
          metrics.depth = qMax<qreal>(metrics.depth, tag->getDepth());
          metrics.ascent = qMax<qreal>(metrics.ascent, tag->getHeight() - tag->getDepth());
        }
        const qreal height = metrics.ascent + metrics.depth;
        const qreal width = fullWidth(metrics);
        if (width > kMaxExtent || height > kMaxExtent || width < 0 || height < 0) {
          entry.metrics.error = ui::tr("公式太大");
        } else {
          metrics.ok = true;
          entry.metrics = metrics;
          entry.render = std::move(render);
          entry.tag = std::move(tag);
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
           const QColor& color, qreal tagX) {
  Entry& entry = entryFor(tex, display, pixelSize);
  if (!entry.metrics.ok || (!entry.render && !entry.tag)) return;
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setRenderHint(QPainter::TextAntialiasing, true);
  const QRgb rgba = color.rgba();
  const tex::color foreground = tex::argb(qAlpha(rgba), qRed(rgba), qGreen(rgba), qBlue(rgba));
  tex::Graphics2D_qt graphics(painter);
  try {
    if (entry.render) {
      entry.render->setForeground(foreground);
      const qreal ascent = entry.render->getHeight() - entry.render->getDepth();
      entry.render->draw(graphics, qRound(origin.x()), qRound(origin.y() - ascent));
    }
    if (entry.tag) {
      entry.tag->setForeground(foreground);
      const qreal ascent = entry.tag->getHeight() - entry.tag->getDepth();
      const qreal x = tagX >= 0 ? tagX : origin.x() + entry.metrics.width + entry.metrics.tagGap;
      entry.tag->draw(graphics, qRound(x), qRound(origin.y() - ascent));
    }
  } catch (...) {
  }
  painter->restore();
}

}  // namespace math_render
