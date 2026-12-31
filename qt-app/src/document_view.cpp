#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QHideEvent>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPropertyAnimation>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSvgRenderer>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextLayout>
#include <QTextTable>
#include <QTextTableCell>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

#include "bridge.h"
#include "code_highlight.h"
#include "document_accessibility.h"
#include "image_decode.h"
#include "motion.h"
#include "remote_images.h"
#include "theme.h"
#include "ui_text.h"

namespace docview {

// A raw HTML block inside `<div align="center">` centers the blocks its
// preview shows, unless one names its own alignment.
QJsonObject withDefaultAlignment(QJsonObject preview, const QString& align) {
  if (align.isEmpty()) return preview;
  QJsonArray blocks = preview.value(QStringLiteral("blocks")).toArray();
  for (int index = 0; index < blocks.size(); ++index) {
    QJsonObject block = blocks.at(index).toObject();
    if (block.contains(QStringLiteral("align"))) continue;
    block.insert(QStringLiteral("align"), align);
    blocks.replace(index, block);
  }
  preview.insert(QStringLiteral("blocks"), blocks);
  return preview;
}

// GitHub alerts ("callouts"): a quote whose first line is [!NOTE], [!TIP],
// [!IMPORTANT], [!WARNING] or [!CAUTION], any case, with Obsidian's optional
// +/- fold mark. The marker stays ordinary text in the document, so it saves
// as written; only its look and the quote rule's colour change.
// Returns the kind (1 to 5 in that order, 0 for none) and the marker's length.
int calloutKind(const QString& text, int* markerLength) {
  static const QRegularExpression marker(
      QStringLiteral("^\\[!(note|tip|important|warning|caution)\\][+-]?(?=[\\s\\x{2028}]|$)"),
      // Unicode \\s, so "[!NOTE]" followed by U+3000 is a callout here too, as
      // in the HTML export (Rust's char::is_whitespace).
      QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
  const auto match = marker.match(text);
  if (!match.hasMatch()) return 0;
  if (markerLength) *markerLength = int(match.capturedLength(0));
  static const QStringList kinds{"note", "tip", "important", "warning", "caution"};
  return int(kinds.indexOf(match.captured(1).toLower())) + 1;
}

// The outermost quote a block belongs to; a block quoted while editing has no
// QuoteNodeProperty and stands for itself.
int quoteOwner(const QTextBlockFormat& format) {
  return format.hasProperty(QuoteNodeProperty) ? format.intProperty(QuoteNodeProperty)
                                               : format.intProperty(NodeProperty);
}

// Whether the block opens its outermost quote.
bool startsOutermostQuote(const QTextBlock& block) {
  const QTextBlockFormat format = block.blockFormat();
  if (format.intProperty(QuoteDepthProperty) == 0) return false;
  const QTextBlock previous = block.previous();
  return !previous.isValid() || previous.blockFormat().intProperty(QuoteDepthProperty) == 0 ||
         quoteOwner(previous.blockFormat()) != quoteOwner(format);
}

// The callout a block opens: only the first block of an outermost quote, and
// only when its marker is plain text (not code, a link, bold or italic).
int blockCalloutKind(const QTextBlock& block, int* markerLength) {
  if (block.blockFormat().intProperty(QuoteDepthProperty) != 1 || !startsOutermostQuote(block)) return 0;
  if (block.blockFormat().hasProperty(ExportCalloutProperty)) {
    const int value = block.blockFormat().intProperty(ExportCalloutProperty);
    if (markerLength) *markerLength = value % 1000;
    return value / 1000;
  }
  int length = 0;
  const int kind = calloutKind(block.text(), &length);
  if (kind == 0) return 0;
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    if (!fragment.isValid()) continue;
    if (fragment.position() - block.position() >= length) break;
    const auto cf = fragment.charFormat();
    if (cf.boolProperty(InlineCodeProperty) || cf.isAnchor() || cf.boolProperty(MarkBoldProperty) ||
        cf.boolProperty(MarkItalicProperty) || cf.boolProperty(MarkStrikeProperty) ||
        cf.fontWeight() > QFont::Normal || cf.fontItalic())
      return 0;
  }
  if (markerLength) *markerLength = length;
  return kind;
}

// The callout a block sits in: its outermost quote's, decided by that quote's
// first block. 0 outside a callout.
int calloutOf(const QTextBlock& block) {
  if (block.blockFormat().intProperty(QuoteDepthProperty) == 0) return 0;
  QTextBlock first = block;
  while (!startsOutermostQuote(first) && first.previous().isValid()) first = first.previous();
  return blockCalloutKind(first);
}

QString normalizeLineBreaks(QString text, QChar replacement, bool includeUnicodeSeparators) {
  text.replace(QStringLiteral("\r\n"), QString(replacement));
  text.replace(QLatin1Char('\r'), replacement);
  if (replacement != QLatin1Char('\n')) text.replace(QLatin1Char('\n'), replacement);
  if (includeUnicodeSeparators) {
    text.replace(QChar::LineSeparator, replacement);
    text.replace(QChar::ParagraphSeparator, replacement);
  }
  return text;
}

bool isMathFormat(const QTextFormat& format) {
  return format.objectType() == MathObjectType || format.hasProperty(MathTexProperty);
}

QTextCursor charCursorAt(QTextDocument* document, int position) {
  QTextCursor probe(document);
  probe.setPosition(position);
  probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  return probe;
}

QTextCharFormat charFormatAt(QTextDocument* document, int position) {
  return charCursorAt(document, position).charFormat();
}

QTextCursor mathCursorAt(QTextDocument* document, int position, QTextCharFormat* formatOut) {
  if (!document || position < 0 || position >= document->characterCount() - 1) return {};
  QTextCursor probe = charCursorAt(document, position);
  const QTextCharFormat format = probe.charFormat();
  if (!probe.hasSelection() || !isMathFormat(format) ||
      probe.selectedText() != QString(QChar::ObjectReplacementCharacter))
    return {};
  if (formatOut) *formatOut = format;
  return probe;
}

// A formula's Markdown. The authored spelling is reused while it is intact and
// fits on one line; a table cell always gets `$tex$`, whose pipes the table
// writer escapes itself.
QString mathMarkdown(const QTextFormat& format, bool inTable) {
  const QString source = format.stringProperty(MathSourceProperty);
  if (!inTable && !source.isEmpty() && !source.contains(QLatin1Char('\n')) && !source.contains(QLatin1Char('\r')))
    return source;
  const QString tex = normalizeLineBreaks(format.stringProperty(MathTexProperty).trimmed(), QLatin1Char(' '));
  const QString fence = format.boolProperty(MathDisplayProperty) ? QStringLiteral("$$") : QStringLiteral("$");
  return fence + tex + fence;
}

// The format text typed next to a formula gets: its marks, not the formula.
QTextCharFormat plainAfterMath(QTextCharFormat format) {
  format.clearProperty(QTextFormat::ObjectType);
  for (int property : {MathTexProperty, MathDisplayProperty, MathSourceProperty, MathScrollableProperty})
    format.clearProperty(property);
  format.setVerticalAlignment(QTextCharFormat::AlignNormal);
  return format;
}

// Tall inline objects (images, formulas) must not clip or rise over the line
// above a fixed-height line: keep the normal line height as a minimum.
void relaxFixedLineHeight(QTextBlockFormat& format) {
  if (format.lineHeightType() == QTextBlockFormat::FixedHeight)
    format.setLineHeight(format.lineHeight(), QTextBlockFormat::MinimumHeight);
}

void relaxFixedLineHeight(QTextCursor cursor) {
  QTextBlockFormat block = cursor.blockFormat();
  if (block.lineHeightType() != QTextBlockFormat::FixedHeight) return;
  relaxFixedLineHeight(block);
  cursor.setBlockFormat(block);
}

qreal mathPixelSize(const QTextFormat& format) {
  const QFont font = format.toCharFormat().font();
  const qreal pixels = font.pixelSize() > 0 ? font.pixelSize() : font.pointSizeF() * 96.0 / 72.0;
  return qRound(qMax<qreal>(8, pixels) * 1.1 * 4) / 4.0;
}

void applyRunMarks(QTextCharFormat& format, const QJsonObject& run) {
  if (run.value("bold").toBool()) { format.setProperty(MarkBoldProperty,true); format.setFontWeight(QFont::DemiBold); }
  if (run.value("italic").toBool()) { format.setProperty(MarkItalicProperty,true); format.setFontItalic(true); }
  if (run.value("strike").toBool()) { format.setProperty(MarkStrikeProperty,true); format.setFontStrikeOut(true); }
  const auto link=run.value("link").toObject();
  if (!link.isEmpty()) {
    format.setAnchor(true);format.setAnchorHref(link.value("href").toString());format.setProperty(LinkTitleProperty,link.value("title").toString());
    if (link.value("reference").isObject()) {
      const QJsonObject reference = link.value("reference").toObject();
      format.setProperty(LinkReferenceProperty,reference.toVariantMap());
      if (reference.value("kind").toString() == QStringLiteral("wiki"))
        format.setProperty(WikiLinkProperty, reference.value("label").toString());
    }
  }
  if (run.value("kind").toString() == "image") {
    if (run.contains("altSource")) format.setProperty(ImageAltSourceProperty,run.value("altSource").toString());
    if (run.contains("altOriginal")) format.setProperty(ImageAltOriginalProperty,run.value("altOriginal").toString());
    if (run.value("reference").isObject()) format.setProperty(ImageReferenceProperty,run.value("reference").toObject().toVariantMap());
  }
}

void clearObjectCharProperties(QTextCharFormat& format, bool clearInlineCode) {
  for (int prop : {ListMarkerProperty, ImageSourceProperty, ImageAltProperty, ImageTitleProperty,
                   ImageReferenceProperty, ImageAltSourceProperty, ImageAltOriginalProperty})
    format.clearProperty(prop);
  if (clearInlineCode) format.clearProperty(InlineCodeProperty);
  if (isMathFormat(format)) format = plainAfterMath(format);
}

QTextCharFormat mathFormat(const QTextCharFormat& base, const QString& tex, bool display,
                           const QString& source, const QJsonObject& run) {
  QTextCharFormat format = plainAfterMath(base);
  clearObjectCharProperties(format, true);
  if (!run.isEmpty()) applyRunMarks(format, run);
  format.setObjectType(MathObjectType);
  format.setVerticalAlignment(QTextCharFormat::AlignBaseline);
  format.setProperty(MathTexProperty, tex);
  format.setProperty(MathDisplayProperty, display);
  if (!source.isEmpty()) format.setProperty(MathSourceProperty, source);
  return format;
}


// Fragment-boundary independent fingerprint of a reference label's semantic
// characters. Original Markdown is reused only when text AND marks are intact.
QByteArray referenceFingerprint(const QString& text, const QTextCharFormat& format) {
  QByteArray result;
  for (QChar character : text) {
    QJsonArray atom;
    atom.append(QString(character));
    for (int property : {InlineCodeProperty, MarkBoldProperty, MarkItalicProperty, MarkStrikeProperty, SoftBreakProperty})
      atom.append(format.boolProperty(property));
    atom.append(format.isAnchor()); atom.append(format.anchorHref());
    atom.append(format.stringProperty(LinkTitleProperty));
    for (int property : {ImageSourceProperty, ImageAltProperty, ImageTitleProperty, ImageAltSourceProperty, ImageAltOriginalProperty})
      atom.append(format.stringProperty(property));
    atom.append(QJsonObject::fromVariantMap(format.property(ImageReferenceProperty).toMap()));
    atom.append(format.stringProperty(MathTexProperty));
    atom.append(format.boolProperty(MathDisplayProperty));
    result += QJsonDocument(atom).toJson(QJsonDocument::Compact);
  }
  return result;
}
QByteArray referenceKey(const QJsonObject& reference, int nodeId) {
  return QByteArray::number(nodeId) + ':' + QJsonDocument(reference).toJson(QJsonDocument::Compact);
}
bool replacesBlockStructure(const QTextCursor& cursor, const QString& replacement) {
  if (replacement.contains(QLatin1Char('\n')) || replacement.contains(QLatin1Char('\r')) ||
      replacement.contains(QChar::ParagraphSeparator)) return true;
  if (!cursor.hasSelection()) return false;
  if (cursor.document()->findBlock(cursor.selectionStart()) != cursor.document()->findBlock(cursor.selectionEnd())) return true;
  for (int position = cursor.selectionStart(); position < cursor.selectionEnd(); ++position) {
    if (charFormatAt(cursor.document(), position).boolProperty(ListMarkerProperty)) return true;
  }
  return false;
}

// A wiki link's inner text, its target (`note#heading`) and what it shows:
// the alias after the first `|` (`\\|` in a table cell), else the target.
// Mirrors md/src/wikilink.rs.
int wikiAliasSplit(const QString& inner, int* after) {
  const int bar = inner.indexOf(QLatin1Char('|'));
  if (bar < 0) return -1;
  const int at = bar > 0 && inner.at(bar - 1) == QLatin1Char('\\') ? bar - 1 : bar;
  if (after) *after = bar + 1;
  return at;
}
QString wikiDisplay(const QString& inner) {
  int after = 0;
  const int at = wikiAliasSplit(inner, &after);
  if (at >= 0) {
    const QString alias = inner.mid(after).trimmed();
    if (!alias.isEmpty()) return alias;
    return inner.left(at).trimmed();
  }
  return inner.trimmed();
}
QString wikiLabel(const QString& inner) {
  const int at = wikiAliasSplit(inner);
  return (at >= 0 ? inner.left(at) : inner).trimmed();
}
bool validWikiInner(const QString& inner) {
  // The core's parser: no brackets, no line break, no closing backslash.
  if (inner.contains(QLatin1Char('[')) || inner.contains(QLatin1Char(']')) || inner.contains(QLatin1Char('\n')) ||
      inner.contains(QLatin1Char('\r')) || inner.endsWith(QLatin1Char('\\')) ||
      inner.contains(QChar::LineSeparator) || inner.contains(QChar::ParagraphSeparator) ||
      inner.contains(QChar::ObjectReplacementCharacter))
    return false;
  const QString label = wikiLabel(inner);
  const int hash = label.indexOf(QLatin1Char('#'));
  return !(hash < 0 ? label : label.left(hash)).trimmed().isEmpty() ||
         (hash >= 0 && !label.mid(hash + 1).trimmed().isEmpty());
}
void setWikiLinkFormat(QTextCharFormat& format, const QString& inner, qlonglong sourceId) {
  const QString label = wikiLabel(inner);
  format.setAnchor(true);
  format.setAnchorHref(kWikiScheme + label);
  format.setProperty(LinkTitleProperty, QString());
  format.setProperty(LinkReferenceProperty, QVariantMap{{QStringLiteral("kind"), QStringLiteral("wiki")},
                                                        {QStringLiteral("label"), label},
                                                        {QStringLiteral("textSource"), inner},
                                                        {QStringLiteral("sourceId"), sourceId}});
  format.setProperty(WikiLinkProperty, label);
}
void clearLinkFormat(QTextCharFormat& format) {
  format.setAnchor(false);
  format.setFontUnderline(false);
  for (int prop : {int(QTextFormat::AnchorHref), LinkTitleProperty, LinkReferenceProperty, WikiLinkProperty,
                   int(QTextFormat::ForegroundBrush), int(QTextFormat::TextUnderlineColor)})
    format.clearProperty(prop);
}
// A run that is a wiki link now: code, formulas and images may still carry an
// old link's properties, and are never links.
bool isWikiLinkFormat(const QTextCharFormat& format) {
  return format.hasProperty(WikiLinkProperty) && format.isAnchor() && !format.boolProperty(InlineCodeProperty) &&
         !isMathFormat(format) && !format.hasProperty(ImageSourceProperty);
}
// What a wiki link is written with (its inner text, without [[ ]]) while it
// shows `shown`: edited text becomes the alias, cleaned of what would end the
// link or the line; an alias left blank falls back to the target itself.
// `inTable` gives a table cell's `\|` back as `|`.
QString wikiInnerAsShown(const QVariantMap& reference, const QString& shown, bool inTable) {
  QString inner = reference.value(QStringLiteral("textSource")).toString();
  if (shown != wikiDisplay(inner)) {
    QString alias = shown;
    for (const QChar c : {QChar(QChar::LineSeparator), QChar(QChar::ParagraphSeparator), QChar(QLatin1Char('\r')),
                          QChar(QLatin1Char('\n')), QChar(QLatin1Char('|')), QChar(QLatin1Char('[')),
                          QChar(QLatin1Char(']'))})
      alias.replace(c, QLatin1Char(' '));
    // A closing backslash would escape the link's own `]]`.
    int end = int(alias.size());
    while (end > 0 && alias.at(end - 1).isSpace()) --end;
    if (end > 0 && alias.at(end - 1) == QLatin1Char('\\')) {
      while (end > 0 && (alias.at(end - 1) == QLatin1Char('\\') || alias.at(end - 1).isSpace())) --end;
      alias.truncate(end);
    }
    const QString label = reference.value(QStringLiteral("label")).toString();
    const QString edited = alias.trimmed().isEmpty() ? label : label + QLatin1Char('|') + alias;
    if (validWikiInner(edited)) inner = edited;
  }
  if (inTable) inner.replace(QStringLiteral("\\|"), QStringLiteral("|"));
  return inner;
}

int headingFontSize(int level) {
  return level == 1 ? 30 : level == 2 ? 24 : level == 3 ? 20 : level == 4 ? 18 : 16;
}

QSizeF fitImageSize(const QSize& natural, qreal maxWidth) {
  const qreal w = qMin<qreal>(natural.width(), maxWidth);
  return QSizeF(w, natural.height() * w / natural.width());
}

void paintStatusChip(QPainter& painter, const QRectF& bgRect, const QRectF& textRect, const QString& text,
                     const QFont& font, bool muted, int flags, bool clip) {
  painter.save();
  if (clip) painter.setClipRect(bgRect, Qt::IntersectClip);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(muted ? theme::codeBg() : theme::dangerBg());
  painter.drawRoundedRect(bgRect, kRadiusContent, kRadiusContent);
  painter.setFont(font);
  painter.setPen(muted ? theme::muted() : theme::danger());
  painter.drawText(textRect, flags, text);
  painter.restore();
}

QTextCharFormat bodyFormat() {
  QTextCharFormat format;
  format.setFont(theme::bodyFont(kBody));
  return format;
}

QTextBlockFormat bodyBlock() {
  QTextBlockFormat format;
  // CSS line-height: 1.75 is a multiple of the *font size* (28px at 16px).
  // Qt's proportional height is a percentage of the font metrics instead, which
  // would give ~37px, so the line box is pinned in device pixels.
  format.setLineHeight(theme::bodyLineHeight(), QTextBlockFormat::FixedHeight);
  format.setTopMargin(16);
  // CSS margins collapse: a 16px top margin already supplies the gap, so the
  // bottom margin is dropped instead of adding 32px between every paragraph.
  format.setBottomMargin(0);
  format.setProperty(RoleProperty, RoleBody);
  return format;
}

qreal chineseFirstLineIndent(const QString& text) {
  // A presentation preference, never characters inserted into Markdown. Any
  // authored visible leading whitespace already supplies its own indentation.
  if (!theme::chineseIndent() || text.isEmpty() || text.front().isSpace()) return 0;
  bool chinese = false;
  for (const QChar ch : text) if (ch.script() == QChar::Script_Han) { chinese = true; break; }
  return chinese ? QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(QString(2, QChar(0x3000))) : 0;
}

QSize readImageSize(const QByteArray& rawBytes, bool enforcePixelLimit) {
  if (rawBytes.isEmpty()) return {};
  QBuffer buffer;
  buffer.setData(imageDecode::inputBytes(rawBytes));
  buffer.open(QIODevice::ReadOnly);
  const QSize size = QImageReader(&buffer).size();
  if (!size.isValid()) return {};
  if (enforcePixelLimit && qint64(size.width()) * size.height() > 100000000) return {};
  return size;
}

QTextCharFormat listMarkerFormat() {
  QTextCharFormat format = bodyFormat();
  format.setProperty(ListMarkerProperty, true);
  return format;
}

QString listMarkerText(bool ordered, int number, int depth, bool task, bool checked) {
  if (task) return checked ? QStringLiteral("\u2611  ") : QStringLiteral("\u2610  ");
  if (ordered) return QStringLiteral("%1. ").arg(number);
  return depth > 0 ? QStringLiteral("\u25e6  ") : QStringLiteral("\u2022  ");
}

qreal listMarkerIndent(const QString& marker, bool task) {
  const qreal width = QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(marker);
  return task ? -qMin<qreal>(22.0, width) : -width;
}

QString blockTextWithNewlines(const QTextBlock& block) {
  return block.text().replace(QChar::LineSeparator, QLatin1Char('\n'));
}

bool isFrontMatterBlock(const QTextBlock& block) {
  return block.isValid() && block.blockFormat().boolProperty(FrontMatterProperty);
}

bool isFrontMatterCell(const QTextBlock& block) {
  return isFrontMatterBlock(block) && block.blockFormat().hasProperty(TableRowProperty);
}

// Plain YAML scalar check: keys disallow empty strings and leading `-?:`;
// values allow empty strings and leading `-?:` only before a non-blank.
bool plainYamlScalarSafe(const QString& text, bool isKey) {
  if (text.isEmpty()) return !isKey;
  if (text.front().isSpace() || text.back().isSpace()) return false;
  const QChar first = text.front();
  if (QStringLiteral("#[]{},&*!|>'\"%@`").contains(first)) return false;
  if (QStringLiteral("-?:").contains(first) &&
      (isKey || text.size() <= 1 || text.at(1) == QLatin1Char(' ') || text.at(1) == QLatin1Char('\t')))
    return false;
  return !text.contains(QStringLiteral(": ")) && !text.contains(QStringLiteral(":\t")) &&
         !text.endsWith(QLatin1Char(':')) && !text.contains(QStringLiteral(" #")) &&
         !text.contains(QStringLiteral("\t#"));
}

QString quoteYaml(QString text, const QString& quote) {
  if (quote == QStringLiteral("'")) {
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
  } else {
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('"'), QStringLiteral("\\\""));
  }
  return quote + text + quote;
}

QString formatYamlScalar(const QString& text, const QString& quote, bool isKey) {
  if (!quote.isEmpty()) return quoteYaml(text, quote);
  return plainYamlScalarSafe(text, isKey) ? text : quoteYaml(text, QStringLiteral("\""));
}


void DocumentThemeHighlighter::highlightBlock(const QString& text) {
  if (text.isEmpty()) return;
  const QTextBlock block = currentBlock();
  const auto format = block.blockFormat();
  const int role = format.intProperty(RoleProperty);
  if (role == RoleCode) {
    if (format.boolProperty(RawProperty)) {
      QTextCharFormat muted;
      muted.setForeground(theme::muted());
      setFormat(0, text.size(), muted);
      return;
    }
    for (const auto& range : codehighlight::ranges(text, format.stringProperty(CodeLanguageProperty)))
      setFormat(range.start, range.length, range.format);
    return;
  }

  // A callout's own text is ordinary text, not a quote's muted grey.
  const int depth = format.intProperty(QuoteDepthProperty);
  const bool quoteMuted = (depth > 0 && !(depth == 1 && calloutOf(block) > 0)) ||
                          format.boolProperty(DisplayMutedProperty);
  const int blockPos = block.position();
  QTextCharFormat muted, codeFmt;
  muted.setForeground(theme::muted());
  codeFmt.setForeground(theme::text());
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    if (!fragment.isValid()) continue;
    const auto cf = fragment.charFormat();
    const int start = fragment.position() - blockPos;
    const int len = fragment.length();
    if (quoteMuted && cf.hasProperty(QTextFormat::ForegroundBrush) &&
        cf.foreground().color() == Qt::transparent) continue;
    if (cf.isAnchor()) {
      QTextCharFormat linkFmt;
      linkFmt.setForeground(theme::accent());
      if (!cf.boolProperty(InlineCodeProperty)) {
        linkFmt.setFontUnderline(true);
        linkFmt.setUnderlineColor(theme::linkUnderline());
      }
      // A wiki link to a note that does not exist yet: the link colour,
      // faded, over a dashed line. Ctrl+click, as on every link, offers to
      // create the note; a plain click only places the caret.
      if (cf.hasProperty(WikiLinkProperty) && wikiResolves && !wikiResolves(cf.stringProperty(WikiLinkProperty))) {
        QColor faded = theme::accent();
        faded.setAlphaF(0.62);
        linkFmt.setForeground(faded);
        linkFmt.setUnderlineStyle(QTextCharFormat::DashUnderline);
        linkFmt.setUnderlineColor(theme::linkUnderline());
      }
      setFormat(start, len, linkFmt);
    } else if (quoteMuted) {
      setFormat(start, len, cf.boolProperty(InlineCodeProperty) ? codeFmt : muted);
    }
  }
  // A callout's first line: the marker in the callout's colour while the
  // caret is on it; otherwise its title (the text after the marker, or the
  // type's name, "Note") after room for the icon, with the marker hidden.
  int markerLength = 0;
  const int kind = blockCalloutKind(block, &markerLength);
  if (kind == 0) return;
  QTextCharFormat label;
  label.setForeground(theme::callout(kind));
  label.setFontWeight(QFont::DemiBold);
  if (block == revealedCallout) {
    setFormat(0, markerLength, label);
    return;
  }
  const int lineBreak = text.indexOf(QChar(0x2028));
  const int lineEnd = lineBreak < 0 ? int(text.size()) : lineBreak;
  int titleStart = markerLength;
  // A PDF export blanks hidden characters to zero-width spaces (prepareExport).
  while (titleStart < lineEnd && (text.at(titleStart).isSpace() || text.at(titleStart) == QChar(0x200B)))
    ++titleStart;
  QTextCharFormat hidden;
  hidden.setForeground(Qt::transparent);
  hidden.setFontPointSize(1);
  hidden.setFontLetterSpacingType(QFont::AbsoluteSpacing);
  hidden.setFontLetterSpacing(0);
  // The hidden characters still take a sliver each; the icon's room takes
  // that back so every title starts at the same place.
  QFont tiny = theme::bodyFont(kBody);
  tiny.setPointSizeF(1);
  const int hiddenEnd = titleStart < lineEnd ? titleStart : 2;
  const qreal sliver = QFontMetricsF(tiny).horizontalAdvance(text.mid(0, hiddenEnd));
  QTextCharFormat slot = hidden;
  slot.setFontLetterSpacing(qMax<qreal>(0, kCalloutIcon + kCalloutIconGap - sliver));
  if (titleStart < lineEnd) {
    setFormat(0, titleStart, hidden);
    setFormat(titleStart, lineEnd - titleStart, label);
    // Keep link and inline-code foreground distinctions inside custom callout titles.
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (!fragment.isValid()) continue;
      const int start = qMax(titleStart, fragment.position() - block.position());
      const int end = qMin(lineEnd, fragment.position() - block.position() + fragment.length());
      if (end <= start) continue;
      const auto cf = fragment.charFormat();
      if (cf.isAnchor()) {
        QTextCharFormat linkTitle = label;
        const QString wiki = cf.stringProperty(WikiLinkProperty);
        const bool missing = !wiki.isEmpty() && wikiResolves && !wikiResolves(wiki);
        linkTitle.setForeground(missing ? theme::muted() : theme::accent());
        linkTitle.setUnderlineStyle(missing ? QTextCharFormat::DashUnderline : QTextCharFormat::SingleUnderline);
        linkTitle.setUnderlineColor(missing ? theme::borderStrong() : theme::linkUnderline());
        setFormat(start, end - start, linkTitle);
      } else if (cf.boolProperty(InlineCodeProperty)) {
        QTextCharFormat codeTitle = label;
        codeTitle.setForeground(theme::text());
        setFormat(start, end - start, codeTitle);
      }
    }
  } else {
    const int name = 2;
    const int nameEnd = block.blockFormat().hasProperty(ExportCalloutNameEndProperty)
                            ? block.blockFormat().intProperty(ExportCalloutNameEndProperty)
                            : int(text.indexOf(QLatin1Char(']')));
    setFormat(0, name, hidden);
    QTextCharFormat first = label, rest = label;
    first.setFontCapitalization(QFont::AllUppercase);
    rest.setFontCapitalization(QFont::AllLowercase);
    setFormat(name, 1, first);
    setFormat(name + 1, nameEnd - name - 1, rest);
    setFormat(nameEnd, lineEnd - nameEnd, hidden);
  }
  setFormat(0, 1, slot);
}

}  // namespace docview

using namespace docview;

namespace {

bool hasThemedPicture(const QJsonValue& value) {
  if (value.isObject()) {
    const QJsonObject object = value.toObject();
    if (object.contains(QStringLiteral("srcDark")) || object.contains(QStringLiteral("srcLight"))) return true;
    for (auto it = object.begin(); it != object.end(); ++it) if (hasThemedPicture(it.value())) return true;
  } else if (value.isArray()) {
    for (const QJsonValue& item : value.toArray()) if (hasThemedPicture(item)) return true;
  }
  return false;
}

// Whether the caret sits on a callout's first line (before any U+2028 break).
bool cursorOnCalloutFirstLine(const QTextCursor& cursor) {
  if (cursor.isNull()) return false;
  const QTextBlock block = cursor.block();
  if (blockCalloutKind(block) == 0) return false;
  const int lineBreak = block.text().indexOf(QChar(0x2028));
  const int local = cursor.position() - block.position();
  return lineBreak < 0 || local <= lineBreak;
}

// Lucide icons (ISC licence): info, lightbulb, message-square-warning,
// triangle-alert, octagon-alert, as GitHub and Obsidian use them.
void paintCalloutIcon(QPainter& painter, const QRectF& rect, int kind) {
  static const char* const kPaths[] = {
      R"(<circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/>)",
      R"(<path d="M15 14c.2-1 .7-1.7 1.5-2.5 1-.9 1.5-2.2 1.5-3.5A6 6 0 0 0 6 8c0 1 .2 2.2 1.5 3.5.7.7 1.3 1.5 1.5 2.5"/><path d="M9 18h6"/><path d="M10 22h4"/>)",
      R"(<path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/><path d="M12 7v2"/><path d="M12 13h.01"/>)",
      R"(<path d="m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3"/><path d="M12 9v4"/><path d="M12 17h.01"/>)",
      R"(<path d="M12 16h.01"/><path d="M12 8v4"/><path d="M15.312 2a2 2 0 0 1 1.414.586l4.688 4.688A2 2 0 0 1 22 8.688v6.624a2 2 0 0 1-.586 1.414l-4.688 4.688a2 2 0 0 1-1.414.586H8.688a2 2 0 0 1-1.414-.586l-4.688-4.688A2 2 0 0 1 2 15.312V8.688a2 2 0 0 1 .586-1.414l4.688-4.688A2 2 0 0 1 8.688 2z"/>)"};
  if (kind < 1 || kind > 5) return;
  const QColor colour = theme::callout(kind);
  const quint64 key = (quint64(kind) << 32) | quint64(colour.rgba());
  static QHash<quint64, std::shared_ptr<QSvgRenderer>> cache;
  auto& renderer = cache[key];
  if (!renderer) {
    const QString svg = QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"%1\" "
        "stroke-width=\"1.8\" stroke-linecap=\"round\" stroke-linejoin=\"round\">%2</svg>")
        .arg(colour.name(), QString::fromLatin1(kPaths[kind - 1]));
    renderer = std::make_shared<QSvgRenderer>(svg.toUtf8());
  }
  renderer->render(&painter, rect);
}

void paintRoundedImage(QPainter& painter, const QRectF& rect, const QImage& image, bool intersectClip = false) {
  painter.save();
  QPainterPath clip;
  clip.addRoundedRect(rect, kRadiusContent, kRadiusContent);
  painter.setClipPath(clip, intersectClip ? Qt::IntersectClip : Qt::ReplaceClip);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
  painter.drawImage(rect, image);
  painter.restore();
}

void paintHorizontalEdgeFade(QPainter& painter, const QRectF& rect, qreal width, const QColor& bg,
                             const QColor& clear, bool rightSide) {
  const QRectF edge(rightSide ? rect.right() - width : rect.left(), rect.top(), width, rect.height());
  QLinearGradient grad(edge.left(), 0, edge.right(), 0);
  grad.setColorAt(0, rightSide ? clear : bg);
  grad.setColorAt(1, rightSide ? bg : clear);
  painter.fillRect(edge, grad);
}

qreal codeNaturalWidth(const QTextBlock& block) {
  qreal natural = 0;
  if (QTextLayout* layout = block.layout()) {
    for (int i = 0; i < layout->lineCount(); ++i)
      natural = qMax(natural, layout->lineAt(i).naturalTextWidth() + 32);
  }
  return natural;
}

QJsonObject findRawPreview(const QJsonArray& blocks, const QString& source) {
  const QString trimmed = source.trimmed();
  for (const auto& value : blocks) {
    const auto candidate = value.toObject();
    if (candidate.value(QStringLiteral("type")).toString() == QStringLiteral("raw") &&
        candidate.value(QStringLiteral("text")).toString().trimmed() == trimmed) {
      return candidate.value(QStringLiteral("preview")).toObject();
    }
  }
  return {};
}

QString missingImageLabel(const QTextFormat& format) {
  const QString src = format.stringProperty(ImageSourceProperty);
  if (format.boolProperty(RemoteImageProperty)) {
    const QString alt = format.stringProperty(ImageAltProperty);
    return alt.isEmpty() ? src : alt;
  }
  return ui::tr("图片缺失：%1").arg(src);
}


}  // namespace

DocumentView::DocumentView(QWidget* parent) : QAbstractScrollArea(parent) {
  installDocumentAccessibility();
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  setFocusPolicy(Qt::StrongFocus);
  setAccessibleName(ui::tr("打开"));
  setAccessibleDescription(ui::tr("未打开文件。请选择 .md 或 .markdown 文件。"));
  setMouseTracking(true);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);

  auto* safeDocument = new SafeImageDocument(this);
  safeDocument->imageLoader = [this](const QUrl& url) -> QVariant {
    const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
    return decodedImage(path);
  };
  document_ = safeDocument;
  auto* previewObject = new RawPreviewObject(this);
  previewObject->measure = [this](const QTextFormat& format) {
    const auto surface = rawSurfaces_.value(format.intProperty(RawPreviewOwnerProperty));
    qreal height = 0;
    if (surface.preview) {
      const auto* preview = surface.preview.data();
      height = preview->document()->size().height();
      // QTextDocument measures text, not the extra code surface painted around
      // it. A terminal pre needs its bottom padding inside the child viewport.
      for (QTextBlock block = preview->document()->begin(); block.isValid(); block = block.next()) {
        if (!block.isVisible() || block.blockFormat().intProperty(RoleProperty) != RoleCode) continue;
        const auto bounds = preview->document()->documentLayout()->blockBoundingRect(block);
        height = qMax(height, preview->codeTextBounds(block, bounds).bottom() + 16);
      }
      height += preview->topPadding() + preview->bottomPadding();
    }
    return QSizeF(contentWidth(), qMin<qreal>(20000, qCeil(height)));
  };
  document_->documentLayout()->registerHandler(RawPreviewObjectType, previewObject);
  auto* inlineImage = new RawPreviewObject(this);
  inlineImage->measure = [this](const QTextFormat& format) {
    const QSize size=imageSizes_.value(normalizedImagePath(format.stringProperty(ImagePathProperty)));
    if (format.boolProperty(MissingImageProperty) && !size.isValid()) {
      const QFontMetricsF metrics(theme::bodyFont(13));
      const QString label = missingImageLabel(format);
      return QSizeF(qMin<qreal>(contentWidth(), metrics.horizontalAdvance(label) + 16), metrics.height() + 8);
    }
    if (size.isValid()) return fitImageSize(size, contentWidth());
    return QSizeF(format.doubleProperty(ImageWidthProperty),format.doubleProperty(ImageHeightProperty));
  };
  inlineImage->paint = [this](QPainter* painter, const QRectF& rect, const QTextFormat& format) {
    const QImage image = decodedImage(format.stringProperty(ImagePathProperty));
    if (format.boolProperty(MissingImageProperty) && image.isNull()) {
      // A network image is not missing: it shows its alt text in a quiet chip.
      paintStatusChip(*painter, rect, rect.adjusted(8, 4, -8, -4), missingImageLabel(format),
                      theme::bodyFont(13), format.boolProperty(RemoteImageProperty),
                      Qt::AlignVCenter | Qt::TextSingleLine, true);
      return;
    }
    if (image.isNull()) return;
    paintRoundedImage(*painter, rect, image, true);
  };
  document_->documentLayout()->registerHandler(SafeInlineImageObjectType, inlineImage);
  auto* blockImage=new RawPreviewObject(this);
  blockImage->measure=inlineImage->measure;
  document_->documentLayout()->registerHandler(BlockImageObjectType,blockImage);
  auto* mathObject = new RawPreviewObject(this);
  mathObject->measureAt = [this](int position, const QTextFormat& format) { return mathObjectSize(format, position); };
  mathObject->paintAt = [this](QPainter* painter, const QRectF& rect, int position, const QTextFormat& format) {
    paintMathObject(painter, rect, format, position);
  };
  document_->documentLayout()->registerHandler(MathObjectType, mathObject);
  document_->setDocumentMargin(0);
  document_->setDefaultFont(theme::bodyFont(kBody));
  highlighter_ = new DocumentThemeHighlighter(document_);
  document_->setUndoRedoEnabled(true);

  setAttribute(Qt::WA_InputMethodEnabled, true);
  caretTimer_ = new QTimer(this);
  caretTimer_->setInterval(530);
  connect(caretTimer_, &QTimer::timeout, this, [this] {
    caretOn_ = !caretOn_;
    viewport()->update();
  });

  connect(document_, &QTextDocument::contentsChange, this, [this](int position, int removed, int added) {
    if (building_ || empty_ || suppressEdits_) return;
    if (removed == 0 && added == 0) return;
    if (replacementIsRedo_) replacementHistory_.reset();
    // Track deleted ownership before advancing cached positions. Normal text
    // edits retain QTextBlock handles, so their indexes need no whole-doc rebuild.
    int changedIndex = -1, touched = 0;
    for (int index=0;index<blockSnapshot_.size();++index) {
      const auto& old=blockSnapshot_[index];
      if(old.end>=position && old.start<=position+removed) {
        if(old.segment>=0)dirtySegments_.insert(old.segment);
        changedIndex=index;++touched;
      }
    }
    const QTextBlock changed=document_->findBlock(position);
    const auto format=changed.blockFormat();
    const int node=format.hasProperty(NodeProperty)?format.intProperty(NodeProperty):-1;
    const int role=format.intProperty(RoleProperty);
    const bool sameBlock=touched==1 && changedIndex>=0 && document_->blockCount()==blockSnapshot_.size() &&
      changed==document_->findBlock(position+added) && segmentOf(changed)==blockSnapshot_[changedIndex].segment &&
      node==blockSnapshot_[changedIndex].node && role==blockSnapshot_[changedIndex].role &&
      removed<blockSnapshot_[changedIndex].end-blockSnapshot_[changedIndex].start+1;
    if(segmentOf(changed)>=0)dirtySegments_.insert(segmentOf(changed));
    const bool fast=sameBlock && blockRectCache_.contains(changed.blockNumber()) &&
      (role==RoleBody || role==RoleHeading || role==RoleListItem || role==RoleTable || (role==RoleCode && !format.boolProperty(RawProperty))) &&
      // A front matter key can change the width of its whole column.
      !(isFrontMatterCell(changed) && format.intProperty(TableColumnProperty)==0);
    if(!fast || (pendingGeometryBlock_.isValid() && pendingGeometryBlock_!=changed))fullGeometryPending_=true;
    else pendingGeometryBlock_=changed;
    if(sameBlock) {
      const int delta=added-removed;
      blockSnapshot_[changedIndex].end+=delta;
      for(int i=changedIndex+1;i<blockSnapshot_.size();++i){blockSnapshot_[i].start+=delta;blockSnapshot_[i].end+=delta;}
      for(auto& region:horizontalRegions_)if(region.blockPosition>position)region.blockPosition+=delta;
    } else snapshotBlocks();
    emit contentEdited();
    if (!layoutQueued_) {
      layoutQueued_ = true;
      QTimer::singleShot(0, this, [this] { layoutQueued_ = false; refreshAfterEdit(); });
    }
  });

  applyTheme();
  theme::onColorSchemeChanged(this, &DocumentView::applyTheme);
  connect(&remote_images::Store::instance(), &remote_images::Store::loaded, this, [this](const QString& url) {
    // HTML previews are refreshed by the document that owns them.
    if (!previewMode_ && applyRemoteImage(url)) relayout();
  });

  connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
    viewport()->update(); layoutRawSurfaces(); placeMathEditor(); emit viewportChanged();
  });
}

void DocumentView::applyTheme() {
  setStyleSheet(theme::verticalScrollBarCss(true) +
                QStringLiteral("QScrollBar::handle:vertical { min-height: 40px; }"));

  QPalette pal = theme::selectionPalette(palette());
  pal.setColor(QPalette::Text, theme::text());
  pal.setColor(QPalette::WindowText, theme::text());
  pal.setColor(QPalette::Base, theme::surface());
  pal.setColor(QPalette::Window, theme::surface());
  setPalette(pal);

  if (!empty_ && highlighter_) highlighter_->rehighlight();
  // A `<picture>` shows the source named for the new color scheme.
  bool rebuilt = false;
  for (auto& surface : rawSurfaces_) {
    if (surface.preview.isNull() || surface.source || !hasThemedPicture(surface.plan)) continue;
    surface.preview->setPlan(surface.plan, documentPath_);
    rebuilt = true;
  }
  if (rebuilt) relayout();
  else viewport()->update();
}

void DocumentView::applyReadingWidth() {
  if (empty_ || document_ == nullptr || qFuzzyCompare(document_->textWidth(), qreal(contentWidth()))) {
    viewport()->update();
    return;
  }
  // At the very top the anchor would land below the top padding: stay at 0.
  const bool atTop = scrollValue() <= 0;
  const QJsonObject anchor = readingAnchor();
  relayout();
  if (atTop) setScrollValue(0);
  else if (!anchor.isEmpty()) restoreReadingAnchor(anchor);
  viewport()->update();
}

int DocumentView::contentWidth() const {
  if (exportWidth_ > 0) return qMax(160, qRound(exportWidth_));
  // A hidden preview's viewport keeps its old (often 160 px) width until it is
  // shown; images measured against it leave the preview too short.
  if (previewMode_) return qMax(160, isVisible() ? viewport()->width() : width() - 2 * frameWidth());
  return theme::readingColumn(viewport()->width(), width() < 760).width;
}

int DocumentView::contentLeft() const {
  if (previewMode_) return 0;
  return theme::readingColumn(viewport()->width(), width() < 760).side;
}

QPointF DocumentView::toDocument(const QPoint& viewportPosition) const {
  return QPointF(viewportPosition.x() - contentLeft(),
                 viewportPosition.y() + verticalScrollBar()->value() - topPadding());
}

void DocumentView::clearImageCaches() {
  clearDecodedImageCaches();
  authorizedImages_.clear();
  imageSources_.clear();
  imageSizes_.clear();
  imageStats_.clear();
  paintedImages_.clear();
}

void DocumentView::releaseLayoutVectors() {
  auto release = [](auto& values) { std::decay_t<decltype(values)>{}.swap(values); };
  release(codeBoxes_);
  release(quoteBars_);
  release(ruleLines_);
  release(imageBoxes_);
  release(tableBoxes_);
  release(inlineBoxes_);
  release(tableRefs_);
  release(horizontalRegions_);
  release(blockSnapshot_);
  release(matches_);
}

void DocumentView::clearRawSurfaces() {
  for (auto& surface : rawSurfaces_) delete surface.preview;
  rawSurfaces_.clear();
}

void DocumentView::resetDocumentState() {
  replacementHistory_.reset();
  if (mathEditor_) { mathEditorPosition_ = -1; commitMathEditor(false); }
  clearPreeditLayout(); preedit_.clear();
  wikiRefreshPending_ = false;
  stopHeadingScroll();
  resetCodeCopyFeedback();
  errorMessage_.clear();
  clearImageCaches();
  previewContext_.clear();
  typingContinuation_ = false; calloutSyncPending_ = false; revealedCallout_ = QTextBlock();
  if (highlighter_) static_cast<DocumentThemeHighlighter*>(highlighter_)->revealedCallout = QTextBlock();
  pendingGeometryBlock_ = QTextBlock(); fullGeometryPending_ = false;
  horizontalOffsets_.clear(); horizontalRegions_.clear();
  editableSegments_.clear(); dirtySegments_.clear(); baselineSegments_.clear();
  segmentModels_.clear(); originalReferenceFingerprints_.clear();
}

void DocumentView::setEmptyState() {
  resetDocumentState();
  // Closing a document is a lifecycle boundary, not an editing operation.
  // Release its model and working storage rather than retaining a hidden draft.
  building_=true; empty_=true;
  setAccessibleName(ui::tr("打开"));
  setAccessibleDescription(ui::tr("未打开文件。请选择 .md 或 .markdown 文件。"));
  clearRawSurfaces();
  releaseLayoutVectors();
  modelTree_=QJsonArray(); nodeBlocks_.clear(); segmentBlocks_.clear(); blockRectCache_.clear();
  documentPath_.clear(); query_.clear(); matchCount_=0; activeMatch_=-1;
  draggingRegion_=-1; dragging_=false; cachedDocumentHeight_=0;
  document_->setUndoRedoEnabled(false); document_->clear(); document_->setUndoRedoEnabled(true); cursor_=QTextCursor(document_);
  building_=false; updateScrollRange(); viewport()->update();
}

void DocumentView::setErrorState(const QString& message) {
  setEmptyState(); errorMessage_=message; setAccessibleName(ui::tr("重新选择")); setAccessibleDescription(ui::tr("打开失败。")+message); viewport()->update();
}

void DocumentView::setDocumentPath(const QString& documentPath) {
  if (empty_) return;
  documentPath_ = documentPath;
  for (auto& surface : rawSurfaces_) {
    if (surface.preview) surface.preview->setDocumentPath(documentPath);
  }
}

void DocumentView::setReadOnly(bool readOnly) {
  if (readOnly_ == readOnly) return;
  if (readOnly && mathEditor_) commitMathEditor(true);
  readOnly_ = readOnly;
  typingContinuation_ = false;
  viewport()->update();
  if (auto* method = QGuiApplication::inputMethod()) method->update(Qt::ImEnabled);
}


bool DocumentView::refreshParagraphIndents(const QTextBlock& only) {
  if (previewMode_ || building_) return false;
  QVector<QPair<QTextBlock, qreal>> changes;
  for (QTextBlock block = only.isValid() ? only : document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    if (format.intProperty(RoleProperty) == RoleBody && !format.hasProperty(ListDepthProperty) &&
        format.intProperty(QuoteDepthProperty) == 0 && !QTextCursor(block).currentTable() &&
        !(format.alignment() & (Qt::AlignHCenter | Qt::AlignRight))) {
      const qreal desired = chineseFirstLineIndent(block.text());
      if (qAbs(format.textIndent() - desired) > 0.01) changes.append({block, desired});
    }
    if (only.isValid()) break;
  }
  if (changes.isEmpty()) return false;
  // Join the edit that changed the visible prefix. This is display formatting,
  // not a second undo step; Undo restores both the text and the derived indent.
  QTextCursor transaction(document_);
  transaction.joinPreviousEditBlock();
  for (const auto& change : changes) {
    QTextCursor cursor(change.first);
    auto format = change.first.blockFormat(); format.setTextIndent(change.second);
    cursor.setBlockFormat(format);
  }
  transaction.endEditBlock();
  return true;
}

void DocumentView::relayout() {
  if (document_ == nullptr) return;
  // Something arrived that changes the picture (an image, a new width).
  motionSnapshot_.reset();

  const qreal width = contentWidth();
  for (auto& surface : rawSurfaces_) {
    surface.preview->resize(qRound(width), surface.preview->height());
    // A hidden QAbstractScrollArea delays its viewport resize until showEvent.
    // Measuring against that stale (often 160px) viewport caches a many-line
    // object height in the parent, even after the child paints at full width.
    // Raw previews occupy the entire reading column, with no inner gutter.
    surface.preview->document()->setTextWidth(width);
    // Its image and code boxes are painted from rects cached at the old width.
    surface.preview->rebuildDecorations();
  }

  // Frames can be destroyed/recreated by delete and undo. Never retain a stale
  // QTextTable pointer across an editing transaction.
  tableRefs_.clear();
  std::function<void(QTextFrame*)> collectTables = [&](QTextFrame* frame) {
    for (QTextFrame* child : frame->childFrames()) {
      if (auto* table = qobject_cast<QTextTable*>(child)) tableRefs_.append(TableRef{table});
      collectTables(child);
    }
  };
  collectTables(document_->rootFrame());
  fitFrontMatterKeyColumn();

  // Object intrinsic sizes follow viewport/image metadata without editing undo history.
  document_->markContentsDirty(0,document_->characterCount());
  document_->setTextWidth(width);
  cachedDocumentHeight_=document_->size().height();
  updateScrollRange();
  rebuildDecorations();
  layoutRawSurfaces();
  placeMathEditor();
  viewport()->update();
}

// A front matter table's key column follows the text size, the longest key
// and the reading width, so a narrower window or column, or a longer key typed
// in place, never pushes the value column off the page.

void DocumentView::updateScrollRange() {
  const qreal contentHeight = empty_ ? 0 : cachedDocumentHeight_>=0?cachedDocumentHeight_:document_->size().height();
  const int total = qCeil(contentHeight) + topPadding() + bottomPadding();
  const int page = viewport()->height();
  verticalScrollBar()->setRange(0, qMax(0, total - page));
  verticalScrollBar()->setPageStep(page);
  verticalScrollBar()->setSingleStep(48);
}

QRectF DocumentView::codeTextBounds(const QTextBlock& block, const QRectF& blockRect) const {
  // Qt's blockBoundingRect can exclude the extra leading of a minimum/fixed
  // line box. Painting, hit testing and scroll controls must cover actual lines.
  qreal top = blockRect.top(), bottom = blockRect.bottom();
  if (const auto* layout = block.layout()) {
    for (int i = 0; i < layout->lineCount(); ++i) {
      const auto line = layout->lineAt(i);
      top = qMin(top, blockRect.top() + line.y());
      bottom = qMax(bottom, blockRect.top() + line.y() + line.height());
    }
    if (!block.blockFormat().boolProperty(RawProperty))
      bottom = qMax(bottom, blockRect.top() + layout->lineCount() * theme::scaled(25.6));
  }
  return QRectF(blockRect.left(), top, blockRect.width(), bottom - top);
}

// The width of the display formula that is all of a top-level paragraph,
// when it is wider than the column; 0 otherwise. Only such a paragraph owns
// its node, so scrolling it moves nothing else.
qreal DocumentView::overflowingDisplayMathWidth(const QTextBlock& block) const {
  if (!scrollableDisplayMathBlock(block)) return 0;
  const QTextFragment math = singleMathFragment(block);
  const qreal natural = mathObjectSize(math.charFormat(), math.position()).width();
  return natural > contentWidth() ? natural : 0;
}

// Whether the block is a top-level paragraph that is one display formula
// (marked scrollable, unless requireMark is false); anything else must fit
// its room instead of overflowing.
bool DocumentView::scrollableDisplayMathBlock(const QTextBlock& block, bool requireMark) const {
  if (!block.isValid()) return false;
  const QTextBlockFormat format = block.blockFormat();
  if (format.intProperty(RoleProperty) != RoleBody || format.intProperty(QuoteDepthProperty) > 0 ||
      format.hasProperty(ListDepthProperty) || format.hasProperty(TableRowProperty))
    return false;
  const int node = format.intProperty(NodeProperty);
  for (const QTextBlock& other : {block.previous(), block.next()})
    if (other.isValid() && other.blockFormat().intProperty(NodeProperty) == node) return false;
  const QTextFragment math = singleMathFragment(block);
  return math.isValid() && math.charFormat().boolProperty(MathDisplayProperty) &&
         (!requireMark || math.charFormat().boolProperty(MathScrollableProperty));
}

qreal DocumentView::horizontalScrollForNode(int node) const {
  for (const auto& region : horizontalRegions_) {
    if (region.node == node) return region.scroll;
  }
  return 0;
}

void DocumentView::appendInlineCodeBoxes(const QTextBlock& block, const QRectF& blockRect, qreal scrollOffset) {
  QTextLayout* textLayout = block.layout();
  if (!textLayout) return;
  const int blockPos = block.position();
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    if (!fragment.isValid()) continue;
    const auto format = fragment.charFormat();
    if (!format.boolProperty(InlineCodeProperty)) continue;
    const int from = fragment.position() - blockPos;
    const int to = from + fragment.length();
    const qreal height = QFontMetricsF(format.font()).height() + kInlineCodePadY * 2;
    for (int i = 0; i < textLayout->lineCount(); ++i) {
      const QTextLine line = textLayout->lineAt(i);
      const int start = qMax(from, line.textStart());
      const int end = qMin(to, line.textStart() + line.textLength());
      if (start >= end) continue;
      const qreal x1 = blockRect.left() - scrollOffset + line.cursorToX(start);
      const qreal x2 = blockRect.left() - scrollOffset + line.cursorToX(end);
      if (x2 <= x1) continue;
      const qreal y = blockRect.top() + line.y() + (line.height() - height) / 2.0;
      inlineBoxes_.append({QRectF(x1 - kInlineCodePadX, y, x2 - x1 + kInlineCodePadX * 2, height)});
    }
  }
}

void DocumentView::clipHorizontalRegion(QPainter& painter, const HorizontalRegion& region) const {
  painter.setClipRect(region.rect, Qt::IntersectClip);
  if (region.copy.isEmpty() && region.rounded) {
    qreal width = region.rect.width();
    for (const auto& table : tableBoxes_) {
      if (qAbs(table.rect.top() - region.rect.top()) < 0.5) {
        width = qMin(width, table.rect.width());
        break;
      }
    }
    QPainterPath rounded;
    rounded.addRoundedRect(QRectF(region.rect.left(), region.rect.top(), width, region.rect.height()).adjusted(1, 1, -1, -1),
                           kRadiusCode, kRadiusCode);
    painter.setClipPath(rounded, Qt::IntersectClip);
  }
  painter.translate(-region.scroll, 0);
}

static void updateHorizontalThumb(QRectF& thumb, const QRectF& track, qreal viewportWidth,
                                  qreal naturalWidth, qreal scroll, qreal maximum, qreal minThumb = 0) {
  const qreal raw = track.width() * viewportWidth / qMax(viewportWidth, naturalWidth);
  const qreal thumbWidth = minThumb > 0 ? qMin(track.width(), qMax(minThumb, raw)) : raw;
  const qreal x = track.left() + (maximum > 0 ? scroll / maximum * (track.width() - thumbWidth) : 0);
  thumb = QRectF(x, track.top(), thumbWidth, 4);
}

static void appendTableGridLines(QTextTable* table, const QVector<qreal>& colX,
                                 const QVector<qreal>& rowY, QVector<QLineF>& grid) {
  const int rows = table->rows();
  const int columns = table->columns();
  for (int row = 0; row < rows; ++row) {
    for (int col = 0; col < columns; ++col) {
      const auto cell = table->cellAt(row, col);
      if (cell.row() != row || cell.column() != col) continue;
      const int right = qMin(columns, col + cell.columnSpan());
      const int bottomRow = qMin(rows, row + cell.rowSpan());
      if (right < columns) grid.append(QLineF(colX.at(right), rowY.at(row), colX.at(right), rowY.at(bottomRow)));
      if (bottomRow < rows) grid.append(QLineF(colX.at(col), rowY.at(bottomRow), colX.at(right), rowY.at(bottomRow)));
    }
  }
}

void DocumentView::rebuildDecorations() {
  horizontalRegions_.clear();
  blockRectCache_.clear();
  codeBoxes_.clear();
  quoteBars_.clear();
  ruleLines_.clear();
  imageBoxes_.clear();
  tableBoxes_.clear();
  inlineBoxes_.clear();
  if (empty_ || document_ == nullptr) return;

  QAbstractTextDocumentLayout* layout = document_->documentLayout();
  const qreal width = contentWidth();
  auto addHorizontalRegion = [&](int node, const QRectF& rect, qreal natural, const QRectF& track,
                                 qreal minThumb = 0, int blockPosition = -1, bool rounded = true,
                                 const QRectF& copy = {}) -> qreal {
    HorizontalRegion region;
    region.node = node;
    region.blockPosition = blockPosition;
    region.rounded = rounded;
    region.rect = rect;
    region.maximum = qMax<qreal>(0, natural - rect.width());
    region.scroll = qBound<qreal>(0, horizontalOffsets_.value(node), region.maximum);
    region.track = track;
    region.copy = copy;
    updateHorizontalThumb(region.thumb, region.track, rect.width(), natural, region.scroll, region.maximum, minThumb);
    horizontalRegions_.append(region);
    return region.scroll;
  };
  QHash<int, int> activeQuoteBars;
  // The callout the outermost quote rule belongs to, decided by its first block.
  int calloutKindHere = 0;

  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    if (!block.isVisible()) continue;
    const QTextBlockFormat format = block.blockFormat();
    const int role = format.intProperty(RoleProperty);
    const QRectF blockRect = layout->blockBoundingRect(block);
    blockRectCache_.insert(block.blockNumber(),blockRect);
    const int quoteLevels = format.intProperty(QuoteDepthProperty);
    for (int level : activeQuoteBars.keys()) if (level > quoteLevels) activeQuoteBars.remove(level);
    if (quoteLevels == 0) {
      calloutKindHere = 0;
    } else if (startsOutermostQuote(block)) {
      calloutKindHere = blockCalloutKind(block);
    }

    if (const qreal natural = overflowingDisplayMathWidth(block); natural > width) {
      // A display formula that still overflows at its smallest scale scrolls
      // like a code block, with the thumb under it and no track.
      addHorizontalRegion(format.intProperty(NodeProperty),
                          QRectF(0, blockRect.top(), width, blockRect.height()), natural,
                          QRectF(12, blockRect.bottom() - 2, qMax<qreal>(24, width - 24), 4),
                          24, -1, false);
    }
    const bool isCodeBlock = role == RoleCode && !format.boolProperty(FrontMatterProperty);
    QRectF codeOuterRect;
    if (isCodeBlock) {
      // blockBoundingRect starts at the document's left edge and already subtracts
      // the block's horizontal margins, so the surface is the full reading column
      // expanded by the 16px code padding. Inside a quote/callout, keep the box
      // tucked inside its container.
      const QRectF textBounds = codeTextBounds(block, blockRect);
      const qreal boxLeft = quoteLevels > 0 ? qMax<qreal>(0, format.leftMargin() - 16) : 0;
      const qreal boxRight = calloutKindHere > 0 ? qMax<qreal>(boxLeft + 48, width - 12) : width;
      const qreal boxWidth = qMax<qreal>(32, boxRight - boxLeft);
      codeOuterRect = QRectF(boxLeft, textBounds.top() - 16, boxWidth, textBounds.height() + 32);
      codeBoxes_.append({codeOuterRect});
      const qreal textWidth = format.boolProperty(RawProperty) ? boxWidth : qMax<qreal>(32, boxWidth - 52);
      addHorizontalRegion(format.intProperty(NodeProperty),
                          QRectF(boxLeft, textBounds.top(), textWidth, textBounds.height()),
                          codeNaturalWidth(block),
                          QRectF(boxLeft + 12, textBounds.bottom() + 11, qMax<qreal>(24, boxWidth - 24), 4),
                          24, block.position(), true,
                          format.boolProperty(RawProperty) ? QRectF() : QRectF(boxRight - 40, textBounds.top(), 28, 28));
    }
    if (quoteLevels > 0) {
      // Each nesting level owns its border. Outer borders continue through
      // deeper children (including nested code blocks) instead of splitting a callout.
      const qreal top = isCodeBlock ? codeOuterRect.top() : blockRect.top();
      const qreal height = isCodeBlock
          ? codeOuterRect.height()
          : qMax(blockRect.height(), block.layout()->lineCount() * theme::bodyLineHeight()) + 6.4;
      const QVariantList insets = format.property(QuoteListInsetsProperty).toList();
      const int owner = quoteOwner(format);
      for (int level = 1; level <= quoteLevels; ++level) {
        const qreal listInset = level <= insets.size() ? insets.at(level - 1).toReal() : 0;
        const QRectF bar(listInset + (level - 1) * 18, top, 2, height);
        const int callout = level == 1 ? calloutKindHere : 0;
        if (activeQuoteBars.contains(level)) {
          QuoteBar& previous = quoteBars_[activeQuoteBars.value(level)];
          const qreal gap = bar.top() - previous.rect.bottom();
          const qreal maxGap = (callout > 0 && previous.owner == owner) ? 48.0 : 24.0;
          if (gap >= -1 && gap <= maxGap && qAbs(previous.rect.left() - bar.left()) < 0.1 &&
              previous.callout == callout && (callout == 0 || previous.owner == owner)) {
            previous.rect.setBottom(qMax(previous.rect.bottom(), bar.bottom()));
            continue;
          }
        }
        activeQuoteBars[level] = quoteBars_.size();
        QuoteBar added{bar, callout};
        added.owner = owner;
        if (callout > 0 && startsOutermostQuote(block) && block.layout()->lineCount() > 0) {
          const QTextLine line = block.layout()->lineAt(0);
          const QPointF origin = block.layout()->position();
          added.revealed = (block == revealedCallout_);
          added.icon = QRectF(origin.x() + line.cursorToX(0) + 1,
                              origin.y() + line.y() + (line.height() - kCalloutIcon) / 2,
                              kCalloutIcon, kCalloutIcon);
        }
        quoteBars_.append(added);
      }
    } else if (role == RoleRule) {
      const qreal y = blockRect.center().y();
      ruleLines_.append(QLineF(0, y, width, y));
    } else if (role == RoleImage) {
      const QSize current=imageSizes_.value(normalizedImagePath(format.stringProperty(ImagePathProperty)),QSize(format.intProperty(ImageWidthProperty),format.intProperty(ImageHeightProperty)));
      if (current.width() > 0 && current.height() > 0) {
        const QSizeF fitted = fitImageSize(current, width);
        qreal left = blockRect.left();
        if (format.alignment() & Qt::AlignHCenter) left += (width - fitted.width()) / 2;
        else if (format.alignment() & Qt::AlignRight) left += width - fitted.width();
        imageBoxes_.append({QRectF(QPointF(left, blockRect.top()), fitted),
                            format.property(ImagePathProperty).toString()});
      }
    }
  }

  for (const TableRef& ref : tableRefs_) {
    if (ref.table == nullptr) continue;
    QRectF rect = layout->frameBoundingRect(ref.table);
    rect.moveLeft(rect.left()-10);
    if (rect.isEmpty()) continue;

    const int rows = ref.table->rows();
    const int columns = ref.table->columns();
    if (rows == 0 || columns == 0) continue;

    QVector<qreal> rowY;
    rowY.reserve(rows + 1);
    qreal bottom = rect.top();
    for (int row = 0; row < rows; ++row) {
      qreal top = std::numeric_limits<qreal>::max();
      qreal rowBottom = 0;
      for (int column = 0; column < columns; ++column) {
        const QTextCursor cell = ref.table->cellAt(row, column).lastCursorPosition();
        const QRectF cellRect = layout->blockBoundingRect(cell.block());
        top = qMin(top, cellRect.top() - 7);
        rowBottom = qMax(rowBottom, cellRect.bottom() + 7);
      }
      rowY.append(top);
      bottom = qMax(bottom, rowBottom);
    }
    // The last row runs to the table's own bottom edge, where the frame is,
    // so column rules reach it.
    rowY.append(qMax(bottom, rect.bottom()));

    QVector<qreal> colX;
    colX.reserve(columns + 1);
    qreal x = rect.left();
    const QTextTableFormat tableFormat = ref.table->format();
    const QList<QTextLength> constraints = tableFormat.columnWidthConstraints();
    for (int column = 0; column < columns; ++column) {
      colX.append(x);
      // A variable column (front matter values) takes the rest of the frame,
      // never less than nothing; front matter columns stay inside the frame.
      qreal columnWidth = column < constraints.size() && constraints.at(column).type() == QTextLength::FixedLength
                              ? constraints.at(column).rawValue()
                              : (rect.right() - x) / (columns - column);
      columnWidth = qMax<qreal>(0, columnWidth);
      if (tableFormat.boolProperty(FrontMatterProperty)) columnWidth = qMin(columnWidth, qMax<qreal>(0, rect.right() - x));
      x += columnWidth;
    }
    colX.append(x);

    const qreal scroll = addHorizontalRegion(
        tableFormat.intProperty(NodeProperty), QRectF(0, rect.top(), width, rect.height()), rect.width(),
        QRectF(12, rect.bottom() - 5, qMax<qreal>(24, width - 24), 4));
    TableBox box; box.rect = rect; box.rows = rowY; box.columns = colX; box.scroll = scroll;
    box.header = !tableFormat.boolProperty(HeaderIsBodyProperty);
    appendTableGridLines(ref.table, colX, rowY, box.grid);
    tableBoxes_.append(box);
  }

  // Inline code: the char format carries no background, so the pill is painted
  // from the layout's format ranges at the exact glyph positions.
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    appendInlineCodeBoxes(block, layout->blockBoundingRect(block),
                          horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty)));
  }
}

QRectF DocumentView::calloutBox(const QuoteBar& bar) const {
  return QRectF(bar.rect.left(), bar.rect.top() - kCalloutPadding,
                qMax<qreal>(0, contentWidth() - bar.rect.left()), bar.rect.height() + kCalloutPadding * 2);
}

// Shows the callout marker the caret is on as typed, and every other one as
// its title. Changes only when the caret enters or leaves a callout's first
// line, and always after the current event: rehighlighting inside an edit
// block would swallow its pending contentsChange (see inputMethodEvent).
void DocumentView::syncCalloutReveal() {
  if (calloutSyncPending_) return;
  calloutSyncPending_ = true;
  QTimer::singleShot(0, this, [this] { calloutSyncPending_ = false; applyCalloutReveal(); });
}

void DocumentView::applyCalloutReveal() {
  if (isComposing()) return;  // the next paint asks again
  QTextBlock wanted;
  if (!empty_ && hasFocus() && cursorOnCalloutFirstLine(cursor_)) wanted = cursor_.block();
  if (wanted == revealedCallout_) return;
  const QTextBlock previous = revealedCallout_;
  revealedCallout_ = wanted;
  if (!highlighter_) return;
  static_cast<DocumentThemeHighlighter*>(highlighter_)->revealedCallout = wanted;
  for (const QTextBlock& block : {previous, wanted}) {
    if (block.isValid() && block.document() == document_) highlighter_->rehighlightBlock(block);
  }
  updateScrollRange();
  rebuildDecorations();
  layoutRawSurfaces();
  viewport()->update();
}

void DocumentView::paintDecorations(QPainter& painter, const QRectF& clip) {
  painter.save();
  painter.setClipRect(clip, Qt::IntersectClip);
  painter.setRenderHint(QPainter::Antialiasing, true);

  // Quote rule: 2px, 20% ink, spanning the whole quote. A callout is a box
  // tinted with its colour instead, with its icon before the title. Drawn
  // before code blocks so code blocks nested inside a callout sit on top.
  painter.setPen(Qt::NoPen);
  // A callout's list items can start overlapping pieces; tint each area once.
  QList<QuoteBar> bars;
  for (const QuoteBar& bar : quoteBars_) {
    bool merged = false;
    if (bar.callout > 0)
      for (QuoteBar& earlier : bars)
        if (earlier.callout == bar.callout && earlier.owner == bar.owner &&
            qAbs(earlier.rect.left() - bar.rect.left()) < 0.1 &&
            bar.rect.top() <= earlier.rect.bottom() + 0.5 && bar.rect.bottom() >= earlier.rect.top() - 0.5) {
          earlier.rect = earlier.rect.united(bar.rect);
          merged = true;
          break;
        }
    if (!merged) bars.append(bar);
  }
  for (const QuoteBar& bar : bars) {
    if (bar.callout > 0) {
      const QRectF box = calloutBox(bar);
      if (!box.intersects(painter.clipBoundingRect())) continue;
      QColor tint = theme::callout(bar.callout);
      tint.setAlphaF(0.1);
      painter.setBrush(tint);
      painter.drawRoundedRect(box, 6, 6);
      if (!bar.revealed && !bar.icon.isNull()) paintCalloutIcon(painter, bar.icon, bar.callout);
      continue;
    }
    if(!bar.rect.intersects(painter.clipBoundingRect()))continue;
    painter.setBrush(theme::borderStrong());
    painter.drawRect(bar.rect);
  }

  // Code blocks: 12px rounded surface with 16px padding.
  for (const CodeBox& box : codeBoxes_) {
    if(!box.rect.intersects(painter.clipBoundingRect()))continue;
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::codeBg());
    painter.drawRoundedRect(box.rect, kRadiusCode, kRadiusCode);
  }

  // Horizontal rules: 1px hairline across the reading column.
  painter.setRenderHint(QPainter::Antialiasing, false);
  painter.setPen(QPen(theme::border(), 1));
  for (const QLineF& line : ruleLines_) {
    painter.drawLine(line);
  }
  painter.setRenderHint(QPainter::Antialiasing, true);

  // Tables: header band, hairline grid, rounded outer frame.
  for (const TableBox& table : tableBoxes_) {
    if(!table.rect.intersects(painter.clipBoundingRect()))continue;
    const QRectF rect = table.rect;
    const int rows = table.rows.size() - 1;
    const int columns = table.columns.size() - 1;
    if (rows <= 0 || columns <= 0) continue;

    painter.save();
    painter.setClipRect(QRectF(0, rect.top(), contentWidth(), rect.height()), Qt::IntersectClip);
    const QRectF container(rect.left(),rect.top(),qMin<qreal>(contentWidth(),rect.width()),rect.height());
    QPainterPath rounded;
    rounded.addRoundedRect(container.adjusted(0.5,0.5,-0.5,-0.5),kRadiusCode,kRadiusCode);

    painter.save();
    painter.setClipPath(rounded, Qt::IntersectClip);
    painter.translate(-table.scroll,0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::bg());
    if (table.header) painter.fillRect(QRectF(rect.left(), table.rows.at(0), rect.width(),
                            table.rows.at(1) - table.rows.at(0)),
                     theme::bg());
    // Grid and frame are hairlines: one device pixel, on whole device
    // pixels, at any scale (a 1px logical pen is two soft rows at 150 %).
    // The border colour is see-through, so the grid is one filled shape:
    // where a row line crosses a column line the pixel is covered once,
    // not twice (stroking each line darkened every crossing). It stops
    // inside the frame's hairline, so where a line meets the frame the
    // pixel is the frame's alone.
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::border());
    {
      const qreal hairline = theme::hairlineWidth(painter);
      const QRectF frame = theme::snapToDevice(painter, container.translated(table.scroll, 0), true);
      painter.save();
      painter.setClipRect(frame.adjusted(hairline, hairline, -hairline, -hairline), Qt::IntersectClip);
      painter.drawPath(theme::hairlineGridPath(painter, table.grid));
      painter.restore();
    }
    painter.restore();

    theme::paintHairline(painter, container, theme::HairlineAll, kRadiusCode, theme::border());
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.restore();
  }

  // Inline code pills behind the glyphs.
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(theme::codeBg());
  for (const InlineBox& box : inlineBoxes_) {
    const QRectF visible=painter.clipBoundingRect();if(box.rect.bottom()<visible.top()||box.rect.top()>visible.bottom())continue;
    painter.save();
    for(const auto& region:horizontalRegions_)if(box.rect.center().y()>=region.rect.top()&&box.rect.center().y()<=region.rect.bottom()){
      clipHorizontalRegion(painter, region);
      break;
    }
    painter.drawRoundedRect(box.rect, 4, 4);painter.restore();
  }

  // Images with the stylesheet's 6px rounding.
  for (const ImageBox& image : imageBoxes_) {
    if (image.rect.bottom() < clip.top() - 200 || image.rect.top() > clip.bottom() + 200) continue;
    // A PDF page leaves out an image that only touches it, so it is not in the file twice.
    if (exportWidth_ > 0 && !image.rect.intersects(clip.adjusted(0, 0.75, 0, -0.75))) continue;
    QImage pixmap = decodedImage(image.path);
    if (pixmap.isNull()) continue;
    // Intersect: a PDF page's clip must also hide the part of an image on the next page.
    paintRoundedImage(painter, image.rect, pixmap, true);
  }

  painter.restore();
}

void DocumentView::paintEmptyState(QPainter& painter) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  const int width = viewport()->width();
  const int height = viewport()->height();
  const QString title = errorMessage_.isEmpty()?ui::tr("未打开文件"):ui::tr("打开失败");
  const QString hint = errorMessage_.isEmpty()?ui::tr("请选择 .md 或 .markdown 文件。"):errorMessage_;

  QFont titleFont = theme::bodyFont(15,QFont::DemiBold);
  QFont hintFont = theme::bodyFont(14);
  QFontMetricsF titleMetrics(titleFont);
  QFontMetricsF hintMetrics(hintFont);
  const int iconSize = errorMessage_.isEmpty()?56:0;
  const int gap = 12;
  const int buttonHeight = 32;
  const qreal hintHeight=hintMetrics.boundingRect(QRectF(0,0,qMax(1,width-64),100000),Qt::AlignHCenter|Qt::TextWrapAnywhere,hint).height();
  const qreal blockHeight = (iconSize?iconSize+gap:0)+titleMetrics.height()+gap+hintHeight+gap+buttonHeight;
  qreal y = (height - blockHeight) / 2.0;

  const QIcon icon = QApplication::windowIcon();
  const QRect iconRect((width - iconSize) / 2, qRound(y), iconSize, iconSize);
  if (iconSize && !icon.isNull()) {
    painter.setClipRect(iconRect);
    icon.paint(&painter, iconRect);
    painter.setClipping(false);
  }
  if(iconSize)y += iconSize + gap;

  painter.setFont(titleFont);
  painter.setPen(theme::text());
  painter.drawText(QRectF(0, y, width, titleMetrics.height()), Qt::AlignHCenter, title);
  y += titleMetrics.height() + gap;

  painter.setFont(hintFont);
  painter.setPen(theme::muted());
  painter.drawText(QRectF(32,y,width-64,hintHeight),Qt::AlignHCenter|Qt::TextWrapAnywhere,hint);
  y += hintHeight+gap;

  const QFont buttonFont = theme::bodyFont(13);
  const QFontMetricsF buttonMetrics(buttonFont);
  const QString buttonText=errorMessage_.isEmpty()?ui::tr("打开"):ui::tr("重新选择");
  const qreal buttonWidth = buttonMetrics.horizontalAdvance(buttonText) + 24;
  const QRectF buttonRect((width - buttonWidth) / 2, y, buttonWidth, buttonHeight);
  painter.setPen(Qt::NoPen);
  painter.setBrush(theme::text());
  painter.drawRoundedRect(buttonRect, theme::radiusControl(), theme::radiusControl());
  painter.setFont(buttonFont);
  painter.setPen(theme::surface());
  painter.drawText(buttonRect, Qt::AlignCenter, buttonText);

  emptyButtonRect_ = buttonRect;
  painter.restore();
}

void DocumentView::beginMotionSnapshot() {
  motionSnapshot_.reset();
  if (empty_ || previewMode_ || document_ == nullptr || !isVisible() || mathEditor_) return;
  // The column and a little either side of it, for what hangs into the margin.
  constexpr int kGutter = 64;
  const int left = contentLeft();
  const QRect area =
      QRect(left - kGutter, 0, contentWidth() + 2 * kGutter, viewport()->height()).intersected(viewport()->rect());
  if (area.isEmpty()) return;
  MotionSnapshot shot;
  // Opaque, so each frame copies it rather than blending it.
  QImage image = viewport()->grab(area).toImage();
  const qreal ratio = image.devicePixelRatio();
  image = image.convertToFormat(QImage::Format_RGB32);
  image.setDevicePixelRatio(ratio);
  shot.pixmap = QPixmap::fromImage(std::move(image));
  shot.offset = area.left() - left;
  shot.width = contentWidth();
  shot.height = viewport()->height();
  shot.scroll = scrollValue();
  shot.revision = document_->revision();
  shot.position = cursor_.position();
  shot.anchor = cursor_.anchor();
  shot.matches = int(matches_.size());
  shot.activeMatch = activeMatch_;
  motionSnapshot_ = std::move(shot);
}

void DocumentView::endMotionSnapshot() {
  if (!motionSnapshot_) return;
  motionSnapshot_.reset();
  viewport()->update();
}

bool DocumentView::motionSnapshotCurrent() const {
  const MotionSnapshot& shot = *motionSnapshot_;
  return !empty_ && document_ != nullptr && !mathEditor_ && shot.width == contentWidth() &&
         shot.height == viewport()->height() && shot.scroll == scrollValue() &&
         shot.revision == document_->revision() && shot.position == cursor_.position() &&
         shot.anchor == cursor_.anchor() && shot.matches == int(matches_.size()) && shot.activeMatch == activeMatch_;
}

void DocumentView::paintEvent(QPaintEvent*) {
  if (motionSnapshot_) {
    if (motionSnapshotCurrent()) {
      const QPixmap& pixmap = motionSnapshot_->pixmap;
      const QRect target(QPoint(contentLeft() + motionSnapshot_->offset, 0),
                         pixmap.deviceIndependentSize().toSize());
      QPainter painter(viewport());
      painter.setClipRegion(QRegion(viewport()->rect()) - target);
      painter.fillRect(viewport()->rect(), theme::surface());
      painter.setClipping(false);
      painter.setCompositionMode(QPainter::CompositionMode_Source);
      painter.drawPixmap(target.topLeft(), pixmap);
      return;
    }
    motionSnapshot_.reset();
  }
  paintedImages_.clear();
  // The caret moved onto or off a callout's first line by a path that did not
  // sync it (a click, an edit): fix it up after this paint.
  if (!empty_ && revealedCallout_ != (hasFocus() && cursorOnCalloutFirstLine(cursor_)
                                          ? cursor_.block() : QTextBlock()))
    syncCalloutReveal();
  QPainter painter(viewport());
  painter.fillRect(viewport()->rect(), theme::surface());

  if (empty_) {
    paintEmptyState(painter);
    return;
  }

  painter.save();
  painter.translate(contentLeft(), topPadding() - verticalScrollBar()->value());
  paintDecorations(painter, QRectF(0, scrollValue() - topPadding(), contentWidth(), viewport()->height()));

  QAbstractTextDocumentLayout::PaintContext context;
  context.palette = palette();
  context.palette.setColor(QPalette::Text, theme::text());
  context.clip = QRectF(0, scrollValue() - topPadding(), contentWidth(), viewport()->height());
  auto addSelection = [&](const QTextCursor& cursor, const QColor& bg, const QColor& fg) {
    QAbstractTextDocumentLayout::Selection selection;
    selection.cursor = cursor;
    selection.format.setBackground(bg);
    selection.format.setForeground(fg);
    context.selections.append(selection);
  };
  for (int index = 0; index < matches_.size() && index < 1000; ++index) {
    const bool active = index == activeMatch_;
    addSelection(matches_.at(index), active ? theme::searchCurrentBg() : theme::hit(),
                 active ? theme::searchCurrentText() : theme::text());
  }
  if (activeMatch_ >= 1000 && activeMatch_ < matches_.size()) {
    addSelection(matches_.at(activeMatch_), theme::searchCurrentBg(), theme::searchCurrentText());
  }
  const bool searchOwnedSelection = searchSelection_ && activeMatch_ >= 0 && activeMatch_ < matches_.size()
      && cursor_.selectionStart() == matches_.at(activeMatch_).selectionStart()
      && cursor_.selectionEnd() == matches_.at(activeMatch_).selectionEnd();
  if (cursor_.hasSelection() && !searchOwnedSelection) {
    addSelection(cursor_, palette().color(QPalette::Highlight), palette().color(QPalette::HighlightedText));
  }
  const VisibleListMarkers listMarkers = hideListMarkers(context);
  // Paint scrolling blocks separately so horizontal movement never moves the
  // reading column, neighbouring prose, or the code-copy button.
  painter.save();
  QRegion ordinary(context.clip.toAlignedRect());
  for (const auto& region : horizontalRegions_) if(region.rect.intersects(context.clip)) {
    // Code reserves the right edge for copy controls. Remove that entire strip
    // from ordinary painting too, otherwise unscrolled long text leaks beneath it.
    const QRectF excluded = region.blockPosition >= 0
        ? QRectF(region.rect.left(), region.rect.top(), contentWidth() - region.rect.left(), region.rect.height()) : region.rect;
    ordinary -= QRegion(excluded.toAlignedRect());
  }
  painter.setClipRegion(ordinary, Qt::IntersectClip);
  document_->documentLayout()->draw(&painter, context);
  painter.restore();
  for (const auto& region : horizontalRegions_) {
    if(!region.rect.intersects(context.clip))continue;
    painter.save();
    clipHorizontalRegion(painter, region);
    auto local = context;
    local.clip = region.rect.intersected(context.clip).translated(region.scroll, 0);
    if (local.clip.isEmpty()) { painter.restore(); continue; }
    document_->documentLayout()->draw(&painter, local);
    painter.restore();
    // Subtle edge fades on horizontally overflowing display formulas so clipped
    // ends visibly invite sideways scrolling.
    if (!region.rounded && region.maximum > 0) {
      const qreal fade = qMin<qreal>(20, region.rect.width() / 6);
      const QColor bg = theme::surface();
      QColor clear = bg;
      clear.setAlpha(0);
      painter.save();
      painter.setPen(Qt::NoPen);
      if (region.scroll < region.maximum - 0.5) paintHorizontalEdgeFade(painter, region.rect, fade, bg, clear, true);
      if (region.scroll > 0.5) paintHorizontalEdgeFade(painter, region.rect, fade, bg, clear, false);
      painter.restore();
    }
  }
  paintListMarkers(painter, listMarkers);
  paintCaret(painter);
  const QPointF pointer = toDocument(viewport()->mapFromGlobal(QCursor::pos()));
  for (const auto& region : horizontalRegions_) {
    if(!region.rect.adjusted(0,-16,52,16).intersects(context.clip))continue;
    if (region.maximum > 0) {
      painter.setPen(Qt::NoPen);
      if (region.blockPosition >= 0) {
        painter.setBrush(theme::codeScrollTrack());
        painter.drawRoundedRect(region.track, 2, 2);
      }
      painter.setBrush(theme::codeScrollThumb());
      painter.drawRoundedRect(region.thumb, 2, 2);
    }
    const bool hovered = region.rect.adjusted(0,-16,52,16).contains(pointer);
    const bool focused = hasFocus() && cursor_.blockFormat().intProperty(NodeProperty) == region.node;
    if (!region.copy.isEmpty() && (hovered || focused || copiedNode_ == region.node || copyErrorNode_ == region.node)) {
      painter.save(); painter.setRenderHint(QPainter::Antialiasing,true);
      painter.setPen(Qt::NoPen);
      painter.setBrush(region.copy.contains(pointer) ? theme::border() : QColor(Qt::transparent));
      painter.drawRoundedRect(region.copy, 6, 6);
      painter.setPen(QPen(theme::muted(),1.4)); painter.setBrush(Qt::NoBrush);
      const QPointF origin=region.copy.topLeft();
      if(copiedNode_==region.node) {
        painter.drawLine(origin+QPointF(7,14),origin+QPointF(12,19));
        painter.drawLine(origin+QPointF(12,19),origin+QPointF(22,8));
      } else if(copyErrorNode_==region.node) {
        painter.drawEllipse(origin+QPointF(14,14),8,8);
        painter.drawLine(origin+QPointF(14,9),origin+QPointF(14,15));
        painter.drawPoint(origin+QPointF(14,19));
      } else {
        painter.drawRoundedRect(QRectF(origin+QPointF(6,10),QSizeF(10,12)),1.5,1.5);
        painter.drawRoundedRect(QRectF(origin+QPointF(10,6),QSizeF(10,12)),1.5,1.5);
      }
      if(copiedNode_==region.node || copyErrorNode_==region.node) {
        const QString feedback = copiedNode_==region.node ? ui::tr("已复制") : ui::tr("复制失败，请重试或手动复制");
        const qreal labelWidth = painter.fontMetrics().horizontalAdvance(feedback) + 12;
        const QRectF label(origin.x()-labelWidth-4,origin.y(),labelWidth,28);
        painter.setPen(Qt::NoPen); painter.setBrush(theme::surface());
        painter.drawRoundedRect(label,4,4);
        painter.setPen(theme::muted()); painter.drawText(label,Qt::AlignCenter,feedback);
      }
      painter.restore();
    }
  }
  painter.restore();
  auto pruneUnpainted = [this](auto& cache) {
    for (const QString& key : cache.keys()) if (!paintedImages_.contains(key)) cache.remove(key);
  };
  pruneUnpainted(imageCache_);
  pruneUnpainted(animationCache_);
}

void DocumentView::resizeEvent(QResizeEvent* event) {
  // Reflow from a user-initiated window resize invalidates an animation's pixel
  // destination. Internal layout transitions (sidebar motion, toolbar docking)
  // keep the scroll alive and retarget it when the reading column reflows.
  const bool internalLayout = internalLayoutDepth_ > 0 || preservingHeadingScroll_;
  const bool keepHeading =
      internalLayout && headingScroll_ && headingScroll_->state() == QAbstractAnimation::Running;
  if (!internalLayout) stopHeadingScroll();
  const qreal oldTextWidth = document_ ? document_->textWidth() : 0.0;
  QAbstractScrollArea::resizeEvent(event);
  if (empty_) {
    updateScrollRange();
    viewport()->update();
    return;
  }
  const bool widthChanged = !qFuzzyCompare(oldTextWidth, qreal(contentWidth()));
  // A scrollbar can resize the viewport without changing the capped text column.
  if (!widthChanged) {
    updateScrollRange(); layoutRawSurfaces(); placeMathEditor(); viewport()->update();
  } else relayout();
  if (keepHeading && !preservingHeadingScroll_) retargetActiveHeadingScroll(widthChanged);
}


QRectF DocumentView::caretRectangleAt(const QTextBlock& block, int localPosition) const {
  if (!block.isValid() || !block.layout()) return {};
  const QTextLine line = block.layout()->lineForTextPosition(localPosition);
  if (!line.isValid()) return {};
  const QRectF blockRect = document_->documentLayout()->blockBoundingRect(block);
  const qreal x = blockRect.left() + line.cursorToX(localPosition) -
                  horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty));
  return QRectF(x, blockRect.top() + line.y(), 1.0, line.height());
}

QRectF DocumentView::caretRectangle() const {
  const QTextBlock block = isComposing() && preeditBlock_.isValid() ? preeditBlock_ : cursor_.block();
  if (!block.isValid()) return {};
  const int position = isComposing() && block == preeditBlock_
      ? preeditPosition_ + preeditCursor_
      : qBound(0, cursor_.position() - block.position(), qMax(0, block.length() - 1));
  return caretRectangleAt(block, position);
}

void DocumentView::paintCaret(QPainter& painter) {
  if (!hasFocus() || empty_ || dragging_ || (isComposing() ? !preeditCursorVisible_ : !caretOn_)) return;
  const QRectF caret = caretRectangle();
  if (caret.isEmpty() || caret.top() < -60) return;
  // The preedit string belongs to QTextLayout, not an overlay: trailing text
  // must move and wrap while the transient string stays out of Markdown/undo.
  painter.fillRect(QRectF(caret.left(), caret.top(), 1.0, caret.height()),
                   isComposing() && preeditCursorColor_.isValid() ? preeditCursorColor_ : theme::text());
}

void DocumentView::resetCaretBlink() {
  caretOn_ = true;
  if (caretTimer_ != nullptr) caretTimer_->start();
  viewport()->update();
}

void DocumentView::ensureCaretVisible() {
  if (empty_) return;
  const int node = cursor_.blockFormat().intProperty(NodeProperty);
  showPreviewsAwayFromCaret();
  syncCalloutReveal();
  if (hasFocus() && rawSurfaces_.contains(node) && !rawSurfaces_[node].source) {
    const QTextCursor saved = cursor_;
    setRawSourceVisible(node, true); cursor_ = saved;
  }
  QRectF caret = caretRectangle();
  if (caret.isEmpty()) return;
  for (const auto& region : horizontalRegions_) {
    if (region.node != cursor_.blockFormat().intProperty(NodeProperty) || region.maximum <= 0) continue;
    // A scrolling formula is one character: its caret sits at either end, so
    // following it would only throw the view to an edge (after an edit, to
    // the far right). Keep where the reader scrolled it.
    if (!region.rounded) break;
    qreal offset = region.scroll;
    if (caret.left() < 16) offset = qMax<qreal>(0, offset + caret.left() - 16);
    else if (caret.left() > region.rect.width() - 24) offset = qMin(region.maximum, offset + caret.left() - region.rect.width() + 24);
    if (offset != region.scroll) { horizontalOffsets_[region.node] = offset; rebuildDecorations(); caret = caretRectangle(); }
    break;
  }
  const int top = verticalScrollBar()->value();
  const int height = viewport()->height();
  const int y = qRound(caret.top() + topPadding());
  if (y < top + 48) {
    verticalScrollBar()->setValue(qMax(0, y - 48));
  } else if (y + 28 > top + height - 48) {
    verticalScrollBar()->setValue(y + 28 - height + 48);
  }
}


void DocumentView::hideEvent(QHideEvent* event) {
  stopHeadingScroll();
  motionSnapshot_.reset();
  QAbstractScrollArea::hideEvent(event);
  clearDecodedImageCaches();
  for (auto& surface : rawSurfaces_) surface.preview->clearDecodedImageCaches();
}

bool DocumentView::applyRemoteImage(const QString& url) {
  bool changed = false;
  if (document_ == nullptr || empty_) return false;
  for (auto it = imageSources_.cbegin(); it != imageSources_.cend(); ++it) {
    if (it.value().trimmed() != url) continue;
    const QSize size = readImageSize(remote_images::Store::instance().bytes(url), true);
    if (!size.isValid()) continue;
    imageSizes_.insert(it.key(), size);
    evictDecodedImage(it.key());
    changed = true;
  }
  for (auto& surface : rawSurfaces_) {
    if (!surface.preview.isNull() && surface.preview->applyRemoteImage(url)) {
      surface.preview->relayout();
      changed = true;
    }
  }
  return changed;
}

bool DocumentView::refreshImagesOnFocus() {
  bool resized = false;
  bool changed = false;
  for (const auto& key : paintedImages_) {
    const QString src = imageSources_.value(key);
    // Embedded bytes only change when the document itself is rebuilt.
    if (QStringView(src).trimmed().startsWith(u"data:", Qt::CaseInsensitive)) continue;
    const QJsonObject stat = bridge::statImage(documentPath_, src);
    const ImageStat current =
        stat.value("ok").toBool()
            ? ImageStat{true, stat.value("size").toInteger(0), stat.value("modifiedAt").toString()}
            : ImageStat{false, -1, QString()};
    if (imageStats_.contains(key) && imageStats_.value(key) == current) {
      continue;
    }
    imageStats_.insert(key, current);
    evictDecodedImage(key);
    changed = true;
    QSize size;
    if (current.ok) {
      const auto data = bridge::readImage(documentPath_, src);
      if (data.ok()) size = readImageSize(data.rawView());
    }
    if (size.isValid() && size != imageSizes_.value(key)) {
      imageSizes_[key] = size;
      resized = true;
    } else if (!size.isValid() && key.startsWith(QStringLiteral("missing-image:")) &&
               imageSizes_.remove(key)) {
      resized = true;
    }
  }
  for (auto& surface : rawSurfaces_) {
    resized = surface.preview->refreshImagesOnFocus() || resized;
  }
  if (resized) relayout();
  else if (changed) viewport()->update();
  return resized;
}

void DocumentView::focusInEvent(QFocusEvent* event) {
  QAbstractScrollArea::focusInEvent(event);
  if (previewMode_) emit rawPreviewFocusEntered();
  else refreshImagesOnFocus();
  resetCaretBlink();
  syncCalloutReveal();
}

void DocumentView::focusOutEvent(QFocusEvent* event) {
  if (event->reason() != Qt::PopupFocusReason) finishComposition();
  QAbstractScrollArea::focusOutEvent(event);
  if (caretTimer_ != nullptr) caretTimer_->stop();
  if (event->reason() != Qt::PopupFocusReason) syncCalloutReveal();
  viewport()->update();
}

void DocumentView::wheelEvent(QWheelEvent* event) {
  stopHeadingScroll();
  // A sideways scroll of a code block or formula moves no caret or page.
  endMotionSnapshot();
  const QPoint angle = event->angleDelta();
  const QPoint pixel = event->pixelDelta();
  if (angle.x() != 0 || pixel.x() != 0 || (event->modifiers() & Qt::ShiftModifier)) {
    const QPointF point = toDocument(event->position().toPoint());
    for (const auto& region : horizontalRegions_) {
      if (region.maximum <= 0 || !region.rect.adjusted(0, -16, 0, 16).contains(point)) continue;
      const qreal delta = !pixel.isNull() ? -(pixel.x() != 0 ? pixel.x() : pixel.y()) : -(angle.x() != 0 ? angle.x() : angle.y()) / 120.0 * 64;
      horizontalOffsets_[region.node] = qBound<qreal>(0, region.scroll + delta, region.maximum);
      rebuildDecorations(); viewport()->update(); event->accept(); return;
    }
  }
  QAbstractScrollArea::wheelEvent(event);
}

void DocumentView::leaveEvent(QEvent* event) {
  viewport()->update();
  viewport()->setCursor(Qt::ArrowCursor);
  QAbstractScrollArea::leaveEvent(event);
}

void DocumentView::clearSearchHighlight() {
  matches_.clear();
  matchCount_ = 0;
  activeMatch_ = -1;
  viewport()->update();
}

void DocumentView::setSearchQuery(const QString& query, bool active) {
  const QString next = active ? query.trimmed() : QString();
  if (next == query_) { applySearchHighlight(query_); return; }
  query_ = next;
  clearSearchHighlight();
  applySearchHighlight(query_);
  if (!matches_.isEmpty()) focusSearchResult(0);
}

void DocumentView::applySearchHighlight(const QString& query) {
  const int previous = activeMatch_;
  matches_.clear();
  if (!query.isEmpty() && document_ != nullptr) {
    QTextCursor found(document_);
    while (!(found = document_->find(query, found)).isNull()) {
      if (segmentOf(found.block()) < 0) continue;
      // List bullets/numbers are layout decorations, not ProseMirror text.
      // Reject even a partial overlap so a query spanning marker + item cannot
      // promote a generated marker into authored Markdown during replacement.
      bool marker = false;
      for (auto fragment = found.block().begin(); !fragment.atEnd(); ++fragment) {
        const auto run = fragment.fragment();
        if (run.position() >= found.selectionEnd()) break;
        if (run.position() + run.length() > found.selectionStart() &&
            run.charFormat().boolProperty(ListMarkerProperty)) { marker = true; break; }
      }
      if (!marker) matches_.append(found);
    }
  }
  matchCount_ = matches_.size();
  activeMatch_ = matches_.isEmpty() || previous < 0 ? -1 : qMin(previous, matchCount_ - 1);
  viewport()->update();
}

QVector<QRectF> DocumentView::activeSearchMatchRects() const {
  QVector<QRectF> result;
  if (activeMatch_ < 0 || activeMatch_ >= matches_.size()) return result;
  const QTextCursor match = matches_.at(activeMatch_);
  doc_layout::forEachLineSliceRect(
      document_, match.selectionStart(), match.selectionEnd(),
      [this](const QTextBlock& block) {
        const qreal horizontal = horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty));
        return document_->documentLayout()->blockBoundingRect(block)
            .translated(contentLeft() - horizontal, topPadding() - scrollValue());
      },
      [&](const QTextBlock&, const QRectF& rect) { result.append(rect); });
  return result;
}

void DocumentView::focusSearchResult(int index) {
  stopHeadingScroll();
  if (matches_.isEmpty()) return;
  activeMatch_ = ((index % matches_.size()) + matches_.size()) % matches_.size();
  cursor_ = matches_.at(activeMatch_);
  searchSelection_ = true;
  const int node = cursor_.blockFormat().intProperty(NodeProperty);
  if (rawSurfaces_.contains(node)) {
    const QTextCursor found = cursor_;
    // Revealing a search hit must not take keyboard focus from the query field.
    setRawSourceVisible(node, true, false); cursor_ = found;
  }
  ensureCaretVisible();
  viewport()->update();
}

void DocumentView::stopHeadingScroll() {
  activeHeadingTarget_.reset();
  if (headingScroll_) headingScroll_->stop();
}

void DocumentView::beginInternalLayout() { ++internalLayoutDepth_; }

void DocumentView::endInternalLayout() {
  if (internalLayoutDepth_ > 0) --internalLayoutDepth_;
}

void DocumentView::setHeadingTopInset(int pixels) {
  const int clamped = qMax(0, pixels);
  if (clamped == headingTopInset_) return;
  headingTopInset_ = clamped;
  if (!preservingHeadingScroll_) retargetActiveHeadingScroll(false);
}

void DocumentView::retargetActiveHeadingScroll(bool reflowed) {
  if (!headingScroll_ || headingScroll_->state() != QAbstractAnimation::Running || !activeHeadingTarget_) return;
  auto* scroll = verticalScrollBar();
  int desired = activeHeadingTarget_->position;
  if (headingTargetPosition(activeHeadingTarget_->index, &desired)) {
    activeHeadingTarget_->position = desired;
  } else if (reflowed) {
    stopHeadingScroll();
    return;
  }
  const int clamped = qBound(0, desired, scroll->maximum());
  if (clamped == qRound(headingScroll_->target())) return;
  if (clamped == scroll->value() && qAbs(headingScroll_->velocity()) < motion::kPixelEpsilon * 10.0) {
    stopHeadingScroll();
    return;
  }
  headingScroll_->animateTo(clamped);
}

void DocumentView::preserveHeadingScroll(const std::function<void()>& layoutChange) {
  const bool preserve = headingScroll_ && headingScroll_->state() == QAbstractAnimation::Running;
  const double speed = preserve ? headingScroll_->velocity() : 0.0;
  const double target = preserve ? headingScroll_->target() : 0.0;
  const int oldWidth = contentWidth();
  {
    const QScopedValueRollback<bool> guard(preservingHeadingScroll_, true);
    layoutChange();
  }
  if (!preserve || !headingScroll_ || headingScroll_->state() != QAbstractAnimation::Running) return;
  if (contentWidth() != oldWidth) {
    retargetActiveHeadingScroll(true);
    return;
  }
  auto* scroll = verticalScrollBar();
  const int current = scroll->value();
  int desired = qRound(target);
  if (activeHeadingTarget_ && headingTargetPosition(activeHeadingTarget_->index, &desired))
    activeHeadingTarget_->position = desired;
  const int clampedTarget = qBound(0, desired, scroll->maximum());
  if (clampedTarget == current && qAbs(speed) < motion::kPixelEpsilon * 10.0) {
    stopHeadingScroll();
    return;
  }
  headingScroll_->animateFrom(current, speed, clampedTarget);
}

void DocumentView::scrollToHeadingPosition(int position) {
  auto* scroll = verticalScrollBar();
  const int target = qBound(0, position, scroll->maximum());
  const bool motion = surfaceMotionEnabled();
  // Respect the reduced-motion preference. Preview children do not own the outer scroll.
  const bool moving = headingScroll_ && headingScroll_->state() == QAbstractAnimation::Running;
  if (!motion || previewMode_ || (!moving && target == scroll->value())) {
    stopHeadingScroll();
    scroll->setValue(target);
    return;
  }
  if (!headingScroll_) {
    headingScroll_ = new motion::SpringAnimation(this, motion::kGlide, motion::kPixelEpsilon);
    headingScroll_->setObjectName("headingScrollAnimation");
    connect(headingScroll_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      verticalScrollBar()->setValue(qRound(value.toDouble()));
    });
    connect(headingScroll_, &QAbstractAnimation::finished, this, [this] { activeHeadingTarget_.reset(); });
    connect(scroll, &QScrollBar::sliderPressed, this, &DocumentView::stopHeadingScroll);
    connect(scroll, &QScrollBar::actionTriggered, this, [this](int) { stopHeadingScroll(); });
  }
  // Another heading picked on the way: it turns from where it is, at the
  // speed it has, instead of starting over.
  if (!moving) headingScroll_->setValueNow(scroll->value());
  headingScroll_->animateTo(target);
}

void DocumentView::setScrollValue(int value) { stopHeadingScroll(); verticalScrollBar()->setValue(value); }

int DocumentView::scrollValue() const { return verticalScrollBar()->value(); }

bool DocumentView::revealText(const QString& text) {
  stopHeadingScroll();
  if (document_ == nullptr || text.isEmpty()) return false;
  QTextCursor found = document_->find(text);
  if (found.isNull()) return false;
  cursor_ = found;
  const int node = cursor_.blockFormat().intProperty(NodeProperty);
  if (rawSurfaces_.contains(node)) { setRawSourceVisible(node, true); cursor_ = found; }
  const QRectF rect = document_->documentLayout()->blockBoundingRect(found.block());
  const int target = qRound(rect.top() + topPadding()) - 80;
  verticalScrollBar()->setValue(qBound(0, target, verticalScrollBar()->maximum()));
  viewport()->update();
  return true;
}

static int countDocumentHeadings(const QTextDocument* doc) {
  int count = 0;
  for (QTextBlock child = doc->begin(); child.isValid(); child = child.next())
    if (child.blockFormat().intProperty(RoleProperty) == RoleHeading) ++count;
  return count;
}

QRectF DocumentView::cachedBlockRect(const QTextBlock& block) const {
  return blockRectCache_.contains(block.blockNumber())
      ? blockRectCache_.value(block.blockNumber())
      : document_->documentLayout()->blockBoundingRect(block);
}

QString DocumentView::rawBlockSource(int node) const {
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    if (format.hasProperty(NodeProperty) && format.intProperty(NodeProperty) == node && format.boolProperty(RawProperty))
      return blockTextWithNewlines(block);
  }
  return {};
}

template <typename Fn>
int DocumentView::forEachHeadingEntry(Fn&& visit) const {
  int total = 0;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    const bool isHeading = format.intProperty(RoleProperty) == RoleHeading;
    const bool isRaw = format.boolProperty(RawProperty);
    if (!isHeading && !isRaw) continue;
    const QRectF rect = cachedBlockRect(block);
    const int node = format.intProperty(NodeProperty);
    if (isRaw && rawSurfaces_.contains(node)) {
      DocumentView* preview = rawSurfaces_.value(node).preview.data();
      const int count = countDocumentHeadings(preview->document_);
      if (!visit(block, rect, node, preview, total, count)) return total + count;
      total += count;
    }
    if (!isHeading) continue;
    if (!visit(block, rect, -1, nullptr, total, 1)) return total + 1;
    ++total;
  }
  return total;
}

bool DocumentView::headingTargetPosition(int index, int* outPosition) const {
  bool found = false;
  forEachHeadingEntry([&](const QTextBlock&, const QRectF& rect, int rawNode,
                          DocumentView*, int first, int count) {
    if (rawNode >= 0) {
      if (index < first || index >= first + count) return true;
      if (outPosition) *outPosition = qRound(rect.top() + topPadding()) - headingTopInset_ - 24;
      found = true;
      return false;
    }
    if (first != index) return true;
    // Match .document-editor heading scroll-margin-block-start:24px plus any
    // floating top chrome currently overlapping the viewport.
    if (outPosition) *outPosition = qRound(rect.top() + topPadding()) - headingTopInset_ - 24;
    found = true;
    return false;
  });
  return found;
}

bool DocumentView::revealHeading(int index) {
  bool found = false;
  forEachHeadingEntry([&](const QTextBlock& block, const QRectF& rect, int rawNode,
                          DocumentView* preview, int first, int count) {
    if (rawNode >= 0) {
      if (index < first || index >= first + count) return true;
      setRawSourceVisible(rawNode, false);
      const int target = qRound(rect.top() + topPadding()) - headingTopInset_ - 24;
      activeHeadingTarget_ = ActiveHeadingTarget{index, target};
      scrollToHeadingPosition(target);
      if (!headingScroll_ || headingScroll_->state() != QAbstractAnimation::Running)
        activeHeadingTarget_.reset();
      preview->revealHeading(index - first);
      found = true;
      return false;
    }
    if (first != index) return true;
    cursor_ = QTextCursor(block);
    // Match .document-editor heading scroll-margin-block-start:24px plus any
    // floating top chrome currently overlapping the viewport.
    const int target = qRound(rect.top() + topPadding()) - headingTopInset_ - 24;
    activeHeadingTarget_ = ActiveHeadingTarget{index, target};
    scrollToHeadingPosition(target);
    if (!headingScroll_ || headingScroll_->state() != QAbstractAnimation::Running)
      activeHeadingTarget_.reset();
    viewport()->update();
    found = true;
    return false;
  });
  return found;
}

int DocumentView::currentHeadingIndex() const {
  int active = -1;
  const int top = verticalScrollBar()->value();
  const int total = forEachHeadingEntry([&](const QTextBlock&, const QRectF& rect, int rawNode,
                                            DocumentView* preview, int first, int count) {
    if (count > 0 && rect.top() + topPadding() <= top + headingTopInset_ + 100)
      active = rawNode >= 0 ? first + qMax(0, preview->currentHeadingIndex()) : first;
    return true;
  });
  return active < 0 && total > 0 ? 0 : active;
}

QPointF DocumentView::hitDocumentPoint(const QPoint& viewportPosition) const {
  QPointF point = toDocument(viewportPosition);
  for (const auto& region : horizontalRegions_) {
    if (region.rect.contains(point)) { point.rx() += region.scroll; break; }
  }
  return point;
}

void DocumentView::layoutRawSurfaces() {
  QHash<int,QRectF> bounds;
  if(rawSurfaces_.isEmpty())return;
  for(QTextBlock block=document_->begin();block.isValid();block=block.next()) {
    const auto format=block.blockFormat();
    const bool preview=format.hasProperty(RawPreviewOwnerProperty);
    if(!preview && !format.boolProperty(RawProperty))continue;
    const int node=preview?format.intProperty(RawPreviewOwnerProperty):format.intProperty(NodeProperty);
    if(!rawSurfaces_.contains(node)||rawSurfaces_.value(node).source==preview)continue;
    bounds[node]=cachedBlockRect(block);
  }
  for (auto& surface : rawSurfaces_) {
    const QRectF rect=bounds.value(surface.node);
    if (rect.isEmpty()) { surface.preview->hide(); continue; }
    const int y = qRound(rect.top() + topPadding() - (surface.source ? 16 : 0)) - scrollValue();
    surface.preview->setGeometry(contentLeft(), y, contentWidth(), qMax(32, qRound(rect.height())));
    const bool visible=y<viewport()->height() && y+rect.height()>0;
    surface.preview->setVisible(!surface.source && visible);

  }
}

// An HTML block shows its source only while the caret is inside it: leaving
// it shows the preview again, rebuilt from the edited source.
bool DocumentView::showPreviewsAwayFromCaret() {
  if (cursor_.hasSelection() || isComposing()) return false;
  const int node = cursor_.blockFormat().intProperty(NodeProperty);
  QList<int> leaving;
  for (auto it = rawSurfaces_.cbegin(); it != rawSurfaces_.cend(); ++it)
    if (it.value().source && it.key() != node) leaving.append(it.key());
  if (leaving.isEmpty()) return false;
  const QTextCursor saved = cursor_;
  for (int other : leaving) setRawSourceVisible(other, false);
  cursor_ = saved;
  return true;
}

void DocumentView::setRawSourceVisible(int node, bool source, bool focusEditor) {
  if (!rawSurfaces_.contains(node)) return;
  auto& surface = rawSurfaces_[node];
  if (surface.source == source) return;
  surface.source = source;
  if (source) surface.preview->clearDecodedImageCaches();
  if (!source) {
    const QString markdown = rawBlockSource(node);
    if (!markdown.isNull()) {
      const QJsonArray context = bridge::planFor(previewContext_).value("plan").toObject().value("blocks").toArray();
      QJsonObject plan = findRawPreview(context, markdown);
      if (plan.isEmpty()) plan = bridge::planFor(markdown).value("plan").toObject();
      const QJsonArray blocks = plan.value("blocks").toArray();
      if (blocks.size() == 1 && blocks.first().toObject().value("type").toString() == "raw")
        plan = blocks.first().toObject().value("preview").toObject();
      surface.plan = withDefaultAlignment(plan, surface.align);
      surface.preview->setPlan(surface.plan, documentPath_);
    }
  } else if (focusEditor) {
    setFocus(Qt::OtherFocusReason);
  }
  bool placedCursor = !source;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    const bool hasNode = format.hasProperty(NodeProperty) && format.intProperty(NodeProperty) == node;
    if (!placedCursor && hasNode) { cursor_ = QTextCursor(block); placedCursor = true; }
    const bool original = hasNode && format.boolProperty(RawProperty);
    const bool preview = format.hasProperty(RawPreviewOwnerProperty) && format.intProperty(RawPreviewOwnerProperty) == node;
    if (original || preview) { block.setVisible(original ? source : !source); if (!block.isVisible()) block.setLineCount(0); }
  }
  relayout();
}

int DocumentView::replacementChangeCount(const QString& replacement) const {
  int count = 0;
  for (const auto& range : matches_) if (range.selectedText() != replacement) ++count;
  return count;
}

QImage DocumentView::decodedImage(const QString& path) {
  const QString key = normalizedImagePath(path);
  if (!authorizedImages_.contains(key)) return {};
  paintedImages_.insert(key);
  if (const auto* animation = animationCache_.object(key)) return animation->movie.currentImage();
  if (const auto* cached = imageCache_.object(key)) return *cached;
  const QString source = imageSources_.value(key);
  // Network images come only from the in-memory download store, never from
  // the file-based reader, and only while the user allows them.
  const bool remote = remote_images::isRemote(source);
  QByteArray remoteBytes;
  bridge::ImageReadResult result;
  if (remote) {
    if (remote_images::enabled()) remoteBytes = remote_images::Store::instance().bytes(source);
    if (remoteBytes.isEmpty()) return {};
  } else {
    result = bridge::readImage(documentPath_, source);
    if (!result.ok()) {
      imageStats_.insert(key, ImageStat{false, -1, QString()});
      imageCache_.insert(key,new QImage,1);
      return {};
    }
    imageStats_.insert(key, ImageStat{true, result.status.value("size").toInteger(result.size),
                                      result.status.value("modifiedAt").toString()});
  }
  const QByteArray view = imageDecode::inputBytes(remote ? remoteBytes : result.rawView());
  QBuffer buffer; buffer.setData(view); buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer);
  const QSize natural = reader.size();
  if (!natural.isValid() || qint64(natural.width()) * natural.height() > 100000000) return {};
  // Printed pages keep three times the column's pixels.
  const qreal ratio = exportWidth_ > 0 ? 3.0 : devicePixelRatioF();
  const QSize scaled = natural.scaled(qMin(natural.width(),qRound(qMax(160, contentWidth()) * ratio)),
                                     8192, Qt::KeepAspectRatio);
  if (scaled.width() < natural.width() || scaled.height() < natural.height()) reader.setScaledSize(scaled);
  if (reader.supportsAnimation() && exportWidth_ <= 0) {
    const QByteArray owned = imageDecode::inputBytes(remote ? remoteBytes : result.ownedBytes());
    auto* animation = new AnimatedImage(owned);
    animation->movie.setCacheMode(QMovie::CacheNone);
    animation->movie.setScaledSize(scaled);
    const int cost=qMax(1,int((owned.size()+qint64(scaled.width())*scaled.height()*4)/1024));
    if (cost <= animationCache_.maxCost()) {
      connect(&animation->movie, &QMovie::frameChanged, this, [this, key](int) {
        if (motionSnapshot_ && paintedImages_.contains(key)) motionSnapshot_.reset();
        viewport()->update();
      });
      animation->movie.start();
      const QImage frame=animation->movie.currentImage();
      if (!frame.isNull()) { animationCache_.insert(key,animation,cost); return frame; }
    }
    delete animation;
  }
  QImage image = reader.read();
  if (image.isNull()) return {};
  imageCache_.insert(key, new QImage(image), qMax(1, int(image.sizeInBytes() / 1024)));
  return image;
}

QSizeF RawPreviewObject::intrinsicSize(QTextDocument*, int position, const QTextFormat& format) {
  if (measureAt) return measureAt(position, format);
  return measure ? measure(format) : QSizeF();
}


void DocumentView::setPreviewContext(const QString& markdown) {
  const bool unchanged = (previewContext_ == markdown);
  previewContext_ = markdown;
  if (unchanged || rawSurfaces_.isEmpty()) return;
  const auto plan = bridge::planFor(markdown).value("plan").toObject();
  const auto blocks = plan.value("blocks").toArray();
  bool changed = false;
  for (auto& surface : rawSurfaces_) {
    if (surface.source) continue;
    const QString source = rawBlockSource(surface.node);
    if (source.isEmpty()) continue;
    QJsonObject preview = findRawPreview(blocks, source);
    if (preview.isEmpty()) continue;
    if (preview.value("blocks").toArray().isEmpty()) {
      QJsonObject run{{"kind","text"},{"text",ui::tr("此内容无法预览，请切换源码查看。")}};
      preview.insert("blocks",QJsonArray{QJsonObject{{"type","paragraph"},{"runs",QJsonArray{run}}}});
    }
    if (preview == surface.plan) continue;
    const int scroll = surface.preview->scrollValue();
    surface.plan = preview; surface.preview->setPlan(preview, documentPath_); surface.preview->setScrollValue(scroll);
    changed = true;
  }
  if (changed) {
    relayout();
    emit viewportChanged();
  }
}

namespace {
QHash<int, int> rawPreviewSegmentOwners(const QJsonArray& model) {
  QHash<int, int> owners;
  std::function<void(const QJsonObject&, int)> collect = [&](const QJsonObject& node, int inherited) {
    const int segment = node.value("segment").toInt(inherited);
    owners.insert(node.value("nodeId").toInt(-1), segment);
    forEachPlanChild(node, [&](const QJsonObject& child) { collect(child, segment); return true; });
  };
  for (const auto& value : model) collect(value.toObject(), -1);
  return owners;
}

int blockSegmentId(const QTextBlock& block, const QHash<int, int>& owners) {
  const auto format = block.blockFormat();
  return format.hasProperty(SegmentProperty)
             ? format.intProperty(SegmentProperty)
             : (format.hasProperty(RawPreviewOwnerProperty)
                    ? owners.value(format.intProperty(RawPreviewOwnerProperty), -1)
                    : -1);
}

QMap<int,QPair<qreal,qreal>> segmentBounds(QTextDocument* document,const QJsonArray& model) {
  const QHash<int, int> owners = rawPreviewSegmentOwners(model);
  QMap<int,QPair<qreal,qreal>> bounds;
  for(auto block=document->begin();block.isValid();block=block.next()) {
    if(!block.isVisible())continue;
    const int segment = blockSegmentId(block, owners);
    if(segment<0)continue;
    const auto rect=document->documentLayout()->blockBoundingRect(block);
    if(!bounds.contains(segment))bounds.insert(segment,{rect.top(),rect.bottom()});
    else{bounds[segment].first=qMin(bounds[segment].first,rect.top());bounds[segment].second=qMax(bounds[segment].second,rect.bottom());}
  }return bounds;
}
QString normalizedAnchorSource(QString source) {
  return normalizeLineBreaks(std::move(source), QLatin1Char('\n')).trimmed();
}
}

QJsonObject DocumentView::readingAnchor() const {
  const auto bounds=segmentBounds(document_,modelTree_);
  if(bounds.isEmpty())return {};
  const qreal top=scrollValue()-topPadding();
  int segment=bounds.lastKey();
  for(auto it=bounds.cbegin();it!=bounds.cend();++it)if(it.value().second>=top){segment=it.key();break;}
  const QString original = segmentModels_.value(segment).value("source").toString();
  const QString serialized=serializeSegment(segment);
  const QString source=serialized==baselineSegments_.value(segment)?original:serialized;
  const auto range=bounds.value(segment);
  return QJsonObject{{"source",source},{"ordinal",segment},{"fraction",qBound<qreal>(0,(top-range.first)/qMax<qreal>(1,range.second-range.first),1)},
    {"heading",currentHeadingIndex()},{"overallRatio",verticalScrollBar()->maximum()>0?double(scrollValue())/verticalScrollBar()->maximum():0}};
}

bool DocumentView::restoreReadingAnchor(const QJsonObject& anchor) {
  const QString source=normalizedAnchorSource(anchor.value("source").toString());
  if(source.isEmpty())return false;
  const int ordinal=anchor.value("ordinal").toInt(0);
  int match=-1,distance=std::numeric_limits<int>::max();
  for(const auto& value:modelTree_) {
    const auto node=value.toObject();const int segment=node.value("segment").toInt(-1);if(segment<0)continue;
    if(normalizedAnchorSource(node.value("source").toString())!=source && normalizedAnchorSource(serializeSegment(segment))!=source)continue;
    if(qAbs(segment-ordinal)<distance){match=segment;distance=qAbs(segment-ordinal);}
  }
  const auto bounds=segmentBounds(document_,modelTree_);
  if(match<0 || !bounds.contains(match))return false;
  const auto range=bounds.value(match);
  const qreal fraction=qBound<qreal>(0,anchor.value("fraction").toDouble(),1);
  setScrollValue(qRound(range.first+fraction*(range.second-range.first)+topPadding()));
  return true;
}

DocumentView::ReadingPositionAnchor DocumentView::readingPositionAnchor() const {
  ReadingPositionAnchor anchor;
  if (empty_ || modelTree_.isEmpty() || scrollValue() <= 0) return anchor;
  anchor.atTop = false;
  const int scroll = scrollValue();
  const qreal top = scroll - topPadding();
  anchor.ratio = verticalScrollBar()->maximum() > 0
                     ? qBound<qreal>(0.0, double(scroll) / verticalScrollBar()->maximum(), 1.0)
                     : 0.0;
  const auto bounds = segmentBounds(document_, modelTree_);
  if (!bounds.isEmpty()) {
    int segment = bounds.lastKey();
    for (auto it = bounds.cbegin(); it != bounds.cend(); ++it) {
      if (it.value().second >= top) { segment = it.key(); break; }
    }
    const auto range = bounds.value(segment);
    anchor.segment = segment;
    anchor.segmentFraction =
        qBound<qreal>(0.0, (top - range.first) / qMax<qreal>(1.0, range.second - range.first), 1.0);
  }
  // Visible top-line character offset adapts exactly to font size and window width changes.
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    if (!block.isVisible()) continue;
    const QRectF rect = document_->documentLayout()->blockBoundingRect(block);
    if (rect.bottom() < top) continue;
    if (QTextLayout* layout = block.layout(); layout && layout->lineCount() > 0) {
      for (int i = 0; i < layout->lineCount(); ++i) {
        const QTextLine line = layout->lineAt(i);
        if (rect.top() + line.y() + line.height() >= top) {
          anchor.charOffset = block.position() + line.textStart();
          break;
        }
      }
    }
    if (anchor.charOffset < 0) anchor.charOffset = block.position();
    break;
  }
  int heading = -1;
  forEachHeadingEntry([&](const QTextBlock& block, const QRectF& rect, int rawNode,
                          DocumentView* preview, int first, int count) {
    if (count > 0 && rect.top() + topPadding() <= scroll + headingTopInset_ + 24) {
      heading = rawNode >= 0 ? first + qMax(0, preview->currentHeadingIndex()) : first;
      anchor.headingStart = block.position();
    }
    return true;
  });
  anchor.heading = heading;
  return anchor;
}

bool DocumentView::restoreReadingPositionAnchor(const ReadingPositionAnchor& anchor) {
  if (empty_ || anchor.atTop) return false;
  // A matching heading can move even when its ordinal hasn't changed. Rebase
  // the visible line on that heading before considering absolute segments.
  int offset = anchor.charOffset;
  int segment = anchor.segment;
  if (anchor.headingStart >= 0 && anchor.heading >= 0) {
    int start = -1, end = document_->characterCount();
    forEachHeadingEntry([&](const QTextBlock& block, const QRectF&, int, DocumentView*, int first, int count) {
      if (count == 0) return true;
      if (first > anchor.heading) {
        end = block.position();
        return false;
      }
      if (anchor.heading < first + count) start = block.position();
      return true;
    });
    if (start >= 0 && start != anchor.headingStart) {
      const int relative = offset < anchor.headingStart ? -1 : offset - anchor.headingStart;
      offset = relative >= 0 && relative < end - start ? start + relative : -1;
      segment = -1;
    }
  }
  const QHash<int, int> owners = rawPreviewSegmentOwners(modelTree_);
  if (offset >= 0 && offset < document_->characterCount()) {
    const QTextBlock block = document_->findBlock(offset);
    if (block.isValid() && block.isVisible()) {
      const int blockSeg = blockSegmentId(block, owners);
      if (segment < 0 || blockSeg == segment) {
        const QRectF rect = document_->documentLayout()->blockBoundingRect(block);
        qreal lineY = 0.0;
        if (QTextLayout* layout = block.layout(); layout && layout->lineCount() > 0) {
          const QTextLine line = layout->lineForTextPosition(offset - block.position());
          if (line.isValid()) lineY = line.y();
        }
        setScrollValue(qRound(rect.top() + lineY + topPadding()));
        return true;
      }
    }
  }
  if (segment >= 0) {
    const auto bounds = segmentBounds(document_, modelTree_);
    if (bounds.contains(segment)) {
      const auto range = bounds.value(segment);
      const qreal fraction = qBound<qreal>(0.0, anchor.segmentFraction, 1.0);
      setScrollValue(qRound(range.first + fraction * (range.second - range.first) + topPadding()));
      return true;
    }
  }
  int target = 0;
  if (anchor.heading >= 0 && headingTargetPosition(anchor.heading, &target)) {
    setScrollValue(qMax(0, target));
    return true;
  }
  if (anchor.ratio > 0.0 && verticalScrollBar()->maximum() > 0) {
    setScrollValue(qRound(qBound<qreal>(0.0, anchor.ratio, 1.0) * verticalScrollBar()->maximum()));
    return true;
  }
  return false;
}

void DocumentView::restoreSelectionState(const QPair<int,int>& state) {
  searchSelection_ = false;
  const int maximum=qMax(0,document_->characterCount()-1);
  cursor_=QTextCursor(document_);cursor_.setPosition(qBound(0,state.first,maximum));
  cursor_.setPosition(qBound(0,state.second,maximum),QTextCursor::KeepAnchor);
  clampToContent(cursor_, document_);
  viewport()->update();
}

void DocumentView::shiftDecorationsBelow(const QRectF& old, qreal delta, int afterBlockNumber, int skipTableIndex) {
  if (qAbs(delta) <= 0.01) return;
  auto shift = [&](QRectF& value) { if (value.top() >= old.bottom() - 0.1) value.translate(0, delta); };
  cachedDocumentHeight_ += delta;
  for (auto it = blockRectCache_.begin(); it != blockRectCache_.end(); ++it)
    if (it.key() > afterBlockNumber) it.value().translate(0, delta);
  for (auto& box : codeBoxes_) shift(box.rect);
  for (auto& box : quoteBars_) {
    if (box.rect.top() <= old.top() && box.rect.bottom() >= old.bottom()) box.rect.setBottom(box.rect.bottom() + delta);
    else shift(box.rect);
  }
  for (auto& line : ruleLines_) if (line.y1() >= old.bottom()) line.translate(0, delta);
  for (auto& box : imageBoxes_) shift(box.rect);
  for (int i = 0; i < tableBoxes_.size(); ++i) {
    if (i == skipTableIndex || tableBoxes_[i].rect.top() < old.bottom()) continue;
    auto& box = tableBoxes_[i];
    box.rect.translate(0, delta);
    for (auto& y : box.rows) y += delta;
    for (auto& line : box.grid) line.translate(0, delta);
  }
  for (auto& region : horizontalRegions_) {
    shift(region.rect);
    shift(region.track);
    shift(region.thumb);
    shift(region.copy);
  }
}

void DocumentView::refreshTableGeometry(const QTextBlock& block) {
  QTextCursor cursor(block);auto* table=cursor.currentTable();if(!table){relayout();return;}
  const QRectF oldCell=blockRectCache_.value(block.blockNumber());
  int index=-1;for(int i=0;i<tableBoxes_.size();++i)if(tableBoxes_[i].rect.contains(oldCell.center())){index=i;break;}
  if(index<0){relayout();return;}
  auto* layout=document_->documentLayout();const QRectF old=tableBoxes_[index].rect;
  QRectF rect=layout->frameBoundingRect(table);rect.moveLeft(rect.left()-10);
  const qreal delta=rect.height()-old.height();const int last=table->lastCursorPosition().blockNumber();
  shiftDecorationsBelow(old, delta, last, index);
  const int node=table->format().intProperty(NodeProperty);
  for(auto& region:horizontalRegions_)if(region.node==node){region.rect.setTop(rect.top());region.rect.setHeight(rect.height());region.track.moveTop(rect.bottom()+4);region.thumb.moveTop(region.track.top());}
  auto& box=tableBoxes_[index];box.rect=rect;box.rows.clear();box.grid.clear();
  for(int row=0;row<table->rows();++row){qreal top=rect.bottom();for(int col=0;col<table->columns();++col){const auto cell=table->cellAt(row,col);if(cell.row()==row)top=qMin(top,layout->blockBoundingRect(cell.firstCursorPosition().block()).top());}box.rows.append(top);}box.rows.append(rect.bottom());
  appendTableGridLines(table, box.columns, box.rows, box.grid);
  for(int i=inlineBoxes_.size()-1;i>=0;--i){if(old.contains(inlineBoxes_[i].rect.center()))inlineBoxes_.removeAt(i);else if(inlineBoxes_[i].rect.top()>=old.bottom()-0.1)inlineBoxes_[i].rect.translate(0,delta);}
  for(auto cellBlock=table->firstCursorPosition().block();cellBlock.isValid()&&cellBlock.blockNumber()<=last;cellBlock=cellBlock.next()){
    const QRectF cellRect=layout->blockBoundingRect(cellBlock);blockRectCache_[cellBlock.blockNumber()]=cellRect;
    appendInlineCodeBoxes(cellBlock, cellRect);
  }
  updateScrollRange();layoutRawSurfaces();viewport()->update();
}

void DocumentView::refreshBlockGeometry(const QTextBlock& block) {
  if(block.blockFormat().intProperty(RoleProperty)==RoleTable){refreshTableGeometry(block);return;}
  const QRectF old=blockRectCache_.value(block.blockNumber());
  const QRectF rect=document_->documentLayout()->blockBoundingRect(block);
  const qreal delta=rect.height()-old.height();
  shiftDecorationsBelow(old, delta, block.blockNumber());
  blockRectCache_[block.blockNumber()]=rect;
  // Refresh just this paragraph's inline pills; later paragraphs translate.
  for(int i=inlineBoxes_.size()-1;i>=0;--i){auto& box=inlineBoxes_[i];if(box.rect.center().y()>=old.top() && box.rect.center().y()<=old.bottom())inlineBoxes_.removeAt(i);else if(box.rect.top()>=old.bottom()-0.1)box.rect.translate(0,delta);}
  appendInlineCodeBoxes(block, rect);
  // A formula that starts or stops overflowing gains or loses its scroll region.
  const int node = block.blockFormat().intProperty(NodeProperty);
  const bool scrolling = std::any_of(horizontalRegions_.cbegin(), horizontalRegions_.cend(),
                                     [&](const HorizontalRegion& region) { return region.node == node && !region.rounded; });
  if (scrolling || overflowingDisplayMathWidth(block) > 0) {
    rebuildDecorations(); updateScrollRange(); layoutRawSurfaces(); viewport()->update();
    return;
  }
  if (block.blockFormat().intProperty(RoleProperty) == RoleCode &&
      !block.blockFormat().boolProperty(FrontMatterProperty)) {
    const QRectF textBounds = codeTextBounds(block, rect);
    for (auto& box : codeBoxes_) if (qAbs(box.rect.top() - (old.top() - 16)) < 0.5)
      box.rect = QRectF(0, textBounds.top() - 16, contentWidth(), textBounds.height() + 32);
    for (auto& region : horizontalRegions_) if (region.blockPosition == block.position()) {
      region.rect.setTop(textBounds.top());
      region.rect.setHeight(textBounds.height());
      const qreal natural = codeNaturalWidth(block);
      region.maximum = qMax<qreal>(0, natural - region.rect.width());
      region.scroll = qBound<qreal>(0, region.scroll, region.maximum);
      region.track.moveTop(textBounds.bottom() + 7);
      updateHorizontalThumb(region.thumb, region.track, region.rect.width(), natural, region.scroll, region.maximum, 24);
    }
  }
  // Editing a quote's first line can make, change or undo a callout: its rule
  // takes the new colour now, not at the next full layout.
  if (block.blockFormat().intProperty(QuoteDepthProperty) == 1 && startsOutermostQuote(block)) {
    const int kind = blockCalloutKind(block);
    const qreal left = block.blockFormat().property(QuoteListInsetsProperty).toList().value(0).toReal();
    bool current = false;
    for (const QuoteBar& bar : quoteBars_)
      if (qAbs(bar.rect.left() - left) < 0.1 && bar.rect.top() <= rect.center().y() &&
          bar.rect.bottom() >= rect.center().y())
        current = bar.callout == kind;
    if (!current) {
      // The quote's other blocks change between muted and ordinary text.
      const int owner = quoteOwner(block.blockFormat());
      QTimer::singleShot(0, this, [this, number = block.blockNumber(), owner] {
        if (!highlighter_) return;
        for (QTextBlock b = document_->findBlockByNumber(number).next();
             b.isValid() && b.blockFormat().intProperty(QuoteDepthProperty) > 0 &&
             quoteOwner(b.blockFormat()) == owner;
             b = b.next())
          highlighter_->rehighlightBlock(b);
      });
      rebuildDecorations();
    }
  }
  updateScrollRange();layoutRawSurfaces();viewport()->update();
}


DocumentView::VisibleListMarkers DocumentView::hideListMarkers(
    QAbstractTextDocumentLayout::PaintContext& context, bool forExport) const {
  // CSS disc/circle markers and task checkboxes are geometric shapes, not
  // font-dependent glyphs whose fallback width can clip past x=0. Hide only
  // the generated marker's ink through the transient paint context; retain
  // its document positions and list-editing semantics.
  VisibleListMarkers result;
  QVector<QPair<int, int>> hiddenRanges;
  auto* textLayout = document_->documentLayout();
  const int firstVisible = textLayout->hitTest(QPointF(0, qMax<qreal>(0, context.clip.top())), Qt::FuzzyHit);
  for (QTextBlock block = document_->findBlock(qMax(0, firstVisible)); block.isValid(); block = block.next()) {
    const QRectF bounds = textLayout->blockBoundingRect(block);
    if (bounds.top() > context.clip.bottom()) break;
    const auto format = block.blockFormat();
    if (!block.isVisible() || !bounds.intersects(context.clip) ||
        !format.hasProperty(ListDepthProperty) || format.boolProperty(ListOrderedProperty)) continue;
    auto fragment = block.begin().fragment();
    if (!fragment.isValid() || !fragment.charFormat().boolProperty(ListMarkerProperty)) continue;
    auto* lines = block.layout();
    if (!lines || lines->lineCount() == 0) continue;
    const auto line = lines->lineAt(0);
    if (forExport) {
      QAbstractTextDocumentLayout::Selection hidden;
      hidden.cursor = QTextCursor(document_);
      hidden.cursor.setPosition(fragment.position());
      hidden.cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
      hidden.format.setForeground(Qt::transparent);
      context.selections.append(hidden);
    } else {
      hiddenRanges.append({fragment.position(), fragment.position() + fragment.length()});
    }
    const int markerEnd = fragment.position() + fragment.length() - block.position();
    const QFontMetricsF metrics(theme::bodyFont(kBody));
    QColor colour = format.intProperty(QuoteDepthProperty) > 0 && calloutOf(block) == 0 ? theme::muted() : theme::text();
    if (!forExport && cursor_.hasSelection() && cursor_.selectionStart() <= fragment.position() &&
        cursor_.selectionEnd() > fragment.position()) colour = palette().color(QPalette::HighlightedText);
    if (format.hasProperty(TaskCheckedProperty)) {
      const qreal size = 14;
      const qreal left = qMax<qreal>(2, bounds.left() + line.cursorToX(markerEnd) - size - 6);
      const qreal boxCenterY = forExport
          ? bounds.top() + line.y() + line.ascent() - metrics.xHeight() / 2
          : bounds.top() + line.y() + (line.ascent() + line.descent()) / 2.0;
      result.checkboxes.append({QRectF(left, boxCenterY - size / 2, size, size),
                                format.boolProperty(TaskCheckedProperty), colour});
    } else {
      const qreal centerY = bounds.top() + line.y() + line.ascent() - metrics.xHeight() / 2;
      result.bullets.append({QPointF(bounds.left() + line.cursorToX(markerEnd) - 14, centerY),
                             format.intProperty(ListDepthProperty) > 0, colour});
    }
  }
  if (!forExport && !hiddenRanges.isEmpty()) {
    // Split any selection overlapping a hidden marker so the marker glyph never
    // renders in HighlightedText behind the custom painted shape, while keeping
    // the selection highlight bar continuous.
    auto makeRange = [&](int from, int to, const QTextCharFormat& fmt) {
      QAbstractTextDocumentLayout::Selection s;
      s.cursor = QTextCursor(document_);
      s.cursor.setPosition(from);
      s.cursor.setPosition(to, QTextCursor::KeepAnchor);
      s.format = fmt;
      return s;
    };
    QVector<QAbstractTextDocumentLayout::Selection> rewritten;
    rewritten.reserve(context.selections.size() + hiddenRanges.size() * 2);
    for (const auto& sel : std::as_const(context.selections)) {
      if (!sel.cursor.hasSelection()) {
        rewritten.append(sel);
        continue;
      }
      int cur = sel.cursor.selectionStart();
      const int end = sel.cursor.selectionEnd();
      for (const auto& range : std::as_const(hiddenRanges)) {
        if (range.second <= cur) continue;
        if (range.first >= end) break;
        if (cur < range.first) rewritten.append(makeRange(cur, range.first, sel.format));
        const int ovStart = qMax(cur, range.first);
        const int ovEnd = qMin(end, range.second);
        QTextCharFormat masked = sel.format;
        masked.setForeground(Qt::transparent);
        rewritten.append(makeRange(ovStart, ovEnd, masked));
        cur = ovEnd;
      }
      if (cur < end) rewritten.append(makeRange(cur, end, sel.format));
    }
    for (const auto& range : std::as_const(hiddenRanges)) {
      QTextCharFormat transparent;
      transparent.setForeground(Qt::transparent);
      rewritten.append(makeRange(range.first, range.second, transparent));
    }
    context.selections = std::move(rewritten);
  }
  return result;
}

void DocumentView::paintListMarkers(QPainter& painter, const VisibleListMarkers& markers) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  for (const auto& bullet : markers.bullets) {
    painter.setPen(bullet.nested ? QPen(bullet.colour, 1) : QPen(Qt::NoPen));
    painter.setBrush(bullet.nested ? QBrush(Qt::NoBrush) : QBrush(bullet.colour));
    const qreal radius = bullet.nested ? 2.5 : 3;
    painter.drawEllipse(bullet.centre, radius, radius);
  }
  for (const auto& box : markers.checkboxes) {
    if (box.checked) {
      painter.setPen(Qt::NoPen);
      painter.setBrush(theme::primaryFill());
      painter.drawRoundedRect(box.rect, 3.5, 3.5);
      QPen check(theme::surface(), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
      painter.setPen(check);
      painter.setBrush(Qt::NoBrush);
      QPainterPath tick;
      tick.moveTo(box.rect.left() + 3.4, box.rect.top() + 7.2);
      tick.lineTo(box.rect.left() + 6.0, box.rect.top() + 9.8);
      tick.lineTo(box.rect.left() + 10.7, box.rect.top() + 4.4);
      painter.drawPath(tick);
    } else {
      painter.setPen(QPen(theme::borderStrong(), 1.3));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(box.rect.adjusted(0.65, 0.65, -0.65, -0.65), 3.5, 3.5);
    }
  }
  painter.restore();
}


bool DocumentView::eventFilter(QObject* watched, QEvent* event) {
  if (mathEditorText_ && watched == mathEditorText_) {
    if (event->type() == QEvent::KeyPress) {
      auto* key = static_cast<QKeyEvent*>(event);
      QTextCharFormat format;
      const bool display = !mathCursorAt(document_, mathEditorPosition_, &format).isNull() &&
                           format.boolProperty(MathDisplayProperty);
      if (key->key() == Qt::Key_Escape) { commitMathEditor(false); return true; }
      if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
          ((key->modifiers() & Qt::ControlModifier) || (!display && !(key->modifiers() & Qt::ShiftModifier)))) {
        commitMathEditor(true);
        return true;
      }
    } else if (event->type() == QEvent::FocusOut) {
      auto* focus = static_cast<QFocusEvent*>(event);
      if (focus->reason() != Qt::PopupFocusReason && focus->reason() != Qt::ActiveWindowFocusReason)
        QTimer::singleShot(0, this, [this] {
          if (mathEditor_ && !mathEditor_->isAncestorOf(QApplication::focusWidget())) commitMathEditor(true);
        });
    }
  }
  return QAbstractScrollArea::eventFilter(watched, event);
}

