// Internal constants, text-format properties, and shared helpers for the
// DocumentView implementation units (document_view*.cpp). Not public API.
#pragma once

#include <QDir>
#include <QFont>
#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QPainter>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFormat>
#include <QTextFragment>
#include <QUrl>
#include <QVariant>
#include <functional>

namespace docview {


constexpr int kBody = 16;
constexpr int kCode = 14;
constexpr int kRadiusCode = 12;
constexpr int kRadiusContent = 6;


constexpr qreal kInlineCodePadX = 4.9;   // 0.35em at 14px
constexpr qreal kInlineCodePadY = 1.4;   // 0.1em

class SafeImageDocument final : public QTextDocument {
 public:
  explicit SafeImageDocument(QObject* parent) : QTextDocument(parent) {}
  std::function<QVariant(const QUrl&)> imageLoader;
 protected:
  QVariant loadResource(int type, const QUrl& name) override {
    if (type == QTextDocument::ImageResource && imageLoader) return imageLoader(name);
    // No implicit filesystem/network loading, even when untrusted Markdown
    // contains a URL that QTextDocument would otherwise know how to open.
    return {};
  }
};

inline QString normalizedImagePath(QString path) {
  return QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
}


enum BlockRole {
  RoleBody = 0,
  RoleHeading = 1,
  RoleCode = 2,
  RoleTable = 4,
  RoleRule = 5,
  RoleImage = 6,
  RoleListItem = 7,
};

constexpr int RoleProperty = QTextFormat::UserProperty + 1;
constexpr int InlineCodeProperty = QTextFormat::UserProperty + 2;
constexpr int ImagePathProperty = QTextFormat::UserProperty + 3;
constexpr int ImageWidthProperty = QTextFormat::UserProperty + 4;
constexpr int ImageHeightProperty = QTextFormat::UserProperty + 5;
constexpr int SegmentProperty = QTextFormat::UserProperty + 6;
constexpr int HeadingLevelProperty = QTextFormat::UserProperty + 7;
constexpr int MarkBoldProperty = QTextFormat::UserProperty + 8;
constexpr int MarkItalicProperty = QTextFormat::UserProperty + 9;
constexpr int MarkStrikeProperty = QTextFormat::UserProperty + 10;
constexpr int SoftBreakProperty = QTextFormat::UserProperty + 11;
constexpr int ListMarkerProperty = QTextFormat::UserProperty + 12;
constexpr int ListOrderedProperty = QTextFormat::UserProperty + 13;
constexpr int ListNumberProperty = QTextFormat::UserProperty + 14;
constexpr int ListDepthProperty = QTextFormat::UserProperty + 15;
constexpr int CodeLanguageProperty = QTextFormat::UserProperty + 16;
constexpr int ImageSourceProperty = QTextFormat::UserProperty + 17;
constexpr int ImageAltProperty = QTextFormat::UserProperty + 18;
constexpr int ImageTitleProperty = QTextFormat::UserProperty + 19;
constexpr int LinkTitleProperty = QTextFormat::UserProperty + 20;
constexpr int NodeProperty = QTextFormat::UserProperty + 21;
constexpr int RawProperty = QTextFormat::UserProperty + 22;
constexpr int QuoteDepthProperty = QTextFormat::UserProperty + 23;
constexpr int TableRowProperty = QTextFormat::UserProperty + 24;
constexpr int TableColumnProperty = QTextFormat::UserProperty + 25;
constexpr int FlattenProperty = QTextFormat::UserProperty + 26;
constexpr int NewListItemProperty = QTextFormat::UserProperty + 27;
constexpr int RawPreviewOwnerProperty = QTextFormat::UserProperty + 28;
constexpr int StructureChangedProperty = QTextFormat::UserProperty + 29;
constexpr int HeaderIsBodyProperty = QTextFormat::UserProperty + 30;
constexpr int CellHeaderProperty = QTextFormat::UserProperty + 33;
constexpr int CellScopeProperty = QTextFormat::UserProperty + 34;
constexpr int AuthoredCellLengthProperty = QTextFormat::UserProperty + 35;
constexpr int TaskCheckedProperty = QTextFormat::UserProperty + 36;
constexpr int ListLooseProperty = QTextFormat::UserProperty + 37;
constexpr int QuoteListInsetsProperty = QTextFormat::UserProperty + 38;
constexpr int LinkReferenceProperty = QTextFormat::UserProperty + 39;
constexpr int ImageReferenceProperty = QTextFormat::UserProperty + 40;
constexpr int ImageAltSourceProperty = QTextFormat::UserProperty + 41;
constexpr int ImageAltOriginalProperty = QTextFormat::UserProperty + 42;
constexpr int DisplayMutedProperty = QTextFormat::UserProperty + 43;
constexpr int ListDelimiterProperty = QTextFormat::UserProperty + 31;
constexpr int MissingImageProperty = QTextFormat::UserProperty + 32;
// A network image: shown as its alt text until it is downloaded.
constexpr int RemoteImageProperty = QTextFormat::UserProperty + 44;
constexpr int RawPreviewObjectType = QTextFormat::UserObject + 1;
constexpr int SafeInlineImageObjectType = QTextFormat::UserObject + 2;
constexpr int BlockImageObjectType = QTextFormat::UserObject + 3;
// `$...$` / `$$...$$`: one object character drawn by math_render. The TeX is
// the formula's content; the source is its authored Markdown, kept so an
// untouched formula saves byte-identical. Editing a formula clears the source.
constexpr int MathObjectType = QTextFormat::UserObject + 4;
constexpr int MathTexProperty = QTextFormat::UserProperty + 45;
constexpr int MathDisplayProperty = QTextFormat::UserProperty + 46;
constexpr int MathSourceProperty = QTextFormat::UserProperty + 47;
// Set on a display formula that is all of a top-level paragraph: only that one
// can scroll sideways, so only it stops shrinking at kMathMinDisplayScale.
// (+56 is reserved by QuoteNodeProperty in the callout PR.)
constexpr int MathScrollableProperty = QTextFormat::UserProperty + 57;
// YAML front matter (segment 0). Simple `key: value` lines are shown the way
// GitHub renders them, as a two-column key/value table edited in place; the
// cells hold the source text and save back through frontMatterMarkdown().
// Anything else is shown as its own muted source lines (a raw-source block).
constexpr int FrontMatterProperty = QTextFormat::UserProperty + 48;
// Per table cell: the authored pieces of its line that are not shown, so the
// line saves byte for byte: the delimiter lines, the `:` with its spacing, a
// quote pair around the value, and trailing blanks.
constexpr int FrontMatterOpenProperty = QTextFormat::UserProperty + 49;
constexpr int FrontMatterCloseProperty = QTextFormat::UserProperty + 50;
constexpr int FrontMatterSeparatorProperty = QTextFormat::UserProperty + 51;
constexpr int FrontMatterQuoteProperty = QTextFormat::UserProperty + 52;
constexpr int FrontMatterTrailProperty = QTextFormat::UserProperty + 53;
constexpr int FrontMatterKeyQuoteProperty = QTextFormat::UserProperty + 54;
// A wiki link run ([[note]]): its label (`note#heading`), what the shell
// resolves to decide whether the note exists. The link's reference keeps the
// authored inner text for saving.
constexpr int WikiLinkProperty = QTextFormat::UserProperty + 55;
// Every block inside a quote: the nodeId of its outermost quote. A quote's
// paragraphs, lists and code blocks each have their own node, so this is what
// tells one quote (and its first block) from the next.
constexpr int QuoteNodeProperty = QTextFormat::UserProperty + 56;
// Set by prepareExport() on a callout's first block once its hidden marker
// characters were blanked, so they leave no text in the PDF: kind * 1000 +
// marker length, and where the default title's name ends.
constexpr int ExportCalloutProperty = QTextFormat::UserProperty + 58;
constexpr int ExportCalloutNameEndProperty = QTextFormat::UserProperty + 59;
inline constexpr QLatin1StringView kWikiScheme("vellora-wikilink:");


// A callout is drawn as Obsidian draws it: a tinted, rounded box with an icon
// and a title in place of the [!TYPE] marker. The marker stays in the text and
// shows as typed while the caret is on its line, so it can be edited.
constexpr qreal kCalloutIcon = 16;
constexpr qreal kCalloutIconGap = 6;
constexpr qreal kCalloutPadding = 6;


class DocumentThemeHighlighter final : public QSyntaxHighlighter {
 public:
  explicit DocumentThemeHighlighter(QTextDocument* document) : QSyntaxHighlighter(document) {}
  // Whether a wiki link's note exists; unset, every link looks like one that does.
  std::function<bool(const QString& label)> wikiResolves;
  // The callout whose marker shows as typed: the first block whose first line holds the caret.
  QTextBlock revealedCallout;
 protected:
  void highlightBlock(const QString& text) override;
};

QJsonObject withDefaultAlignment(QJsonObject preview, const QString& align);
int calloutKind(const QString& text, int* markerLength = nullptr);
int quoteOwner(const QTextBlockFormat& format);
bool startsOutermostQuote(const QTextBlock& block);
int blockCalloutKind(const QTextBlock& block, int* markerLength = nullptr);
int calloutOf(const QTextBlock& block);

QString normalizeLineBreaks(QString text, QChar replacement, bool includeUnicodeSeparators = false);
bool isMathFormat(const QTextFormat& format);
QTextCursor charCursorAt(QTextDocument* document, int position);
QTextCharFormat charFormatAt(QTextDocument* document, int position);
QTextCursor mathCursorAt(QTextDocument* document, int position, QTextCharFormat* formatOut = nullptr);
QString mathMarkdown(const QTextFormat& format, bool inTable = false);
QTextCharFormat plainAfterMath(QTextCharFormat format);
void relaxFixedLineHeight(QTextBlockFormat& format);
void relaxFixedLineHeight(QTextCursor cursor);
qreal mathPixelSize(const QTextFormat& format);

void applyRunMarks(QTextCharFormat& format, const QJsonObject& run);
void clearObjectCharProperties(QTextCharFormat& format, bool clearInlineCode = false);
QTextCharFormat mathFormat(const QTextCharFormat& base, const QString& tex, bool display,
                           const QString& source, const QJsonObject& run = {});
QByteArray referenceFingerprint(const QString& text, const QTextCharFormat& format);
QByteArray referenceKey(const QJsonObject& reference, int nodeId);
bool replacesBlockStructure(const QTextCursor& cursor, const QString& replacement = QString());

int wikiAliasSplit(const QString& inner, int* after = nullptr);
QString wikiDisplay(const QString& inner);
QString wikiLabel(const QString& inner);
bool validWikiInner(const QString& inner);
void setWikiLinkFormat(QTextCharFormat& format, const QString& inner, qlonglong sourceId);
void clearLinkFormat(QTextCharFormat& format);
bool isWikiLinkFormat(const QTextCharFormat& format);
QString wikiInnerAsShown(const QVariantMap& reference, const QString& shown, bool inTable);

int headingFontSize(int level);
QSizeF fitImageSize(const QSize& natural, qreal maxWidth);
void paintStatusChip(QPainter& painter, const QRectF& bgRect, const QRectF& textRect, const QString& text,
                     const QFont& font, bool muted, int flags, bool clip);
QTextCharFormat bodyFormat();
QTextBlockFormat bodyBlock();
qreal chineseFirstLineIndent(const QString& text);
QSize readImageSize(const QByteArray& rawBytes, bool enforcePixelLimit = false);
QTextCharFormat listMarkerFormat();
QString listMarkerText(bool ordered, int number, int depth = 0, bool task = false, bool checked = false);
qreal listMarkerIndent(const QString& marker, bool task = false);
QString blockTextWithNewlines(const QTextBlock& block);
bool isFrontMatterBlock(const QTextBlock& block);
bool isFrontMatterCell(const QTextBlock& block);
bool plainYamlScalarSafe(const QString& text, bool isKey);
QString quoteYaml(QString text, const QString& quote);
QString formatYamlScalar(const QString& text, const QString& quote, bool isKey);
int contentStartPosition(const QTextDocument* document);
void clampToContent(QTextCursor& cursor, const QTextDocument* document);

struct WikiLinkSpan {
  int start = 0;
  int end = 0;
  QString shown;
  QTextCharFormat format;
  QVariant identity;
};
// Visits each contiguous wiki-link span in `block`; returning false stops early.
template <typename Fn>
bool forEachWikiLinkSpan(const QTextBlock& block, Fn&& visit) {
  for (auto it = block.begin(); !it.atEnd();) {
    const QTextFragment fragment = it.fragment();
    if (!fragment.isValid() || !isWikiLinkFormat(fragment.charFormat())) { ++it; continue; }
    WikiLinkSpan span;
    span.start = fragment.position();
    span.end = span.start + fragment.length();
    span.shown = fragment.text();
    span.format = fragment.charFormat();
    span.identity = span.format.property(LinkReferenceProperty);
    for (++it; !it.atEnd() && it.fragment().isValid() && isWikiLinkFormat(it.fragment().charFormat()) &&
               it.fragment().charFormat().property(LinkReferenceProperty) == span.identity; ++it) {
      span.end = it.fragment().position() + it.fragment().length();
      span.shown += it.fragment().text();
    }
    if (!visit(span)) return false;
  }
  return true;
}

template <typename Fn>
bool forEachPlanChild(const QJsonObject& node, Fn&& visit) {
  for (const auto& child : node.value(QStringLiteral("blocks")).toArray())
    if (!visit(child.toObject())) return false;
  for (const auto& item : node.value(QStringLiteral("items")).toArray())
    for (const auto& child : item.toArray())
      if (!visit(child.toObject())) return false;
  return true;
}


}  // namespace docview
