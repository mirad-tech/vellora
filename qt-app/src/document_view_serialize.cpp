#include "document_view.h"
#include "document_view_internal.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPair>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSet>
#include <QStringList>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextTable>
#include <QVector>
#include <algorithm>
#include <utility>

using namespace docview;

namespace {

// A `$` in edited text is written as kPendingDollar first; resolveDollars()
// then escapes only those that could pair into `$...$` math, so ordinary
// prices ("$5 and $10") stay as written.
constexpr QChar kPendingDollar(0xE0FF);

QString escapedText(const QString& text, bool pendingDollars = false) {
  QString out;
  qsizetype start = 0;
  for (qsizetype i = 0; i < text.size(); ++i) {
    const QChar c = text.at(i);
    if (c.unicode() > 127 || !QStringLiteral("&<>\\`*_[]~$").contains(c)) continue;
    out += QStringView(text).sliced(start, i - start);
    start = i + 1;
    if (c == '$' && pendingDollars) out += kPendingDollar;
    else if (c == '&') out += QStringLiteral("&amp;");
    else if (c == '<') out += QStringLiteral("&lt;");
    else if (c == '>') out += QStringLiteral("&gt;");
    else {
      out += QLatin1Char('\\');
      out += c;
    }
  }
  if (!start) return text;
  out += QStringView(text).sliced(start);
  return out;
}

// A paragraph that is one display formula keeps its own lines: `$$`, the TeX,
// `$$`, never the paragraph line escaping (a TeX line may start with `-`).
QString displayMathMarkdown(const QTextFormat& format) {
  const QString source = format.stringProperty(MathSourceProperty);
  if (!source.isEmpty()) return source;
  return QStringLiteral("$$\n") + format.stringProperty(MathTexProperty).trimmed() + QStringLiteral("\n$$");
}

// Mirrors pulldown-cmark: `$` opens math before a non-space character and
// closes it after one. Next to a formula every such `$` is escaped.
QString resolveDollars(QString text, bool besideMath, bool mathBefore = false, bool mathAfter = false) {
  const auto first = text.indexOf(kPendingDollar);
  if (first < 0) return text;
  const auto opener = [&](qsizetype i) {
    return (i + 1 < text.size() && !text.at(i + 1).isSpace()) || (mathAfter && i + 1 == text.size());
  };
  const auto closer = [&](qsizetype i) {
    return (i > 0 && !text.at(i - 1).isSpace()) || (mathBefore && i == 0);
  };
  // Each opener needs any later closer; each closer needs any earlier opener.
  auto lastClose = text.lastIndexOf(kPendingDollar);
  while (lastClose > first && !closer(lastClose))
    lastClose = text.lastIndexOf(kPendingDollar, lastClose - 1);
  bool seenOpen = false;
  QString out;
  out.reserve(text.size());
  qsizetype start = 0;
  for (auto i = first; i >= 0; i = text.indexOf(kPendingDollar, start)) {
    out += QStringView(text).sliced(start, i - start);
    const bool opens = opener(i);
    if ((opens && (besideMath || i < lastClose)) || (closer(i) && (besideMath || seenOpen)))
      out += QLatin1Char('\\');
    out += QLatin1Char('$');
    seenOpen |= opens;
    start = i + 1;
  }
  out += QStringView(text).sliced(start);
  return out;
}

QString paragraphMarkdown(QString text) {
  if (text.isEmpty()) return QStringLiteral("&nbsp;");
  if (!text.contains(QLatin1Char('\n')) && !text.at(0).isDigit() &&
      !QStringLiteral(" \t#>+=|:-").contains(text.at(0))) return text;
  // Match the baseline SafeParagraph exporter: inline marks have already been
  // escaped, but every physical line must also be protected from block syntax.
  // Encoding indentation preserves the actual spaces/tabs without turning an
  // ordinary edited paragraph into an indented code block on its next open.
  static const QRegularExpression punctuation(QStringLiteral(R"(^([ \t]{0,3})([#>+=|:\-]))"));
  static const QRegularExpression ordered(QStringLiteral(R"(^([ \t]{0,3}\d+)([.)]))"));
  QStringList lines = text.split(QLatin1Char('\n'));
  for (QString& line : lines) {
    const auto mark = punctuation.match(line);
    const auto number = ordered.match(line);
    if (mark.hasMatch()) line.insert(mark.capturedStart(2), QLatin1Char('\\'));
    else if (number.hasMatch()) line.insert(number.capturedStart(2), QLatin1Char('\\'));
    int indent = 0;
    QString encoded;
    while (indent < line.size() && (line.at(indent) == QLatin1Char(' ') || line.at(indent) == QLatin1Char('\t'))) {
      encoded += line.at(indent) == QLatin1Char(' ') ? QStringLiteral("&#32;") : QStringLiteral("&#9;");
      ++indent;
    }
    if (indent) line.replace(0, indent, encoded);
  }
  return lines.join(QLatin1Char('\n'));
}
QString destination(QString text) {
  text.replace('&', QStringLiteral("&amp;"));
  text.replace('\\', QStringLiteral("\\\\"));
  text.replace('(', QStringLiteral("\\("));
  text.replace(')', QStringLiteral("\\)"));
  text.replace(' ', QStringLiteral("%20"));
  text.replace('\t', QStringLiteral("%09"));
  text.replace('\n', QStringLiteral("%0A"));
  return text;
}
QString titleSuffix(QString title) {
  if (title.isEmpty()) return {};
  title.replace('&', QStringLiteral("&amp;"));
  title.replace('\\', QStringLiteral("\\\\"));
  title.replace('"', QStringLiteral("\\\""));
  return QStringLiteral(" \"") + title + QStringLiteral("\"");
}
QString referenceMarkdown(const QString& text, const QJsonObject& reference) {
  const QString kind = reference.value("kind").toString();
  const QString head = QLatin1Char('[') + text + QLatin1Char(']');
  if (text == reference.value("textSource").toString()) {
    if (kind == "shortcut") return head;
    if (kind == "collapsed") return head + QStringLiteral("[]");
  }
  return head + QLatin1Char('[') + reference.value("label").toString() + QLatin1Char(']');
}
QString wrapMark(const QString& text, const QString& delimiter) {
  int begin=0,end=text.size();
  while(begin<end && text.at(begin).isSpace()) ++begin;
  while(end>begin && text.at(end-1).isSpace()) --end;
  if(begin==end) return text;
  return text.left(begin)+delimiter+text.mid(begin,end-begin)+delimiter+text.mid(end);
}

QString minFence(const QString& text, QChar ch, int minimum) {
  int length = minimum, run = 0;
  for (QChar c : text) {
    run = c == ch ? run + 1 : 0;
    length = qMax(length, run + 1);
  }
  return QString(length, ch);
}

QString fenced(QString text, QString language) {
  text.replace(QChar::LineSeparator, QLatin1Char('\n'));
  language.replace(QRegularExpression(QStringLiteral("[\r\n]")), QStringLiteral(" "));
  const QChar ch = language.contains('`') ? QLatin1Char('~') : QLatin1Char('`');
  const QString fence = minFence(text, ch, 3);
  return fence + (language.startsWith(ch) ? QStringLiteral(" ") : QString()) + language +
         QLatin1Char('\n') + text + (text.isEmpty() || text.endsWith(QLatin1Char('\n')) ? QString() : QStringLiteral("\n")) + fence;
}

QString inlineLinkMarkdown(const QString& label, const QString& href, const QString& title, bool isImage = false) {
  return (isImage ? QStringLiteral("![") : QStringLiteral("[")) + label + QStringLiteral("](") +
         destination(href) + titleSuffix(title) + QLatin1Char(')');
}

// Whether a segment's source writes hard breaks as a trailing backslash and
// never as trailing spaces. An edited block then keeps the backslash, which
// editors and whitespace hooks that trim line ends cannot turn into a soft break.
bool prefersBackslashBreaks(const QString& source) {
  bool backslash = false;
  QString normalized = source;
  normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
  const QStringList lines = normalized.split(QLatin1Char('\n'));
  for (int i = 0; i + 1 < lines.size(); ++i) {
    QStringView line(lines.at(i));
    if (lines.at(i + 1).trimmed().isEmpty()) continue;
    int run = 0;
    while (run < line.size() && line.at(line.size() - 1 - run) == QLatin1Char('\\')) ++run;
    if (run % 2) backslash = true;
    else if (line.endsWith(QStringLiteral("  "))) return false;
  }
  return backslash;
}

// A plain text run as its segment spells it: hard breaks as `\` when the source
// used those, and no-break spaces as `&nbsp;` when the source wrote the entity.
QString respelledText(QString text, bool backslashBreaks, bool nbspEntities) {
  if (nbspEntities) text.replace(QChar(QChar::Nbsp), QStringLiteral("&nbsp;"));
  if (backslashBreaks) text.replace(QStringLiteral("  \n"), QStringLiteral("\\\n"));
  return text;
}

template <typename Fn>
bool anyPlanNode(const QJsonObject& node, Fn&& predicate) {
  if (predicate(node)) return true;
  return !forEachPlanChild(node, [&](const QJsonObject& child) { return !anyPlanNode(child, predicate); });
}

template <typename Fn>
void walkPlanNodes(const QJsonArray& nodes, Fn&& visitor) {
  auto walk = [&](auto& self, const QJsonObject& node) -> void {
    visitor(node);
    forEachPlanChild(node, [&](const QJsonObject& child) { self(self, child); return true; });
  };
  for (const auto& value : nodes) walk(walk, value.toObject());
}


}  // namespace

// ---------------------------------------------------------------------------
// Qt QTextDocument -> Markdown segment serializer
//
// Responsibility boundary vs Rust `md/src/export.rs`:
// - `DocumentView` edits live directly in Qt's `QTextDocument` (blocks, char
//   format properties, `QTextTable` cells, inline image atoms, and reference
//   fingerprints) rather than mutating a Rust `vellora_md::Document` AST per
//   keystroke.
// - `inlineMarkdown` serializes a single `QTextBlock`'s inline fragments (marks,
//   soft/hard breaks, code spans, inline/reference links, and image atoms),
//   reusing authored `textSource` / `altSource` when fingerprints still match.
// - `serializeNode` / `serializeFlatSegment` / `serializeSegment` reconstruct
//   Markdown only for segments dirtied in `QTextDocument`. `pendingEdits()`
//   compares each dirty segment against `baselineSegments_` and sends changed
//   `(segment, markdown)` pairs to `bridge::spliceSegments` (`vellora_splice_text`
//   -> `vellora_md::splice_markdown`), which splices those strings directly into
//   the baseline file's byte ranges without invoking `md/src/export.rs`.
// - Rust's `md/src/export.rs` instead serializes `vellora_md::Block` ASTs for
//   `PreservedMarkdown`, Rust-side AST edits, and golden/fidelity verification.
// ---------------------------------------------------------------------------
struct BlockMathPiece {
  bool isMath = false;
  QString text;
  bool standalone = false;
  QChar firstShown;
  QChar lastShown;
};

static bool isBlockMath(const QTextCharFormat& format) {
  if (!isMathFormat(format) || !format.boolProperty(MathDisplayProperty)) return false;
  const QString source = format.stringProperty(MathSourceProperty);
  return (source.isEmpty() ? format.stringProperty(MathTexProperty).trimmed() : source).contains(QLatin1Char('\n'));
}

static bool hasBlockMath(const QTextBlock& block) {
  for (auto it = block.begin(); !it.atEnd(); ++it)
    if (isBlockMath(it.fragment().charFormat())) return true;
  return false;
}

static QString serializeInline(const QTextBlock& block,
                               const QHash<QByteArray, QByteArray>& originalReferenceFingerprints,
                               QVector<BlockMathPiece>* mathPieces = nullptr,
                               bool backslashBreaks = false, bool nbspEntities = false) {
  QString out;
  bool besideMath = false;
  QVector<QPair<QString,QTextCharFormat>> runs;
  auto sameMarks=[](const QTextCharFormat& a,const QTextCharFormat& b) {
    for(int property:{InlineCodeProperty,MarkBoldProperty,MarkItalicProperty,MarkStrikeProperty,SoftBreakProperty,ListMarkerProperty})
      if(a.boolProperty(property)!=b.boolProperty(property)) return false;
    return a.isAnchor()==b.isAnchor() && a.anchorHref()==b.anchorHref() && a.stringProperty(LinkTitleProperty)==b.stringProperty(LinkTitleProperty) &&
        a.property(LinkReferenceProperty)==b.property(LinkReferenceProperty);
  };
  for (auto iterator = block.begin(); !iterator.atEnd(); ++iterator) {
    const auto fragment=iterator.fragment();
    if(!fragment.isValid())continue;
    const auto format=fragment.charFormat();
    if(!runs.isEmpty() && !format.hasProperty(ImageSourceProperty) && !runs.last().second.hasProperty(ImageSourceProperty) &&
       !isMathFormat(format) && !isMathFormat(runs.last().second) && sameMarks(format,runs.last().second))
      runs.last().first+=fragment.text();
    else runs.append({fragment.text(),format});
  }
  // A wiki link is written back as authored while it shows what it showed:
  // `[[` + its inner text + `]]`. Edited text becomes the alias. Marks around
  // it stay outside the brackets, where they were written.
  const bool inTable = block.blockFormat().hasProperty(TableRowProperty);
  QJsonObject activeWiki;
  QString wikiText;
  QTextCharFormat wikiFormat;
  QChar pieceFirst, pieceLast;
  const auto noteShown = [&](const QString& shown) {
    if (!mathPieces || shown.isEmpty()) return;
    const auto normalized = [](QChar c) {
      return c == QChar::LineSeparator || c == QChar::ParagraphSeparator ? QLatin1Char('\n') : c;
    };
    if (pieceFirst.isNull()) pieceFirst = normalized(shown.at(0));
    pieceLast = normalized(shown.at(shown.size() - 1));
  };
  const auto flushWiki = [&] {
    if (activeWiki.isEmpty()) return;
    const QString shown = wikiText;
    // The table writer escapes every `|` itself.
    const QString inner = wikiInnerAsShown(activeWiki.toVariantMap(), shown, inTable);
    QString text = shown.isEmpty() ? QString() : QStringLiteral("[[") + inner + QStringLiteral("]]");
    if (!text.isEmpty()) {
      noteShown(shown);
      if (wikiFormat.boolProperty(MarkBoldProperty)) text = wrapMark(text, QStringLiteral("**"));
      if (wikiFormat.boolProperty(MarkItalicProperty)) text = wrapMark(text, QStringLiteral("*"));
      if (wikiFormat.boolProperty(MarkStrikeProperty)) text = wrapMark(text, QStringLiteral("~~"));
    }
    out += text;
    activeWiki = QJsonObject();
    wikiText.clear();
  };
  QString referenceText, referenceHref;
  QByteArray currentReferenceFingerprint;
  QJsonObject activeReference;
  const auto flushReference = [&] {
    if (!activeReference.isEmpty()) {
      const auto original = originalReferenceFingerprints.constFind(referenceKey(activeReference, block.blockFormat().intProperty(NodeProperty)));
      const QString label = original != originalReferenceFingerprints.cend() && original.value() == QCryptographicHash::hash(currentReferenceFingerprint, QCryptographicHash::Sha256)
          ? activeReference.value("textSource").toString() : referenceText;
      out += referenceMarkdown(label, activeReference);
    }
    currentReferenceFingerprint.clear();
    referenceText.clear(); referenceHref.clear(); activeReference = QJsonObject();
  };
  const auto flushTextPiece = [&] {
    if (!mathPieces || out.isEmpty()) return;
    mathPieces->append({false, out, false, pieceFirst, pieceLast});
    out.clear();
    pieceFirst = QChar();
    pieceLast = QChar();
  };
  for (const auto& run : runs) {
    QString text = run.first;
    const QTextCharFormat format = run.second;
    if (text.isEmpty() || format.boolProperty(ListMarkerProperty)) continue;
    if (isWikiLinkFormat(format)) {
      const QJsonObject reference = QJsonObject::fromVariantMap(format.property(LinkReferenceProperty).toMap());
      if (reference != activeWiki) {
        flushReference();
        flushWiki();
        activeWiki = reference;
        wikiFormat = format;
      }
      wikiText += text;
      continue;
    }
    flushWiki();
    if (mathPieces && isBlockMath(format)) {
      flushReference();
      const QString display = displayMathMarkdown(format);
      const bool standalone = format.boolProperty(MathScrollableProperty) &&
          display.startsWith(QStringLiteral("$$\n")) && display.endsWith(QStringLiteral("\n$$"));
      besideMath = true;
      for (QChar character : text) {
        if (character == QChar::ObjectReplacementCharacter) {
          flushTextPiece();
          mathPieces->append({true, display, standalone, {}, {}});
        } else if (character == QChar::LineSeparator) {
          noteShown(QString(character));
          out += QStringLiteral("  \n");
        } else if (character == QChar::ParagraphSeparator) {
          noteShown(QString(character));
          out += QLatin1Char('\n');
        } else {
          noteShown(QString(character));
          out += escapedText(QString(character), true);
        }
      }
      continue;
    }
    noteShown(run.first);
    bool plain = false;
    const bool code = format.boolProperty(InlineCodeProperty);
    // Visual heading/table weight is not an inline Markdown mark.
    const bool bold = format.boolProperty(MarkBoldProperty);
    const bool italic = format.boolProperty(MarkItalicProperty);
    const bool strike = format.boolProperty(MarkStrikeProperty);
    const QString href = format.anchorHref();
    if (isMathFormat(format)) {
      // Identical adjacent formulas may share one fragment: one per object.
      // Text typed with the formula's format (a line break after it) is text.
      const QString markdown = mathMarkdown(format, block.blockFormat().hasProperty(TableRowProperty));
      besideMath = true;
      QString spelled;
      for (QChar character : text) {
        if (character == QChar::ObjectReplacementCharacter) spelled += markdown;
        else if (character == QChar::LineSeparator) spelled += QStringLiteral("  \n");
        else if (character == QChar::ParagraphSeparator) spelled += QLatin1Char('\n');
        else spelled += escapedText(QString(character), true);
      }
      text = spelled;
    } else if (format.hasProperty(ImageSourceProperty)) {
      const QString alt = format.hasProperty(ImageAltSourceProperty) &&
          format.stringProperty(ImageAltProperty) == format.stringProperty(ImageAltOriginalProperty)
          ? format.stringProperty(ImageAltSourceProperty) : escapedText(format.stringProperty(ImageAltProperty));
      const QJsonObject reference = QJsonObject::fromVariantMap(format.property(ImageReferenceProperty).toMap());
      const QString imageMarkdown = reference.isEmpty()
          ? inlineLinkMarkdown(alt, format.stringProperty(ImageSourceProperty),
                               format.stringProperty(ImageTitleProperty), true)
          : QLatin1Char('!') + referenceMarkdown(alt, reference);
      // QTextDocument may merge adjacent identical image atoms into one format
      // fragment. Serialize every object, not just every fragment, and retain
      // any ordinary text rather than silently treating it as image metadata.
      text = escapedText(text, true);
      text.replace(QString(QChar::ObjectReplacementCharacter), imageMarkdown);
    } else if (code) {
      const QString fence = minFence(text, QLatin1Char('`'), 1);
      const bool pad = text.startsWith('`') || text.endsWith('`') ||
                       (text.startsWith(' ') && text.endsWith(' ') && !text.trimmed().isEmpty());
      text = fence + (pad ? " " : "") + text + (pad ? " " : "") + fence;
    } else {
      text = escapedText(text, true);
      text.replace(QChar::LineSeparator, format.boolProperty(SoftBreakProperty) ?
                   QStringLiteral("\n") : QStringLiteral("  \n"));
      text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
      plain = true;
    }
    if (bold) text = wrapMark(text, QStringLiteral("**"));
    if (italic) text = wrapMark(text, QStringLiteral("*"));
    if (strike) text = wrapMark(text, QStringLiteral("~~"));
    // After the marks, which keep trailing spaces outside the delimiters.
    if (plain) text = respelledText(text, backslashBreaks, nbspEntities);
    const QJsonObject reference = QJsonObject::fromVariantMap(format.property(LinkReferenceProperty).toMap());
    if (format.isAnchor() && !reference.isEmpty()) {
      if (activeReference != reference || referenceHref != href) {
        flushReference(); activeReference = reference; referenceHref = href;
      }
      referenceText += text;
      currentReferenceFingerprint += referenceFingerprint(run.first, format);
    } else {
      flushReference();
      if (format.isAnchor()) text = inlineLinkMarkdown(text, href, format.stringProperty(LinkTitleProperty));
      out += text;
    }
  }
  flushReference();
  flushWiki();
  if (mathPieces) {
    flushTextPiece();
    for (int i = 0; i < mathPieces->size(); ++i) {
      BlockMathPiece& piece = (*mathPieces)[i];
      if (piece.isMath) continue;
      const bool mathBefore = i > 0 && mathPieces->at(i - 1).isMath;
      const bool mathAfter = i + 1 < mathPieces->size() && mathPieces->at(i + 1).isMath;
      piece.text = resolveDollars(piece.text, besideMath, mathBefore, mathAfter);
    }
    return {};
  }
  // A break at the very end is no line break in Markdown; a `\` there would
  // show as text, so it stays two spaces as before.
  if (backslashBreaks && out.endsWith(QStringLiteral("\\\n"))) {
    int run = 0;
    while (run < out.size() - 1 && out.at(out.size() - 2 - run) == QLatin1Char('\\')) ++run;
    if (run % 2) out.replace(out.size() - 2, 2, QStringLiteral("  \n"));
  }
  return resolveDollars(out, besideMath);
}

QString DocumentView::inlineMarkdown(const QTextBlock& block) const {
  return serializeInline(block, originalReferenceFingerprints_, nullptr, backslashBreaks_, nbspEntities_);
}

QString DocumentView::serializeNode(const QJsonObject& node) const {
  const QString type = node.value("type").toString();
  const int id = node.value("nodeId").toInt(-1);
  if (type == "raw" && node.value("hidden").toBool()) return node.value("text").toString();
  if (type == "quote") {
    QStringList children;
    for (const auto& child : node.value("blocks").toArray()) {
      const QString text = serializeNode(child.toObject());
      if (!text.isEmpty()) children.append(text);
    }
    if (children.isEmpty()) return {};
    QString result = children.join(QStringLiteral("\n\n"));
    // An edited callout's first line comes back escaped (\[!NOTE\]); keep the marker.
    static const QRegularExpression escapedCallout(
        QStringLiteral("^\\\\\\[!(note|tip|important|warning|caution)\\\\\\](?=[+-]?(?:\\s|$))"),
        QRegularExpression::CaseInsensitiveOption);
    result.replace(escapedCallout, QStringLiteral("[!\\1]"));
    result.replace(QStringLiteral("\n"), QStringLiteral("\n> "));
    return QStringLiteral("> ") + result;
  }
  if (type == "list") {
    QStringList items;
    const bool ordered = node.value("ordered").toBool();
    int number = node.value("start").toInt(1);
    const QString delimiter = node.value("delimiter").toString(QStringLiteral("."));
    for (const auto& item : node.value("items").toArray()) {
      QString text;
      for (const auto& child : item.toArray()) {
        const QString part = serializeNode(child.toObject());
        if (part.isEmpty()) continue;
        if (!text.isEmpty()) text += child.toObject().value("type").toString() == "list" ? QStringLiteral("\n") : QStringLiteral("\n\n");
        text += part;
      }
      if (text.isEmpty()) {
        // Preserve a still-present empty item, but never resurrect deleted nodes.
        auto isLive = [this](const QJsonObject& child) {
          const int childId = child.value("nodeId").toInt(-1);
          for (const auto& block : nodeBlocks_.value(childId))
            if (block.isValid() && block.blockFormat().intProperty(NodeProperty) == childId &&
                block.blockFormat().hasProperty(ListDepthProperty)) return true;
          return false;
        };
        bool present = false;
        for (const auto& child : item.toArray()) if (anyPlanNode(child.toObject(), isLive)) { present = true; break; }
        if (!present) continue;
      }
      auto nextMarker = [&] {
        return ordered ? QString::number(number++) + delimiter + QLatin1Char(' ') : QStringLiteral("- ");
      };
      const QString marker = nextMarker();
      text.replace(QStringLiteral("\n"), QLatin1Char('\n') + QString(marker.size(), QLatin1Char(' ')));
      const QStringList splits = text.split(QChar(0xFDD0));
      for (int split = 0; split < splits.size(); ++split) {
        items.append((split == 0 ? marker : nextMarker()) + splits.at(split));
      }
    }
    return items.join(node.value("loose").toBool() ? QStringLiteral("\n\n") : QStringLiteral("\n"));
  }
  if (type == "table") {
    QMap<QPair<int, int>, QStringList> cells;
    int maxRow = -1, maxColumn = -1;
    // The paragraph that carries the table can take typed text (the caret
    // reaches it from above, or with Ctrl+Home). It used to be shown and never
    // saved; it is saved as a paragraph above the table.
    QStringList above;
    for (const QTextBlock& block : nodeBlocks_.value(id)) {
      const QTextBlockFormat format = block.blockFormat();
      if (!format.hasProperty(NodeProperty) || format.intProperty(NodeProperty) != id) continue;
      if (!format.hasProperty(TableRowProperty)) {
        // The carrier is a paragraph, not a cell: keep display TeX on its own lines.
        if (!block.text().isEmpty()) {
          // Encode trailing spaces/tabs so CommonMark does not strip them at
          // the end of the paragraph before the table.
          QString out = serializeBlockBody(block);
          if (!out.endsWith(QStringLiteral("  \n"))) {
            int end = out.size();
            while (end > 0 && (out.at(end - 1) == QLatin1Char(' ') || out.at(end - 1) == QLatin1Char('\t'))) --end;
            if (end < out.size()) {
              QString encoded;
              for (int i = end; i < out.size(); ++i)
                encoded += out.at(i) == QLatin1Char(' ') ? QStringLiteral("&#32;") : QStringLiteral("&#9;");
              out.replace(end, out.size() - end, encoded);
            }
          }
          above.append(out);
        }
        continue;
      }
      const int row = format.intProperty(TableRowProperty), column = format.intProperty(TableColumnProperty);
      // A cell writes its breaks as <br>: from two spaces, never a backslash.
      QString text = serializeInline(block, originalReferenceFingerprints_, nullptr, false, nbspEntities_);
      text.replace(QStringLiteral("  \n"), QStringLiteral("<br>"));
      text.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
      text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
      cells[{row, column}].append(text);
      maxRow = qMax(maxRow, row); maxColumn = qMax(maxColumn, column);
    }
    if (maxRow < 0) return {};
    QStringList lines;
    for (int row = 0; row <= maxRow; ++row) {
      QStringList values;
      for (int col = 0; col <= maxColumn; ++col) values.append(cells.value({row, col}).join(QStringLiteral("<br>")));
      lines.append(QStringLiteral("| ") + values.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
      if (row == 0) {
        values.clear();
        const QJsonArray align = node.value("align").toArray();
        for (int col = 0; col <= maxColumn; ++col) {
          const QString a = col < align.size() ? align.at(col).toString() : QString();
          values.append(a == "left" ? ":---" : a == "center" ? ":---:" : a == "right" ? "---:" : "---");
        }
        lines.append(QStringLiteral("| ") + values.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
      }
    }
    above.append(lines.join(QLatin1Char('\n')));
    return above.join(QStringLiteral("\n\n"));
  }
  QStringList parts;
  for (const QTextBlock& block : nodeBlocks_.value(id)) {
    const QTextBlockFormat format = block.blockFormat();
    if (!format.hasProperty(NodeProperty) || format.intProperty(NodeProperty) != id) continue;
    const QString text = serializeBlockBody(block);
    if (format.boolProperty(NewListItemProperty) && !parts.isEmpty()) {
      parts.last() += QChar(0xFDD0) + text;
    } else parts.append(text);
  }
  return parts.join(QStringLiteral("\n\n"));
}

// The front matter table back to its source: each row is its line, the shown
// key and value with the separator, quotes and trailing blanks kept aside.
QString DocumentView::frontMatterMarkdown(int segment) const {
  QMap<int, QPair<QString, QString>> cells;
  QMap<int, QTextBlockFormat> pieces;
  QString open, close;
  for (const QTextBlock& block : segmentBlocks_.value(segment)) {
    if (!isFrontMatterCell(block)) continue;
    const auto format = block.blockFormat();
    const int row = format.intProperty(TableRowProperty);
    QString text = block.text();
    text.replace(QChar::LineSeparator, QLatin1Char(' '));
    (format.intProperty(TableColumnProperty) == 0 ? cells[row].first : cells[row].second) += text;
    if (format.intProperty(TableColumnProperty) == 1 || !pieces.contains(row)) pieces[row] = format;
    open = format.stringProperty(FrontMatterOpenProperty);
    close = format.stringProperty(FrontMatterCloseProperty);
  }
  QStringList lines{open};
  for (auto it = cells.cbegin(); it != cells.cend(); ++it) {
    const auto format = pieces.value(it.key());
    QString separator = format.stringProperty(FrontMatterSeparatorProperty);
    const QString quote = format.stringProperty(FrontMatterQuoteProperty);
    const QString keyQuote = format.stringProperty(FrontMatterKeyQuoteProperty);
    const QString& key = it.value().first;
    const QString& value = it.value().second;
    // What the reader typed is written as YAML that reads back the same: in
    // the line's own quotes (escaped where needed), as plain text where plain
    // YAML keeps it, and in double quotes otherwise. Untouched rows and
    // harmless edits keep every authored byte.
    const QString keyText = formatYamlScalar(key, keyQuote, true);
    const QString valueText = formatYamlScalar(value, quote, false);
    // A value typed after a bare `key:` needs the space YAML requires.
    if (separator == QStringLiteral(":") && !valueText.isEmpty()) separator += QLatin1Char(' ');
    lines.append(keyText + separator + valueText + format.stringProperty(FrontMatterTrailProperty));
  }
  return lines.join(QLatin1Char('\n')) + close;
}

QString DocumentView::serializeSegment(int segment) const {
  // The segment's own spelling of hard breaks and no-break spaces, read from
  // its source, so an edited block does not rewrite them.
  const QString source = segmentModels_.value(segment).value("source").toString();
  QScopedValueRollback<bool> breaks(backslashBreaks_, prefersBackslashBreaks(source));
  QScopedValueRollback<bool> nbsp(nbspEntities_, source.contains(QStringLiteral("&nbsp;")) &&
                                                     !source.contains(QChar(QChar::Nbsp)));
  for (const QTextBlock& block : segmentBlocks_.value(segment))
    if (isFrontMatterCell(block)) return frontMatterMarkdown(segment);
  const QJsonObject model = segmentModels_.value(segment);
  if (model.value("type").toString() == "raw" && model.value("hidden").toBool()) {
    QString original = model.value("text").toString();
    const QString appended = serializeFlatSegment(segment);
    if (!appended.isEmpty()) {
      if (!original.endsWith(QLatin1Char('\n'))) original += QLatin1Char('\n');
      if (!original.endsWith(QStringLiteral("\n\n"))) original += QLatin1Char('\n');
      original += appended;
    }
    return original;
  }
  const auto blocks = segmentBlocks_.value(segment);
  for (const QTextBlock& block : blocks)
    if (block.blockFormat().boolProperty(StructureChangedProperty)) return serializeFlatSegment(segment);
  for (const QTextBlock& block : blocks) {
    if (!block.blockFormat().boolProperty(FlattenProperty)) continue;
    if (block.text().isEmpty() && !block.next().isValid()) return {};
    return serializeNode(QJsonObject{{"type", "paragraph"}, {"nodeId", block.blockFormat().intProperty(NodeProperty)}});
  }
  return serializeNode(model);
}

QVector<QPair<int, QString>> DocumentView::pendingEdits() const {
  QVector<QPair<int, QString>> edits;
  for (int segment : dirtySegments_) {
    const QString markdown = serializeSegment(segment);
    if (markdown != baselineSegments_.value(segment)) edits.append({segment, markdown});
  }
  std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return edits;
}


// A display formula written on its own lines (`$$`, TeX, `$$`) that shares a
// paragraph with typed text keeps those lines. Joined into one line, a `%`
// comment in the TeX swallowed the rest of the formula (`Q$$a % note b$$`).
// An edited formula has no authored source left, so its TeX decides.
static QString protectContinuationLines(const QString& text) {
  const int nl = text.indexOf(QLatin1Char('\n'));
  if (nl < 0 || nl + 1 >= text.size()) return text;
  return text.left(nl + 1) + paragraphMarkdown(text.mid(nl + 1));
}
static QString splitBlockMath(const QTextBlock& block,
                              const QHash<QByteArray, QByteArray>& originalReferenceFingerprints,
                              const QString& separator) {
  QVector<BlockMathPiece> pieces;
  serializeInline(block, originalReferenceFingerprints, &pieces);
  QString out;
  bool prevMath = false;
  bool prevStandalone = false;
  QChar prevLastShown;
  for (const BlockMathPiece& piece : pieces) {
    if (piece.isMath) {
      if (!out.isEmpty()) {
        if (prevMath) {
          out += separator;
        } else if (piece.standalone) {
          const QChar last = prevLastShown.isNull() ? out.at(out.size() - 1) : prevLastShown;
          if (last != QLatin1Char('\n') && !last.isSpace() && !last.isPunct()) out += separator;
        }
      }
      out += piece.text;
      prevMath = true;
      prevStandalone = piece.standalone;
      prevLastShown = QChar();
    } else {
      if (piece.text.isEmpty()) continue;
      if (!prevMath) {
        out += out.isEmpty() ? paragraphMarkdown(piece.text) : protectContinuationLines(piece.text);
      } else {
        const QChar first = piece.firstShown.isNull() ? piece.text.at(0) : piece.firstShown;
        const bool separate = prevStandalone && first != QLatin1Char('\n') && !first.isSpace() && !first.isPunct();
        if (separate) {
          out += separator;
          out += paragraphMarkdown(piece.text);
        } else {
          out += protectContinuationLines(piece.text);
        }
      }
      prevMath = false;
      prevStandalone = false;
      prevLastShown = piece.lastShown;
    }
  }
  return out;
}

QString DocumentView::serializeBlockBody(const QTextBlock& block) const {
  const auto format = block.blockFormat();
  const int role = format.intProperty(RoleProperty);
  QString out;
  if (role == RoleCode) {
    const QString text = blockTextWithNewlines(block);
    out = format.boolProperty(RawProperty) ? text : fenced(text, format.stringProperty(CodeLanguageProperty));
  } else if (role == RoleRule) {
    out = QStringLiteral("---");
  } else {
    const QTextFragment only = singleMathFragment(block);
    const bool inList = format.hasProperty(ListDepthProperty);
    const bool mayHoldFormula = (role == RoleBody || role == RoleListItem) && !format.hasProperty(TableRowProperty);
    if (mayHoldFormula && only.isValid() && only.charFormat().boolProperty(MathDisplayProperty) &&
        ((role == RoleBody && !inList) || isBlockMath(only.charFormat())))
      out = displayMathMarkdown(only.charFormat());
    else if (mayHoldFormula && hasBlockMath(block))
      // Inside a list item or a quote the parts stay one paragraph, so a
      // tight list does not turn loose. The caller indents every line.
      out = splitBlockMath(block, originalReferenceFingerprints_,
                           inList || format.intProperty(QuoteDepthProperty) > 0 ? QStringLiteral("\n")
                                                                                : QStringLiteral("\n\n"));
    else {
      const QString text = inlineMarkdown(block);
      if (role == RoleHeading)
        out = QString(qBound(1, format.intProperty(HeadingLevelProperty), 6), QLatin1Char('#')) + QLatin1Char(' ') + text;
      else if (role != RoleImage && !(text.isEmpty() && format.hasProperty(ListDepthProperty)))
        out = paragraphMarkdown(text);
      else
        out = text;
    }
  }
  if (format.hasProperty(TaskCheckedProperty))
    out.prepend(format.boolProperty(TaskCheckedProperty) ? QStringLiteral("[x] ") : QStringLiteral("[ ] "));
  return out;
}


QString DocumentView::serializeFlatSegment(int segment) const {
  QHash<int, QJsonObject> nodes;
  walkPlanNodes(modelTree_, [&](const QJsonObject& node) { nodes.insert(node.value("nodeId").toInt(-1), node); });
  QSet<int> tables;
  QString output;
  bool previousList = false;
  bool previousLoose = false;
  QHash<int,int> numbers;
  QHash<int,int> markerWidths;
  int previousDepth=-1;
  for (const QTextBlock& block : segmentBlocks_.value(segment)) {
    const auto format=block.blockFormat(); const int role=format.intProperty(RoleProperty);
    const int nodeId=format.intProperty(NodeProperty); const auto node=nodes.value(nodeId);
    const bool list=format.hasProperty(ListNumberProperty) || role==RoleListItem;
    // Backspace on an emptied item's marker leaves an empty paragraph where the
    // item was until the next Backspace joins the lines. Saved as is, it became
    // a lone "&nbsp;" line: between two items it split the list, and for the
    // first or last item it stayed above or below the list. Leave it out
    // whenever an item of the same quote depth sits right beside it.
    if (role == RoleBody && !list && !format.hasProperty(ListDepthProperty) && block.text().isEmpty()) {
      const auto listNeighbour = [this, &block, segment](const QTextBlock& other) {
        return other.isValid() && segmentOf(other) == segment && other.blockFormat().intProperty(RoleProperty) == RoleListItem &&
               other.blockFormat().intProperty(QuoteDepthProperty) == block.blockFormat().intProperty(QuoteDepthProperty);
      };
      if (listNeighbour(block.previous()) || listNeighbour(block.next())) continue;
    }
    QString text;
    if (node.value("type").toString()=="table") {
      if(tables.contains(nodeId)) continue; tables.insert(nodeId); text=serializeNode(node);
    } else {
      text = serializeBlockBody(block);
    }
    // Merge quote ancestors at the list level where each was entered. Putting
    // all quote markers outside the list changes `- > text` into `> - text`.
    const int depth = format.hasProperty(ListDepthProperty) ? format.intProperty(ListDepthProperty) : -1;
    QString marker;
    if (list) {
      if (depth <= previousDepth) {
        for (int key : numbers.keys()) if (key > depth) numbers.remove(key);
        for (int key : markerWidths.keys()) if (key > depth) markerWidths.remove(key);
      }
      marker = QStringLiteral("- ");
      if (format.boolProperty(ListOrderedProperty)) {
        const int number = numbers.contains(depth) ? numbers.value(depth) : format.intProperty(ListNumberProperty);
        numbers[depth] = number + 1;
        marker = QString::number(number) + (format.stringProperty(ListDelimiterProperty).isEmpty() ? QStringLiteral(".") : format.stringProperty(ListDelimiterProperty)) + QLatin1Char(' ');
      }
      markerWidths[depth] = marker.size();
      previousDepth = depth;
    }
    QString prefix, continuation;
    const int quotes = format.intProperty(QuoteDepthProperty);
    const QVariantList quoteInsets = format.property(QuoteListInsetsProperty).toList();
    int quoteIndex = 0;
    for (int level = 0; level <= depth + 1; ++level) {
      while (quoteIndex < quotes &&
             (quoteIndex >= quoteInsets.size() || quoteInsets.at(quoteIndex).toInt() / 24 <= level)) {
        prefix += QStringLiteral("> ");
        continuation += QStringLiteral("> ");
        ++quoteIndex;
      }
      if (level <= depth) {
        const QString indent(markerWidths.value(level, 2), QLatin1Char(' '));
        prefix += list && level == depth ? marker : indent;
        continuation += indent;
      }
    }
    // Missing/stale ancestry after lifting a list cannot discard quote syntax.
    while (quoteIndex++ < quotes) {
      prefix += QStringLiteral("> ");
      continuation += QStringLiteral("> ");
    }
    text.replace(QStringLiteral("\n"), QLatin1Char('\n') + continuation);
    text.prepend(prefix);
    const bool loose = format.boolProperty(ListLooseProperty);
    if(!output.isEmpty()) output+=list&&previousList&&!loose&&!previousLoose?QStringLiteral("\n"):QStringLiteral("\n\n");
    output+=text;previousList=list;
    previousLoose=loose;
  }
  return output;
}

