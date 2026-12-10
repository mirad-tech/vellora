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


// ---- Commands MicroTeX lacks, rewritten to ones it has ----------------------

// The `{...}` group at `at` (after spaces); empty when there is none.
bool takeGroup(const QString& s, int& at, QString* inner) {
  int open = at;
  while (open < s.size() && s.at(open).isSpace()) ++open;
  if (open >= s.size() || s.at(open) != QLatin1Char('{')) return false;
  const int close = matchingBrace(s, open);
  if (close < 0) return false;
  *inner = s.mid(open + 1, close - open - 1);
  at = close + 1;
  return true;
}

// `[...]` at `at` (after spaces), if any.
bool takeOptional(const QString& s, int& at, QString* inner) {
  int open = at;
  while (open < s.size() && s.at(open).isSpace()) ++open;
  if (open >= s.size() || s.at(open) != QLatin1Char('[')) return false;
  int depth = 0;
  for (int i = open; i < s.size(); ++i) {
    if (s.at(i) == QLatin1Char('{')) ++depth;
    else if (s.at(i) == QLatin1Char('}')) --depth;
    else if (s.at(i) == QLatin1Char(']') && depth == 0) {
      *inner = s.mid(open + 1, i - open - 1);
      at = i + 1;
      return true;
    }
  }
  return false;
}

const QHash<QString, QString>& simpleAliases() {
  static const QHash<QString, QString> aliases{
      {QStringLiteral("coloneqq"), QStringLiteral("\\mathrel{:=}")},
      {QStringLiteral("eqqcolon"), QStringLiteral("\\mathrel{=:}")},
      {QStringLiteral("coloneq"), QStringLiteral("\\mathrel{:-}")},
      {QStringLiteral("intop"), QStringLiteral("\\int")},
      {QStringLiteral("sgn"), QStringLiteral("\\operatorname{sgn}")},
      {QStringLiteral("bm"), QStringLiteral("\\boldsymbol")},
      {QStringLiteral("mathbfit"), QStringLiteral("\\boldsymbol")},
      {QStringLiteral("mathnormal"), QString()},
      {QStringLiteral("emph"), QStringLiteral("\\textit")},
      {QStringLiteral("textnormal"), QStringLiteral("\\text")},
      {QStringLiteral("hbox"), QStringLiteral("\\text")},
      {QStringLiteral("enspace"), QStringLiteral("\\hspace{0.5em}")},
      {QStringLiteral("mathstrut"), QStringLiteral("\\vphantom{(}")},
      {QStringLiteral("hfill"), QStringLiteral("\\quad")},
      {QStringLiteral("space"), QStringLiteral("\\ ")},
      {QStringLiteral("nobreakspace"), QStringLiteral("\\ ")},
      {QStringLiteral("dotsm"), QStringLiteral("\\cdots")},
      {QStringLiteral("circledR"), QStringLiteral("\\text{\u00AE}")},
      {QStringLiteral("pounds"), QStringLiteral("\\text{\u00A3}")},
      {QStringLiteral("textdegree"), QStringLiteral("\\degree")},
      {QStringLiteral("textbackslash"), QStringLiteral("\\backslash")},
      {QStringLiteral("underbar"), QStringLiteral("\\underline")},
      {QStringLiteral("widecheck"), QStringLiteral("\\check")},
      {QStringLiteral("utilde"), QStringLiteral("\\underset{\\sim}")},
      {QStringLiteral("overgroup"), QStringLiteral("\\overset{\\frown}")},
      {QStringLiteral("undergroup"), QStringLiteral("\\underset{\\smile}")},
      {QStringLiteral("overbracket"), QStringLiteral("\\overline")},
      {QStringLiteral("underbracket"), QStringLiteral("\\underline")},
      {QStringLiteral("nonumber"), QString()},  // outside \tag handling, as in KaTeX
  };
  return aliases;
}

// `\xRightarrow[below]{above}` and friends, built from the plain arrow.
const QHash<QString, QString>& extensibleArrows() {
  static const QHash<QString, QString> arrows{
      {QStringLiteral("xRightarrow"), QStringLiteral("\\Longrightarrow")},
      {QStringLiteral("xLeftarrow"), QStringLiteral("\\Longleftarrow")},
      {QStringLiteral("xleftrightarrow"), QStringLiteral("\\longleftrightarrow")},
      {QStringLiteral("xLeftrightarrow"), QStringLiteral("\\Longleftrightarrow")},
      {QStringLiteral("xhookrightarrow"), QStringLiteral("\\hookrightarrow")},
      {QStringLiteral("xhookleftarrow"), QStringLiteral("\\hookleftarrow")},
      {QStringLiteral("xmapsto"), QStringLiteral("\\longmapsto")},
      {QStringLiteral("xrightharpoonup"), QStringLiteral("\\rightharpoonup")},
      {QStringLiteral("xrightharpoondown"), QStringLiteral("\\rightharpoondown")},
      {QStringLiteral("xleftharpoonup"), QStringLiteral("\\leftharpoonup")},
      {QStringLiteral("xleftharpoondown"), QStringLiteral("\\leftharpoondown")},
      {QStringLiteral("xrightleftharpoons"), QStringLiteral("\\rightleftharpoons")},
      {QStringLiteral("xleftrightharpoons"), QStringLiteral("\\leftrightharpoons")},
      {QStringLiteral("xlongequal"), QStringLiteral("=")},
      {QStringLiteral("xtwoheadrightarrow"), QStringLiteral("\\twoheadrightarrow")},
      {QStringLiteral("xtwoheadleftarrow"), QStringLiteral("\\twoheadleftarrow")},
      {QStringLiteral("xtofrom"), QStringLiteral("\\rightleftarrows")},
  };
  return arrows;
}

// Environments MicroTeX lacks, renamed to the nearest one it has.
QString environmentAlias(const QString& name) {
  static const QHash<QString, QString> names{
      {QStringLiteral("align*"), QStringLiteral("align")},
      {QStringLiteral("alignat*"), QStringLiteral("alignat")},
      {QStringLiteral("gather*"), QStringLiteral("gather")},
      {QStringLiteral("equation*"), QStringLiteral("equation")},
      {QStringLiteral("multline*"), QStringLiteral("multline")},
      {QStringLiteral("eqnarray*"), QStringLiteral("eqnarray")},
      {QStringLiteral("dcases"), QStringLiteral("cases")},
      {QStringLiteral("dcases*"), QStringLiteral("cases")},
      {QStringLiteral("cases*"), QStringLiteral("cases")},
      {QStringLiteral("darray"), QStringLiteral("array")},
      {QStringLiteral("matrix*"), QStringLiteral("matrix")},
      {QStringLiteral("pmatrix*"), QStringLiteral("pmatrix")},
      {QStringLiteral("bmatrix*"), QStringLiteral("bmatrix")},
      {QStringLiteral("Bmatrix*"), QStringLiteral("Bmatrix")},
      {QStringLiteral("vmatrix*"), QStringLiteral("vmatrix")},
      {QStringLiteral("Vmatrix*"), QStringLiteral("Vmatrix")},
      {QStringLiteral("subarray"), QStringLiteral("smallmatrix")},
  };
  return names.value(name, name);
}

QString rewriteAliases(const QString& s) {
  QString out;
  out.reserve(s.size());
  int i = 0;
  while (i < s.size()) {
    if (s.at(i) != QLatin1Char('\\')) {
      out += s.at(i++);
      continue;
    }
    const int nameEnd = commandEnd(s, i);
    const QString name = s.mid(i + 1, nameEnd - i - 1);
    int at = nameEnd;
    QString a, b;
    if (simpleAliases().contains(name)) {
      out += simpleAliases().value(name);
      // `\bm x` must not become `\boldsymbolx`.
      if (!out.isEmpty() && out.back().isLetter() && at < s.size() && s.at(at).isLetter()) out += QLatin1Char(' ');
      i = at;
    } else if (extensibleArrows().contains(name)) {
      const bool hasBelow = takeOptional(s, at, &b);
      takeGroup(s, at, &a);
      QString arrow = extensibleArrows().value(name);
      if (!a.trimmed().isEmpty()) arrow = QStringLiteral("\\overset{") + a + QStringLiteral("}{") + arrow + QLatin1Char('}');
      if (hasBelow && !b.trimmed().isEmpty())
        arrow = QStringLiteral("\\underset{") + b + QStringLiteral("}{") + arrow + QLatin1Char('}');
      out += QStringLiteral("\\mathrel{") + arrow + QLatin1Char('}');
      i = at;
    } else if ((name == QLatin1String("begin") || name == QLatin1String("end")) && takeGroup(s, at, &a)) {
      const QString env = a.trimmed();
      const QString alias = environmentAlias(env);
      if (name == QLatin1String("begin") && env == QLatin1String("rcases")) {
        out += QStringLiteral("\\left.\\begin{array}{ll}");
      } else if (name == QLatin1String("end") && env == QLatin1String("rcases")) {
        out += QStringLiteral("\\end{array}\\right\\}");
      } else {
        out += QLatin1Char('\\') + name + QLatin1Char('{') + alias + QLatin1Char('}');
        // `pmatrix*` takes a column alignment; `subarray` its column spec.
        if (name == QLatin1String("begin") && (env.endsWith(QLatin1Char('*')) || env == QLatin1String("subarray"))) {
          int next = at;
          if (env == QLatin1String("subarray") ? takeGroup(s, next, &b) : takeOptional(s, next, &b)) at = next;
        }
        if (env == QLatin1String("dcases") && name == QLatin1String("begin")) out += QStringLiteral("\\displaystyle ");
      }
      i = at;
    } else if (name == QLatin1String("mkern") || name == QLatin1String("mskip")) {
      // `\mkern3mu`: math units are eighteenths of an em.
      static const QRegularExpression length(QStringLiteral("^\\s*(-?[0-9]*\\.?[0-9]+)\\s*mu"));
      const auto m = length.match(QStringView(s).mid(at));
      if (m.hasMatch()) {
        out += QStringLiteral("\\hspace{") + QString::number(m.captured(1).toDouble() / 18.0, 'g', 4) +
               QStringLiteral("em}");
        i = at + int(m.capturedLength());
      } else {
        out += s.mid(i, nameEnd - i);
        i = nameEnd;
      }
    } else if (name == QLatin1String("verb") && at < s.size() && !s.at(at).isLetter() && !s.at(at).isSpace()) {
      const int close = s.indexOf(s.at(at), at + 1);
      if (close < 0) {
        out += s.mid(i, nameEnd - i);
        i = nameEnd;
      } else {
        out += QStringLiteral("\\texttt{") + s.mid(at + 1, close - at - 1) + QLatin1Char('}');
        i = close + 1;
      }
    } else if (name == QLatin1String("unicode") && takeGroup(s, at, &a)) {
      // `\unicode{65}`, `\unicode{x41}`, `\unicode{0x41}`
      QString code = a.trimmed();
      bool ok = false;
      uint value = 0;
      if (code.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) value = code.mid(2).toUInt(&ok, 16);
      else if (code.startsWith(QLatin1Char('x'), Qt::CaseInsensitive)) value = code.mid(1).toUInt(&ok, 16);
      else value = code.toUInt(&ok, 10);
      if (ok && value > 0x20 && value <= 0x10FFFF && QChar::isPrint(char32_t(value)))
        out += QStringLiteral("\\text{") + QString::fromUcs4(reinterpret_cast<const char32_t*>(&value), 1) +
               QLatin1Char('}');
      i = at;
    } else if (name == QLatin1String("cancelto") && takeGroup(s, at, &a) && takeGroup(s, at, &b)) {
      out += QStringLiteral("{\\cancel{") + b + QStringLiteral("}}^{") + a + QLatin1Char('}');
      i = at;
    } else if (name == QLatin1String("label") && takeGroup(s, at, &a)) {
      i = at;
    } else if ((name == QLatin1String("ref") || name == QLatin1String("eqref")) && takeGroup(s, at, &a)) {
      out += name == QLatin1String("eqref") ? QStringLiteral("\\text{(") + a + QStringLiteral(")}")
                                            : QStringLiteral("\\text{") + a + QLatin1Char('}');
      i = at;
    } else if (name == QLatin1String("href") && takeGroup(s, at, &a) && takeGroup(s, at, &b)) {
      out += QLatin1Char('{') + b + QLatin1Char('}');
      i = at;
    } else if (name == QLatin1String("url") && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\texttt{") + a + QLatin1Char('}');
      i = at;
    } else if ((name == QLatin1String("bra") || name == QLatin1String("Bra")) && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\left\\langle ") + a + QStringLiteral("\\right|");
      i = at;
    } else if ((name == QLatin1String("ket") || name == QLatin1String("Ket")) && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\left|") + a + QStringLiteral("\\right\\rangle ");
      i = at;
    } else if ((name == QLatin1String("braket") || name == QLatin1String("Braket")) && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\left\\langle ") + a + QStringLiteral("\\right\\rangle ");
      i = at;
    } else if (name == QLatin1String("abs") && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\left|") + a + QStringLiteral("\\right|");
      i = at;
    } else if (name == QLatin1String("norm") && takeGroup(s, at, &a)) {
      out += QStringLiteral("\\left\\|") + a + QStringLiteral("\\right\\|");
      i = at;
    } else {
      out += s.mid(i, nameEnd - i);
      i = nameEnd;
    }
  }
  return out;
}

// ---- \ce{...} and \pu{...} (mhchem), translated to plain TeX ----------------

QString chemFormula(const QString& token);

// `->[above][below]`: the optional texts after an arrow, each read as \ce.
QString chemArrow(const QString& arrow, const QString& above, const QString& below) {
  QString base;
  if (arrow == QLatin1String("->")) base = QStringLiteral("\\longrightarrow");
  else if (arrow == QLatin1String("<-")) base = QStringLiteral("\\longleftarrow");
  else if (arrow == QLatin1String("<->")) base = QStringLiteral("\\longleftrightarrow");
  else if (arrow == QLatin1String("<-->")) base = QStringLiteral("\\rightleftarrows");
  else base = QStringLiteral("\\rightleftharpoons");  // <=>, <=>>, <<=>
  if (above.isEmpty() && below.isEmpty()) return base;
  if (arrow == QLatin1String("->") || arrow == QLatin1String("<-")) {
    const QString name = arrow == QLatin1String("->") ? QStringLiteral("\\xrightarrow") : QStringLiteral("\\xleftarrow");
    return name + (below.isEmpty() ? QString() : QLatin1Char('[') + below + QLatin1Char(']')) + QLatin1Char('{') + above +
           QLatin1Char('}');
  }
  QString out = base;
  if (!below.isEmpty()) out = QStringLiteral("\\underset{") + below + QStringLiteral("}{") + out + QLatin1Char('}');
  if (!above.isEmpty()) out = QStringLiteral("\\overset{") + above + QStringLiteral("}{") + out + QLatin1Char('}');
  return out;
}

QString chemText(const QString& text);

// `[...]` after an arrow; `at` is on the `[`. Returns the text and moves `at` past `]`.
QString bracketArgument(const QString& s, int& at) {
  int depth = 0;
  for (int i = at; i < s.size(); ++i) {
    if (s.at(i) == QLatin1Char('[') || s.at(i) == QLatin1Char('{')) ++depth;
    else if ((s.at(i) == QLatin1Char(']') || s.at(i) == QLatin1Char('}')) && --depth == 0) {
      const QString inner = s.mid(at + 1, i - at - 1);
      at = i + 1;
      return inner;
    }
  }
  const QString inner = s.mid(at + 1);
  at = s.size();
  return inner;
}

// A superscript or subscript body: `{...}` as is, else a charge (`2+`, `-`,
// `3`) or one character.
QString scriptBody(const QString& s, int& at) {
  if (at >= s.size()) return QString();
  if (s.at(at) == QLatin1Char('{')) {
    const int close = matchingBrace(s, at);
    const int end = close < 0 ? s.size() : close;
    const QString inner = s.mid(at + 1, end - at - 1);
    at = close < 0 ? s.size() : close + 1;
    return inner;
  }
  int end = at;
  while (end < s.size() && (s.at(end).isDigit() || s.at(end) == QLatin1Char('.'))) ++end;
  if (end < s.size() && (s.at(end) == QLatin1Char('+') || s.at(end) == QLatin1Char('-'))) ++end;
  if (end == at) ++end;
  const QString body = s.mid(at, end - at);
  at = end;
  return body;
}

QString chargeTex(QString charge) {
  charge.replace(QLatin1Char('-'), QStringLiteral("{-}"));
  return charge;
}

// One species: `2H2O`, `SO4^2-`, `Fe^{3+}`, `^{14}_{6}C`, `(aq)`, `CuSO4*5H2O`,
// `CH3-CH=CH2`.
QString chemFormula(const QString& token) {
  QString out;
  int i = 0;
  // A leading coefficient (`2`, `1/2`) stays upright before the formula.
  int coef = 0;
  while (coef < token.size() && (token.at(coef).isDigit() || token.at(coef) == QLatin1Char('/') ||
                                 token.at(coef) == QLatin1Char('.')))
    ++coef;
  if (coef > 0 && coef < token.size() && (token.at(coef).isLetter() || token.at(coef) == QLatin1Char('(') ||
                                          token.at(coef) == QLatin1Char('[') || token.at(coef) == QLatin1Char('\\'))) {
    out += token.left(coef) + QStringLiteral("\\,");
    i = coef;
  } else if (coef == token.size()) {
    return token;  // a bare number
  }
  bool hasBase = false;    // something a script can attach to
  bool prescript = false;  // the last thing was `{}^{14}`, so `_{6}` joins it
  while (i < token.size()) {
    const QChar c = token.at(i);
    if (c != QLatin1Char('^') && c != QLatin1Char('_')) prescript = false;
    if (c == QLatin1Char('$')) {  // math passes through
      const int close = token.indexOf(QLatin1Char('$'), i + 1);
      const int end = close < 0 ? token.size() : close;
      out += token.mid(i + 1, end - i - 1);
      i = end + 1;
      hasBase = true;
    } else if (c == QLatin1Char('\\')) {
      const int end = commandEnd(token, i);
      out += token.mid(i, end - i);
      i = end;
      hasBase = true;
    } else if (c.isUpper()) {
      int end = i + 1;
      while (end < token.size() && token.at(end).isLower()) ++end;
      out += QStringLiteral("\\mathrm{") + token.mid(i, end - i) + QLatin1Char('}');
      i = end;
      hasBase = true;
    } else if (c.isLetter() && c.unicode() > 0x7F) {  // words (`催化剂`) set as text
      int end = i + 1;
      while (end < token.size() && token.at(end).isLetter() && token.at(end).unicode() > 0x7F) ++end;
      out += QStringLiteral("\\text{") + token.mid(i, end - i) + QLatin1Char('}');
      i = end;
      hasBase = true;
    } else if (c.isLower()) {  // (aq), (s), a lone lowercase name
      int end = i + 1;
      while (end < token.size() && token.at(end).isLetter()) ++end;
      out += QStringLiteral("\\mathrm{") + token.mid(i, end - i) + QLatin1Char('}');
      i = end;
      hasBase = true;
    } else if (c.isDigit()) {
      int end = i;
      while (end < token.size() && token.at(end).isDigit()) ++end;
      // A count after an atom (`H2`, `NH4+`); charges take `^` (`Fe^3+`).
      if (hasBase) {
        out += QStringLiteral("_{") + token.mid(i, end - i) + QLatin1Char('}');
      } else {
        out += token.mid(i, end - i);
      }
      i = end;
    } else if (c == QLatin1Char('^') || c == QLatin1Char('_')) {
      ++i;
      const QString body = scriptBody(token, i);
      if (!hasBase && !prescript) out += QStringLiteral("{}");  // an isotope's mass and atomic number
      prescript = !hasBase;
      out += c + QStringLiteral("{") + (c == QLatin1Char('^') ? chargeTex(body) : body) + QLatin1Char('}');
    } else if (c == QLatin1Char('+') || c == QLatin1Char('-')) {
      // A trailing sign is a charge; a dash between atoms is a bond.
      const bool trailing = i + 1 == token.size() || token.at(i + 1) == QLatin1Char('(');
      if (trailing || c == QLatin1Char('+')) {
        int end = i;
        while (end < token.size() && (token.at(end) == QLatin1Char('+') || token.at(end) == QLatin1Char('-'))) ++end;
        out += QStringLiteral("^{") + chargeTex(token.mid(i, end - i)) + QLatin1Char('}');
        i = end;
      } else {
        out += QStringLiteral("{-}");
        ++i;
      }
    } else if (c == QLatin1Char('=')) {
      out += QStringLiteral("{=}");
      ++i;
    } else if (c == QLatin1Char('#')) {
      out += QStringLiteral("{\\equiv}");
      ++i;
    } else if (c == QLatin1Char('*') || c == QChar(0x00B7)) {
      out += QStringLiteral("\\cdot ");
      ++i;
      hasBase = false;
      // The coefficient of the hydrate (`*5H2O`) stays upright.
      int end = i;
      while (end < token.size() && token.at(end).isDigit()) ++end;
      out += token.mid(i, end - i);
      i = end;
    } else {
      out += c;
      ++i;
      hasBase = c == QLatin1Char(')') || c == QLatin1Char(']');
    }
  }
  return out;
}

QString chemText(const QString& text) {
  QString out;
  const QString s = text.trimmed();
  int i = 0;
  const auto atSpace = [&](int at) { return at >= s.size() || s.at(at).isSpace(); };
  const auto separate = [&]() {
    if (!out.isEmpty() && !out.endsWith(QLatin1Char(' '))) out += QLatin1Char(' ');
  };
  while (i < s.size()) {
    if (s.at(i).isSpace()) { ++i; continue; }
    // Arrows, longest first.
    static const char* arrows[] = {"<=>>", "<<=>", "<-->", "<=>", "<->", "->", "<-"};
    bool matched = false;
    for (const char* arrow : arrows) {
      const QString a = QLatin1String(arrow);
      if (!s.mid(i).startsWith(a)) continue;
      int at = i + a.size();
      QString above, below;
      if (at < s.size() && s.at(at) == QLatin1Char('[')) above = chemText(bracketArgument(s, at));
      if (at < s.size() && s.at(at) == QLatin1Char('[')) below = chemText(bracketArgument(s, at));
      separate();
      out += QStringLiteral("\\mathrel{") + chemArrow(a, above, below) + QStringLiteral("} ");
      i = at;
      matched = true;
      break;
    }
    if (matched) continue;
    const QChar c = s.at(i);
    // A lone `+`, `=`, `^` (gas) or `v` (precipitate) between spaces.
    if (atSpace(i + 1) && (i == 0 || s.at(i - 1).isSpace())) {
      QString op;
      if (c == QLatin1Char('+')) op = QStringLiteral("+");
      else if (c == QLatin1Char('=')) op = QStringLiteral("=");
      else if (c == QLatin1Char('^')) op = QStringLiteral("\\uparrow");
      else if (c == QLatin1Char('v')) op = QStringLiteral("\\downarrow");
      if (!op.isEmpty()) {
        separate();
        out += op + QLatin1Char(' ');
        ++i;
        continue;
      }
    }
    // A species runs to the next space (braces and `$...$` kept whole).
    int end = i, depth = 0;
    bool math = false;
    while (end < s.size()) {
      const QChar d = s.at(end);
      if (d == QLatin1Char('$')) math = !math;
      else if (!math && d == QLatin1Char('{')) ++depth;
      else if (!math && d == QLatin1Char('}')) --depth;
      else if (!math && depth <= 0 && d.isSpace()) break;
      if (!math && depth <= 0 && (s.mid(end).startsWith(QStringLiteral("->")) ||
                                  s.mid(end).startsWith(QStringLiteral("<-")) ||
                                  s.mid(end).startsWith(QStringLiteral("<=")) || s.mid(end).startsWith(QStringLiteral("<<"))) &&
          end > i)
        break;
      ++end;
    }
    separate();
    out += QLatin1Char('{') + chemFormula(s.mid(i, end - i)) + QLatin1Char('}');
    i = end;
  }
  return out.trimmed();
}

// `\pu{123 kJ/mol}`: the number as is, the unit upright.
QString physicalUnit(const QString& text) {
  const QString s = text.trimmed();
  int split = 0;
  // A command (`\mu`, `\Omega`) starts the unit, not the number.
  while (split < s.size() && !s.at(split).isLetter() && s.at(split) != QLatin1Char('%') &&
         s.at(split) != QLatin1Char('\\'))
    ++split;
  QString number = s.left(split).trimmed();
  number.replace(QLatin1Char('*'), QStringLiteral("\\times "));
  QString unit = s.mid(split).trimmed();
  if (unit.isEmpty()) return number;
  QString upright;
  for (int i = 0; i < unit.size(); ++i) {
    const QChar c = unit.at(i);
    if (c == QLatin1Char('\\')) {
      // Copy a command whole, and keep it apart from a letter after it.
      const int end = commandEnd(unit, i);
      upright += unit.mid(i, end - i);
      if (end - i > 2 && end < unit.size() && unit.at(end).isLetter()) upright += QLatin1Char(' ');
      i = end - 1;
    } else if (c.isSpace() || c == QLatin1Char('*') || c == QChar(0x00B7)) upright += QStringLiteral("\\,");
    else if (c == QLatin1Char('^')) {
      ++i;
      upright += QStringLiteral("^{") + chargeTex(scriptBody(unit, i)) + QLatin1Char('}');
      --i;
    } else if (c == QLatin1Char('%')) upright += QStringLiteral("\\%");
    else upright += c;
  }
  return (number.isEmpty() ? QString() : number + QStringLiteral("\\,")) + QStringLiteral("\\mathrm{") + upright +
         QLatin1Char('}');
}

// Replaces every `\ce{...}` and `\pu{...}` with its translation.
QString rewriteChemistry(const QString& s) {
  QString out;
  int i = 0;
  while (i < s.size()) {
    if (s.at(i) != QLatin1Char('\\')) { out += s.at(i++); continue; }
    const int nameEnd = commandEnd(s, i);
    const QString name = s.mid(i, nameEnd - i);
    if (name == QLatin1String("\\ce") || name == QLatin1String("\\pu")) {
      int open = nameEnd;
      while (open < s.size() && s.at(open).isSpace()) ++open;
      const int close = open < s.size() && s.at(open) == QLatin1Char('{') ? matchingBrace(s, open) : -1;
      if (close >= 0) {
        const QString inner = s.mid(open + 1, close - open - 1);
        out += QLatin1Char('{') + (name == QLatin1String("\\ce") ? chemText(inner) : physicalUnit(inner)) +
               QLatin1Char('}');
        i = close + 1;
        continue;
      }
    }
    out += name;
    i = nameEnd;
  }
  return out;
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


bool bracesBalanced(const QString& s) {
  int depth = 0;
  for (int i = 0; i < s.size(); ++i) {
    const QChar c = s.at(i);
    if (c == QLatin1Char('\\')) {
      ++i;  // `\{` and `\}` are characters, not groups
      continue;
    }
    if (c == QLatin1Char('{')) ++depth;
    else if (c == QLatin1Char('}') && --depth < 0) return false;
  }
  return depth == 0;
}

bool environmentsBalanced(const QString& s) {
  static const QRegularExpression marker(QStringLiteral("\\\\(begin|end)\\s*\\{([^{}]*)\\}"));
  QStringList open;
  for (auto it = marker.globalMatch(s); it.hasNext();) {
    const auto m = it.next();
    // `\\begin` is a line break followed by the word, not an environment.
    int slashes = 0;
    for (int k = int(m.capturedStart()) - 1; k >= 0 && s.at(k) == QLatin1Char('\\'); --k) ++slashes;
    if (slashes % 2) continue;
    if (m.captured(1) == QLatin1String("begin")) open.append(m.captured(2).trimmed());
    else if (open.isEmpty() || open.takeLast() != m.captured(2).trimmed()) return false;
  }
  return open.isEmpty();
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
  // The renderer reads past an unclosed group or environment (`\mathbb{`
  // while typing) and can crash, so those never reach it.
  if (!bracesBalanced(out)) return fail(ui::tr("公式的花括号不配对"));
  if (!environmentsBalanced(out)) return fail(ui::tr("公式的 \\begin 与 \\end 不配对"));
  return rewriteColor(rewriteChemistry(rewriteAliases(out)));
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
