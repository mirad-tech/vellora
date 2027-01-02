#include "code_highlight.h"

#include <QHash>
#include <QSet>
#include <QStringList>

#include "theme.h"

namespace codehighlight {
namespace {

bool inList(QStringView value, std::initializer_list<const char*> items) {
  for (const char* item : items) {
    if (value == QLatin1StringView(item)) return true;
  }
  return false;
}

QSet<QString> wordSet(const char* words) {
  const QStringList list = QString::fromLatin1(words).split(QLatin1Char(' '), Qt::SkipEmptyParts);
  return QSet<QString>(list.cbegin(), list.cend());
}

QString normalizedLanguage(const QString& value) {
  QString tag = value.trimmed().toLower();
  if (tag.startsWith(QStringLiteral("language-"))) tag.remove(0, 9);
  if (inList(tag, {"sh", "zsh"})) return QStringLiteral("bash");
  if (inList(tag, {"md", "mkd", "mkdown"})) return QStringLiteral("markdown");
  if (inList(tag, {"html", "xhtml", "rss", "atom", "xjb", "xsd", "xsl", "plist", "wsf", "svg"}))
    return QStringLiteral("xml");
  return tag;
}

bool isJavaScript(const QString& language) {
  return inList(language, {"javascript", "js", "typescript", "ts", "mjs", "cjs", "mts", "cts", "jsx", "tsx"});
}

bool lineBreak(QChar ch) {
  return ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QChar::LineSeparator ||
         ch == QChar::ParagraphSeparator;
}

bool wordStart(QChar ch) {
  return ch.isLetter() || ch == QLatin1Char('_') || ch == QLatin1Char('$');
}

bool wordPart(QChar ch) { return wordStart(ch) || ch.isDigit(); }

QTextCharFormat tokenFormat(bool strong = false, bool comment = false) {
  QTextCharFormat format;
  format.setForeground(strong ? theme::text() : theme::muted());
  if (strong) format.setFontWeight(QFont::DemiBold);
  if (comment) format.setFontItalic(true);
  return format;
}

struct LexerFormats {
  QTextCharFormat muted = tokenFormat();
  QTextCharFormat strong = tokenFormat(true);
  QTextCharFormat comment = tokenFormat(false, true);
  QTextCharFormat emphasis = [] {
    QTextCharFormat fmt;
    fmt.setFontItalic(true);
    return fmt;
  }();
};

void appendRange(QList<QTextLayout::FormatRange>& result, qsizetype begin, qsizetype end,
                 const QTextCharFormat& format) {
  if (end > begin) result.append({int(begin), int(end - begin), format});
}

bool startsAt(const QString& text, qsizetype at, const char* literal) {
  return QStringView(text).mid(at).startsWith(QLatin1StringView(literal));
}

qsizetype scanThrough(const QString& text, qsizetype at, const char* terminator) {
  const QString token = QString::fromLatin1(terminator);
  const qsizetype end = text.indexOf(token, at);
  return end < 0 ? text.size() : end + token.size();
}

qsizetype scanEndOfLine(const QString& text, qsizetype at) {
  const qsizetype size = text.size();
  while (at < size && !lineBreak(text.at(at))) ++at;
  return at;
}

qsizetype scanQuotedToken(const QString& text, qsizetype begin, bool allowEscape,
                          bool stopAtLineBreak = false) {
  const qsizetype size = text.size();
  const QChar quote = text.at(begin);
  qsizetype i = begin + 1;
  while (i < size) {
    const QChar current = text.at(i);
    if (allowEscape && current == QLatin1Char('\\')) {
      i = qMin(size, i + 2);
      continue;
    }
    if (current == quote) return i + 1;
    if (stopAtLineBreak && lineBreak(current)) break;
    ++i;
  }
  return i;
}

qsizetype scanWord(const QString& text, qsizetype begin, QLatin1StringView extra = {}) {
  const qsizetype size = text.size();
  qsizetype i = begin + 1;
  while (i < size && (wordPart(text.at(i)) || (!extra.isEmpty() && extra.contains(text.at(i))))) ++i;
  return i;
}

// Letters, digits and '_' only: in C, C++, Java, Go, Rust and Python '$' ends a word.
qsizetype scanIdentifier(const QString& text, qsizetype begin) {
  const qsizetype size = text.size();
  qsizetype i = begin + 1;
  while (i < size && (text.at(i).isLetterOrNumber() || text.at(i) == QLatin1Char('_'))) ++i;
  return i;
}

qsizetype scanNumberWithUnit(const QString& text, qsizetype begin) {
  const qsizetype size = text.size();
  qsizetype i = begin + 1;
  while (i < size && (text.at(i).isLetterOrNumber() || QStringLiteral(".%").contains(text.at(i)))) {
    ++i;
  }
  return i;
}

bool tryScanMarkdownLineStart(const QString& text, qsizetype& i, bool& atLineStart,
                              const LexerFormats& fmt, QList<QTextLayout::FormatRange>& result) {
  const qsizetype size = text.size();
  const qsizetype begin = i;
  const QChar ch = text.at(i);
  const qsizetype lineEnd = scanEndOfLine(text, i);

  if (ch == QLatin1Char('#')) {
    qsizetype end = i;
    while (end < lineEnd && text.at(end) == QLatin1Char('#')) ++end;
    if (end - i <= 6 && (end == lineEnd || text.at(end).isSpace())) {
      i = lineEnd;
      appendRange(result, begin, i, fmt.strong);
      return true;
    }
  }
  if (startsAt(text, i, "```") || startsAt(text, i, "~~~")) {
    const QString fence = text.mid(i, 3);
    i = lineEnd;
    while (i < size) {
      ++i;
      const qsizetype nextEnd = scanEndOfLine(text, i);
      if (text.mid(i, nextEnd - i).trimmed().startsWith(fence)) {
        i = nextEnd;
        break;
      }
      i = nextEnd;
    }
    appendRange(result, begin, i, fmt.muted);
    return true;
  }
  if (ch == QLatin1Char('>')) {
    i = lineEnd;
    appendRange(result, begin, i, fmt.comment);
    return true;
  }
  if (QStringLiteral("-*+").contains(ch) && i + 1 < size && text.at(i + 1).isSpace()) {
    ++i;
    appendRange(result, begin, i, fmt.muted);
    atLineStart = false;
    return true;
  }
  if (ch.isDigit()) {
    qsizetype end = i + 1;
    while (end < size && text.at(end).isDigit()) ++end;
    if (end + 1 < size && QStringLiteral(".)").contains(text.at(end)) &&
        text.at(end + 1).isSpace()) {
      i = end + 1;
      appendRange(result, begin, i, fmt.muted);
      atLineStart = false;
      return true;
    }
  }
  const QString line = text.mid(i, lineEnd - i).trimmed();
  if (!line.isEmpty() &&
      (line == QString(line.size(), QLatin1Char('=')) ||
       line == QString(line.size(), QLatin1Char('-')))) {
    i = lineEnd;
    appendRange(result, begin, i, fmt.strong);
    return true;
  }
  return false;
}

// text.indexOf(needle, from) for a scan that only moves forward: an earlier
// answer still holds for a later `from` it does not pass, so no stretch of
// text is searched twice and a line full of unmatched delimiters stays linear.
template <typename Needle>
class ForwardFind {
 public:
  ForwardFind(const QString& text, Needle needle) : text_(&text), needle_(std::move(needle)) {}
  qsizetype from(qsizetype at) {
    if (searchedFrom_ < 0 || at < searchedFrom_ || (found_ >= 0 && found_ < at)) {
      searchedFrom_ = at;
      found_ = text_->indexOf(needle_, at);
    }
    return found_;
  }

 private:
  const QString* text_;
  Needle needle_;
  qsizetype searchedFrom_ = -1;
  qsizetype found_ = -1;
};

QList<QTextLayout::FormatRange> markdownRanges(const QString& text) {
  QList<QTextLayout::FormatRange> result;
  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;
  bool atLineStart = true;
  // The end of the line holding `at`, remembered for the rest of that line.
  qsizetype lineFrom = -1, lineTo = -1;
  auto lineEndAt = [&](qsizetype at) {
    if (lineFrom < 0 || at < lineFrom || at > lineTo) {
      lineFrom = at;
      lineTo = scanEndOfLine(text, at);
    }
    return lineTo;
  };
  ForwardFind<QString> findStar(text, QStringLiteral("*")), findStars(text, QStringLiteral("**"));
  ForwardFind<QString> findUnderscore(text, QStringLiteral("_")), findUnderscores(text, QStringLiteral("__"));
  ForwardFind<QChar> findLabelEnd(text, QLatin1Char(']')), findTargetEnd(text, QLatin1Char(')'));
  QHash<qsizetype, ForwardFind<QString>> findFence;

  while (i < size) {
    const qsizetype begin = i;
    const QChar ch = text.at(i);
    if (lineBreak(ch)) {
      ++i;
      atLineStart = true;
      continue;
    }
    if (ch.isSpace()) {
      ++i;
      continue;
    }
    if (startsAt(text, i, "<!--")) {
      i = scanThrough(text, i + 4, "-->");
      appendRange(result, begin, i, fmt.comment);
      atLineStart = false;
      continue;
    }
    if (atLineStart && tryScanMarkdownLineStart(text, i, atLineStart, fmt, result)) {
      continue;
    }
    atLineStart = false;

    if (ch == QLatin1Char('\\')) {
      i = qMin(size, i + 2);
      continue;
    }
    if (ch == QLatin1Char('`')) {
      qsizetype end = i;
      while (end < size && text.at(end) == ch) ++end;
      const QString fence = text.mid(i, end - i);
      auto finder = findFence.find(fence.size());
      if (finder == findFence.end()) finder = findFence.insert(fence.size(), ForwardFind<QString>(text, fence));
      const qsizetype close = finder->from(end);
      i = close < 0 ? end : close + fence.size();
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch == QLatin1Char('*') || ch == QLatin1Char('_')) {
      const bool bold = i + 1 < size && text.at(i + 1) == ch;
      const qsizetype width = bold ? 2 : 1;
      auto& finder = ch == QLatin1Char('*') ? (bold ? findStars : findStar) : (bold ? findUnderscores : findUnderscore);
      const qsizetype close = finder.from(i + width);
      if (close >= 0 && close < lineEndAt(i)) {
        i = close + width;
        appendRange(result, begin, i, bold ? fmt.strong : fmt.emphasis);
        continue;
      }
    }
    if (ch == QLatin1Char('[') || startsAt(text, i, "![")) {
      const qsizetype lineEnd = lineEndAt(i);
      const qsizetype label = findLabelEnd.from(i + 1);
      if (label >= 0 && label < lineEnd && label + 1 < size &&
          text.at(label + 1) == QLatin1Char('(')) {
        const qsizetype close = findTargetEnd.from(label + 2);
        if (close >= 0 && close < lineEnd) {
          i = close + 1;
          appendRange(result, begin, i, fmt.muted);
          continue;
        }
      }
    }
    ++i;
  }
  return result;
}

QList<QTextLayout::FormatRange> xmlRanges(const QString& text) {
  QList<QTextLayout::FormatRange> result;
  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;
  bool insideTag = false;
  bool tagName = false;
  bool declaration = false;

  while (i < size) {
    const qsizetype begin = i;
    const QChar ch = text.at(i);
    if (lineBreak(ch) || ch.isSpace()) {
      ++i;
      continue;
    }
    if (startsAt(text, i, "<!--")) {
      i = scanThrough(text, i + 4, "-->");
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (startsAt(text, i, "<![CDATA[")) {
      i = scanThrough(text, i + 9, "]]>");
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch == QLatin1Char('<')) {
      ++i;
      insideTag = true;
      tagName = true;
      declaration = false;
      if (i < size && text.at(i) == QLatin1Char('/')) {
        ++i;
      } else if (i < size && QStringLiteral("!?").contains(text.at(i))) {
        ++i;
        declaration = true;
      }
      continue;
    }
    if (insideTag && ch == QLatin1Char('>')) {
      insideTag = false;
      ++i;
      continue;
    }
    if (ch == QLatin1Char('&')) {
      const qsizetype close = text.indexOf(QLatin1Char(';'), i + 1);
      if (close >= 0 && close - i <= 32) {
        i = close + 1;
        appendRange(result, begin, i, fmt.muted);
        continue;
      }
    }
    if (!insideTag) {
      ++i;
      continue;
    }
    if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
      i = scanQuotedToken(text, begin, true);
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch.isDigit()) {
      i = scanNumberWithUnit(text, begin);
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (wordStart(ch) || ch == QLatin1Char('-')) {
      i = scanWord(text, begin, QLatin1StringView("-:"));
      appendRange(result, begin, i, tagName && !declaration ? fmt.strong : fmt.muted);
      tagName = false;
      continue;
    }
    ++i;
  }
  return result;
}

QList<QTextLayout::FormatRange> bashRanges(const QString& text) {
  static const QSet<QString> shellKeywords = wordSet(
      "if then else elif fi for while until do done case esac in function select time coproc");
  static const QSet<QString> shellBuiltins = wordSet(
      "echo printf read cd pwd export local declare typeset readonly unset set shift source eval "
      "exec exit return break continue test trap wait true false alias unalias let getopts command");

  QList<QTextLayout::FormatRange> result;
  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;

  while (i < size) {
    const qsizetype begin = i;
    const QChar ch = text.at(i);
    if (lineBreak(ch) || ch.isSpace()) {
      ++i;
      continue;
    }
    if (ch == QLatin1Char('#') &&
        (i == 0 || text.at(i - 1).isSpace() || lineBreak(text.at(i - 1)) ||
         QStringLiteral(";|&(").contains(text.at(i - 1)))) {
      i = scanEndOfLine(text, i);
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char('`')) {
      i = scanQuotedToken(text, begin, ch != QLatin1Char('\''));
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch == QLatin1Char('$')) {
      ++i;
      if (i < size && text.at(i) == QLatin1Char('{')) {
        i = scanThrough(text, i + 1, "}");
      } else if (i < size && QStringLiteral("?#!@$*0123456789").contains(text.at(i))) {
        ++i;
      } else {
        while (i < size && wordPart(text.at(i))) ++i;
      }
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch.isDigit()) {
      i = scanNumberWithUnit(text, begin);
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (wordStart(ch) || ch == QLatin1Char('-')) {
      i = scanWord(text, begin, QLatin1StringView("-"));
      const QString word = text.mid(begin, i - begin);
      if (shellKeywords.contains(word)) {
        appendRange(result, begin, i, fmt.strong);
      } else if (shellBuiltins.contains(word) || (i < size && text.at(i) == QLatin1Char('='))) {
        appendRange(result, begin, i, fmt.muted);
      }
      continue;
    }
    ++i;
  }
  return result;
}

QList<QTextLayout::FormatRange> cssRanges(const QString& text) {
  QList<QTextLayout::FormatRange> result;
  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;
  int cssDepth = 0;

  while (i < size) {
    const qsizetype begin = i;
    const QChar ch = text.at(i);
    if (lineBreak(ch) || ch.isSpace()) {
      ++i;
      continue;
    }
    if (startsAt(text, i, "/*")) {
      i = scanThrough(text, i + 2, "*/");
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
      i = scanQuotedToken(text, begin, true);
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch == QLatin1Char('{')) {
      ++cssDepth;
      ++i;
      continue;
    }
    if (ch == QLatin1Char('}')) {
      cssDepth = qMax(0, cssDepth - 1);
      ++i;
      continue;
    }
    if (ch == QLatin1Char('@') || ch == QLatin1Char('#') || ch == QLatin1Char('.') ||
        ch == QLatin1Char(':')) {
      i = scanWord(text, begin, QLatin1StringView("-"));
      if (i > begin + 1) {
        appendRange(result, begin, i, ch == QLatin1Char('@') ? fmt.strong : fmt.muted);
      }
      continue;
    }
    if (ch.isDigit()) {
      i = scanNumberWithUnit(text, begin);
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (wordStart(ch) || ch == QLatin1Char('-')) {
      i = scanWord(text, begin, QLatin1StringView("-"));
      appendRange(result, begin, i, cssDepth == 0 ? fmt.strong : fmt.muted);
      continue;
    }
    ++i;
  }
  return result;
}

// C, C++, Java, Go, Rust and Python: one lexer, a spec per language. Same
// token weights as the legacy grammars above: keywords, declared names and
// calls semibold; types, literals, numbers, strings and meta (preprocessor
// lines, annotations, decorators, macros) muted; comments italic.
struct ProgramSpec {
  QSet<QString> keywords;
  QSet<QString> types;      // primitive and standard type names: muted
  QSet<QString> literals;   // true/false/null-likes: muted
  QSet<QString> builtins;   // well-known functions: muted, not semibold
  QSet<QString> declarers;  // the word after one of these is a declared name
  bool slashComments = true;
  bool nestedBlockComments = false;  // Rust
  bool hashComments = false;         // Python
  bool preprocessor = false;         // C, C++: '#' at line start
  bool annotations = false;          // Java @Name, Python @decorator
  bool cppStrings = false;           // L"", u8"", R"delim(...)delim"
  bool pythonStrings = false;        // r"", b'', f"""..."""
  bool rustStrings = false;          // b"", r#"..."#, lifetimes, macros!
  bool backtickRaw = false;          // Go `raw`
  bool tripleDoubleQuote = false;    // Java """text block"""
  bool digitSeparatorQuote = false;  // C++14 1'000'000
};

bool atLineStartBefore(const QString& text, qsizetype at) {
  for (qsizetype j = at - 1; j >= 0; --j) {
    const QChar c = text.at(j);
    if (lineBreak(c)) return true;
    if (!c.isSpace()) return false;
  }
  return true;
}

// From an opening quote at `at`: a string that may span lines (triple quotes)
// or not. Returns the end offset.
qsizetype scanPythonString(const QString& text, qsizetype at) {
  const qsizetype size = text.size();
  const QChar quote = text.at(at);
  if (at + 2 < size && text.at(at + 1) == quote && text.at(at + 2) == quote) {
    qsizetype i = at + 3;
    while (i < size) {
      if (text.at(i) == QLatin1Char('\\')) {
        i = qMin(size, i + 2);
        continue;
      }
      if (text.at(i) == quote && i + 2 < size && text.at(i + 1) == quote && text.at(i + 2) == quote)
        return i + 3;
      ++i;
    }
    return size;
  }
  return scanQuotedToken(text, at, true, true);
}

// Rust raw string from the 'r' at `at`: r"..." or r#"..."#, any number of #.
qsizetype scanRustRawString(const QString& text, qsizetype at) {
  const qsizetype size = text.size();
  qsizetype i = at + 1;
  int hashes = 0;
  while (i < size && text.at(i) == QLatin1Char('#')) {
    ++hashes;
    ++i;
  }
  if (i >= size || text.at(i) != QLatin1Char('"')) return -1;
  const QString close = QLatin1Char('"') + QString(hashes, QLatin1Char('#'));
  const qsizetype end = text.indexOf(close, i + 1);
  return end < 0 ? size : end + close.size();
}

// C++ raw string from the opening quote at `at` (after the R): "delim( ... )delim".
qsizetype scanCppRawString(const QString& text, qsizetype at) {
  const qsizetype size = text.size();
  const qsizetype open = text.indexOf(QLatin1Char('('), at + 1);
  if (open < 0 || open - at - 1 > 16) return scanQuotedToken(text, at, true, true);
  const QString delimiter = text.mid(at + 1, open - at - 1);
  for (const QChar c : delimiter) {
    if (c.isSpace() || c == QLatin1Char('\\') || c == QLatin1Char(')') || c == QLatin1Char('"'))
      return scanQuotedToken(text, at, true, true);
  }
  const QString close = QLatin1Char(')') + delimiter + QLatin1Char('"');
  const qsizetype end = text.indexOf(close, open + 1);
  return end < 0 ? size : end + close.size();
}

qsizetype scanProgramNumber(const QString& text, qsizetype begin, bool quoteSeparators) {
  const qsizetype size = text.size();
  const bool hex =
      text.at(begin) == QLatin1Char('0') && begin + 1 < size &&
      (text.at(begin + 1) == QLatin1Char('x') || text.at(begin + 1) == QLatin1Char('X'));
  bool dot = text.at(begin) == QLatin1Char('.');
  qsizetype i = begin + 1;
  while (i < size) {
    const QChar c = text.at(i);
    const QChar previous = text.at(i - 1).toLower();
    if (c.isLetterOrNumber() || c == QLatin1Char('_')) {
      ++i;
    } else if (c == QLatin1Char('.') && !dot && i + 1 < size && text.at(i + 1).isDigit()) {
      dot = true;  // 1.5, but not 0..n or 10.to_string()
      ++i;
    } else if (quoteSeparators && c == QLatin1Char('\'') && i + 1 < size &&
               text.at(i + 1).isLetterOrNumber()) {
      i += 2;  // 1'000'000
    } else if ((c == QLatin1Char('+') || c == QLatin1Char('-')) &&
               ((previous == QLatin1Char('e') && !hex) || (previous == QLatin1Char('p') && hex)) &&
               i >= begin + 2 &&
               (text.at(i - 2).isDigit() || text.at(i - 2) == QLatin1Char('_') ||
                text.at(i - 2) == QLatin1Char('\'')) &&
               i + 1 < size && text.at(i + 1).isDigit()) {
      ++i;  // 1e-9, 0x1p+3
    } else {
      break;
    }
  }
  return i;
}

QList<QTextLayout::FormatRange> programRanges(const QString& text, const ProgramSpec& spec) {
  QList<QTextLayout::FormatRange> result;
  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;
  bool declarationName = false;

  while (i < size) {
    const qsizetype begin = i;
    const QChar ch = text.at(i);
    if (ch.isSpace() || lineBreak(ch)) {
      ++i;
      continue;
    }
    const QChar next = i + 1 < size ? text.at(i + 1) : QChar();
    if (spec.slashComments && ch == QLatin1Char('/') && next == QLatin1Char('/')) {
      i = scanEndOfLine(text, i + 2);
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (spec.slashComments && ch == QLatin1Char('/') && next == QLatin1Char('*')) {
      i += 2;
      int depth = 1;
      while (i < size && depth > 0) {
        if (text.at(i) == QLatin1Char('*') && i + 1 < size && text.at(i + 1) == QLatin1Char('/')) {
          --depth;
          i += 2;
        } else if (spec.nestedBlockComments && text.at(i) == QLatin1Char('/') && i + 1 < size &&
                   text.at(i + 1) == QLatin1Char('*')) {
          ++depth;
          i += 2;
        } else {
          ++i;
        }
      }
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (spec.hashComments && ch == QLatin1Char('#')) {
      i = scanEndOfLine(text, i);
      appendRange(result, begin, i, fmt.comment);
      continue;
    }
    if (spec.preprocessor && ch == QLatin1Char('#') && atLineStartBefore(text, i)) {
      // The directive and its continuation lines; a trailing // comment stays italic.
      qsizetype end = scanEndOfLine(text, i);
      while (end > i && end < size && text.at(end - 1) == QLatin1Char('\\')) {
        const bool crlf = text.at(end) == QLatin1Char('\r') && end + 1 < size &&
                          text.at(end + 1) == QLatin1Char('\n');
        end = scanEndOfLine(text, end + (crlf ? 2 : 1));
      }
      // One pass: skip "..." strings, then the first // or /* starts a comment.
      qsizetype j = i + 1;
      while (j < end) {
        const QChar c = text.at(j);
        if (c == QLatin1Char('"')) {
          j = qMin(end, scanQuotedToken(text, j, true));
          continue;
        }
        if (c == QLatin1Char('/') && j + 1 < end &&
            (text.at(j + 1) == QLatin1Char('/') || text.at(j + 1) == QLatin1Char('*')))
          break;
        ++j;
      }
      appendRange(result, begin, j, fmt.muted);
      if (j < end && text.at(j + 1) == QLatin1Char('/')) {
        appendRange(result, j, end, fmt.comment);
        i = end;
      } else {
        i = j;  // a /* block comment is lexed by the main loop
      }
      continue;
    }
    if (spec.annotations && ch == QLatin1Char('@') && i + 1 < size && wordStart(text.at(i + 1)) &&
        (!spec.pythonStrings || atLineStartBefore(text, i))) {
      i = scanWord(text, i + 1, QLatin1StringView("."));
      appendRange(result, begin, i, fmt.muted);
      continue;
    }
    if (ch == QLatin1Char('"')) {
      const bool triple = spec.tripleDoubleQuote && i + 2 < size &&
                          text.at(i + 1) == QLatin1Char('"') && text.at(i + 2) == QLatin1Char('"');
      i = (spec.pythonStrings || triple)
              ? scanPythonString(text, i)
              : scanQuotedToken(text, i, true, !spec.rustStrings);
      appendRange(result, begin, i, fmt.muted);
      declarationName = false;
      continue;
    }
    if (ch == QLatin1Char('\'')) {
      if (spec.pythonStrings) {
        i = scanPythonString(text, i);
      } else if (spec.rustStrings) {
        // 'a' '\n' '\u{1F600}' are chars; 'a and 'static are lifetimes.
        qsizetype after = i + 1;
        if (after < size && text.at(after) == QLatin1Char('\\')) {
          i = scanQuotedToken(text, i, true, true);
        } else {
          if (after < size && text.at(after).isHighSurrogate()) ++after;
          if (after + 1 < size && text.at(after + 1) == QLatin1Char('\'')) {
            i = after + 2;
          } else if (after < size &&
                     (text.at(after).isLetter() || text.at(after) == QLatin1Char('_'))) {
            i = scanIdentifier(text, after);
          } else {
            ++i;
            continue;
          }
        }
      } else {
        i = scanQuotedToken(text, i, true, true);
      }
      appendRange(result, begin, i, fmt.muted);
      declarationName = false;
      continue;
    }
    if (spec.backtickRaw && ch == QLatin1Char('`')) {
      const qsizetype close = text.indexOf(QLatin1Char('`'), i + 1);
      i = close < 0 ? size : close + 1;
      appendRange(result, begin, i, fmt.muted);
      declarationName = false;
      continue;
    }
    if (ch.isDigit() || (ch == QLatin1Char('.') && next.isDigit())) {
      i = scanProgramNumber(text, i, spec.digitSeparatorQuote);
      appendRange(result, begin, i, fmt.muted);
      declarationName = false;
      continue;
    }
    if (ch.isLetter() || ch == QLatin1Char('_')) {
      i = scanIdentifier(text, begin);
      const QString word = text.mid(begin, i - begin);
      const QChar after = i < size ? text.at(i) : QChar();
      // String prefixes glued to a quote.
      if (spec.cppStrings && after == QLatin1Char('"') &&
          inList(word, {"L", "u", "U", "u8", "R", "LR", "uR", "UR", "u8R"})) {
        i = word.endsWith(QLatin1Char('R')) ? scanCppRawString(text, i)
                                            : scanQuotedToken(text, i, true, true);
        appendRange(result, begin, i, fmt.muted);
        declarationName = false;
        continue;
      }
      if (spec.cppStrings && after == QLatin1Char('\'') && inList(word, {"L", "u", "U", "u8"})) {
        i = scanQuotedToken(text, i, true, true);
        appendRange(result, begin, i, fmt.muted);
        declarationName = false;
        continue;
      }
      if (spec.pythonStrings && (after == QLatin1Char('"') || after == QLatin1Char('\'')) &&
          word.size() <= 2 &&
          inList(word.toLower(), {"r", "u", "b", "f", "br", "rb", "fr", "rf"})) {
        i = scanPythonString(text, i);
        appendRange(result, begin, i, fmt.muted);
        declarationName = false;
        continue;
      }
      if (spec.rustStrings && inList(word, {"r", "br"}) &&
          (after == QLatin1Char('"') || after == QLatin1Char('#'))) {
        const qsizetype end = scanRustRawString(text, i - 1);
        if (end > 0) {
          i = end;
          appendRange(result, begin, i, fmt.muted);
          declarationName = false;
          continue;
        }
      }
      if (spec.rustStrings && word == QLatin1StringView("b") &&
          (after == QLatin1Char('"') || after == QLatin1Char('\''))) {
        i = scanQuotedToken(text, i, true, after == QLatin1Char('\''));
        appendRange(result, begin, i, fmt.muted);
        declarationName = false;
        continue;
      }
      if (spec.rustStrings && after == QLatin1Char('!') &&
          !(i + 1 < size && text.at(i + 1) == QLatin1Char('='))) {
        ++i;  // println! vec! macro_rules!
        appendRange(result, begin, i, fmt.muted);
        declarationName = word == QLatin1StringView("macro_rules");
        continue;
      }
      qsizetype ahead = i;
      while (ahead < size && text.at(ahead).isSpace() && !lineBreak(text.at(ahead)))
        ++ahead;
      const bool call = ahead < size && text.at(ahead) == QLatin1Char('(');
      if (spec.keywords.contains(word)) {
        appendRange(result, begin, i, fmt.strong);
      } else if (spec.types.contains(word) || spec.literals.contains(word) ||
                 spec.builtins.contains(word)) {
        appendRange(result, begin, i, fmt.muted);
      } else if (declarationName || call) {
        appendRange(result, begin, i, fmt.strong);
      }
      declarationName = spec.declarers.contains(word);
      continue;
    }
    declarationName = false;
    ++i;
  }
  return result;
}

const ProgramSpec& cSpec(bool cpp) {
  static const ProgramSpec c = [] {
    ProgramSpec s;
    s.keywords = wordSet(
        "auto break case const continue default do else enum extern for goto if inline register "
        "restrict return sizeof static struct switch typedef union volatile while _Alignas "
        "_Alignof "
        "_Atomic _Generic _Noreturn _Static_assert _Thread_local alignas alignof static_assert "
        "thread_local typeof constexpr");
    s.types = wordSet(
        "void char short int long float double signed unsigned bool _Bool _Complex size_t ssize_t "
        "ptrdiff_t intptr_t uintptr_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t "
        "uint64_t wchar_t FILE");
    s.literals = wordSet("true false NULL nullptr");
    s.builtins = wordSet(
        "printf fprintf sprintf snprintf scanf malloc calloc realloc free memcpy "
        "memset strlen strcmp strcpy fopen fclose assert exit");
    s.declarers = wordSet("struct enum union");
    s.preprocessor = true;
    s.cppStrings = true;
    return s;
  }();
  static const ProgramSpec cxx = [] {
    ProgramSpec s = c;
    s.keywords.unite(wordSet(
        "alignas alignof and and_eq asm bitand bitor catch class co_await co_return co_yield compl "
        "concept consteval constinit const_cast decltype delete dynamic_cast explicit export final "
        "friend mutable namespace new noexcept not not_eq operator or or_eq override private "
        "protected public reinterpret_cast requires static_cast template this throw try typeid "
        "typename using virtual xor xor_eq"));
    s.types.unite(
        wordSet("char8_t char16_t char32_t string string_view vector map unordered_map set "
                "unordered_set array optional variant unique_ptr shared_ptr weak_ptr pair tuple "
                "function std"));
    s.builtins.unite(wordSet("cout cin cerr endl move forward make_unique make_shared"));
    s.declarers.unite(wordSet("class namespace concept"));
    s.digitSeparatorQuote = true;
    return s;
  }();
  return cpp ? cxx : c;
}

const ProgramSpec& javaSpec() {
  static const ProgramSpec s = [] {
    ProgramSpec s;
    s.keywords = wordSet(
        "abstract assert break case catch class const continue default do else enum extends final "
        "finally for goto if implements import instanceof interface native new package permits "
        "private protected public record return sealed static strictfp super switch synchronized "
        "this throw throws transient try var void volatile while yield");
    s.types = wordSet(
        "boolean byte char short int long float double String Object Integer Long "
        "Double Boolean Character List Map Set Optional");
    s.literals = wordSet("true false null");
    s.declarers = wordSet("class interface enum record extends implements new");
    s.annotations = true;
    s.tripleDoubleQuote = true;
    return s;
  }();
  return s;
}

const ProgramSpec& goSpec() {
  static const ProgramSpec s = [] {
    ProgramSpec s;
    s.keywords = wordSet(
        "break case chan const continue default defer else fallthrough for func go goto if import "
        "interface map package range return select struct switch type var");
    s.types = wordSet(
        "bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune "
        "string "
        "uint uint8 uint16 uint32 uint64 uintptr any comparable");
    s.literals = wordSet("true false nil iota");
    s.builtins = wordSet(
        "append cap clear close complex copy delete imag len make max min new panic "
        "print println real recover");
    s.declarers = wordSet("type");
    s.backtickRaw = true;
    return s;
  }();
  return s;
}

const ProgramSpec& rustSpec() {
  static const ProgramSpec s = [] {
    ProgramSpec s;
    s.keywords = wordSet(
        "as async await break const continue crate dyn else enum extern fn for if impl in let loop "
        "match mod move mut pub ref return self Self static struct super trait type union unsafe "
        "use "
        "where while yield");
    s.types = wordSet(
        "i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec "
        "Option "
        "Result Box Rc Arc HashMap HashSet");
    s.literals = wordSet("true false Some None Ok Err");
    s.declarers = wordSet("fn struct enum trait type mod union");
    s.nestedBlockComments = true;
    s.rustStrings = true;
    return s;
  }();
  return s;
}

const ProgramSpec& pythonSpec() {
  static const ProgramSpec s = [] {
    ProgramSpec s;
    s.keywords = wordSet(
        "and as assert async await break class continue def del elif else except finally for from "
        "global if import in is lambda nonlocal not or pass raise return try while with yield "
        "match "
        "case");
    s.types = wordSet("int float complex str bytes bool list dict set tuple object type");
    s.literals = wordSet("True False None");
    s.builtins = wordSet(
        "print len range enumerate zip map filter sorted open isinstance super abs min max sum any "
        "all "
        "iter next repr hasattr getattr setattr input self cls");
    s.declarers = wordSet("def class");
    s.slashComments = false;
    s.hashComments = true;
    s.annotations = true;
    s.pythonStrings = true;
    return s;
  }();
  return s;
}

const ProgramSpec* programSpec(const QString& tag) {
  if (inList(tag, {"c", "h"})) return &cSpec(false);
  if (inList(tag, {"cpp", "c++", "cc", "cxx", "hpp", "hh", "hxx", "h++", "ino"}))
    return &cSpec(true);
  if (inList(tag, {"java", "jsp"})) return &javaSpec();
  if (inList(tag, {"go", "golang"})) return &goSpec();
  if (inList(tag, {"rust", "rs"})) return &rustSpec();
  if (inList(tag, {"python", "py", "gyp", "ipython", "python3", "py3"})) return &pythonSpec();
  return nullptr;
}

struct LexerEntry {
  QLatin1StringView tag;
  QList<QTextLayout::FormatRange> (*run)(const QString&);
};

constexpr LexerEntry kOtherLexers[] = {
    {QLatin1StringView("markdown"), markdownRanges},
    {QLatin1StringView("xml"), xmlRanges},
    {QLatin1StringView("bash"), bashRanges},
    {QLatin1StringView("css"), cssRanges},
};

}  // namespace

bool supports(const QString& language) {
  const QString tag = normalizedLanguage(language);
  return isJavaScript(tag) || programSpec(tag) ||
         inList(tag, {"json", "jsonc", "bash", "css", "markdown", "xml"});
}

QList<QTextLayout::FormatRange> ranges(const QString& text, const QString& language) {
  QList<QTextLayout::FormatRange> result;
  const QString tag = normalizedLanguage(language);
  for (const auto& entry : kOtherLexers) {
    if (tag == entry.tag) return entry.run(text);
  }
  if (const ProgramSpec* spec = programSpec(tag)) return programRanges(text, *spec);
  const bool javascript = isJavaScript(tag);
  if (!javascript && !inList(tag, {"json", "jsonc"})) return result;

  const bool typescript = inList(tag, {"typescript", "ts", "mts", "cts", "tsx"});
  const bool comments = javascript || tag == QStringLiteral("jsonc");
  static const QSet<QString> keywords = wordSet(
      "as async await break case catch class const continue debugger declare default delete do else "
      "enum export extends finally for from function get if implements import in infer instanceof "
      "interface is keyof let namespace new of override private protected public readonly return "
      "satisfies set static super switch this throw try type typeof var void while with yield");
  // Match the registered legacy TypeScript grammar: primitive type names are
  // built_in (muted), not keyword (semibold). Keep these out of JavaScript.
  static const QSet<QString> typeBuiltins =
      wordSet("any boolean never number string symbol unknown void object bigint");
  static const QSet<QString> classTitles =
      wordSet("JSON Math Promise Array Object String Number Boolean Date Map Set RegExp Error");
  static const QSet<QString> literals = wordSet("true false null undefined NaN Infinity");
  static const QSet<QString> builtins =
      wordSet("console window document setTimeout setInterval parseInt parseFloat");

  const LexerFormats fmt;
  const qsizetype size = text.size();
  qsizetype i = 0;
  bool declarationName = false;
  bool regexAllowed = true;

  while (i < size) {
    const QChar ch = text.at(i);
    if (ch.isSpace() || lineBreak(ch)) {
      ++i;
      continue;
    }
    const qsizetype start = i;
    if (comments && ch == QLatin1Char('/') && i + 1 < size && text.at(i + 1) == QLatin1Char('/')) {
      i = scanEndOfLine(text, i + 2);
      appendRange(result, start, i, fmt.comment);
      continue;
    }
    if (comments && ch == QLatin1Char('/') && i + 1 < size && text.at(i + 1) == QLatin1Char('*')) {
      i += 2;
      while (i < size && !(text.at(i - 1) == QLatin1Char('*') && text.at(i) == QLatin1Char('/'))) {
        ++i;
      }
      if (i < size) ++i;
      appendRange(result, start, i, fmt.comment);
      continue;
    }
    if (ch == QLatin1Char('"') ||
        (javascript && (ch == QLatin1Char('\'') || ch == QLatin1Char('`')))) {
      i = scanQuotedToken(text, start, true, ch != QLatin1Char('`'));
      appendRange(result, start, i, fmt.muted);
      regexAllowed = false;
      declarationName = false;
      continue;
    }
    if (javascript && ch == QLatin1Char('/') && regexAllowed) {
      ++i;
      bool characterClass = false;
      while (i < size && !lineBreak(text.at(i))) {
        const QChar current = text.at(i++);
        if (current == QLatin1Char('\\')) {
          if (i < size) ++i;
          continue;
        }
        if (current == QLatin1Char('[')) characterClass = true;
        if (current == QLatin1Char(']')) characterClass = false;
        if (current == QLatin1Char('/') && !characterClass) {
          while (i < size && text.at(i).isLetter()) ++i;
          break;
        }
      }
      appendRange(result, start, i, fmt.muted);
      regexAllowed = false;
      continue;
    }
    if (ch.isDigit() || (ch == QLatin1Char('.') && i + 1 < size && text.at(i + 1).isDigit())) {
      ++i;
      while (i < size && (text.at(i).isLetterOrNumber() || text.at(i) == QLatin1Char('_') ||
                          text.at(i) == QLatin1Char('.'))) {
        ++i;
      }
      if (i < size && i > start &&
          (text.at(i - 1) == QLatin1Char('e') || text.at(i - 1) == QLatin1Char('E')) &&
          (text.at(i) == QLatin1Char('+') || text.at(i) == QLatin1Char('-'))) {
        ++i;
        while (i < size && text.at(i).isDigit()) ++i;
      }
      appendRange(result, start, i, fmt.muted);
      regexAllowed = false;
      declarationName = false;
      continue;
    }
    if (wordStart(ch)) {
      i = scanWord(text, start);
      const QString word = text.mid(start, i - start);
      qsizetype next = i;
      while (next < size && text.at(next).isSpace()) ++next;
      if (typescript && typeBuiltins.contains(word)) {
        appendRange(result, start, i, fmt.muted);
      } else if (javascript &&
                 (declarationName || keywords.contains(word) || classTitles.contains(word))) {
        appendRange(result, start, i, fmt.strong);
      } else if (literals.contains(word) ||
                 (javascript &&
                  (builtins.contains(word) || (next < size && text.at(next) == QLatin1Char(':'))))) {
        appendRange(result, start, i, fmt.muted);
      } else if (javascript && next < size && text.at(next) == QLatin1Char('(')) {
        appendRange(result, start, i, fmt.strong);
      }
      declarationName = javascript && (inList(word, {"function", "class", "interface"}) ||
                                       (typescript && word == QLatin1StringView("type")));
      regexAllowed = javascript && inList(word, {"return", "throw", "yield", "case"});
      continue;
    }
    regexAllowed = QStringLiteral("=([{,:;!?&|+-*%").contains(ch);
    if (ch != QLatin1Char('*')) declarationName = false;
    ++i;
  }
  return result;
}

}  // namespace codehighlight
