#include "document_view.h"
#include "motion.h"
#include "image_decode.h"
#include "remote_images.h"
#include "document_accessibility.h"
#include "math_render.h"

#include <cmath>
#include <memory>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QAccessible>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <cstring>
#include <utility>
#include <QMimeData>
#include <QTextDocumentFragment>
#include <QInputMethodEvent>
#include <QInputMethod>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QImageReader>
#include <QUrl>
#include <QJsonDocument>
#include <QToolTip>
#include <QCryptographicHash>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QFrame>
#include <QFocusEvent>
#include <QPalette>
#include <QScrollBar>
#include <QStyleHints>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextTable>
#include <QWheelEvent>
#include <QTextTableCell>
#include <QRegularExpression>
#include <QPropertyAnimation>
#include <QMenu>
#include <QContextMenuEvent>
#include <QSyntaxHighlighter>
#include <QSvgRenderer>
#include <QTimer>
#include "code_highlight.h"
#include <QtMath>

#include <algorithm>
#include <limits>
#include <type_traits>

#include "bridge.h"
#include "hairline.h"
#include "shortcuts.h"
#include "theme.h"
#include "ui_text.h"

namespace {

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
QString normalizedImagePath(QString path) {
  return QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
}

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
const QString kWikiScheme = QStringLiteral("vellora-wikilink:");

// GitHub alerts ("callouts"): a quote whose first line is [!NOTE], [!TIP],
// [!IMPORTANT], [!WARNING] or [!CAUTION], any case, with Obsidian's optional
// +/- fold mark. The marker stays ordinary text in the document, so it saves
// as written; only its look and the quote rule's colour change.
// Returns the kind (1 to 5 in that order, 0 for none) and the marker's length.
int calloutKind(const QString& text, int* markerLength = nullptr) {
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
int blockCalloutKind(const QTextBlock& block, int* markerLength = nullptr) {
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

// A callout is drawn as Obsidian draws it: a tinted, rounded box with an icon
// and a title in place of the [!TYPE] marker. The marker stays in the text and
// shows as typed while the caret is on its line, so it can be edited.
constexpr qreal kCalloutIcon = 16;
constexpr qreal kCalloutIconGap = 6;
constexpr qreal kCalloutPadding = 6;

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
        "stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">%2</svg>")
        .arg(colour.name(), QString::fromLatin1(kPaths[kind - 1]));
    renderer = std::make_shared<QSvgRenderer>(svg.toUtf8());
  }
  renderer->render(&painter, rect);
}

// A formula wider than its room shrinks to fit. A scrollable display formula
// (MathScrollableProperty) stops shrinking at kMathMinDisplayScale and scrolls
// sideways instead (#48), so a very long one stays readable; every other
// formula (inline, or in a quote, list or table) keeps fitting its room.
constexpr qreal kMathMinDisplayScale = 0.75;
qreal mathScale(qreal full, qreal available, bool scrollable) {
  if (full <= available || full <= 0) return 1.0;
  const qreal fit = available / full;
  return scrollable ? qMax(fit, kMathMinDisplayScale) : fit;
}

class DocumentThemeHighlighter final : public QSyntaxHighlighter {
 public:
  explicit DocumentThemeHighlighter(QTextDocument* document) : QSyntaxHighlighter(document) {}
  // Whether a wiki link's note exists; unset, every link looks like one that does.
  std::function<bool(const QString& label)> wikiResolves;
  // The callout whose marker shows as typed: the first block whose first line holds the caret.
  QTextBlock revealedCallout;
 protected:
  void highlightBlock(const QString& text) override {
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
};

// A `$` in edited text is written as kPendingDollar first; resolveDollars()
// then escapes only those that could pair into `$...$` math, so ordinary
// prices ("$5 and $10") stay as written.
constexpr QChar kPendingDollar(0xE0FF);

QString escapedText(const QString& text, bool pendingDollars = false) {
  QString out;
  for (QChar c : text) {
    if (c == QLatin1Char('$') && pendingDollars) { out += kPendingDollar; continue; }
    if (c == '&') out += QStringLiteral("&amp;");
    else if (c == '<') out += QStringLiteral("&lt;");
    else if (c == '>') out += QStringLiteral("&gt;");
    else {
      if (QStringLiteral("\\`*_[]~$").contains(c)) out += QLatin1Char('\\');
      out += c;
    }
  }
  return out;
}

bool isMathFormat(const QTextFormat& format) {
  return format.objectType() == MathObjectType || format.hasProperty(MathTexProperty);
}

// A formula's Markdown. The authored spelling is reused while it is intact and
// fits on one line; a table cell always gets `$tex$`, whose pipes the table
// writer escapes itself.
QString mathMarkdown(const QTextFormat& format, bool inTable = false) {
  const QString source = format.stringProperty(MathSourceProperty);
  if (!inTable && !source.isEmpty() && !source.contains(QLatin1Char('\n')) && !source.contains(QLatin1Char('\r')))
    return source;
  QString tex = format.stringProperty(MathTexProperty).trimmed();
  tex.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
  tex.replace(QLatin1Char('\r'), QLatin1Char(' '));
  tex.replace(QLatin1Char('\n'), QLatin1Char(' '));
  const QString fence = format.boolProperty(MathDisplayProperty) ? QStringLiteral("$$") : QStringLiteral("$");
  return fence + tex + fence;
}

// A paragraph that is one display formula keeps its own lines: `$$`, the TeX,
// `$$`, never the paragraph line escaping (a TeX line may start with `-`).
QString displayMathMarkdown(const QTextFormat& format) {
  const QString source = format.stringProperty(MathSourceProperty);
  if (!source.isEmpty()) return source;
  return QStringLiteral("$$\n") + format.stringProperty(MathTexProperty).trimmed() + QStringLiteral("\n$$");
}

// The format text typed next to a formula gets: its marks, not the formula.
QTextCharFormat plainAfterMath(QTextCharFormat format) {
  format.clearProperty(QTextFormat::ObjectType);
  for (int property : {MathTexProperty, MathDisplayProperty, MathSourceProperty, MathScrollableProperty})
    format.clearProperty(property);
  format.setVerticalAlignment(QTextCharFormat::AlignNormal);
  return format;
}

// A formula can be taller than a fixed line: let its line grow instead of
// drawing over the line above (as inline images do).
void letLineFitMath(QTextCursor cursor) {
  auto block = cursor.blockFormat();
  if (block.lineHeightType() != QTextBlockFormat::FixedHeight) return;
  block.setLineHeight(block.lineHeight(), QTextBlockFormat::MinimumHeight);
  cursor.setBlockFormat(block);
}

qreal mathPixelSize(const QTextFormat& format) {
  const QFont font = format.toCharFormat().font();
  const qreal pixels = font.pixelSize() > 0 ? font.pixelSize() : font.pointSizeF() * 96.0 / 72.0;
  return qRound(qMax<qreal>(8, pixels) * 1.1 * 4) / 4.0;
}

// Mirrors pulldown-cmark: `$` opens math before a non-space character and
// closes it after one. Next to a formula every such `$` is escaped.
QString resolveDollars(QString text, bool besideMath) {
  QVector<int> pending;
  for (int i = 0; i < text.size(); ++i) if (text.at(i) == kPendingDollar) pending.append(i);
  if (pending.isEmpty()) return text;
  const auto opener = [&](int i) { return i + 1 < text.size() && !text.at(i + 1).isSpace(); };
  const auto closer = [&](int i) { return i > 0 && !text.at(i - 1).isSpace(); };
  QVector<bool> escape(pending.size(), false);
  for (int k = 0; k < pending.size(); ++k) {
    const int at = pending.at(k);
    bool pairs = besideMath && (opener(at) || closer(at));
    for (int j = k + 1; !pairs && j < pending.size(); ++j) pairs = opener(at) && closer(pending.at(j));
    for (int j = 0; !pairs && j < k; ++j) pairs = closer(at) && opener(pending.at(j));
    escape[k] = pairs;
  }
  for (int k = pending.size() - 1; k >= 0; --k)
    text.replace(pending.at(k), 1, escape.at(k) ? QStringLiteral("\\$") : QStringLiteral("$"));
  return text;
}

QString paragraphMarkdown(QString text) {
  if (text.isEmpty()) return QStringLiteral("&nbsp;");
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
bool replacesBlockStructure(const QTextCursor& cursor, const QString& replacement = QString()) {
  if (replacement.contains(QLatin1Char('\n')) || replacement.contains(QLatin1Char('\r')) ||
      replacement.contains(QChar::ParagraphSeparator)) return true;
  if (!cursor.hasSelection()) return false;
  if (cursor.document()->findBlock(cursor.selectionStart()) != cursor.document()->findBlock(cursor.selectionEnd())) return true;
  for (int position = cursor.selectionStart(); position < cursor.selectionEnd(); ++position) {
    QTextCursor probe(cursor.document()); probe.setPosition(position);
    probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    if (probe.charFormat().boolProperty(ListMarkerProperty)) return true;
  }
  return false;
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
// A wiki link's inner text, its target (`note#heading`) and what it shows:
// the alias after the first `|` (`\\|` in a table cell), else the target.
// Mirrors md/src/wikilink.rs.
int wikiAliasSplit(const QString& inner, int* after = nullptr) {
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
// The inner text with its note part replaced, spacing, #heading and |alias kept.
QString wikiRetarget(const QString& inner, const QString& note) {
  const int aliasAt = wikiAliasSplit(inner);
  const int targetEnd = aliasAt >= 0 ? aliasAt : int(inner.size());
  int noteEnd = inner.left(targetEnd).indexOf(QLatin1Char('#'));
  if (noteEnd < 0) noteEnd = targetEnd;
  const QString part = inner.left(noteEnd);
  int lead = 0;
  while (lead < part.size() && part.at(lead).isSpace()) ++lead;
  int tail = part.size();
  while (tail > lead && part.at(tail - 1).isSpace()) --tail;
  return part.left(lead) + note + part.mid(tail) + inner.mid(noteEnd);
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

int headingFontSize(int level) {
  return level == 1 ? 30 : level == 2 ? 24 : level == 3 ? 20 : level == 4 ? 18 : 16;
}

Qt::Alignment parseAlignment(const QString& align, Qt::Alignment fallback = Qt::Alignment()) {
  if (align == QStringLiteral("center")) return Qt::AlignHCenter;
  if (align == QStringLiteral("right")) return Qt::AlignRight;
  return fallback;
}

QSizeF fitImageSize(const QSize& natural, qreal maxWidth) {
  const qreal w = qMin<qreal>(natural.width(), maxWidth);
  return QSizeF(w, natural.height() * w / natural.width());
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

qreal codeNaturalWidth(const QTextBlock& block) {
  qreal natural = 0;
  if (QTextLayout* layout = block.layout()) {
    for (int i = 0; i < layout->lineCount(); ++i)
      natural = qMax(natural, layout->lineAt(i).naturalTextWidth() + 32);
  }
  return natural;
}

QString inlineLinkMarkdown(const QString& label, const QString& href, const QString& title, bool isImage = false) {
  return (isImage ? QStringLiteral("![") : QStringLiteral("[")) + label + QStringLiteral("](") +
         destination(href) + titleSuffix(title) + QLatin1Char(')');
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
  format.setLineHeight(theme::scaled(28), QTextBlockFormat::FixedHeight);
  format.setTopMargin(16);
  // CSS margins collapse: a 16px top margin already supplies the gap, so the
  // bottom margin is dropped instead of adding 32px between every paragraph.
  format.setBottomMargin(0);
  format.setProperty(RoleProperty, RoleBody);
  return format;
}

QTextBlockFormat changedBodyBlock(const QTextBlock& source, int segment) {
  QTextBlockFormat format = bodyBlock();
  format.setProperty(NodeProperty, source.blockFormat().intProperty(NodeProperty));
  format.setProperty(SegmentProperty, segment);
  format.setProperty(StructureChangedProperty, true);
  return format;
}

qreal chineseFirstLineIndent(const QString& text) {
  // A presentation preference, never characters inserted into Markdown. Any
  // authored visible leading whitespace already supplies its own indentation.
  if (text.isEmpty() || text.front().isSpace()) return 0;
  bool chinese = false;
  for (const QChar ch : text) if (ch.script() == QChar::Script_Han) { chinese = true; break; }
  return chinese ? QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(QString(2, QChar(0x3000))) : 0;
}

QSize readImageSize(const QByteArray& rawBytes, bool enforcePixelLimit = false) {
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

QString blockTextWithNewlines(const QTextBlock& block) {
  return block.text().replace(QChar::LineSeparator, QLatin1Char('\n'));
}

bool isFrontMatterBlock(const QTextBlock& block) {
  return block.isValid() && block.blockFormat().boolProperty(FrontMatterProperty);
}

bool isFrontMatterCell(const QTextBlock& block) {
  return isFrontMatterBlock(block) && block.blockFormat().hasProperty(TableRowProperty);
}

// One front matter line split into what the key/value table shows (key and
// value) and what it keeps aside (separator, quotes, trailing blanks).
struct FrontMatterLine {
  QString keyQuote, key, separator, quote, value, trail;
};

// YAML starts a plain scalar with `-`, `?` or `:` only when a non-blank
// follows; every other indicator needs quotes.
bool plainYamlStartSafe(const QString& text) {
  const QChar first = text.at(0);
  if (QStringLiteral("#[]{},&*!|>'\"%@`").contains(first)) return false;
  if (QStringLiteral("-?:").contains(first))
    return text.size() > 1 && text.at(1) != QLatin1Char(' ') && text.at(1) != QLatin1Char('\t');
  return true;
}

// Plain text that reads back as itself after `key: `: no comment, no nested
// mapping, no indicator up front and no blanks YAML would strip.
bool plainYamlValueSafe(const QString& text) {
  if (text.isEmpty()) return true;
  if (text.front().isSpace() || text.back().isSpace() || !plainYamlStartSafe(text)) return false;
  return !text.contains(QStringLiteral(": ")) && !text.contains(QStringLiteral(":\t")) &&
         !text.endsWith(QLatin1Char(':')) && !text.contains(QStringLiteral(" #")) &&
         !text.contains(QStringLiteral("\t#"));
}

// A key written without quotes: not empty, no blanks at either end, no `:`
// that would end it early, no comment and no indicator up front.
bool plainYamlKeySafe(const QString& key) {
  return !key.isEmpty() && !key.front().isSpace() && !key.back().isSpace() &&
         !QStringLiteral("#-[]{}?:,&*!|>'\"%@`").contains(key.front()) &&
         !key.contains(QStringLiteral(": ")) && !key.contains(QStringLiteral(":\t")) &&
         !key.endsWith(QLatin1Char(':')) && !key.contains(QStringLiteral(" #")) &&
         !key.contains(QStringLiteral("\t#"));
}

// Reads the quoted YAML scalar whose opening quote is text[from]. Only the
// escapes quoteYaml() writes are accepted: \" and \\ in double quotes, '' in
// single quotes. Returns the index after the closing quote, or -1.
int readQuotedYaml(const QString& text, int from, QString& out) {
  const QChar quote = text.at(from);
  out.clear();
  for (int i = from + 1; i < text.size(); ++i) {
    const QChar c = text.at(i);
    if (quote == QLatin1Char('"') && c == QLatin1Char('\\')) {
      if (i + 1 >= text.size() || (text.at(i + 1) != QLatin1Char('"') && text.at(i + 1) != QLatin1Char('\\'))) return -1;
      out += text.at(++i);
    } else if (c == quote) {
      if (quote == QLatin1Char('\'') && i + 1 < text.size() && text.at(i + 1) == quote) {
        out += quote;
        ++i;
        continue;
      }
      return i + 1;
    } else {
      out += c;
    }
  }
  return -1;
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

// A front matter cell holds one YAML line: line breaks become spaces.
QString singleYamlLine(QString text) {
  text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
  for (const QChar breakChar : {QChar(u'\r'), QChar(u'\n'), QChar(QChar::LineSeparator), QChar(QChar::ParagraphSeparator)})
    text.replace(breakChar, QLatin1Char(' '));
  return text;
}

// Only a plain one-line `key: value` mapping entry becomes a table row: its
// key and value are plain text frontMatterMarkdown() writes back unchanged,
// or quoted with only the escapes it writes. Block scalars, flow collections,
// lists, nesting, anchors, tags, comments and blank lines return false, and
// the whole front matter stays as source lines.
bool parseFrontMatterLine(const QString& line, const QString& next, FrontMatterLine& out) {
  int end = line.size();
  while (end > 0 && (line.at(end - 1) == QLatin1Char(' ') || line.at(end - 1) == QLatin1Char('\t'))) --end;
  const QString body = line.left(end);
  out.trail = line.mid(end);
  out.keyQuote.clear();
  if (body.isEmpty() || body.at(0).isSpace()) return false;
  int colon = -1;
  if (body.at(0) == QLatin1Char('"') || body.at(0) == QLatin1Char('\'')) {
    colon = readQuotedYaml(body, 0, out.key);
    if (colon < 0 || colon >= body.size() || body.at(colon) != QLatin1Char(':') ||
        (colon + 1 < body.size() && body.at(colon + 1) != QLatin1Char(' ') && body.at(colon + 1) != QLatin1Char('\t')))
      return false;
    out.keyQuote = body.at(0);
  } else {
    for (int i = 0; i < body.size(); ++i) {
      if (body.at(i) != QLatin1Char(':')) continue;
      if (i + 1 == body.size() || body.at(i + 1) == QLatin1Char(' ') || body.at(i + 1) == QLatin1Char('\t')) { colon = i; break; }
    }
    if (colon <= 0) return false;
    out.key = body.left(colon);
    if (!plainYamlKeySafe(out.key)) return false;
  }
  int value = colon + 1;
  while (value < body.size() && (body.at(value) == QLatin1Char(' ') || body.at(value) == QLatin1Char('\t'))) ++value;
  out.separator = body.mid(colon, value - colon);
  out.value = body.mid(value);
  out.quote.clear();
  if (out.value.isEmpty()) {
    // `key:` followed by an indented block or a list is a nested value.
    return next.isEmpty() || !(next.at(0).isSpace() || next.startsWith(QLatin1Char('-')));
  }
  const QChar first = out.value.at(0);
  if (first == QLatin1Char('\'') || first == QLatin1Char('"')) {
    QString inner;
    if (readQuotedYaml(out.value, 0, inner) != out.value.size()) return false;
    out.quote = first;
    out.value = inner;
    return true;
  }
  return plainYamlValueSafe(out.value);
}

// The key column fits the longest bold key plus the cells' 10px padding each
// side, at least 96px, and at most 40% of the reading column (half of a very
// narrow one), so the value column always keeps room.
qreal frontMatterKeyWidth(const QStringList& keys, qreal contentWidth) {
  const QFontMetricsF boldMetrics(theme::bodyFont(kBody, QFont::Bold));
  qreal keyWidth = 96.0;
  for (const QString& key : keys) keyWidth = qMax(keyWidth, std::ceil(boldMetrics.horizontalAdvance(key)) + 1 + 20);
  const qreal cap = qMax(qMin<qreal>(96.0, contentWidth * 0.5), contentWidth * 0.4);
  return qMax<qreal>(0, qMin(keyWidth, cap));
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

// A block image is a painted placeholder only while it is the sole content.
// Once edited, promote a surviving image to a real inline object, or restore a
// normal paragraph after its removal. Call inside the user's undo transaction.
void normalizeBlockImage(QTextCursor& cursor, bool forceInline = false) {
  const QTextBlock block = cursor.block();
  const auto previous = block.blockFormat();
  if (previous.intProperty(RoleProperty) != RoleImage) return;
  bool hasImage = false, hasText = false;
  for (auto it=block.begin();!it.atEnd();++it) {
    const auto fragment=it.fragment();
    if(fragment.charFormat().hasProperty(ImageSourceProperty)) hasImage=true;
    else if(!fragment.text().isEmpty()) hasText=true;
  }
  if(hasImage && !hasText && !forceInline) return;
  struct ImageFragment { int position; int length; QTextCharFormat format; };
  QVector<ImageFragment> images;
  for(auto it=block.begin();!it.atEnd();++it) {
    const auto fragment=it.fragment();
    if(fragment.charFormat().hasProperty(ImageSourceProperty)) images.append({fragment.position(),fragment.length(),fragment.charFormat()});
  }
  for(int i=images.size()-1;i>=0;--i) {
    const auto& image=images.at(i); auto format=image.format;
    format.setFont(theme::bodyFont(kBody));
    format.clearProperty(QTextFormat::ForegroundBrush);
    format.setObjectType(SafeInlineImageObjectType);
    format.setProperty(ImagePathProperty,previous.stringProperty(ImagePathProperty));
    format.setProperty(ImageHeightProperty, previous.doubleProperty(ImageHeightProperty));
    format.setProperty(ImageWidthProperty, previous.doubleProperty(ImageWidthProperty));
    QTextCursor replacement(block);replacement.setPosition(image.position);replacement.setPosition(image.position+image.length,QTextCursor::KeepAnchor);
    replacement.insertText(QString(QChar::ObjectReplacementCharacter),format);
  }
  auto format=previous;
  format.setProperty(RoleProperty,RoleBody);
  format.clearProperty(ImagePathProperty);format.clearProperty(ImageWidthProperty);format.clearProperty(ImageHeightProperty);
  format.setLineHeight(theme::scaled(28),hasImage ? QTextBlockFormat::MinimumHeight : QTextBlockFormat::FixedHeight);
  QTextCursor change(block);change.setBlockFormat(format);
}

QString missingImageLabel(const QTextFormat& format) {
  const QString src = format.stringProperty(ImageSourceProperty);
  if (format.boolProperty(RemoteImageProperty)) {
    const QString alt = format.stringProperty(ImageAltProperty);
    return alt.isEmpty() ? src : alt;
  }
  return ui::tr("图片缺失：%1").arg(src);
}

QString runText(const QJsonArray& runs) {
  QString text;
  for (const QJsonValue& value : runs) {
    text += value.toObject().value("text").toString();
  }
  return text;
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
      const bool remote = format.boolProperty(RemoteImageProperty);
      painter->save(); painter->setClipRect(rect, Qt::IntersectClip);
      painter->setRenderHint(QPainter::Antialiasing, true);
      painter->setPen(Qt::NoPen); painter->setBrush(remote ? theme::codeBg() : theme::dangerBg());
      painter->drawRoundedRect(rect, kRadiusContent, kRadiusContent);
      painter->setFont(theme::bodyFont(13)); painter->setPen(remote ? theme::muted() : theme::danger());
      painter->drawText(rect.adjusted(8, 4, -8, -4), Qt::AlignVCenter | Qt::TextSingleLine,
                        missingImageLabel(format));
      painter->restore(); return;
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
  const int available = qMin(theme::documentMaxWidth(), viewport()->width());
  const int padding = width() < 760 ? 20 : theme::documentPaddingInline();
  return qMax(160, available - padding * 2);
}

int DocumentView::contentLeft() const {
  if (previewMode_) return 0;
  const int padding = width() < 760 ? 20 : theme::documentPaddingInline();
  return qMax(padding, (viewport()->width() - contentWidth()) / 2);
}

QPointF DocumentView::toDocument(const QPoint& viewportPosition) const {
  return QPointF(viewportPosition.x() - contentLeft(),
                 viewportPosition.y() + verticalScrollBar()->value() - topPadding());
}

void DocumentView::clearImageCaches() {
  imageCache_.clear();
  animationCache_.clear();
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

void DocumentView::setEmptyState() {
  if (mathEditor_) { mathEditorPosition_ = -1; commitMathEditor(false); }
  wikiRefreshPending_ = false;
  stopHeadingScroll();
  resetCodeCopyFeedback();
  // Closing a document is a lifecycle boundary, not an editing operation.
  // Release its model and working storage rather than retaining a hidden draft.
  building_=true;empty_=true;errorMessage_.clear();
  setAccessibleName(ui::tr("打开"));
  setAccessibleDescription(ui::tr("未打开文件。请选择 .md 或 .markdown 文件。"));
  clearImageCaches();
  clearRawSurfaces();
  releaseLayoutVectors();
  originalReferenceFingerprints_.clear();
  modelTree_=QJsonArray();baselineSegments_.clear();segmentModels_.clear();nodeBlocks_.clear();segmentBlocks_.clear();blockRectCache_.clear();horizontalOffsets_.clear();editableSegments_.clear();dirtySegments_.clear();
  documentPath_.clear();previewContext_.clear();query_.clear();preedit_.clear();matchCount_=0;activeMatch_=-1;copiedNode_=-1;draggingRegion_=-1;dragging_=false;typingContinuation_=false;
  pendingGeometryBlock_=QTextBlock();fullGeometryPending_=false;cachedDocumentHeight_=0;
  document_->setUndoRedoEnabled(false);document_->clear();document_->setUndoRedoEnabled(true);cursor_=QTextCursor(document_);
  building_=false;updateScrollRange();viewport()->update();
}

void DocumentView::setErrorState(const QString& message) {
  if (mathEditor_) { mathEditorPosition_ = -1; commitMathEditor(false); }
  setEmptyState();errorMessage_=message;setAccessibleName(ui::tr("重新选择"));setAccessibleDescription(ui::tr("打开失败。")+message);viewport()->update();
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

void DocumentView::setPlan(QJsonObject plan, const QString& documentPath) {
  if (mathEditor_) { mathEditorPosition_ = -1; commitMathEditor(false); }
  clearPreeditLayout(); preedit_.clear();
  wikiRefreshPending_ = false;
  stopHeadingScroll();
  resetCodeCopyFeedback();
  errorMessage_.clear();
  // Follows Settings > Text size; blocks set their own fonts from the same scale.
  document_->setDefaultFont(theme::bodyFont(kBody));
  setAccessibleName(ui::tr("文档编辑器"));setAccessibleDescription(QString());
  clearImageCaches();
  if(normalizedImagePath(documentPath_)!=normalizedImagePath(documentPath)) {
    // A different file owns a different working set. Keep same-file reparses
    // reusable, but do not carry the previous file's peak vector capacities.
    releaseLayoutVectors();
    matchCount_=0;activeMatch_=-1;
  }
  documentPath_ = documentPath;
  previewContext_.clear();
  {
    const QJsonArray planBlocks = plan.value("blocks").toArray();
    bool hasRawBlock = false;
    for (const auto& block : planBlocks) {
      if (block.toObject().value("type").toString() == QStringLiteral("raw")) {
        hasRawBlock = true;
        break;
      }
    }
    if (hasRawBlock) {
      for (const auto& block : planBlocks) previewContext_ += block.toObject().value("source").toString();
    }
  }
  typingContinuation_ = false;
  calloutSyncPending_ = false;
  revealedCallout_ = QTextBlock();
  if (highlighter_) static_cast<DocumentThemeHighlighter*>(highlighter_)->revealedCallout = QTextBlock();
  cachedDocumentHeight_=-1; pendingGeometryBlock_=QTextBlock(); fullGeometryPending_=false;
  horizontalOffsets_.clear();
  horizontalRegions_.clear();
  empty_ = false;
  building_ = true;
  editableSegments_.clear();
  dirtySegments_.clear();
  baselineSegments_.clear(); segmentModels_.clear();
  document_->setLayoutEnabled(false);
  document_->setUndoRedoEnabled(false);
  buildDocument(plan);
  // A printed page has no horizontal scroll: code wraps instead.
  if (exportWidth_ > 0) {
    for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
      QTextBlockFormat format = block.blockFormat();
      if (format.intProperty(RoleProperty) != RoleCode || !format.nonBreakableLines()) continue;
      format.setNonBreakableLines(false);
      QTextCursor(block).setBlockFormat(format);
    }
  }
  // Everything below reads the document and the slimmed modelTree_. Dropping
  // this reference (the last one when the caller moved it in) frees the parsed
  // plan before layout allocates, which lowers the peak for large files.
  plan = QJsonObject();
  originalReferenceFingerprints_.clear();
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment(); if (!fragment.isValid()) continue;
      const auto format = fragment.charFormat();
      const auto reference = QJsonObject::fromVariantMap(format.property(LinkReferenceProperty).toMap());
      if (format.isAnchor() && !reference.isEmpty() && !format.boolProperty(ListMarkerProperty))
        originalReferenceFingerprints_[referenceKey(reference, block.blockFormat().intProperty(NodeProperty))] += referenceFingerprint(fragment.text(), format);
    }
  }
  for (auto& fingerprint : originalReferenceFingerprints_)
    fingerprint = QCryptographicHash::hash(fingerprint, QCryptographicHash::Sha256);
  snapshotBlocks();
  for (const auto& value : modelTree_) {
    const auto node = value.toObject();
    const int segment = node.value("segment").toInt(-1);
    segmentModels_.insert(segment, node);
    if (segment >= 0) baselineSegments_.insert(segment, serializeSegment(segment));
  }
  document_->setTextWidth(contentWidth());
  if (highlighter_) highlighter_->rehighlight();
  document_->setUndoRedoEnabled(true);
  document_->setLayoutEnabled(true);
  document_->clearUndoRedoStacks();
  building_ = false;
  cursor_ = QTextCursor(document_);
  cursor_.movePosition(QTextCursor::NextBlock);
  if (!cursor_.blockFormat().hasProperty(SegmentProperty)) {
    // A document opening with its front matter table starts in the first cell.
    QTextBlock next = cursor_.block().next();
    while (next.isValid() && !next.blockFormat().hasProperty(SegmentProperty)) next = next.next();
    if (isFrontMatterCell(next)) cursor_ = QTextCursor(next);
  }
  relayout();
  verticalScrollBar()->setValue(0);
  if (!query_.isEmpty()) applySearchHighlight(query_);
}

namespace {

template <typename Fn>
QJsonArray mapPlanNodes(const QJsonArray& input, Fn&& transform, bool fillEmptyListItems = false) {
  QJsonArray result;
  for (const auto& value : input) {
    QJsonObject node = value.toObject();
    transform(node);
    if (node.contains(QStringLiteral("blocks"))) {
      node.insert(QStringLiteral("blocks"),
                  mapPlanNodes(node.value(QStringLiteral("blocks")).toArray(), transform, fillEmptyListItems));
    }
    if (node.contains(QStringLiteral("items"))) {
      QJsonArray items;
      for (const auto& item : node.value(QStringLiteral("items")).toArray()) {
        QJsonArray children = item.toArray();
        if (fillEmptyListItems && children.isEmpty()) {
          children.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                      {QStringLiteral("runs"), QJsonArray()}});
        }
        items.append(mapPlanNodes(children, transform, fillEmptyListItems));
      }
      node.insert(QStringLiteral("items"), items);
    }
    result.append(node);
  }
  return result;
}

template <typename Fn>
bool anyPlanNode(const QJsonObject& node, Fn&& predicate) {
  if (predicate(node)) return true;
  for (const auto& child : node.value(QStringLiteral("blocks")).toArray())
    if (anyPlanNode(child.toObject(), predicate)) return true;
  for (const auto& item : node.value(QStringLiteral("items")).toArray())
    for (const auto& child : item.toArray())
      if (anyPlanNode(child.toObject(), predicate)) return true;
  return false;
}

template <typename Fn>
void walkPlanNodes(const QJsonArray& nodes, Fn&& visitor) {
  for (const auto& value : nodes) {
    const QJsonObject node = value.toObject();
    visitor(node);
    walkPlanNodes(node.value(QStringLiteral("blocks")).toArray(), visitor);
    for (const auto& item : node.value(QStringLiteral("items")).toArray())
      walkPlanNodes(item.toArray(), visitor);
  }
}

QJsonArray annotatePlanNodes(const QJsonArray& input, int& nextNode) {
  return mapPlanNodes(input, [&nextNode](QJsonObject& node) { node.insert(QStringLiteral("nodeId"), nextNode++); }, true);
}

// After the document is built, modelTree_ is only read for structure: segment
// and node ids, the retained segment `source`, list numbering, nesting, table
// column alignment and the original text of hidden raw HTML.
QJsonArray slimBuiltModel(const QJsonArray& input) {
  static const QLatin1StringView renderOnly[] = {
      QLatin1StringView("runs"), QLatin1StringView("header"), QLatin1StringView("rows"),
      QLatin1StringView("cellHeaders"), QLatin1StringView("spans"), QLatin1StringView("preview")};
  return mapPlanNodes(input, [](QJsonObject& node) {
    for (const auto key : renderOnly) node.remove(key);
    if (node.value(QStringLiteral("type")).toString() == QStringLiteral("code")) node.remove(QStringLiteral("text"));
  });
}

struct TableCellSpan {
  int row = 0;
  int column = 0;
  int rows = 1;
  int columns = 1;
};

bool tableSpansExceedLimits(const QJsonArray& spanRows, int bodyRowCount) {
  if (!spanRows.isEmpty() && bodyRowCount > 255) return true;
  qint64 spanCells = 0;
  for (const auto& spanRow : spanRows) {
    for (const auto& value : spanRow.toArray()) {
      const auto span = value.toObject();
      const int width = qMax(1, span.value(QStringLiteral("colspan")).toInt(1));
      const int height = qMax(1, span.value(QStringLiteral("rowspan")).toInt(1));
      spanCells += qint64(width) * height;
      if (width > 256 || height > 256 || spanCells > 10000) return true;
    }
  }
  return false;
}

void expandTableSpanGrid(const QJsonArray& spanRows, const QJsonArray& headerRows,
                         QJsonArray& header, QJsonArray& rows, QVector<TableCellSpan>& spans,
                         QHash<QPair<int, int>, QJsonObject>& cellHeaders) {
  QJsonArray original;
  original.append(header);
  for (const auto& row : rows) original.append(row);

  QVector<QVector<QJsonArray>> grid;
  QSet<QPair<int, int>> occupied;
  int columnCount = 0;
  for (int row = 0; row < original.size() && row < 256; ++row) {
    const QJsonArray cells = original.at(row).toArray();
    const QJsonArray sizes = row < spanRows.size() ? spanRows.at(row).toArray() : QJsonArray();
    const QJsonArray headers =
        row < headerRows.size() ? headerRows.at(row).toArray() : QJsonArray();
    int column = 0;
    for (int cell = 0; cell < cells.size() && column < 256; ++cell) {
      while (occupied.contains({row, column}) && column < 256) ++column;
      if (column >= 256) break;
      const QJsonObject size = cell < sizes.size() ? sizes.at(cell).toObject() : QJsonObject();
      const int height = qBound(1, size.value(QStringLiteral("rowspan")).toInt(1), 256 - row);
      const int width =
          qBound(1, size.value(QStringLiteral("colspan")).toInt(1), qMax(1, 256 - column));
      if (qint64(row + height) * (column + width) > 10000) break;
      if (grid.size() < row + height) grid.resize(row + height);
      for (int r = row; r < row + height; ++r) {
        if (grid[r].size() < column + width) grid[r].resize(column + width);
        for (int c = column; c < column + width; ++c) occupied.insert({r, c});
      }
      grid[row][column] = cells.at(cell).toArray();
      if (cell < headers.size()) cellHeaders.insert({row, column}, headers.at(cell).toObject());
      spans.append({row, column, height, width});
      column += width;
      columnCount = qMax(columnCount, column);
    }
  }
  rows = QJsonArray();
  for (int row = 0; row < grid.size(); ++row) {
    QJsonArray cells;
    for (int col = 0; col < columnCount; ++col) {
      cells.append(col < grid[row].size() ? grid[row][col] : QJsonArray());
    }
    if (row == 0) {
      header = cells;
    } else {
      rows.append(cells);
    }
  }
}

void insertInvisibleAnchorText(QTextCursor& target) {
  QTextCharFormat invisible;
  invisible.setFont(theme::bodyFont(1));
  invisible.setForeground(Qt::transparent);
  target.insertText(QString(QChar(0x200B)), invisible);
}

}  // namespace

struct DocumentView::BuildContext {
  DocumentView& view;
  QTextCursor cursor;
  int currentNode = -1;
  int quoteDepth = 0;
  // Inside a footnote definition (Export as PDF): no first-line indent.
  bool inFootnote = false;
  int quoteNode = -1;  // the outermost quote's nodeId while inside one
  bool inCallout = false;  // true while building an outermost callout quote
  QVariantList quoteListInsets;
  int currentListDepth = -1;
  bool firstContent = true;
  int hiddenInsertionNode = -1;
  int hiddenInsertionSegment = -1;
  qreal pendingInnerBottomPadding = 0;

  explicit BuildContext(DocumentView& owner) : view(owner), cursor(owner.document_) {}

  static void insertSpacerBlock(QTextCursor& target, qreal height, Qt::Alignment align = {}) {
    QTextBlockFormat fmt;
    fmt.setTopMargin(0);
    fmt.setBottomMargin(0);
    fmt.setLineHeight(height, QTextBlockFormat::FixedHeight);
    if (align) fmt.setAlignment(align);
    target.setBlockFormat(fmt);
    insertInvisibleAnchorText(target);
  }

  void insertLeadingZeroHeightBlock() { insertSpacerBlock(cursor, 0); }

  Qt::Alignment currentAlignment;

  bool loadLocalImage(const QString& src, QString& outPath, QSize& outSize) {
    const QJsonObject resolved = bridge::resolveImage(view.documentPath_, src);
    if (!resolved.value(QStringLiteral("ok")).toBool()) return false;
    const QString path = resolved.value(QStringLiteral("path")).toString();
    if (path.isEmpty()) return false;
    const auto data = bridge::readImage(view.documentPath_, src);
    if (!data.ok()) return false;
    const QSize size = readImageSize(data.rawView());
    if (!size.isValid()) return false;
    const QString key = normalizedImagePath(path);
    view.authorizedImages_.insert(key);
    view.imageSources_.insert(key, src);
    view.imageSizes_.insert(key, size);
    view.imageStats_.insert(
        key, ImageStat{true, data.status.value(QStringLiteral("size")).toInteger(data.size),
                       data.status.value(QStringLiteral("modifiedAt")).toString()});
    outPath = path;
    outSize = size;
    return true;
  }

  // A `<picture>` in an HTML preview names a source per color scheme.
  static QString imageSource(const QJsonObject& run) {
    const QString themed =
        run.value(theme::isDark() ? QStringLiteral("srcDark") : QStringLiteral("srcLight")).toString();
    return themed.isEmpty() ? run.value(QStringLiteral("src")).toString() : themed;
  }

  void openBlock(QTextBlockFormat format, int segment) {
    // Inner padding must not collapse with the next sibling's outer margin.
    // QTextBlock margins alone cannot represent both sides of that boundary.
    format.setTopMargin(format.topMargin() + pendingInnerBottomPadding);
    pendingInnerBottomPadding = 0;
    if (segment >= 0) format.setProperty(SegmentProperty, segment);
    format.setProperty(NodeProperty, currentNode);
    if (currentListDepth >= 0) {
      format.setProperty(ListDepthProperty, currentListDepth);
      format.setLeftMargin(format.leftMargin() + 24 * (currentListDepth + 1));
    }
    format.setProperty(QuoteDepthProperty, quoteDepth);
    if (quoteDepth > 0) format.setProperty(QuoteNodeProperty, quoteNode);
    format.setProperty(QuoteListInsetsProperty, quoteListInsets);
    if (quoteDepth > 0) format.setLeftMargin(format.leftMargin() + quoteDepth * 18);
    if (inCallout && format.rightMargin() < 14) format.setRightMargin(14);
    cursor.insertBlock(format);
    // The block's own character format is used when its last character is
    // removed. Reset it explicitly: insertBlock(format) otherwise inherits the
    // preceding heading/code/hidden spacer, even though inserted runs look right.
    const auto base = bodyFormat();
    cursor.setBlockCharFormat(base);
    cursor.setCharFormat(base);
    firstContent = false;
  }

  static void populateImageFormat(QTextCharFormat& format, const QJsonObject& run, const QString& src,
                                  const QString& path, int objectType) {
    format.setProperty(ImageSourceProperty, src);
    format.setProperty(ImageAltProperty, run.value(QStringLiteral("alt")).toString());
    format.setProperty(ImageTitleProperty, run.value(QStringLiteral("title")).toString());
    format.setProperty(ImagePathProperty, path);
    applyRunMarks(format, run);
    format.setObjectType(objectType);
  }

  void insertInlineImageRun(QTextCursor& into, const QJsonObject& run,
                            const QTextCharFormat& base) {
    // Fixed text leading makes tall inline objects rise over earlier lines.
    // Keep the paragraph's normal rhythm as a minimum, not an object cap.
    auto imageBlock = into.blockFormat();
    if (imageBlock.lineHeightType() == QTextBlockFormat::FixedHeight) {
      imageBlock.setLineHeight(imageBlock.lineHeight(), QTextBlockFormat::MinimumHeight);
      into.setBlockFormat(imageBlock);
    }
    const QString src = imageSource(run);
    const bool remote = remote_images::isRemote(src);
    if (remote && view.previewMode_ && !remote_images::enabled()) {
      // An HTML preview shows a network image's alt text, as before network
      // images existed, unless the user turned them on.
      QJsonObject text = run;
      text.insert(QStringLiteral("kind"), QStringLiteral("text"));
      text.insert(QStringLiteral("text"), run.value(QStringLiteral("alt")).toString());
      if (!text.value(QStringLiteral("text")).toString().isEmpty()) insertInlineTextRun(into, text, base);
      return;
    }
    QString path;
    QSize imageSize;
    if (!remote && loadLocalImage(src, path, imageSize)) {
      QTextImageFormat imageFormat;
      imageFormat.setName(path);
      const QSizeF fitted = fitImageSize(imageSize, view.contentWidth());
      imageFormat.setWidth(fitted.width());
      imageFormat.setHeight(fitted.height());
      imageFormat.setProperty(ImageWidthProperty, fitted.width());
      imageFormat.setProperty(ImageHeightProperty, fitted.height());
      populateImageFormat(imageFormat, run, src, path, SafeInlineImageObjectType);
      into.insertText(QString(QChar::ObjectReplacementCharacter), imageFormat);
      return;
    }

    // A cache identity only, never a filesystem path. Every retry still
    // passes the original source to bridge::readImage's authorization.
    const QString key = normalizedImagePath(QStringLiteral("missing-image:") + src);
    QTextCharFormat alt = base;
    alt.setFont(theme::bodyFont(13));
    alt.setProperty(MissingImageProperty, true);
    populateImageFormat(alt, run, src, key, SafeInlineImageObjectType);
    view.authorizedImages_.insert(key);
    view.imageSources_.insert(key, src);
    view.imageStats_.insert(key, ImageStat{});
    if (remote) {
      alt.setProperty(RemoteImageProperty, true);
      const QSize size = readImageSize(remote_images::Store::instance().bytes(src), true);
      if (size.isValid()) view.imageSizes_.insert(key, size);
    }
    // The UI label is painted only: one image occupies one cursor position,
    // exactly like a successfully decoded image, including IME and search.
    into.insertText(QString(QChar::ObjectReplacementCharacter), alt);
  }

  void insertInlineCodeRun(QTextCursor& into, const QJsonObject& run, const QTextCharFormat& base) {
    QTextCharFormat code;
    code.setFont(theme::monoFont(kCode));
    code.setProperty(InlineCodeProperty, true);
    if (base.fontWeight() >= QFont::DemiBold) code.setFontWeight(QFont::DemiBold);
    applyRunMarks(code, run);
    into.insertText(run.value(QStringLiteral("text")).toString(), code);
  }

  void insertMathRun(QTextCursor& into, const QJsonObject& run, const QTextCharFormat& base) {
    // A tall formula must not rise over the line above a fixed-height line.
    auto block = into.blockFormat();
    if (block.lineHeightType() == QTextBlockFormat::FixedHeight) {
      block.setLineHeight(block.lineHeight(), QTextBlockFormat::MinimumHeight);
      into.setBlockFormat(block);
    }
    into.insertText(QString(QChar::ObjectReplacementCharacter),
                    DocumentView::mathFormat(base, run.value(QStringLiteral("tex")).toString(),
                                             run.value(QStringLiteral("display")).toBool(),
                                             run.value(QStringLiteral("source")).toString(), run));
  }

  void insertInlineTextRun(QTextCursor& into, const QJsonObject& run, const QTextCharFormat& base) {
    QTextCharFormat format = base;
    applyRunMarks(format, run);
    into.insertText(run.value(QStringLiteral("text")).toString(), format);
  }

  // A footnote's number, raised as in the HTML export (Export as PDF only): a
  // reference links to its definition, and the definition's number is the
  // place that link names.
  void insertFootnoteRun(QTextCursor& into, const QJsonObject& run, const QTextCharFormat& base, bool reference) {
    QTextCharFormat format = base;
    applyRunMarks(format, run);
    format.setVerticalAlignment(QTextCharFormat::AlignSuperScript);
    const QString label = run.value(QStringLiteral("label")).toString();
    if (reference) {
      format.setAnchor(true);
      // prepareExport decodes it back to the label, whatever its characters.
      format.setAnchorHref(QStringLiteral("#") + QString::fromLatin1(QUrl::toPercentEncoding(label)));
    } else {
      format.setAnchorNames({label});
    }
    into.insertText(QString::number(run.value(QStringLiteral("number")).toInt()), format);
    if (!reference) into.insertText(QStringLiteral(" "), base);
  }

  void insertRuns(QTextCursor& into, const QJsonArray& runs, const QTextCharFormat& base) {
    for (const QJsonValue& value : runs) {
      const QJsonObject run = value.toObject();
      const QString kind = run.value(QStringLiteral("kind")).toString();
      if (kind == QStringLiteral("hardBreak") || kind == QStringLiteral("softBreak")) {
        QTextCharFormat breakFormat = base;
        if (kind == QStringLiteral("softBreak")) breakFormat.setProperty(SoftBreakProperty, true);
        applyRunMarks(breakFormat, run);
        into.insertText(QString(QChar::LineSeparator), breakFormat);
      } else if (kind == QStringLiteral("image")) {
        insertInlineImageRun(into, run, base);
      } else if (kind == QStringLiteral("code")) {
        insertInlineCodeRun(into, run, base);
      } else if (kind == QStringLiteral("math")) {
        insertMathRun(into, run, base);
      } else if (kind == QStringLiteral("footnoteRef") || kind == QStringLiteral("footnoteLabel")) {
        insertFootnoteRun(into, run, base, kind == QStringLiteral("footnoteRef"));
      } else {
        insertInlineTextRun(into, run, base);
      }
    }
  }

  bool tryInsertSingleImageParagraph(const QJsonObject& run, int segment) {
    const QString src = imageSource(run);
    QString path;
    QSize imageSize;
    if (!loadLocalImage(src, path, imageSize)) return false;
    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 16);
    if (currentAlignment) format.setAlignment(currentAlignment);
    format.setProperty(RoleProperty, RoleImage);
    format.setProperty(ImagePathProperty, path);
    format.setProperty(ImageWidthProperty, imageSize.width());
    format.setProperty(ImageHeightProperty, imageSize.height());
    format.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
    openBlock(format, segment);
    QTextCharFormat spacer;
    spacer.setFont(theme::bodyFont(1));
    spacer.setForeground(Qt::transparent);
    spacer.setProperty(ImageWidthProperty, imageSize.width());
    spacer.setProperty(ImageHeightProperty, imageSize.height());
    populateImageFormat(spacer, run, src, path, BlockImageObjectType);
    cursor.insertText(QString(QChar::ObjectReplacementCharacter), spacer);
    return true;
  }

  void insertParagraphBlock(const QJsonObject& block, int depth, int segment) {
    const QJsonArray runs = block.value(QStringLiteral("runs")).toArray();
    currentAlignment = parseAlignment(block.value(QStringLiteral("align")).toString());
    // A paragraph holding a single image becomes a block image so it can be
    // painted with the stylesheet's 6px rounding and full content width.
    if (runs.size() == 1 &&
        runs.first().toObject().value(QStringLiteral("kind")).toString() ==
            QStringLiteral("image") &&
        tryInsertSingleImageParagraph(runs.first().toObject(), segment)) {
      return;
    }

    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 16);
    const bool displayMath = runs.size() == 1 &&
        runs.first().toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("math") &&
        runs.first().toObject().value(QStringLiteral("display")).toBool();
    if (currentAlignment) {
      format.setAlignment(currentAlignment);
    } else if (displayMath) {
      format.setAlignment(Qt::AlignHCenter);
    } else if (!view.previewMode_ && depth == 0 && quoteDepth == 0 && !inFootnote) {
      format.setTextIndent(chineseFirstLineIndent(runText(runs)));
    }
    openBlock(format, segment);
    insertRuns(cursor, runs, bodyFormat());
    // Only a top-level paragraph that is one display formula can scroll.
    if (displayMath && depth == 0 && quoteDepth == 0 && currentListDepth < 0) {
      QTextCursor math(cursor.block());
      math.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
      QTextCharFormat scrollable;
      scrollable.setProperty(MathScrollableProperty, true);
      math.mergeCharFormat(scrollable);
    }
  }

  void insertHeadingBlock(const QJsonObject& block, int segment) {
    const int level = block.value(QStringLiteral("level")).toInt(1);
    const int size = headingFontSize(level);
    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 32);
    format.setLineHeight(theme::scaled(size * 1.3), QTextBlockFormat::FixedHeight);
    format.setProperty(RoleProperty, RoleHeading);
    format.setProperty(HeadingLevelProperty, level);
    if (const auto alignment = parseAlignment(block.value(QStringLiteral("align")).toString()))
      format.setAlignment(alignment);
    openBlock(format, segment);
    QTextCharFormat heading;
    heading.setFont(theme::bodyFont(size, QFont::DemiBold));
    cursor.setBlockCharFormat(heading);
    insertRuns(cursor, block.value(QStringLiteral("runs")).toArray(), heading);
  }

  // Front matter that is not a simple key/value list is source text the reader
  // edits like any paragraph: body font,
  // body line box and wrapping, no code surface and no preview to swap with.
  // It keeps the raw-source role so it still saves verbatim and Return, Tab and
  // paste stay inside it as plain lines.
  void insertFrontMatterBlock(const QJsonObject& block, int segment) {
    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 16);
    format.setProperty(RoleProperty, RoleCode);
    format.setProperty(RawProperty, true);
    format.setProperty(FrontMatterProperty, true);
    openBlock(format, segment);
    QString text = block.value(QStringLiteral("text")).toString();
    text.replace(QLatin1Char('\n'), QChar::LineSeparator);
    cursor.insertText(text, bodyFormat());
    pendingInnerBottomPadding = 0;
  }

  // Simple front matter looks the way GitHub renders it: a key/value table
  // with the keys bold, edited in place like any table cell. The cells hold
  // the source text; the line's other pieces ride on the cell blocks, so the
  // segment saves verbatim except for what the reader typed.
  bool insertFrontMatterTable(const QJsonObject& block, int segment) {
    const QStringList lines = block.value(QStringLiteral("text")).toString().split(QLatin1Char('\n'));
    int close = 1;
    auto delimiter = [](QString line) {
      while (!line.isEmpty() && line.back().isSpace()) line.chop(1);
      return line == QStringLiteral("---") || line == QStringLiteral("...");
    };
    while (close < lines.size() && !delimiter(lines.at(close))) ++close;
    if (close >= lines.size() || close < 2) return false;
    QVector<FrontMatterLine> entries;
    for (int line = 1; line < close; ++line) {
      FrontMatterLine entry;
      if (!parseFrontMatterLine(lines.at(line), line + 1 < close ? lines.at(line + 1) : QString(), entry)) return false;
      entries.append(entry);
    }
    const QString open = lines.first();
    const QString closing = QLatin1Char('\n') + lines.mid(close).join(QLatin1Char('\n'));

    QStringList keys;
    for (const auto& entry : entries) keys.append(entry.key);
    const qreal keyWidth = frontMatterKeyWidth(keys, view.contentWidth());

    QTextTableFormat tableFormat;
    tableFormat.setBorder(0);
    tableFormat.setMargin(0);
    tableFormat.setAlignment(Qt::AlignLeft);
    tableFormat.setBorderBrush(Qt::NoBrush);
    tableFormat.setCellSpacing(0);
    tableFormat.setCellPadding(0);
    // The full reading column, so long values wrap instead of scrolling.
    tableFormat.setWidth(QTextLength(QTextLength::PercentageLength, 100));
    tableFormat.setColumnWidthConstraints({QTextLength(QTextLength::FixedLength, keyWidth),
                                           QTextLength(QTextLength::VariableLength, 0)});
    tableFormat.setProperty(RoleProperty, RoleTable);
    tableFormat.setProperty(NodeProperty, currentNode);
    tableFormat.setProperty(SegmentProperty, segment);
    tableFormat.setProperty(HeaderIsBodyProperty, true);
    tableFormat.setProperty(FrontMatterProperty, true);

    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 16);
    format.setBottomMargin(32);
    // The table's anchor block owns no source: text typed there could not be
    // saved, so it is not editable (the caret starts in the first cell).
    openBlock(format, -1);
    QTextTable* table = cursor.insertTable(entries.size(), 2, tableFormat);
    view.tableRefs_.append({table});
    for (int row = 0; row < entries.size(); ++row) {
      const auto& entry = entries.at(row);
      const QString texts[2] = {entry.key, entry.value};
      for (int column = 0; column < 2; ++column) {
        QJsonArray runs;
        if (!texts[column].isEmpty())
          runs.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("text")}, {QStringLiteral("text"), texts[column]}});
        fillTableCell(table, row, column, runs, column == 0, segment, {}, {});
        if (column == 0) {
          auto cellFormat = table->cellAt(row, 0).format();
          cellFormat.setProperty(CellScopeProperty, QStringLiteral("row"));
          table->cellAt(row, 0).setFormat(cellFormat);
        }
        QTextCursor cell = table->cellAt(row, column).lastCursorPosition();
        QTextBlockFormat pieces;
        pieces.setProperty(FrontMatterProperty, true);
        pieces.setProperty(FrontMatterOpenProperty, open);
        pieces.setProperty(FrontMatterCloseProperty, closing);
        pieces.setProperty(FrontMatterSeparatorProperty, entry.separator);
        pieces.setProperty(FrontMatterQuoteProperty, entry.quote);
        pieces.setProperty(FrontMatterKeyQuoteProperty, entry.keyQuote);
        pieces.setProperty(FrontMatterTrailProperty, entry.trail);
        cell.mergeBlockFormat(pieces);
      }
    }
    cursor = table->lastCursorPosition();
    cursor.movePosition(QTextCursor::NextBlock);
    insertSpacerBlock(cursor, 16);
    return true;
  }

  void insertCodeOrRawBlock(const QJsonObject& block, bool raw, int segment) {
    if (raw && block.value(QStringLiteral("frontMatter")).toBool()) {
      if (!insertFrontMatterTable(block, segment)) insertFrontMatterBlock(block, segment);
      return;
    }
    QTextBlockFormat format = bodyBlock();
    // 16px padding above/below plus the stylesheet's 16px margin.
    format.setTopMargin(firstContent ? 16 : 32);
    format.setBottomMargin(16);
    format.setLeftMargin(16);
    format.setRightMargin(16);
    // CSS pre inherits 16px and line-height:1.6; its 14px code child does
    // not reduce that 25.6px line box. Raw source is a separate surface.
    format.setLineHeight(theme::scaled(raw ? 22.4 : 25.6),
                         raw ? QTextBlockFormat::MinimumHeight : QTextBlockFormat::FixedHeight);
    format.setProperty(RoleProperty, RoleCode);
    format.setNonBreakableLines(true);
    format.setProperty(RawProperty, raw);
    if (!raw) format.setProperty(CodeLanguageProperty, block.value(QStringLiteral("language")).toString());
    openBlock(format, segment);
    QTextCharFormat code;
    code.setFont(theme::monoFont(raw ? 13 : kCode));
    cursor.setBlockCharFormat(code);

    if (raw && !view.previewMode_ &&
        !block.value(QStringLiteral("preview")).toObject().value(QStringLiteral("blocks")).toArray().isEmpty()) {
      RawSurface surface;
      surface.node = currentNode;
      surface.preview = new DocumentView(view.viewport());
      surface.preview->previewMode_ = true;
      surface.preview->exportWidth_ = view.exportWidth_;
      surface.preview->readOnly_ = true;
      surface.preview->resize(view.contentWidth(), 400);
      surface.align = block.value(QStringLiteral("align")).toString();
      surface.plan = withDefaultAlignment(block.value(QStringLiteral("preview")).toObject(), surface.align);
      surface.preview->setPlan(surface.plan, view.documentPath_);
      QObject::connect(surface.preview, &DocumentView::linkActivated, &view,
                       &DocumentView::linkActivated);
      QObject::connect(surface.preview, &DocumentView::sourceEditRequested, &view,
                       [&v = view, node = currentNode] {
                         v.setRawSourceVisible(node, true);
                         v.ensureCaretVisible();
                       });
      QObject::connect(surface.preview, &DocumentView::viewportChanged, &view,
                       &DocumentView::viewportChanged);
      QObject::connect(surface.preview, &DocumentView::rawPreviewFocusEntered, &view,
                       [&v = view] { v.refreshImagesOnFocus(); });
      view.rawSurfaces_.insert(currentNode, surface);
    }

    QString codeText = block.value(QStringLiteral("text")).toString();
    if (!raw && codeText.endsWith(QLatin1Char('\n'))) codeText.chop(1);
    codeText.replace(QLatin1Char('\n'), QChar::LineSeparator);
    cursor.insertText(codeText, code);

    if (raw && view.rawSurfaces_.contains(currentNode)) {
      QTextBlock sourceBlock = cursor.block();
      QTextBlockFormat placeholder = bodyBlock();
      // The inline preview object owns its measured height. A fixed body
      // line clips tall previews and lets their child widget cover the next block.
      placeholder.setLineHeight(1, QTextBlockFormat::MinimumHeight);
      // openBlock already consumed the preceding surface's inner padding.
      // Carry that spacing to the visible placeholder, removing only this
      // raw source block's own top padding (the preview paints its own).
      placeholder.setTopMargin(qMax<qreal>(0, sourceBlock.blockFormat().topMargin() - 16));
      placeholder.setBottomMargin(16);
      placeholder.setProperty(RawPreviewOwnerProperty, currentNode);
      cursor.insertBlock(placeholder, bodyFormat());
      QTextCharFormat object;
      object.setObjectType(RawPreviewObjectType);
      object.setProperty(RawPreviewOwnerProperty, currentNode);
      cursor.insertText(QString(QChar::ObjectReplacementCharacter), object);
      sourceBlock.setVisible(false);
      sourceBlock.setLineCount(0);
    }
    pendingInnerBottomPadding = raw && view.rawSurfaces_.contains(currentNode) ? 0 : 16;
  }

  void insertListBlock(const QJsonObject& block, int depth, int segment) {
    const bool ordered = block.value(QStringLiteral("ordered")).toBool();
    const int start = block.value(QStringLiteral("start")).toInt(1);
    const QJsonArray items = block.value(QStringLiteral("items")).toArray();
    const QJsonArray tasks = block.value(QStringLiteral("tasks")).toArray();
    for (int index = 0; index < items.size(); ++index) {
      const int before = cursor.position();
      insertBlocks(items.at(index).toArray(), depth + 1, segment);
      QTextBlock first = view.document_->findBlock(before).next();
      if (!first.isValid()) continue;
      QTextCursor item(first);
      QTextBlockFormat format = first.blockFormat();
      format.setTopMargin(depth > 0 ? 4 : (index == 0 ? format.topMargin() : 4));
      format.setLeftMargin(24 * (depth + 1) + quoteDepth * 18);
      format.setProperty(ListOrderedProperty, ordered);
      format.setProperty(ListNumberProperty, start + index);
      format.setProperty(ListDepthProperty, depth);
      format.setProperty(ListDelimiterProperty,
                         block.value(QStringLiteral("delimiter")).toString(QStringLiteral(".")));
      format.setProperty(ListLooseProperty, block.value(QStringLiteral("loose")).toBool());
      const bool task = index < tasks.size() && tasks.at(index).isBool();
      if (task) format.setProperty(TaskCheckedProperty, tasks.at(index).toBool());
      if (format.intProperty(RoleProperty) == RoleBody) {
        format.setProperty(RoleProperty, RoleListItem);
      }
      const QString marker =
          task ? (tasks.at(index).toBool() ? QStringLiteral("\u2611  ")
                                           : QStringLiteral("\u2610  "))
          : ordered ? QStringLiteral("%1. ").arg(start + index)
                    : (depth > 0 ? QStringLiteral("\u25e6  ") : QStringLiteral("\u2022  "));
      const qreal markerWidth = QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(marker);
      format.setTextIndent(task ? -qMin<qreal>(22.0, markerWidth) : -markerWidth);
      item.setBlockFormat(format);
      item.insertText(marker, listMarkerFormat());
    }
  }

  QVector<Qt::Alignment> columnAlignments;

  void fillTableCell(QTextTable* table, int row, int column, const QJsonArray& runs,
                     bool headerCell, int segment, const QJsonArray& headerRows,
                     const QHash<QPair<int, int>, QJsonObject>& cellHeaders) {
    QTextTableCell cell = table->cellAt(row, column);
    QTextTableCellFormat cellFormat;
    const auto semantic = cellHeaders.value({row, column});
    // Metadata only: do not reinterpret the retained HTML or change layout.
    const bool semanticHeader = semantic.isEmpty() ? (headerRows.isEmpty() && headerCell)
                                                   : semantic.value(QStringLiteral("header")).toBool();
    cellFormat.setProperty(CellHeaderProperty, semanticHeader);
    cellFormat.setProperty(
        CellScopeProperty,
        semantic.isEmpty() ? (semanticHeader ? QStringLiteral("col") : QStringLiteral("auto"))
                           : semantic.value(QStringLiteral("scope")).toString(QStringLiteral("unknown")));
    cellFormat.setBorder(0);
    // Qt places the first row's text flush with the table frame and only
    // honours cell padding between rows. Carry CSS's 6px padding plus
    // the grid-border allowance in the cell spacer and bottom padding.
    cellFormat.setTopPadding(0);
    cellFormat.setBottomPadding(7);
    cellFormat.setLeftPadding(10);
    cellFormat.setRightPadding(10);
    cell.setFormat(cellFormat);

    QTextCursor cellCursor = cell.firstCursorPosition();
    insertSpacerBlock(cellCursor, 7, column < columnAlignments.size() ? columnAlignments.at(column) : Qt::AlignLeft);

    QTextBlockFormat cellBlock;
    cellBlock.setProperty(RoleProperty, RoleTable);
    cellBlock.setProperty(SegmentProperty, segment);
    cellBlock.setProperty(NodeProperty, currentNode);
    cellBlock.setProperty(TableRowProperty, row);
    cellBlock.setProperty(TableColumnProperty, column);
    // Presentation preference only: the retained plan keeps the authored
    // Markdown alignment markers for serialization and saving.
    cellBlock.setAlignment(column < columnAlignments.size() ? columnAlignments.at(column) : Qt::AlignLeft);
    cellBlock.setLineHeight(theme::scaled(28), QTextBlockFormat::FixedHeight);
    cellBlock.setTopMargin(0);
    cellBlock.setBottomMargin(0);
    cellCursor.insertBlock(cellBlock);

    QTextCharFormat base;
    base.setFont(theme::bodyFont(kBody, headerCell ? QFont::Bold : QFont::Normal));
    cellCursor.setBlockCharFormat(base);
    cellCursor.setCharFormat(base);
    const int authoredStart = cellCursor.position();
    insertRuns(cellCursor, runs, base);
    if (!headerRows.isEmpty()) {
      // Raw previews are read-only and rebuilt from source on changes.
      // mergeCells can append separator/spacer text from covered empty
      // cells. Retain the actual content extent, not a duplicate string.
      auto metadata = cell.format();
      metadata.setProperty(AuthoredCellLengthProperty, cellCursor.position() - authoredStart);
      cell.setFormat(metadata);
    }
  }

  void insertTableBlock(const QJsonObject& block, int segment) {
    QJsonArray header = block.value(QStringLiteral("header")).toArray();
    QJsonArray rows = block.value(QStringLiteral("rows")).toArray();
    const QJsonArray spanRows = block.value(QStringLiteral("spans")).toArray();
    const QJsonArray headerRows = block.value(QStringLiteral("cellHeaders")).toArray();
    if (tableSpansExceedLimits(spanRows, rows.size())) {
      QTextBlockFormat mutedBlock = bodyBlock();
      mutedBlock.setProperty(DisplayMutedProperty, true);
      openBlock(mutedBlock, segment);
      cursor.insertText(ui::tr("表格过大，请切换源码查看。"), bodyFormat());
      return;
    }

    QVector<TableCellSpan> spans;
    QHash<QPair<int, int>, QJsonObject> cellHeaders;
    if (!spanRows.isEmpty()) {
      expandTableSpanGrid(spanRows, headerRows, header, rows, spans, cellHeaders);
    }
    const int columns = qMax<qsizetype>(1, header.size());

    QFontMetricsF bodyMetrics(theme::bodyFont(kBody));
    QFontMetricsF boldMetrics(theme::bodyFont(kBody, QFont::Bold));
    QFontMetricsF codeMetrics(theme::monoFont(kCode));
    QVector<qreal> natural(columns, 96.0);  // stylesheet min-width: 96px
    // Inline code is set in the monospace font: measure it in that font, or a
    // column sized for body text breaks `lightPreset: "alabaster"` apart.
    auto runsAdvance = [&](const QJsonArray& runs, const QFontMetricsF& text) {
      qreal advance = 0;
      for (const QJsonValue& value : runs) {
        const QJsonObject run = value.toObject();
        const QString runString = run.value(QStringLiteral("text")).toString();
        if (run.value(QStringLiteral("kind")).toString() == QStringLiteral("math")) {
          const auto math = math_render::measure(run.value(QStringLiteral("tex")).toString(),
                                                 run.value(QStringLiteral("display")).toBool(),
                                                 mathPixelSize(bodyFormat()));
          advance += math.ok ? math_render::fullWidth(math)
                             : codeMetrics.horizontalAdvance(run.value(QStringLiteral("source")).toString()) + 12;
          continue;
        }
        advance += run.value(QStringLiteral("kind")).toString() == QStringLiteral("code")
                       ? codeMetrics.horizontalAdvance(runString) + kInlineCodePadX * 2
                       : text.horizontalAdvance(runString);
      }
      return advance;
    };
    auto measure = [&](const QJsonArray& cells) {
      for (int column = 0; column < cells.size() && column < columns; ++column) {
        qreal advance = runsAdvance(cells.at(column).toArray(),
                                    column < header.size() ? boldMetrics : bodyMetrics);
        // Qt lays text out in 26.6 fixed point; a column exactly as wide as the
        // fractional advance can wrap its last word (seen with Noto Sans bold
        // headers, possible with any font). Round up and keep one pixel of slack.
        advance = std::ceil(advance) + 1;
        const qreal width = advance + 20;  // 10px padding each side
        natural[column] = qMax(natural[column], width);
      }
    };
    measure(header);
    for (const QJsonValue& row : rows) measure(row.toArray());

    qreal total = 0;
    for (qreal width : natural) total += width;

    QTextTableFormat tableFormat;
    tableFormat.setBorder(0);
    tableFormat.setMargin(0);
    tableFormat.setAlignment(Qt::AlignLeft);
    tableFormat.setBorderBrush(Qt::NoBrush);
    tableFormat.setCellSpacing(0);
    tableFormat.setCellPadding(0);
    tableFormat.setWidth(QTextLength(QTextLength::FixedLength, total));
    QList<QTextLength> constraints;
    for (qreal width : natural) constraints.append(QTextLength(QTextLength::FixedLength, width));
    tableFormat.setColumnWidthConstraints(constraints);
    tableFormat.setProperty(RoleProperty, RoleTable);
    tableFormat.setProperty(NodeProperty, currentNode);
    tableFormat.setProperty(SegmentProperty, segment);
    tableFormat.setProperty(HeaderIsBodyProperty, block.value(QStringLiteral("headerIsBody")).toBool());

    QTextBlockFormat format = bodyBlock();
    // The legacy overflow-x:auto tableWrapper prevents the table's 16px
    // margin from collapsing through it with a preceding heading's 12px.
    // Ordinary paragraph siblings still use the collapsed-margin path.
    const bool afterHeading = cursor.blockFormat().intProperty(RoleProperty) == RoleHeading;
    format.setTopMargin(firstContent ? 0 : 16 + (afterHeading ? 12 : 0));
    format.setBottomMargin(32);
    openBlock(format, segment);
    QTextTable* table = cursor.insertTable(rows.size() + 1, columns, tableFormat);
    view.tableRefs_.append({table});

    // Column alignment from the delimiter row (:---, :---:, ---:). Cells
    // without one stay left aligned. Set while filling, so a large table
    // costs no extra pass over its blocks.
    columnAlignments = QVector<Qt::Alignment>(columns, Qt::AlignLeft);
    const QJsonArray alignments = block.value(QStringLiteral("align")).toArray();
    for (int column = 0; column < columns && column < alignments.size(); ++column) {
      columnAlignments[column] = parseAlignment(alignments.at(column).toString(), Qt::AlignLeft);
    }
    const bool headerBold = !block.value(QStringLiteral("headerIsBody")).toBool();
    for (int column = 0; column < columns; ++column) {
      fillTableCell(table, 0, column, header.at(column).toArray(), headerBold, segment, headerRows,
                    cellHeaders);
    }
    for (int row = 0; row < rows.size(); ++row) {
      const QJsonArray cells = rows.at(row).toArray();
      for (int column = 0; column < columns; ++column) {
        fillTableCell(table, row + 1, column,
                      column < cells.size() ? cells.at(column).toArray() : QJsonArray(), false,
                      segment, headerRows, cellHeaders);
      }
    }
    columnAlignments.clear();

    for (const auto& span : spans) {
      if (span.rows > 1 || span.columns > 1) {
        table->mergeCells(span.row, span.column, span.rows, span.columns);
      }
    }
    cursor = table->lastCursorPosition();
    cursor.movePosition(QTextCursor::NextBlock);
    insertSpacerBlock(cursor, 16);
  }

  void insertHorizontalRuleBlock(int segment) {
    QTextBlockFormat format = bodyBlock();
    format.setTopMargin(firstContent ? 0 : 24);
    format.setLineHeight(2, QTextBlockFormat::FixedHeight);
    format.setProperty(RoleProperty, RoleRule);
    openBlock(format, segment);
    insertInvisibleAnchorText(cursor);
  }

  // A footnote definition (Export as PDF): its blocks, the first one opened by
  // the footnote's number, as the HTML export writes it.
  void insertFootnoteBlock(const QJsonObject& block, int depth, int segment) {
    const QJsonObject label{{QStringLiteral("kind"), QStringLiteral("footnoteLabel")},
                            {QStringLiteral("label"), block.value(QStringLiteral("label"))},
                            {QStringLiteral("number"), block.value(QStringLiteral("number"))}};
    QJsonArray blocks = block.value(QStringLiteral("blocks")).toArray();
    QJsonObject first = blocks.isEmpty() ? QJsonObject() : blocks.first().toObject();
    if (first.value(QStringLiteral("type")).toString() == QStringLiteral("paragraph")) {
      QJsonArray runs = first.value(QStringLiteral("runs")).toArray();
      runs.prepend(label);
      first.insert(QStringLiteral("runs"), runs);
      blocks.replace(0, first);
    } else {
      blocks.prepend(QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                 {QStringLiteral("runs"), QJsonArray{label}}});
    }
    const bool outer = std::exchange(inFootnote, true);
    insertBlocks(blocks, depth, segment);
    inFootnote = outer;
  }

  void insertBlocks(const QJsonArray& list, int depth, int inheritedSegment) {
    if (depth > 16) return;

    for (const QJsonValue& value : list) {
      const QJsonObject block = value.toObject();
      const QString type = block.value(QStringLiteral("type")).toString();
      currentNode = block.value(QStringLiteral("nodeId")).toInt(-1);
      currentListDepth = depth - 1;
      const int segment = block.value(QStringLiteral("segment")).toInt(inheritedSegment);
      if (type == QStringLiteral("raw") && block.value(QStringLiteral("hidden")).toBool()) {
        hiddenInsertionNode = currentNode;
        hiddenInsertionSegment = segment;
        continue;
      }
      bool handled = true;
      if (type == QStringLiteral("paragraph")) {
        insertParagraphBlock(block, depth, segment);
      } else if (type == QStringLiteral("heading")) {
        insertHeadingBlock(block, segment);
      } else if (type == QStringLiteral("code") || type == QStringLiteral("raw")) {
        insertCodeOrRawBlock(block, type == QStringLiteral("raw"), segment);
      } else if (type == QStringLiteral("quote")) {
        ++quoteDepth;
        const QJsonArray innerBlocks = block.value(QStringLiteral("blocks")).toArray();
        if (quoteDepth == 1) {
          quoteNode = currentNode;
          inCallout = false;
          if (!innerBlocks.isEmpty()) {
            const QJsonObject first = innerBlocks.first().toObject();
            if (first.value(QStringLiteral("type")).toString() == QStringLiteral("paragraph")) {
              const QJsonArray runs = first.value(QStringLiteral("runs")).toArray();
              if (!runs.isEmpty()) {
                const QJsonObject firstRun = runs.first().toObject();
                const bool plain = firstRun.value(QStringLiteral("type")).toString() == QStringLiteral("text") &&
                                   !firstRun.value(QStringLiteral("code")).toBool() &&
                                   !firstRun.value(QStringLiteral("bold")).toBool() &&
                                   !firstRun.value(QStringLiteral("italic")).toBool() &&
                                   !firstRun.value(QStringLiteral("strike")).toBool() &&
                                   firstRun.value(QStringLiteral("href")).toString().isEmpty();
                if (plain && calloutKind(firstRun.value(QStringLiteral("text")).toString()) > 0)
                  inCallout = true;
              }
            }
          }
        }
        // Lists entered later live inside this quote and must not move its rule.
        quoteListInsets.append(24 * depth);
        insertBlocks(innerBlocks, depth, segment);
        quoteListInsets.removeLast();
        if (--quoteDepth == 0) {
          quoteNode = -1;
          inCallout = false;
        }
        // CSS blockquote contributes 0.2em padding on each side, in addition
        // to the collapsed paragraph margin. Keep that space out of the text.
        pendingInnerBottomPadding += 6.4;
      } else if (type == QStringLiteral("list")) {
        insertListBlock(block, depth, segment);
      } else if (type == QStringLiteral("table")) {
        insertTableBlock(block, segment);
      } else if (type == QStringLiteral("hr")) {
        insertHorizontalRuleBlock(segment);
      } else if (type == QStringLiteral("footnote")) {
        insertFootnoteBlock(block, depth, segment);
      } else {
        handled = false;
      }
      if (handled && segment >= 0) view.editableSegments_.insert(segment);
    }
  }
};

void DocumentView::buildDocument(const QJsonObject& plan) {
  clearRawSurfaces();
  document_->clear();
  tableRefs_.clear();

  int nextNode = 0;
  modelTree_ = annotatePlanNodes(plan.value(QStringLiteral("blocks")).toArray(), nextNode);

  BuildContext ctx(*this);
  ctx.cursor.beginEditBlock();
  ctx.insertLeadingZeroHeightBlock();
  ctx.insertBlocks(modelTree_, 0, -1);
  if (ctx.firstContent && ctx.hiddenInsertionSegment >= 0) {
    // Metadata-only documents still need a safe insertion point. Its serializer
    // appends body text after the hidden source instead of replacing that source.
    ctx.currentNode = ctx.hiddenInsertionNode;
    ctx.currentListDepth = -1;
    ctx.quoteDepth = 0;
    ctx.quoteListInsets.clear();
    ctx.openBlock(bodyBlock(), ctx.hiddenInsertionSegment);
    ctx.cursor.setCharFormat(bodyFormat());
    editableSegments_.insert(ctx.hiddenInsertionSegment);
  }
  ctx.cursor.endEditBlock();
  modelTree_ = slimBuiltModel(modelTree_);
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

#ifdef VELLORA_ENABLE_TEST_HOOKS
  if (qEnvironmentVariableIsSet("VELLORA_LAYOUT_DUMP")) {
    QFile file(QDir::temp().filePath(QStringLiteral("vellora-layout.txt")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
      QTextStream out(&file);
      const QStringList families = QFontDatabase::families();
      QStringList variable;
      for (const QString& family : families) {
        if (family.contains(QStringLiteral("Variable"))) variable << family;
      }
      out << "variable families=" << variable.join(QStringLiteral(" | ")) << "\n";
      const QFontInfo info(theme::bodyFont(16));
      const QString sample = QStringLiteral(
          "Vellora 用于阅读、直接编辑与源码编辑。这份文档用于对照中文、English、数字 0123456789，以及 强");
      out << "sample advance=" << QFontMetricsF(theme::bodyFont(16)).horizontalAdvance(sample) << "\n";
      out << "font=" << info.family() << " px=" << info.pixelSize() << " weight=" << info.weight()
          << "\n";
      out << "viewport=" << viewport()->width() << "x" << viewport()->height()
          << " contentWidth=" << width << " left=" << contentLeft()
          << " docSize=" << document_->size().width() << "x" << document_->size().height() << "\n";
      for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
        const int role = block.blockFormat().intProperty(RoleProperty);
        if (role != RoleCode && role != RoleHeading) continue;
        const QRectF r = document_->documentLayout()->blockBoundingRect(block);
        out << "block role=" << role << " rect=" << r.left() << "," << r.top() << " " << r.width()
            << "x" << r.height() << " text=" << block.text().left(12) << "\n";
      }
      for (const TableRef& ref : tableRefs_) {
        if (!ref.table) continue;
        const QList<QTextLength> c = ref.table->format().columnWidthConstraints();
        out << "table frameTop=" << document_->documentLayout()->frameBoundingRect(ref.table).top()
            << " frameLeft=" << document_->documentLayout()->frameBoundingRect(ref.table).left();
        out << " table cols=" << c.size() << " widths=";
        for (const QTextLength& length : c) out << length.rawValue() << ",";
        out << " frame=" << document_->documentLayout()->frameBoundingRect(ref.table).width() << "\n";
        for (int r = 0; r < qMin(3, ref.table->rows()); ++r) {
          for (int c = 0; c < qMin(2, ref.table->columns()); ++c) {
            QTextTableCell cell = ref.table->cellAt(r, c);
            QTextTableCellFormat cf = cell.format().toTableCellFormat();
            const QTextCursor cc = cell.firstCursorPosition();
            const QRectF cr = document_->documentLayout()->blockBoundingRect(cc.block());
            out << "  cell(" << r << "," << c << ") pad=" << cf.topPadding() << "/" << cf.bottomPadding()
                << " blockTop=" << cr.top() << " h=" << cr.height() << "\n";
          }
        }
      }
    }
  }

#endif
  cachedDocumentHeight_=document_->size().height();
  updateScrollRange();
  rebuildDecorations();
  layoutRawSurfaces();
  viewport()->update();
}

// A front matter table's key column follows the text size, the longest key
// and the reading width, so a narrower window or column, or a longer key typed
// in place, never pushes the value column off the page.
void DocumentView::fitFrontMatterKeyColumn() {
  for (const TableRef& ref : tableRefs_) {
    QTextTable* table = ref.table;
    if (table == nullptr || !table->format().boolProperty(FrontMatterProperty) || table->columns() != 2) continue;
    QStringList keys;
    for (int row = 0; row < table->rows(); ++row) keys.append(table->cellAt(row, 0).lastCursorPosition().block().text());
    const qreal keyWidth = frontMatterKeyWidth(keys, contentWidth());
    QTextTableFormat format = table->format();
    const QList<QTextLength> current = format.columnWidthConstraints();
    if (current.size() == 2 && current.first().type() == QTextLength::FixedLength &&
        qAbs(current.first().rawValue() - keyWidth) < 0.5)
      continue;
    // Layout, not an edit: never its own undo step, and never at the cost of
    // the redo history (the next relayout after an edit fits it then).
    if (document_->isRedoAvailable()) continue;
    format.setColumnWidthConstraints({QTextLength(QTextLength::FixedLength, keyWidth),
                                      QTextLength(QTextLength::VariableLength, 0)});
    const bool previous = suppressEdits_;
    suppressEdits_ = true;
    if (document_->isUndoAvailable()) {
      QTextCursor transaction(document_);
      transaction.joinPreviousEditBlock();
      table->setFormat(format);
      transaction.endEditBlock();
    } else {
      document_->setUndoRedoEnabled(false);
      table->setFormat(format);
      document_->setUndoRedoEnabled(true);
    }
    suppressEdits_ = previous;
  }
}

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
      HorizontalRegion region;
      region.node = format.intProperty(NodeProperty);
      region.rounded = false;
      region.rect = QRectF(0, blockRect.top(), width, blockRect.height());
      region.maximum = natural - width;
      region.scroll = qBound<qreal>(0, horizontalOffsets_.value(region.node), region.maximum);
      region.track = QRectF(12, blockRect.bottom() - 2, qMax<qreal>(24, width - 24), 4);
      updateHorizontalThumb(region.thumb, region.track, width, natural, region.scroll, region.maximum, 24);
      horizontalRegions_.append(region);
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
      HorizontalRegion region;
      region.node = format.intProperty(NodeProperty);
      region.blockPosition = block.position();
      const qreal textWidth = format.boolProperty(RawProperty) ? boxWidth : qMax<qreal>(32, boxWidth - 52);
      region.rect = QRectF(boxLeft, textBounds.top(), textWidth, textBounds.height());
      const qreal natural = codeNaturalWidth(block);
      region.maximum = qMax<qreal>(0, natural - textWidth);
      region.scroll = qBound<qreal>(0, horizontalOffsets_.value(region.node), region.maximum);
      region.track = QRectF(boxLeft + 12, textBounds.bottom() + 11, qMax<qreal>(24, boxWidth - 24), 4);
      updateHorizontalThumb(region.thumb, region.track, textWidth, natural, region.scroll, region.maximum, 24);
      if (!format.boolProperty(RawProperty)) region.copy = QRectF(boxRight - 40, textBounds.top(), 28, 28);
      horizontalRegions_.append(region);
    }
    if (quoteLevels > 0) {
      // Each nesting level owns its border. Outer borders continue through
      // deeper children (including nested code blocks) instead of splitting a callout.
      const qreal top = isCodeBlock ? codeOuterRect.top() : blockRect.top();
      const qreal height = isCodeBlock
          ? codeOuterRect.height()
          : qMax(blockRect.height(), block.layout()->lineCount() * theme::scaled(28.0)) + 6.4;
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

    HorizontalRegion region;
    region.node = tableFormat.intProperty(NodeProperty);
    region.rect = QRectF(0, rect.top(), width, rect.height());
    region.maximum = qMax<qreal>(0, rect.width() - width);
    region.scroll = qBound<qreal>(0, horizontalOffsets_.value(region.node), region.maximum);
    region.track = QRectF(12, rect.bottom() - 5, qMax<qreal>(24, width - 24), 4);
    updateHorizontalThumb(region.thumb, region.track, width, rect.width(), region.scroll, region.maximum);
    horizontalRegions_.append(region);
    TableBox box; box.rect = rect; box.rows = rowY; box.columns = colX; box.scroll = region.scroll;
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

void DocumentView::paintEvent(QPaintEvent*) {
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
      if (region.scroll < region.maximum - 0.5) {
        const QRectF rightEdge(region.rect.right() - fade, region.rect.top(), fade, region.rect.height());
        QLinearGradient grad(rightEdge.left(), 0, rightEdge.right(), 0);
        grad.setColorAt(0, clear);
        grad.setColorAt(1, bg);
        painter.fillRect(rightEdge, grad);
      }
      if (region.scroll > 0.5) {
        const QRectF leftEdge(region.rect.left(), region.rect.top(), fade, region.rect.height());
        QLinearGradient grad(leftEdge.left(), 0, leftEdge.right(), 0);
        grad.setColorAt(0, bg);
        grad.setColorAt(1, clear);
        painter.fillRect(leftEdge, grad);
      }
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
  for (const QString& key : imageCache_.keys()) if (!paintedImages_.contains(key)) imageCache_.remove(key);
  for (const QString& key : animationCache_.keys()) if (!paintedImages_.contains(key)) animationCache_.remove(key);
}

void DocumentView::resizeEvent(QResizeEvent* event) {
  // Reflow invalidates an animation's pixel destination. Let the user's resize
  // take over rather than continuing towards an obsolete heading position.
  stopHeadingScroll();
  QAbstractScrollArea::resizeEvent(event);
  if (empty_) {
    updateScrollRange();
    viewport()->update();
    return;
  }
  // A scrollbar can resize the viewport without changing the capped text column.
  if (qFuzzyCompare(document_->textWidth(), qreal(contentWidth()))) {
    updateScrollRange(); layoutRawSurfaces(); viewport()->update();
  } else relayout();
}

bool DocumentView::writeCodeClipboard(const QString& text) {
#ifdef Q_OS_WIN
  // QClipboard::setText is void. Check the actual Win32 transfer instead of
  // reporting success for a locked clipboard (or an unchanged previous value).
  const SIZE_T bytes = (SIZE_T(text.size()) + 1) * sizeof(wchar_t);
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!data) return false;
  void* target = GlobalLock(data);
  if (!target) { GlobalFree(data); return false; }
  std::memcpy(target, text.utf16(), bytes);
  GlobalUnlock(data);
  if (!OpenClipboard(reinterpret_cast<HWND>(window()->winId()))) {
    GlobalFree(data); return false;
  }
  const bool accepted = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
  CloseClipboard();
  // On success the OS owns the allocation, including after this widget closes.
  if (!accepted) GlobalFree(data);
  return accepted;
#else
  auto* clipboard = QApplication::clipboard();
  if (!clipboard) return false;
  clipboard->setText(text);
  return clipboard->ownsClipboard() && clipboard->text() == text;
#endif
}

void DocumentView::updateCopyAccessibleDescription(const QString& description) {
  setAccessibleDescription(description);
  QAccessibleEvent changed(this, QAccessible::DescriptionChanged);
  QAccessible::updateAccessibility(&changed);
}

void DocumentView::resetCodeCopyFeedback() {
  if (copyFeedbackTimer_) copyFeedbackTimer_->stop();
  const bool hadFeedback = copiedNode_ >= 0 || copyErrorNode_ >= 0;
  copiedNode_ = copyErrorNode_ = -1;
  if (hadFeedback) updateCopyAccessibleDescription(QString());
  viewport()->update();
}

void DocumentView::copyCodeText(int node, const QString& text) {
  resetCodeCopyFeedback();
  if (!copyFeedbackTimer_) {
    copyFeedbackTimer_ = new QTimer(this);
    copyFeedbackTimer_->setSingleShot(true);
    copyFeedbackTimer_->setTimerType(Qt::PreciseTimer);
    connect(copyFeedbackTimer_, &QTimer::timeout, this, &DocumentView::resetCodeCopyFeedback);
  }
  const bool copied = writeCodeClipboard(text);
  if (copied) copiedNode_ = node;
  else copyErrorNode_ = node;
  updateCopyAccessibleDescription(copied ? ui::tr("已复制") : ui::tr("复制失败，请重试或手动复制"));
  QAccessibleAnnouncementEvent announcement(this, accessibleDescription());
  QAccessible::updateAccessibility(&announcement);
  if (copied) copyFeedbackTimer_->start(2500);
  viewport()->update();
}

// The first block is the zero-height layout spacer inserted by
// BuildContext::insertLeadingZeroHeightBlock; it has no segment, and neither
// have a leading front matter table's anchor block and its cells' spacers. A
// caret or selection end inside one lets an edit merge text into a block that
// belongs to no segment, and that text is dropped on save. Returns the first
// block with a segment (where setPlan() puts the caret), or 0 when there is no
// spacer.
static int contentStartPosition(const QTextDocument* document) {
  const QTextBlock first = document->begin();
  const QTextBlock next = first.next();
  if (!next.isValid() || first.blockFormat().hasProperty(SegmentProperty)) return 0;
  for (QTextBlock block = next; block.isValid(); block = block.next())
    if (block.blockFormat().hasProperty(SegmentProperty)) return block.position();
  return next.position();
}

static void clampToContent(QTextCursor& cursor, const QTextDocument* document) {
  const int start = contentStartPosition(document);
  if (start == 0 || (cursor.anchor() >= start && cursor.position() >= start)) return;
  const int anchor = qMax(cursor.anchor(), start);
  cursor.setPosition(anchor);
  cursor.setPosition(qMax(cursor.position(), start), QTextCursor::KeepAnchor);
}

static bool isRuleBlock(const QTextBlock& block) {
  return block.isValid() && block.blockFormat().intProperty(RoleProperty) == RoleRule;
}

// Code and visible raw-source blocks serialize as block.text(). Merging another
// block into them turns images into U+FFFC and drops link targets and marks;
// merging them into a paragraph rewrites their text as inline content.
static bool keepsVerbatimText(const QTextBlock& block) {
  if (!block.isValid()) return false;
  const QTextBlockFormat format = block.blockFormat();
  return format.intProperty(RoleProperty) == RoleCode || format.boolProperty(RawProperty);
}

// Deletes a horizontal rule as a whole. Merging across it would keep the rule's
// block format (Qt keeps the earlier block's format), so the neighbouring text
// would serialize as "---" and its own segment would come out empty.
static bool removeRuleBlock(QTextDocument* document, const QTextBlock& rule) {
  const QTextBlock before = rule.previous();
  if (!isRuleBlock(rule) || !before.isValid() || QTextCursor(before).currentTable()) return false;
  QTextCursor range(document);
  range.setPosition(rule.position() - 1);  // the separator that ends `before`
  range.setPosition(rule.position() + rule.length() - 1, QTextCursor::KeepAnchor);
  range.removeSelectedText();
  return true;
}

QString DocumentView::linkAtCursor(const QTextCursor& cursor) const {
  QString href = cursor.charFormat().anchorHref();
  if (!href.isEmpty()) return href;
  QTextCursor probe = cursor;
  probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  return probe.charFormat().anchorHref();
}

void DocumentView::finishComposition() {
  if (!isComposing()) return;
  if (auto* method = QGuiApplication::inputMethod()) method->commit();
  if (isComposing()) {
    clearPreeditLayout();
    preedit_.clear();
    relayout();
    // The links skipped while the paragraph was being composed.
    if (std::exchange(wikiRefreshPending_, false)) refreshWikiLinks();
    emit contentEdited();
  }
}

void DocumentView::finishCaretAction() {
  resetCaretBlink();
  ensureCaretVisible();
}

void DocumentView::mousePressEvent(QMouseEvent* event) {
  searchSelection_ = false;
  stopHeadingScroll();
  if (empty_) {
    if (event->button() == Qt::LeftButton && emptyButtonRect_.contains(event->pos())) {
      emit openRequested();
      return;
    }
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  if (event->button() != Qt::LeftButton) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }

  finishComposition();
  const QPointF documentPoint = toDocument(event->pos());
  for (int index = 0; index < horizontalRegions_.size(); ++index) {
    auto& region = horizontalRegions_[index];
    if (!region.copy.isEmpty() && region.copy.contains(documentPoint)) {
      copyCodeText(region.node, blockTextWithNewlines(document_->findBlock(region.blockPosition)));
      return;
    }
    if (region.maximum > 0 && region.track.adjusted(0, -5, 0, 5).contains(documentPoint)) {
      draggingRegion_ = index; dragStartX_ = documentPoint.x(); dragStartScroll_ = region.scroll;
      if (!region.thumb.contains(documentPoint)) {
        horizontalOffsets_[region.node] = qBound<qreal>(0, (documentPoint.x() - region.track.left()) / region.track.width() * region.maximum, region.maximum);
        rebuildDecorations(); dragStartScroll_ = horizontalRegions_[index].scroll; viewport()->update();
      }
      return;
    }
  }

  if (mathEditor_) commitMathEditor(true);
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position < 0) return;
  if (event->modifiers() == Qt::NoModifier && !readOnly_) {
    const int math = mathObjectAt(event->pos());
    if (math >= 0 && blockEditable(document_->findBlock(math))) {
      cursor_.setPosition(math + 1);
      dragging_ = false;
      editMathAt(math);
      return;
    }
  }
  const QTextBlock taskBlock = document_->findBlock(position);
  if (event->modifiers() == Qt::NoModifier && blockEditable(taskBlock) &&
      taskBlock.blockFormat().hasProperty(TaskCheckedProperty)) {
    const auto fragment = taskBlock.begin().fragment();
    auto* layout = taskBlock.layout();
    if (fragment.isValid() && fragment.charFormat().boolProperty(ListMarkerProperty) && layout && layout->lineCount()) {
      const auto line = layout->lineAt(0);
      const QRectF bounds = document_->documentLayout()->blockBoundingRect(taskBlock);
      const qreal left = bounds.left() + line.cursorToX(0);
      const qreal right = bounds.left() + line.cursorToX(fragment.length());
      const QRectF hit(left, bounds.top() + line.y(), qMax<qreal>(16, right-left), line.height());
      if (hit.contains(documentPoint)) {
        QTextCursor change(taskBlock); change.beginEditBlock();
        auto format = taskBlock.blockFormat();
        const bool checked = !format.boolProperty(TaskCheckedProperty);
        format.setProperty(TaskCheckedProperty, checked); change.setBlockFormat(format);
        change.setPosition(fragment.position());
        change.setPosition(fragment.position()+fragment.length(), QTextCursor::KeepAnchor);
        change.insertText(checked ? QStringLiteral("\u2611  ") : QStringLiteral("\u2610  "), listMarkerFormat());
        change.endEditBlock(); cursor_ = change; dragging_ = false;
        setFocus(Qt::MouseFocusReason); finishCaretAction();
        return;
      }
    }
  }
  QTextCursor cursor(document_);
  cursor.setPosition(position);
  if (doubleClickTimer_.isValid() && doubleClickTimer_.elapsed() <= QApplication::doubleClickInterval() &&
      cursor.block().position() == doubleClickedBlock_) {
    // Select the block's own text only. BlockUnderCursor also takes the previous
    // block's separator, so typing over it merged the text into that block.
    const QTextBlock clicked = cursor.block();
    cursor.setPosition(clicked.position());
    cursor.setPosition(clicked.position() + clicked.length() - 1, QTextCursor::KeepAnchor);
    clampToContent(cursor, document_);
    cursor_ = cursor; dragging_ = false;
    doubleClickTimer_.invalidate(); setFocus(Qt::MouseFocusReason); viewport()->update(); return;
  }
  if (event->modifiers() & Qt::ShiftModifier) {
    cursor.setPosition(cursor_.anchor(), QTextCursor::KeepAnchor);
  }
  cursor_ = cursor;
  dragging_ = true;
  setFocus(Qt::MouseFocusReason);
  resetCaretBlink();
  viewport()->update();
}

void DocumentView::mouseMoveEvent(QMouseEvent* event) {
  if (empty_) {
    viewport()->setCursor(emptyButtonRect_.contains(event->pos()) ? Qt::PointingHandCursor
                                                                  : Qt::ArrowCursor);
    return;
  }
  if (draggingRegion_ >= 0 && draggingRegion_ < horizontalRegions_.size() && (event->buttons() & Qt::LeftButton)) {
    const auto& region = horizontalRegions_[draggingRegion_];
    const qreal range = region.track.width() - region.thumb.width();
    if (range > 0) horizontalOffsets_[region.node] = qBound<qreal>(0, dragStartScroll_ + (toDocument(event->pos()).x() - dragStartX_) * region.maximum / range, region.maximum);
    rebuildDecorations(); viewport()->update(); return;
  }
  if (dragging_ && (event->buttons() & Qt::LeftButton)) {
    const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
    if (position >= 0) {
      QTextCursor cursor(document_);
      cursor.setPosition(cursor_.anchor());
      cursor.setPosition(position, QTextCursor::KeepAnchor);
      cursor_ = cursor;
      viewport()->update();
    }
    return;
  }
  const QPointF documentPoint = toDocument(event->pos());
  viewport()->update();
  for (const auto& region : horizontalRegions_) {
    if ((!region.copy.isEmpty() && region.copy.contains(documentPoint)) ||
        (region.maximum > 0 && region.thumb.adjusted(-3,-4,3,4).contains(documentPoint))) {
      viewport()->setCursor(Qt::PointingHandCursor); return;
    }
  }
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  QString href;
  if (position >= 0) {
    QTextCursor probe(document_);
    probe.setPosition(qMin(position + 1, document_->characterCount() - 1));
    href = probe.charFormat().anchorHref();
  }
  viewport()->setCursor(href.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
}

void DocumentView::mouseReleaseEvent(QMouseEvent* event) {
  if (draggingRegion_ >= 0) { draggingRegion_ = -1; return; }
  if (empty_) {
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }
  const bool wasDragging = dragging_;
  dragging_ = false;
  if (!wasDragging || event->button() != Qt::LeftButton) return;
  if (cursor_.hasSelection()) return;
  if (showPreviewsAwayFromCaret()) viewport()->update();
  syncCalloutReveal();
  const QString href = linkAtCursor(cursor_);
  if (!href.isEmpty() && (event->modifiers() & Qt::ControlModifier)) { emit linkActivated(href); return; }
  if (previewMode_ && readOnly_ && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier)))
    emit sourceEditRequested();
}

void DocumentView::mouseDoubleClickEvent(QMouseEvent* event) {
  if (empty_) return;
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position < 0) return;
  QTextCursor cursor(document_);
  cursor.setPosition(position);
  cursor.select(QTextCursor::WordUnderCursor);
  doubleClickTimer_.start(); doubleClickedBlock_ = cursor.block().position();
  cursor_ = cursor;
  viewport()->update();
}

bool DocumentView::focusNextPrevChild(bool next) {
  const int role=cursor_.blockFormat().intProperty(RoleProperty);
  if(!empty_ && !readOnly_ && (role==RoleCode || role==RoleListItem || cursor_.currentTable()))return false;
  return QAbstractScrollArea::focusNextPrevChild(next);
}

bool DocumentView::handleReadOnlyOrEmptyKey(QKeyEvent* event) {
  if (empty_) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
        event->key() == Qt::Key_Space) {
      event->accept();
      emit openRequested();
      return true;
    }
    QAbstractScrollArea::keyPressEvent(event);
    return true;
  }

  if (previewMode_ && readOnly_ && event->modifiers() == Qt::NoModifier &&
      (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
       event->key() == Qt::Key_Space)) {
    emit sourceEditRequested();
    event->accept();
    return true;
  }

  if (readOnly_ &&
      (event->matches(QKeySequence::Cut) || event->matches(QKeySequence::Paste) ||
       event->matches(QKeySequence::Undo) || event->matches(QKeySequence::Redo) ||
       event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete ||
       event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
       (!event->text().isEmpty() && !(event->modifiers() & Qt::ControlModifier)))) {
    event->ignore();
    return true;
  }
  return false;
}

namespace {

bool blockContainsInlineImage(const QTextBlock& block) {
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto character = it.fragment().charFormat();
    if (character.objectType() == SafeInlineImageObjectType || character.isImageFormat() ||
        character.objectType() == MathObjectType) {
      return true;
    }
  }
  return false;
}

// Ordered list markers are literal text. After an item is inserted, removed
// or moved, number the whole list again the way serialization will write it,
// so the screen matches the saved file without reopening it.
void renumberOrderedList(const QTextBlock& anchor) {
  const auto segmentOfBlock = [](const QTextBlock& block) {
    return block.isValid() && block.blockFormat().hasProperty(SegmentProperty)
               ? block.blockFormat().intProperty(SegmentProperty) : -1;
  };
  const int segment = segmentOfBlock(anchor);
  if (segment < 0) return;
  QTextBlock block = anchor;
  while (segmentOfBlock(block.previous()) == segment) block = block.previous();
  QHash<int, int> numbers;
  int previousDepth = -1;
  for (; segmentOfBlock(block) == segment; block = block.next()) {
    QTextBlockFormat format = block.blockFormat();
    const bool list = format.hasProperty(ListNumberProperty) || format.intProperty(RoleProperty) == RoleListItem;
    if (!list) continue;
    const int depth = format.hasProperty(ListDepthProperty) ? format.intProperty(ListDepthProperty) : -1;
    if (depth <= previousDepth) {
      for (int key : numbers.keys()) if (key > depth) numbers.remove(key);
    }
    previousDepth = depth;
    if (!format.boolProperty(ListOrderedProperty)) continue;
    const int number = numbers.contains(depth) ? numbers.value(depth) : format.intProperty(ListNumberProperty);
    numbers[depth] = number + 1;
    if (format.hasProperty(TaskCheckedProperty)) {
      if (format.intProperty(ListNumberProperty) != number) {
        format.setProperty(ListNumberProperty, number);
        QTextCursor(block).setBlockFormat(format);
      }
      continue;
    }
    const QString marker = QStringLiteral("%1. ").arg(number);
    auto it = block.begin();
    if (it.atEnd() || !it.fragment().charFormat().boolProperty(ListMarkerProperty)) continue;
    const QTextFragment fragment = it.fragment();
    if (fragment.text() == marker && format.intProperty(ListNumberProperty) == number) continue;
    const QTextCharFormat markerFormat = fragment.charFormat();
    QTextCursor edit(block);
    edit.setPosition(fragment.position());
    edit.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    edit.insertText(marker, markerFormat);
    format = block.blockFormat();
    format.setProperty(ListNumberProperty, number);
    format.setTextIndent(-QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(marker));
    QTextCursor(block).setBlockFormat(format);
  }
}

// The first item of an ordered list hands its number to the next item at its
// level when it leaves the list, so "1. one / 2. two" without "one" becomes
// "1. two", not "2. two".
void handOnFirstOrderedNumber(const QTextBlock& block) {
  const auto segmentOfBlock = [](const QTextBlock& other) {
    return other.isValid() && other.blockFormat().hasProperty(SegmentProperty)
               ? other.blockFormat().intProperty(SegmentProperty) : -1;
  };
  const auto format = block.blockFormat();
  if (!format.boolProperty(ListOrderedProperty) || !format.hasProperty(ListDepthProperty)) return;
  const int segment = segmentOfBlock(block);
  const auto listBlock = [&](const QTextBlock& other) {
    return other.isValid() && segmentOfBlock(other) == segment && other.blockFormat().hasProperty(ListDepthProperty);
  };
  const int depth = format.intProperty(ListDepthProperty);
  for (auto before = block.previous(); listBlock(before); before = before.previous()) {
    const int beforeDepth = before.blockFormat().intProperty(ListDepthProperty);
    if (beforeDepth < depth) break;
    if (beforeDepth == depth) return;
  }
  for (auto after = block.next(); listBlock(after); after = after.next()) {
    auto afterFormat = after.blockFormat();
    const int afterDepth = afterFormat.intProperty(ListDepthProperty);
    if (afterDepth < depth) return;
    if (afterDepth > depth) continue;
    if (afterFormat.boolProperty(ListOrderedProperty)) {
      afterFormat.setProperty(ListNumberProperty, format.intProperty(ListNumberProperty));
      QTextCursor(after).setBlockFormat(afterFormat);
    }
    return;
  }
}

void removeLeadingListMarker(const QTextBlock& block) {
  QTextCursor marker(block);
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    if (!fragment.charFormat().boolProperty(ListMarkerProperty)) break;
    marker.setPosition(fragment.position());
    marker.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    marker.removeSelectedText();
    break;
  }
}

void restyleBlockFragments(const QTextBlock& block, const QTextBlockFormat& format, int level) {
  const bool heading = format.intProperty(RoleProperty) == RoleHeading;
  const int size = heading ? headingFontSize(level) : kBody;
  const bool isCodeBlock = format.intProperty(RoleProperty) == RoleCode;
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto fragment = it.fragment();
    auto character = fragment.charFormat();
    character.setFont(character.boolProperty(InlineCodeProperty) || isCodeBlock
                          ? theme::monoFont(kCode)
                          : theme::bodyFont(size));
    character.setFontWeight(
        heading || character.boolProperty(MarkBoldProperty) ? QFont::DemiBold : QFont::Normal);
    character.setFontItalic(character.boolProperty(MarkItalicProperty));
    character.setFontStrikeOut(character.boolProperty(MarkStrikeProperty));
    if (!(character.hasProperty(QTextFormat::ForegroundBrush) &&
          character.foreground().color() == Qt::transparent)) {
      character.clearProperty(QTextFormat::ForegroundBrush);
    }
    QTextCursor span(block);
    span.setPosition(fragment.position());
    span.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    span.setCharFormat(character);
  }
}

}  // namespace

bool DocumentView::handleBlockStructureShortcut(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable) return false;
  using shortcuts::Action;
  const Action action = shortcuts::matchAny(
      event, {Action::CodeBlock, Action::Paragraph, Action::Heading1, Action::Heading2, Action::Heading3,
              Action::Heading4, Action::Heading5, Action::Heading6, Action::OrderedList, Action::BulletList,
              Action::Quote});
  return action != Action::Count && applyBlockStructureAction(static_cast<int>(action));
}

bool DocumentView::applyBlockStructureAction(int rawAction) {
  using shortcuts::Action;
  const auto action = static_cast<Action>(rawAction);
  const bool codeKey = action == Action::CodeBlock;
  const bool headingKey = action == Action::Paragraph ||
                          (action >= Action::Heading1 && action <= Action::Heading6);
  const bool listKey = action == Action::OrderedList || action == Action::BulletList;
  const bool quoteKey = action == Action::Quote;
  if (!(headingKey || listKey || quoteKey || codeKey)) return false;
  if (protectNestedStructure(cursor_)) return true;

  QVector<QTextBlock> blocks;
  for (auto block = document_->findBlock(cursor_.selectionStart());
       block.isValid() && block.position() <= cursor_.selectionEnd(); block = block.next()) {
    if (cursor_.hasSelection() && block.position() == cursor_.selectionEnd()) break;
    const auto format = block.blockFormat();
    if (format.boolProperty(RawProperty) || format.intProperty(RoleProperty) == RoleTable ||
        format.intProperty(RoleProperty) == RoleImage) {
      continue;
    }
    blocks.append(block);
    if (!cursor_.hasSelection()) break;
  }

  const int level = action == Action::Paragraph ? 0
                    : headingKey ? static_cast<int>(action) - static_cast<int>(Action::Heading1) + 1
                                 : 0;
  const bool ordered = action == Action::OrderedList;
  const auto initial = cursor_.blockFormat();
  const bool lift =
      codeKey ? initial.intProperty(RoleProperty) == RoleCode
      : headingKey ? (initial.intProperty(RoleProperty) == RoleHeading &&
                      initial.intProperty(HeadingLevelProperty) == level)
      : listKey ? (initial.intProperty(RoleProperty) == RoleListItem &&
                   initial.boolProperty(ListOrderedProperty) == ordered)
                : initial.intProperty(QuoteDepthProperty) > 0;

  cursor_.beginEditBlock();
  int number = 1;
  for (const auto& block : blocks) {
    auto format = block.blockFormat();
    bool hasImage = blockContainsInlineImage(block);
    // Code serializes plain text. Convert image objects to their Markdown
    // spelling first, within this same undo transaction, rather than losing
    // their alt text, destination and title as an object replacement glyph.
    if (codeKey && !lift && hasImage) {
      QString literal = inlineMarkdown(block);
      literal.replace(QLatin1Char('\n'), QChar::LineSeparator);
      QTextCursor replacement(block);
      replacement.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
      replacement.insertText(literal, bodyFormat());
      hasImage = false;
    }
    if (!quoteKey) {
      removeLeadingListMarker(block);
      for (int property :
           {ListNumberProperty, ListDepthProperty, ListOrderedProperty, ListDelimiterProperty,
            NewListItemProperty, HeadingLevelProperty, TaskCheckedProperty, ListLooseProperty}) {
        format.clearProperty(property);
      }
      format.setProperty(RoleProperty, RoleBody);
      format.setTextIndent(0);
      format.setLineHeight(theme::scaled(28), QTextBlockFormat::FixedHeight);
      format.setTopMargin(16);
      format.setBottomMargin(0);
    } else {
      const int nextQuoteDepth = lift ? qMax(0, format.intProperty(QuoteDepthProperty) - 1)
                                      : format.intProperty(QuoteDepthProperty) + 1;
      format.setProperty(QuoteDepthProperty, nextQuoteDepth);
      if (!format.hasProperty(ListDepthProperty)) {
        format.setTextIndent(nextQuoteDepth == 0 && format.intProperty(RoleProperty) == RoleBody
                                 ? chineseFirstLineIndent(block.text())
                                 : 0);
      }
    }
    if (codeKey && !lift) {
      format.setProperty(RoleProperty, RoleCode);
      format.setProperty(CodeLanguageProperty, QString());
      format.setLineHeight(theme::scaled(25.6), QTextBlockFormat::FixedHeight);
      format.setTopMargin(32);
      format.setBottomMargin(16);
      format.setNonBreakableLines(true);
    } else if (codeKey && lift) {
      format.setNonBreakableLines(false);
      format.clearProperty(CodeLanguageProperty);
    }
    if (headingKey && level && !lift) {
      format.setProperty(RoleProperty, RoleHeading);
      format.setProperty(HeadingLevelProperty, level);
      format.setLineHeight(theme::scaled(headingFontSize(level) * 1.3), QTextBlockFormat::FixedHeight);
      format.setTopMargin(block.previous().previous().isValid() ? 32 : 0);
    }
    if (listKey && !lift) {
      format.setProperty(RoleProperty, RoleListItem);
      format.setProperty(ListDepthProperty, 0);
      format.setProperty(ListOrderedProperty, ordered);
      format.setProperty(ListNumberProperty, number++);
      format.setProperty(ListDelimiterProperty, QStringLiteral("."));
      format.setProperty(NewListItemProperty, true);
      format.setTopMargin(0);
    }
    format.setLeftMargin(format.intProperty(QuoteDepthProperty) * 18 +
                         (format.hasProperty(ListDepthProperty)
                              ? 24 * (format.intProperty(ListDepthProperty) + 1)
                              : 0) +
                         (format.intProperty(RoleProperty) == RoleCode ? 16 : 0));
    // A text-only fixed line height clips inline images after a structure
    // change. Keep the normal text height as a minimum for these blocks.
    if (hasImage && format.lineHeightType() == QTextBlockFormat::FixedHeight) {
      format.setLineHeight(format.lineHeight(), QTextBlockFormat::MinimumHeight);
    }
    format.setProperty(StructureChangedProperty, true);
    QTextCursor change(block);
    change.setBlockFormat(format);
    restyleBlockFragments(block, format, level);
    if (listKey && !lift) {
      const QString marker =
          ordered ? QString::number(format.intProperty(ListNumberProperty)) + QStringLiteral(". ")
                  : QStringLiteral("\u2022  ");
      format.setTextIndent(-QFontMetricsF(theme::bodyFont(kBody)).horizontalAdvance(marker));
      QTextCursor item(block);
      item.setBlockFormat(format);
      auto mark = bodyFormat();
      mark.setProperty(ListMarkerProperty, true);
      item.insertText(marker, mark);
    }
  }
  cursor_.endEditBlock();
  if (highlighter_) {
    for (const auto& block : blocks) {
      if (block.isValid()) highlighter_->rehighlightBlock(block);
    }
  }
  resetCaretBlink();
  viewport()->update();
  return true;
}

bool DocumentView::handleInlineMarkShortcut(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable) return false;
  using shortcuts::Action;
  if (shortcuts::matches(Action::Math, event)) {
    insertMath();
    return true;
  }
  const Action mark = shortcuts::matchAny(event, {Action::Bold, Action::Italic, Action::InlineCode, Action::Strike});
  if (mark == Action::Count) return false;
  if (isFrontMatterBlock(cursor_.block())) return true;  // plain source text: no marks

  QTextCharFormat format;
  const int property = mark == Action::InlineCode ? InlineCodeProperty
                       : mark == Action::Bold     ? MarkBoldProperty
                       : mark == Action::Italic   ? MarkItalicProperty
                                                  : MarkStrikeProperty;
  const bool enabled = !cursor_.charFormat().boolProperty(property);
  format.setProperty(property, enabled);
  if (property == InlineCodeProperty) {
    format.setFont(enabled ? theme::monoFont(kCode) : theme::bodyFont(kBody));
    if (enabled) {
      for (int mark : {MarkBoldProperty, MarkItalicProperty, MarkStrikeProperty}) {
        format.setProperty(mark, false);
      }
      format.setFontWeight(QFont::Normal);
      format.setFontItalic(false);
      format.setFontStrikeOut(false);
      format.setAnchor(false);
      format.setAnchorHref(QString());
    }
  }
  if (property == MarkBoldProperty) {
    format.setFontWeight(
        enabled || cursor_.blockFormat().intProperty(RoleProperty) == RoleHeading
            ? QFont::DemiBold
            : QFont::Normal);
  }
  if (property == MarkItalicProperty) format.setFontItalic(enabled);
  if (property == MarkStrikeProperty) format.setFontStrikeOut(enabled);
  // Code is never a link: a merge cannot remove a link's properties, so the
  // code text loses them one piece at a time (a renamed note's link would
  // otherwise come back to life inside it). The pieces are found before the
  // merge, which already turns the anchor off: wiki links, and Markdown links
  // by their reference, title or address.
  const auto linkPiece = [](const QTextCharFormat& piece) {
    return piece.isAnchor() || piece.hasProperty(WikiLinkProperty) || piece.hasProperty(LinkReferenceProperty) ||
           piece.hasProperty(LinkTitleProperty) || !piece.anchorHref().isEmpty();
  };
  QVector<QPair<int, int>> linkRanges;
  const bool clearLinks = property == InlineCodeProperty && enabled;
  if (clearLinks && cursor_.hasSelection()) {
    const int from = cursor_.selectionStart(), to = cursor_.selectionEnd();
    for (QTextBlock block = document_->findBlock(from); block.isValid() && block.position() < to; block = block.next()) {
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        if (!fragment.isValid()) continue;
        const int start = qMax(from, fragment.position());
        const int end = qMin(to, fragment.position() + fragment.length());
        if (start < end && linkPiece(fragment.charFormat())) linkRanges.append({start, end});
      }
    }
  }
  cursor_.beginEditBlock();
  cursor_.mergeCharFormat(format);
  if (clearLinks) {
    if (cursor_.hasSelection()) {
      QVector<QPair<QPair<int, int>, QTextCharFormat>> pieces;
      for (const auto& range : linkRanges) {
        // The merged formats, piece by piece (the merge may have split them).
        for (QTextBlock block = document_->findBlock(range.first); block.isValid() && block.position() < range.second;
             block = block.next()) {
          for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid()) continue;
            const int start = qMax(range.first, fragment.position());
            const int end = qMin(range.second, fragment.position() + fragment.length());
            if (start >= end) continue;
            QTextCharFormat piece = fragment.charFormat();
            clearLinkFormat(piece);
            pieces.append({{start, end}, piece});
          }
        }
      }
      QTextCursor edit(document_);
      for (const auto& piece : pieces) {
        edit.setPosition(piece.first.first);
        edit.setPosition(piece.first.second, QTextCursor::KeepAnchor);
        edit.setCharFormat(piece.second);
      }
    } else {
      QTextCharFormat typing = cursor_.charFormat();
      clearLinkFormat(typing);
      cursor_.setCharFormat(typing);
    }
  }
  cursor_.endEditBlock();
  viewport()->update();
  return true;
}

bool DocumentView::handleCodeBlockKey(QKeyEvent* event, bool editable) {
  if (readOnly_ || !editable ||
      cursor_.blockFormat().intProperty(RoleProperty) != RoleCode ||
      cursor_.blockFormat().boolProperty(RawProperty)) {
    return false;
  }
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const bool atStart = cursor_.position() == cursor_.block().position();
  const bool atEnd =
      cursor_.position() == cursor_.block().position() + cursor_.block().length() - 1;

  if (event->key() == Qt::Key_Backspace && !cursor_.hasSelection() && atStart &&
      (cursor_.block().text().isEmpty() || !cursor_.block().previous().previous().isValid())) {
    applyBlockStructureAction(static_cast<int>(shortcuts::Action::CodeBlock));
    return true;
  }

  if (!cursor_.hasSelection() && !shift && !control &&
      ((event->key() == Qt::Key_Up && atStart && !cursor_.block().previous().previous().isValid()) ||
       (event->key() == Qt::Key_Down && atEnd &&
        (!cursor_.block().next().isValid() || segmentOf(cursor_.block().next()) < 0)))) {
    if (protectNestedStructure(cursor_)) return true;
    const bool before = event->key() == Qt::Key_Up;
    cursor_.beginEditBlock();
    auto original = cursor_.blockFormat();
    original.setProperty(StructureChangedProperty, true);
    const QTextBlockFormat body = changedBodyBlock(cursor_.block(), segmentOf(cursor_.block()));
    cursor_.insertBlock(before ? original : body, before ? cursor_.charFormat() : bodyFormat());
    if (before) {
      cursor_.movePosition(QTextCursor::PreviousBlock);
      cursor_.setBlockFormat(body);
      cursor_.setCharFormat(bodyFormat());
    }
    cursor_.endEditBlock();
    ensureCaretVisible();
    return true;
  }

  if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return true;
    const bool outdent = shift || event->key() == Qt::Key_Backtab;
    if (cursor_.hasSelection()) {
      // Indent only inside this one code block. A selection reaching into a
      // neighbouring block would be re-inserted as plain text and joined.
      const QTextBlock first = document_->findBlock(cursor_.selectionStart());
      if (first != document_->findBlock(cursor_.selectionEnd()) || !blockEditable(first) ||
          first.blockFormat().intProperty(RoleProperty) != RoleCode || first.blockFormat().boolProperty(RawProperty))
        return true;
      QString selected = cursor_.selectedText();
      selected.replace(QChar::ParagraphSeparator, QChar::LineSeparator);
      auto lines = selected.split(QChar::LineSeparator);
      for (auto& line : lines) {
        if (outdent) {
          int count = 0;
          while (count < 2 && count < line.size() && line.at(count) == QLatin1Char(' ')) ++count;
          line.remove(0, count);
        } else {
          line.prepend(QStringLiteral("  "));
        }
      }
      cursor_.beginEditBlock();
      cursor_.insertText(lines.join(QChar::LineSeparator));
      cursor_.endEditBlock();
    } else if (!outdent) {
      insertTyped(QStringLiteral("  "));
    } else {
      const auto block = cursor_.block();
      const QString text = block.text();
      const int offset = cursor_.position() - block.position();
      const int start = offset ? text.lastIndexOf(QChar::LineSeparator, offset - 1) + 1 : 0;
      int count = 0;
      while (count < 2 && start + count < text.size() && text.at(start + count) == QLatin1Char(' ')) {
        ++count;
      }
      if (count) {
        QTextCursor line(block);
        line.setPosition(block.position() + start);
        line.setPosition(block.position() + start + count, QTextCursor::KeepAnchor);
        line.removeSelectedText();
      }
    }
    ensureCaretVisible();
    return true;
  }
  return false;
}

bool DocumentView::handleStructuralKey(QKeyEvent* event, bool editable) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const bool isReturn = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
  const bool isTab = event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab;

  // A front matter value is one YAML line, so Return never breaks it: like a
  // form, it moves to the end of the next row's value, and from the last row
  // to the start of the document body. The file is not changed.
  if (isReturn && isFrontMatterCell(cursor_.block())) {
    QTextTable* table = cursor_.currentTable();
    const int row = table ? table->cellAt(cursor_).row() : -1;
    if (table && row + 1 < table->rows()) {
      cursor_ = table->cellAt(row + 1, 1).lastCursorPosition();
    } else if (table) {
      QTextBlock next = table->lastCursorPosition().block().next();
      while (next.isValid() && (!holdsEditableText(next) || segmentOf(next) == segmentOf(cursor_.block()))) next = next.next();
      if (next.isValid()) cursor_ = QTextCursor(next);
    }
    typingContinuation_ = false;
    finishCaretAction();
    return true;
  }
  if (isTab && isFrontMatterCell(cursor_.block())) {
    // Tab moves between cells but never adds a row the file has no line for.
    QTextTable* table = cursor_.currentTable();
    const auto cell = table ? table->cellAt(cursor_) : QTextTableCell();
    const int index = cell.row() * 2 + cell.column() + (shift || event->key() == Qt::Key_Backtab ? -1 : 1);
    if (table && index >= 0 && index < table->rows() * 2) {
      cursor_ = table->cellAt(index / 2, index % 2).lastCursorPosition();
      cursor_.movePosition(QTextCursor::StartOfBlock);
    }
    finishCaretAction();
    return true;
  }

  // Ctrl+Return (with or without Shift) leaves a code block; elsewhere it and Shift+Return break the line.
  if (isReturn && editable && (control ? cursor_.blockFormat().intProperty(RoleProperty) != RoleCode : shift)) {
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return true;
    cursor_.beginEditBlock();
    if (removeSelectionForEdit(cursor_)) cursor_.insertText(QString(QChar::LineSeparator));
    cursor_.endEditBlock();
    finishCaretAction();
    return true;
  }

  if (isReturn && control && editable) {
    if (protectNestedStructure(cursor_)) return true;
    cursor_.movePosition(QTextCursor::EndOfBlock);
    cursor_.insertBlock(changedBodyBlock(cursor_.block(), segmentOf(cursor_.block())), bodyFormat());
    finishCaretAction();
    return true;
  }

  if (isTab && editable && cursor_.currentTable()) {
    QTextTable* table = cursor_.currentTable();
    const auto cell = table->cellAt(cursor_);
    const bool backward = shift || event->key() == Qt::Key_Backtab;
    const int index = cell.row() * table->columns() + cell.column() + (backward ? -1 : 1);
    if (index < 0) return true;
    if (index >= table->rows() * table->columns()) {
      cursor_.beginEditBlock();
      const auto prototype = cursor_.blockFormat();
      table->appendRows(1);
      for (int column = 0; column < table->columns(); ++column) {
        QTextCursor cellCursor = table->cellAt(table->rows() - 1, column).firstCursorPosition();
        auto format = prototype;
        format.setProperty(TableRowProperty, table->rows() - 1);
        format.setProperty(TableColumnProperty, column);
        cellCursor.setBlockFormat(format);
        cellCursor.setCharFormat(bodyFormat());
      }
      cursor_.endEditBlock();
    }
    cursor_ = table->cellAt(index / table->columns(), index % table->columns()).lastCursorPosition();
    cursor_.movePosition(QTextCursor::StartOfBlock);
    finishCaretAction();
    return true;
  }

  if (isTab && editable && cursor_.blockFormat().intProperty(RoleProperty) == RoleListItem) {
    changeListLevel(shift || event->key() == Qt::Key_Backtab ? -1 : 1);
    return true;
  }

  if (event->key() == Qt::Key_Tab && editable &&
      cursor_.blockFormat().intProperty(RoleProperty) == RoleCode) {
    insertTyped(QStringLiteral("  "));
    return true;
  }

  return false;
}

bool DocumentView::handleClipboardAndHistoryKey(QKeyEvent* event, bool editable) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;

  if (event->matches(QKeySequence::Copy)) {
    copySelection();
    return true;
  }
  if (event->matches(QKeySequence::Cut)) {
    if (cursor_.hasSelection()) {
      copySelection();
      deleteBackward();
      finishCaretAction();
    }
    return true;
  }
  if (event->matches(QKeySequence::Paste)) {
    if (editable || cursor_.hasSelection()) insertTyped(QApplication::clipboard()->text());
    return true;
  }
  if (event->matches(QKeySequence::Undo) && !(control && shift && event->key() == Qt::Key_Z)) {
    document_->undo(&cursor_);
    finishCaretAction();
    return true;
  }
  if (!readOnly_ &&
      (event->matches(QKeySequence::Redo) || (control && shift && event->key() == Qt::Key_Z))) {
    document_->redo(&cursor_);
    finishCaretAction();
    return true;
  }
  if (event->matches(QKeySequence::SelectAll)) {
    QTextCursor cursor(document_);
    const int start = contentStartPosition(document_);
    if (start > 0) cursor.setPosition(start); else cursor.movePosition(QTextCursor::NextBlock);
    cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    cursor_ = cursor;
    viewport()->update();
    return true;
  }
  if (event->key() == Qt::Key_Escape) {
    if (cursor_.hasSelection()) {
      cursor_.clearSelection();
      viewport()->update();
    }
    return true;
  }
  return false;
}

bool DocumentView::handleNavigationAndEditKey(QKeyEvent* event) {
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
  const QTextCursor::MoveMode moveMode =
      shift ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor;

  switch (event->key()) {
    case Qt::Key_Left:
      moveCursor(control ? QTextCursor::WordLeft : QTextCursor::Left, moveMode);
      return true;
    case Qt::Key_Right:
      moveCursor(control ? QTextCursor::WordRight : QTextCursor::Right, moveMode);
      return true;
    case Qt::Key_Up:
      moveCursor(QTextCursor::Up, moveMode);
      return true;
    case Qt::Key_Down:
      moveCursor(QTextCursor::Down, moveMode);
      return true;
    case Qt::Key_Home:
      if (!control) {
        moveCursor(QTextCursor::StartOfLine, moveMode);
      } else {
        moveCursor(QTextCursor::Start, moveMode);
        while (segmentOf(cursor_.block()) < 0 && cursor_.block().next().isValid())
          moveCursor(QTextCursor::NextBlock, moveMode);
      }
      return true;
    case Qt::Key_End:
      moveCursor(control ? QTextCursor::End : QTextCursor::EndOfLine, moveMode);
      return true;
    case Qt::Key_Backspace:
      if (control && !cursor_.hasSelection()) {
        cursor_.movePosition(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
      }
      deleteBackward();
      return true;
    case Qt::Key_Delete:
      if (control && !cursor_.hasSelection()) {
        cursor_.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
      }
      deleteForward();
      return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (!control) {
        splitBlockAtCursor();
        return true;
      }
      break;
    case Qt::Key_PageDown:
    case Qt::Key_PageUp: {
      const bool down = event->key() == Qt::Key_PageDown;
      cursor_.movePosition(down ? QTextCursor::Down : QTextCursor::Up, moveMode,
                           qMax(1, viewport()->height() / 28 - 1));
      verticalScrollBar()->setValue(verticalScrollBar()->value() +
                                    (down ? 1 : -1) * viewport()->height() * 9 / 10);
      finishCaretAction();
      return true;
    }
    default:
      break;
  }

  if (!control && !event->text().isEmpty() && event->text().at(0).isPrint()) {
    insertTyped(event->text());
    return true;
  }
  return false;
}

void DocumentView::keyPressEvent(QKeyEvent* event) {
  // While an input method composes, its keys are its own, not the list's.
  if (keyInterceptor && !isComposing() && keyInterceptor(event)) return;
  searchSelection_ = false;
  stopHeadingScroll();
  if (handleReadOnlyOrEmptyKey(event)) return;

  if (event->text().isEmpty() || (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
    typingContinuation_ = false;
  }
  const bool editable = blockEditable(cursor_.block());

  // Alt+Return link activation precedes structure/code shortcuts, matching original dispatch order.
  if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
      (event->modifiers() & Qt::AltModifier)) {
    const QString href = linkAtCursor(cursor_);
    if (!href.isEmpty()) emit linkActivated(href);
    return;
  }
  if (handleBlockStructureShortcut(event, editable)) return;
  if (handleInlineMarkShortcut(event, editable)) return;
  if (handleCodeBlockKey(event, editable)) return;
  if (handleStructuralKey(event, editable)) return;
  if (handleClipboardAndHistoryKey(event, editable)) return;
  if (handleNavigationAndEditKey(event)) return;

  QAbstractScrollArea::keyPressEvent(event);
}

QJsonObject DocumentView::selectionMime() const {
  if(!cursor_.hasSelection())return {};
  bool hasImage = false;
  for (QTextBlock block = document_->findBlock(cursor_.selectionStart()); block.isValid() && block.position() < cursor_.selectionEnd(); block = block.next())
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (fragment.position() < cursor_.selectionEnd() && fragment.position() + fragment.length() > cursor_.selectionStart() &&
          fragment.charFormat().hasProperty(ImageSourceProperty)) hasImage = true;
    }
  if (hasImage) {
    // Export semantic images, never the painted failure label. The isolated
    // document cannot load filesystem/network resources while producing HTML.
    SafeImageDocument copy(nullptr); QTextCursor insertion(&copy);
    insertion.insertFragment(QTextDocumentFragment(cursor_));
    struct ImageExport { int position; QTextCharFormat format; };
    QVector<ImageExport> images;
    for (QTextBlock block = copy.begin(); block.isValid(); block = block.next())
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const auto fragment = it.fragment();
        if (fragment.charFormat().hasProperty(ImageSourceProperty))
          for (int i = 0; i < fragment.length(); ++i)
            images.append({fragment.position() + i, fragment.charFormat()});
      }
    QString text = copy.toPlainText();
    for (int i = images.size() - 1; i >= 0; --i) {
      const auto& item = images[i]; const auto& format = item.format;
      const QString source = format.stringProperty(ImageSourceProperty);
      const QString alt = format.stringProperty(ImageAltProperty);
      const QString title = format.stringProperty(ImageTitleProperty);
      // Match ProseMirror's textBetween default: image leaves contribute no
      // plain text, while HTML carries the complete semantic image.
      text.remove(item.position, 1);
      QTextImageFormat exported; exported.setName(source);
      exported.setProperty(QTextFormat::ImageAltText, alt);
      exported.setProperty(QTextFormat::ImageTitle, title);
      QTextCursor image(&copy); image.setPosition(item.position);
      image.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor); image.setCharFormat(exported);
    }
    QString html = copy.toHtml();
    // Legacy LocalImage exports data-local-src, not a loadable src. Preserve
    // that inert contract even for rejected schemes; Qt escaped the value.
    html.replace(QRegularExpression(QStringLiteral("(<img\\b[^>]*?)\\bsrc=")), QStringLiteral("\\1data-local-src="));
    return {{"text", text}, {"html", html}};
  }
  QString text=cursor_.selectedText();text.replace(QChar::ParagraphSeparator,QLatin1Char('\n'));text.replace(QChar::LineSeparator,QLatin1Char('\n'));
  return {{"text",text},{"html",QTextDocumentFragment(cursor_).toHtml()}};
}

void DocumentView::copySelection() {
  const auto data=selectionMime();if(data.isEmpty())return;
  auto* mime=new QMimeData;mime->setText(data.value("text").toString());mime->setHtml(data.value("html").toString());
  QApplication::clipboard()->setMimeData(mime);
}

int DocumentView::segmentOf(const QTextBlock& block) const {
  if (!block.isValid()) return -1;
  return block.blockFormat().hasProperty(SegmentProperty) ? block.blockFormat().intProperty(SegmentProperty) : -1;
}

bool DocumentView::blockEditable(const QTextBlock& block) const {
  if (readOnly_) return false;
  const int segment = segmentOf(block);
  return segment >= 0 && editableSegments_.contains(segment);
}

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
QString DocumentView::inlineMarkdown(const QTextBlock& block) const {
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
  const auto flushWiki = [&] {
    if (activeWiki.isEmpty()) return;
    const QString shown = wikiText;
    // The table writer escapes every `|` itself.
    const QString inner = wikiInnerAsShown(activeWiki.toVariantMap(), shown, inTable);
    QString text = shown.isEmpty() ? QString() : QStringLiteral("[[") + inner + QStringLiteral("]]");
    if (!text.isEmpty()) {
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
      const auto original = originalReferenceFingerprints_.constFind(referenceKey(activeReference, block.blockFormat().intProperty(NodeProperty)));
      const QString label = original != originalReferenceFingerprints_.cend() && original.value() == QCryptographicHash::hash(currentReferenceFingerprint, QCryptographicHash::Sha256)
          ? activeReference.value("textSource").toString() : referenceText;
      out += referenceMarkdown(label, activeReference);
    }
    currentReferenceFingerprint.clear();
    referenceText.clear(); referenceHref.clear(); activeReference = QJsonObject();
  };
  for (const auto& run : runs) {
    QString text = run.first;
    const QTextCharFormat format = run.second;
    if (text.isEmpty() || format.boolProperty(ListMarkerProperty)) continue;
    if (format.hasProperty(WikiLinkProperty) && format.isAnchor() && !isMathFormat(format) &&
        !format.hasProperty(ImageSourceProperty) && !format.boolProperty(InlineCodeProperty)) {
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
    }
    if (bold) text = wrapMark(text, QStringLiteral("**"));
    if (italic) text = wrapMark(text, QStringLiteral("*"));
    if (strike) text = wrapMark(text, QStringLiteral("~~"));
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
  return resolveDollars(out, besideMath);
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
    for (const QTextBlock& block : nodeBlocks_.value(id)) {
      const QTextBlockFormat format = block.blockFormat();
      if (!format.hasProperty(NodeProperty) || format.intProperty(NodeProperty) != id ||
          !format.hasProperty(TableRowProperty)) continue;
      const int row = format.intProperty(TableRowProperty), column = format.intProperty(TableColumnProperty);
      QString text = inlineMarkdown(block);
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
    return lines.join(QLatin1Char('\n'));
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
    const QString keyText = !keyQuote.isEmpty()       ? quoteYaml(key, keyQuote)
                            : plainYamlKeySafe(key)   ? key
                                                      : quoteYaml(key, QStringLiteral("\""));
    const QString valueText = !quote.isEmpty()           ? quoteYaml(value, quote)
                              : plainYamlValueSafe(value) ? value
                                                          : quoteYaml(value, QStringLiteral("\""));
    // A value typed after a bare `key:` needs the space YAML requires.
    if (separator == QStringLiteral(":") && !valueText.isEmpty()) separator += QLatin1Char(' ');
    lines.append(keyText + separator + valueText + format.stringProperty(FrontMatterTrailProperty));
  }
  return lines.join(QLatin1Char('\n')) + close;
}

QString DocumentView::serializeSegment(int segment) const {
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

void DocumentView::snapshotBlocks() {
  blockSnapshot_.clear(); nodeBlocks_.clear(); segmentBlocks_.clear();
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const int segment = segmentOf(block);
    blockSnapshot_.append({block.position(), block.position() + block.length() - 1, segment,block.blockFormat().hasProperty(NodeProperty)?block.blockFormat().intProperty(NodeProperty):-1,block.blockFormat().intProperty(RoleProperty)});
    if(segment>=0)segmentBlocks_[segment].append(block);
    const auto format=block.blockFormat();
    if(format.hasProperty(NodeProperty))nodeBlocks_[format.intProperty(NodeProperty)].append(block);
  }
}

void DocumentView::refreshAfterEdit() {
  if (building_ || empty_) return;
  const bool previous = suppressEdits_;
  suppressEdits_ = true;
  if (refreshParagraphIndents(fullGeometryPending_ ? QTextBlock() : pendingGeometryBlock_)) fullGeometryPending_ = true;
  if(!fullGeometryPending_ && pendingGeometryBlock_.isValid())refreshBlockGeometry(pendingGeometryBlock_);
  else relayout();
  pendingGeometryBlock_=QTextBlock();fullGeometryPending_=false;
  suppressEdits_ = previous;
  applySearchHighlight(query_);
  ensureCaretVisible();
}

QString DocumentView::selectedText() const {
  if (isComposing() || !cursor_.hasSelection() ||
      document_->findBlock(cursor_.selectionStart()) != document_->findBlock(cursor_.selectionEnd())) return {};
  QString text = cursor_.selectedText();
  if (text.contains(QChar::ObjectReplacementCharacter) || text.contains(QChar::LineSeparator)) return {};
  return text;
}

static void intersectCharFormat(QTextCharFormat& target, const QTextCharFormat& other) {
  const auto properties = target.properties();
  for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
    if (other.property(it.key()) != it.value()) target.clearProperty(it.key());
  }
}

void DocumentView::replaceRange(QTextCursor& range, const QString& replacement) {
  // Like typing, a replacement never breaks a front matter cell's YAML line.
  const QString text = isFrontMatterCell(document_->findBlock(range.selectionStart())) ? singleYamlLine(replacement) : replacement;
  QTextCharFormat format;
  bool first = true;
  for (int position = range.selectionStart(); position < range.selectionEnd(); ++position) {
    QTextCursor probe(document_); probe.setPosition(position); probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    if (first) { format = probe.charFormat(); first = false; }
    else intersectCharFormat(format, probe.charFormat());
  }
  if (first) format = range.charFormat();
  for (int prop : {ListMarkerProperty, ImageSourceProperty, ImageAltProperty, ImageTitleProperty,
                   ImageReferenceProperty, ImageAltSourceProperty, ImageAltOriginalProperty}) {
    format.clearProperty(prop);
  }
  if (isMathFormat(format)) format = plainAfterMath(format);
  range.insertText(text, format);
}

bool DocumentView::replaceCurrent(const QString& replacement) {
  if (readOnly_ || isComposing() || activeMatch_ < 0 || activeMatch_ >= matches_.size()) return false;
  QTextCursor range = matches_.at(activeMatch_);
  if (replacesBlockStructure(range, replacement) && protectNestedStructure(range)) return false;
  const QString text = isFrontMatterCell(range.block()) ? singleYamlLine(replacement) : replacement;
  const bool changed = range.selectedText() != text;
  const int delta = changed ? text.size() - (range.selectionEnd() - range.selectionStart()) : 0;
  QVector<QPair<int,int>> following;
  for (int i = activeMatch_ + 1; i < matches_.size(); ++i)
    following.append({matches_[i].selectionStart() + delta, matches_[i].selectionEnd() + delta});
  if (changed) {
    range.beginEditBlock(); replaceRange(range, replacement); range.endEditBlock();
    cursor_ = range;
    refreshAfterEdit();
  }
  // Select only a surviving original range, never a match introduced by the
  // replacement. Exact endpoints matter when previously adjacent matches merge.
  activeMatch_ = -1;
  for (const auto& old : following) {
    for (int i = 0; i < matches_.size(); ++i) {
      if (matches_[i].selectionStart() == old.first && matches_[i].selectionEnd() == old.second) {
        focusSearchResult(i); return changed;
      }
    }
  }
  viewport()->update();
  return changed;
}

int DocumentView::replaceAll(const QString& replacement) {
  if (readOnly_ || isComposing()) return 0;
  const auto ranges = matches_;
  for (const auto& range : ranges)
    if (replacesBlockStructure(range, replacement) && protectNestedStructure(range)) return 0;
  const int changes = replacementChangeCount(replacement);
  if (changes == 0) return 0;
  QTextCursor transaction(document_); transaction.beginEditBlock();
  for (int i = ranges.size() - 1; i >= 0; --i) {
    QTextCursor range = ranges.at(i);
    const QString text = isFrontMatterCell(range.block()) ? singleYamlLine(replacement) : replacement;
    if (range.selectedText() != text) replaceRange(range, text);
  }
  transaction.endEditBlock();
  refreshAfterEdit();
  return changes;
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
    const QString text = inlineMarkdown(block);
    if (only.isValid() && only.charFormat().boolProperty(MathDisplayProperty) && role == RoleBody &&
        !format.hasProperty(ListDepthProperty) && !format.hasProperty(TableRowProperty))
      out = displayMathMarkdown(only.charFormat());
    else if (role == RoleHeading)
      out = QString(qBound(1, format.intProperty(HeadingLevelProperty), 6), QLatin1Char('#')) + QLatin1Char(' ') + text;
    else if (role != RoleImage && !(text.isEmpty() && format.hasProperty(ListDepthProperty)))
      out = paragraphMarkdown(text);
    else
      out = text;
  }
  if (format.hasProperty(TaskCheckedProperty))
    out.prepend(format.boolProperty(TaskCheckedProperty) ? QStringLiteral("[x] ") : QStringLiteral("[ ] "));
  return out;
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

void DocumentView::moveCursor(QTextCursor::MoveOperation operation, QTextCursor::MoveMode mode) {
  QTextCursor next = cursor_;
  if (next.hasSelection() && mode == QTextCursor::MoveAnchor &&
      (operation == QTextCursor::Left || operation == QTextCursor::Right)) {
    next.setPosition(operation == QTextCursor::Left ? next.selectionStart() : next.selectionEnd());
  } else next.movePosition(operation, mode);
  clampToContent(next, document_);
  cursor_ = next;
  finishCaretAction();
}


bool DocumentView::protectNestedStructure(const QTextCursor& range) {
  std::function<bool(const QJsonObject&, int, int)> risky = [&](const QJsonObject& node, int lists, int quotes) {
    const QString type = node.value("type").toString();
    lists += type == "list"; quotes += type == "quote";
    if (lists >= 2 && quotes > 0) return true;
    for (const auto& child : node.value("blocks").toArray()) if (risky(child.toObject(), lists, quotes)) return true;
    for (const auto& item : node.value("items").toArray())
      for (const auto& child : item.toArray()) if (risky(child.toObject(), lists, quotes)) return true;
    return false;
  };
  QSet<int> checked;
  for (QTextBlock block = document_->findBlock(range.selectionStart()); block.isValid() && block.position() <= range.selectionEnd(); block = block.next()) {
    const int segment = segmentOf(block);
    if (!checked.contains(segment)) {
      checked.insert(segment);
      if (risky(segmentModels_.value(segment), 0, 0)) {
        QToolTip::showText(viewport()->mapToGlobal(QPoint(24, 24)),
            ui::tr("此嵌套结构请在源码模式中调整，以保留原有层级。普通文字和任务勾选仍可直接编辑。"), this, QRect(), 6000);
        return true;
      }
    }
    if (!range.hasSelection()) break;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Cross-block selection edits
//
// Single-key Backspace/Delete never merge text into a rule, code/raw-source or
// placeholder block (removeRuleBlock, keepsVerbatimText, blockEditable). A
// selection that crosses a block boundary used to skip those checks and call
// removeSelectedText() directly. Qt keeps the *first* block's format when it
// joins two blocks, so the surviving text would serialize as "---", be pulled
// into a code block, or land in a block that owns no segment and vanish on
// save while the screen still showed it. Every path that replaces or deletes
// a selection (Backspace, Delete, typing, paste, input-method commit, line
// breaks, cut, accessibility) first calls prepareSelectionEdit() and then
// removes the range with removeSelectionForEdit().

static int textEnd(const QTextBlock& block) { return block.position() + block.length() - 1; }

// Blocks in different table cells (or a cell and the surrounding flow) are not
// joined by Qt; it clears cells or the whole table instead.
static bool sameCell(const QTextBlock& a, const QTextBlock& b) {
  if (!a.isValid() || !b.isValid()) return false;
  const QTextCursor first(a), second(b);
  if (first.currentFrame() != second.currentFrame()) return false;
  QTextTable* table = first.currentTable();
  return !table || table->cellAt(a.position()) == table->cellAt(b.position());
}

static bool isPlaceholderBlock(const QTextBlock& block) {
  return !block.blockFormat().hasProperty(SegmentProperty) ||
         block.blockFormat().hasProperty(RawPreviewOwnerProperty);
}

static bool selectsWholeDocument(const QTextDocument* document, int start, int end) {
  const QTextBlock firstContent = document->begin().next();
  // A leading front matter table puts blocks without a segment before the
  // first text; Select All starts after them.
  return firstContent.isValid() && start <= qMax(firstContent.position(), contentStartPosition(document)) &&
         end >= document->characterCount() - 1;
}

// The front matter key/value table, which is always the document's first frame.
static QTextTable* frontMatterTable(const QTextDocument* document) {
  const QList<QTextFrame*> frames = document->rootFrame()->childFrames();
  auto* table = frames.isEmpty() ? nullptr : qobject_cast<QTextTable*>(frames.first());
  return table && table->format().boolProperty(FrontMatterProperty) ? table : nullptr;
}

static void setOrderedSelection(QTextCursor& range, int start, int end, bool backward) {
  range.setPosition(backward ? end : start);
  range.setPosition(backward ? start : end, QTextCursor::KeepAnchor);
}

bool DocumentView::holdsEditableText(const QTextBlock& block) const {
  return block.isValid() && blockEditable(block) && block.isVisible() &&
         !block.blockFormat().hasProperty(RawPreviewOwnerProperty);
}

bool DocumentView::mergesSafely(const QTextBlock& block) const {
  return holdsEditableText(block) && !isRuleBlock(block) && !keepsVerbatimText(block);
}

namespace {
struct SelectionRemovalPlan {
  QVector<QPair<int, int>> tails;   // in-block ranges, document order
  int from = 0;                     // final range [from, end)
  bool adopt = false;               // give the joined block the last block's format
  QTextBlockFormat adoptFormat;
  bool clear = false;               // both ends consumed: leave an empty paragraph
  QTextBlockFormat clearFormat;
};
}  // namespace

// Plans the removal of [start, end) so no block whose text must not absorb
// another block's text keeps its format over joined content. Returns false
// when the range cannot be removed that way (the caller refuses the edit).
static bool planSelectionRemoval(const QTextDocument* document, int start, int end,
                                 const std::function<bool(const QTextBlock&)>& safe,
                                 SelectionRemovalPlan& plan) {
  plan = SelectionRemovalPlan();
  plan.from = start;
  for (;;) {
    const QTextBlock first = document->findBlock(plan.from);
    const QTextBlock last = document->findBlock(end);
    if (first == last || !sameCell(first, last)) return true;
    const bool tail = end < textEnd(last);
    if (safe(first) && (!tail || safe(last))) return true;
    if (plan.from == first.position()) {
      if (tail) {
        plan.adopt = true;
        plan.adoptFormat = last.blockFormat();
      } else if (first.blockFormat().hasProperty(SegmentProperty)) {
        // An empty rule or code block would still serialize as "---" or a
        // fence; an empty paragraph in the same segment serializes as nothing.
        plan.clear = true;
        plan.clearFormat = bodyBlock();
        plan.clearFormat.setProperty(SegmentProperty, first.blockFormat().intProperty(SegmentProperty));
        plan.clearFormat.setProperty(NodeProperty, first.blockFormat().intProperty(NodeProperty));
        plan.clearFormat.setProperty(StructureChangedProperty, true);
      }
      return true;
    }
    // Keep the boundary after `first`: trim its selected end and continue.
    const QTextBlock next = first.next();
    if (!next.isValid() || !sameCell(first, next)) return false;
    if (plan.from < textEnd(first)) plan.tails.append({plan.from, textEnd(first)});
    plan.from = next.position();
  }
}

DocumentView::SelectionEdit DocumentView::prepareSelectionEdit(QTextCursor& range) const {
  if (!range.hasSelection()) return SelectionEdit::Ready;
  if (readOnly_) return SelectionEdit::Refused;
  const bool backward = range.position() < range.anchor();
  const int originalStart = range.selectionStart(), originalEnd = range.selectionEnd();
  if (selectsWholeDocument(document_, originalStart, originalEnd)) return SelectionEdit::Ready;
  // Each front matter row is one YAML line. A selection reaching past one cell
  // (into another cell, the table's anchor or the body) would clear cells or
  // drop rows, so only a selection inside a single cell is edited there.
  if (QTextTable* frontMatter = frontMatterTable(document_)) {
    if (originalStart <= frontMatter->lastPosition() && originalEnd >= frontMatter->firstPosition()) {
      const QTextBlock first = document_->findBlock(originalStart), last = document_->findBlock(originalEnd);
      if (!sameCell(first, last) || QTextCursor(first).currentTable() != frontMatter) return SelectionEdit::Refused;
    }
  }
  int start = originalStart, end = originalEnd;
  // Trim leading and trailing edges so selections never start/end inside a
  // placeholder or cross a non-mergeable boundary.
  auto trimEdge = [&](bool leading) {
    for (;;) {
      const int pos = leading ? start : end;
      const QTextBlock block = document_->findBlock(pos);
      if (!block.isValid() || start >= end || block == document_->findBlock(leading ? end : start)) break;
      const QTextBlock neighbour = leading ? block.next() : block.previous();
      if (!sameCell(leading ? block : neighbour, leading ? neighbour : block)) break;
      const bool atEdge = leading ? (start == textEnd(block)) : (end == block.position());
      if (isPlaceholderBlock(block) || (atEdge && (!mergesSafely(block) || !mergesSafely(neighbour)))) {
        if (leading) start = neighbour.position();
        else end = textEnd(neighbour);
        continue;
      }
      break;
    }
  };
  trimEdge(true);
  trimEdge(false);
  if (start >= end) {
    // Only block separators were selected; edit at the boundary instead.
    range.setPosition(qBound(originalStart, start, originalEnd));
    return SelectionEdit::Collapsed;
  }
  const QTextBlock first = document_->findBlock(start);
  const QTextBlock last = document_->findBlock(end);
  if (first == last) {
    // The same rule as accessibility canEdit(): only real, editable text.
    if (!holdsEditableText(first) || isRuleBlock(first)) return SelectionEdit::Refused;
  } else if (sameCell(first, last)) {
    if (start > first.position() && !holdsEditableText(first)) return SelectionEdit::Refused;
    if (end < textEnd(last) && !holdsEditableText(last)) return SelectionEdit::Refused;
    SelectionRemovalPlan plan;
    if (!planSelectionRemoval(document_, start, end, [this](const QTextBlock& b) { return mergesSafely(b); }, plan))
      return SelectionEdit::Refused;
  }
  setOrderedSelection(range, start, end, backward);
  return SelectionEdit::Ready;
}

bool DocumentView::removeSelectionForEdit(QTextCursor& range) {
  const SelectionEdit state = prepareSelectionEdit(range);
  if (state == SelectionEdit::Refused) return false;
  if (state == SelectionEdit::Collapsed || !range.hasSelection()) return true;
  const int start = range.selectionStart(), end = range.selectionEnd();
  QTextCursor edit(document_);
  edit.beginEditBlock();
  if (selectsWholeDocument(document_, start, end)) {
    // The block after the spacer may own no segment (a front matter table's
    // anchor), so the text left behind takes the first segment that exists.
    int firstSegment = -1;
    for (QTextBlock block = document_->begin(); block.isValid() && firstSegment < 0; block = block.next())
      firstSegment = segmentOf(block);
    if (firstSegment < 0)
      for (int segment : editableSegments_)
        if (firstSegment < 0 || segment < firstSegment) firstSegment = segment;
    range.setPosition(qMin(start, document_->begin().next().position()));
    range.setPosition(end, QTextCursor::KeepAnchor);
    range.removeSelectedText();
    if (firstSegment >= 0) {
      QTextBlockFormat format = bodyBlock();
      format.setProperty(SegmentProperty, firstSegment);
      format.setProperty(NodeProperty, -1000);
      format.setProperty(FlattenProperty, true);
      range.setBlockFormat(format); range.setCharFormat(bodyFormat());
    }
    edit.endEditBlock();
    return true;
  }
  SelectionRemovalPlan plan;
  if (!planSelectionRemoval(document_, start, end, [this](const QTextBlock& b) { return mergesSafely(b); }, plan)) {
    edit.endEditBlock();
    return false;
  }
  edit.setPosition(plan.from);
  edit.setPosition(end, QTextCursor::KeepAnchor);
  edit.removeSelectedText();
  if (plan.adopt) {
    edit.setBlockFormat(plan.adoptFormat);
  } else if (plan.clear) {
    edit.setBlockFormat(plan.clearFormat);
    edit.setBlockCharFormat(bodyFormat());
  }
  for (int i = plan.tails.size() - 1; i >= 0; --i) {
    edit.setPosition(plan.tails.at(i).first);
    edit.setPosition(plan.tails.at(i).second, QTextCursor::KeepAnchor);
    edit.removeSelectedText();
  }
  edit.endEditBlock();
  range.setPosition(start);
  return true;
}

void DocumentView::insertTyped(const QString& text) {
  if (text.isEmpty()) return;
  clampToContent(cursor_, document_);
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  const bool inlineNewlines = cursor_.blockFormat().intProperty(RoleProperty) == RoleCode ||
      cursor_.blockFormat().intProperty(RoleProperty) == RoleTable;
  if (replacesBlockStructure(cursor_, inlineNewlines ? QString() : text) && protectNestedStructure(cursor_)) return;
  if (!blockEditable(cursor_.block()) && !cursor_.hasSelection()) return;
  const bool join = typingContinuation_ && !cursor_.hasSelection() && cursor_.position() == lastTypingPosition_;
  if (join) cursor_.joinPreviousEditBlock(); else cursor_.beginEditBlock();
  // Preserve a replaced label only when every selected character belongs to
  // one link identity, excluding plain text and distinct reference sourceIds.
  QTextCharFormat selectedFormat;
  const bool replacedSelection = cursor_.hasSelection();
  bool selectedLink = replacedSelection;
  bool firstSelected = true;
  for (int position = cursor_.selectionStart(); selectedLink && position < cursor_.selectionEnd(); ++position) {
    QTextCursor probe(document_);
    probe.setPosition(position);
    probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    const QTextCharFormat candidate = probe.charFormat();
    if (!candidate.isAnchor() || candidate.hasProperty(ImageSourceProperty) ||
        candidate.boolProperty(ListMarkerProperty) || probe.selectedText().contains(QChar::ParagraphSeparator)) {
      selectedLink = false;
      break;
    }
    if (firstSelected) { selectedFormat = candidate; firstSelected = false; }
    else {
      if (candidate.anchorHref() != selectedFormat.anchorHref() ||
          candidate.property(LinkTitleProperty) != selectedFormat.property(LinkTitleProperty) ||
          candidate.property(LinkReferenceProperty) != selectedFormat.property(LinkReferenceProperty)) {
        selectedLink = false;
        break;
      }
      intersectCharFormat(selectedFormat, candidate);
    }
  }
  if (cursor_.hasSelection()) deleteBackward();
  if (cursor_.hasSelection()) { cursor_.endEditBlock(); return; }  // never insertText over a joined range
  QTextCharFormat format = selectedLink ? selectedFormat : cursor_.charFormat();
  if (replacedSelection && !selectedLink && format.isAnchor()) clearLinkFormat(format);
  // Typing right after a wiki link continues the text, not the link.
  if (!selectedLink && format.hasProperty(WikiLinkProperty)) {
    QTextCursor next(document_);
    next.setPosition(cursor_.position());
    next.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    const QTextCharFormat after = next.hasSelection() ? next.charFormat() : QTextCharFormat();
    if (next.selectedText().contains(QChar::ParagraphSeparator) ||
        after.property(LinkReferenceProperty) != format.property(LinkReferenceProperty))
      clearLinkFormat(format);
  }
  if (format.boolProperty(ListMarkerProperty) || format.hasProperty(ImageSourceProperty)) format = bodyFormat();
  if (isMathFormat(format)) format = plainAfterMath(format);
  QString normalized = text;
  normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
  if (isFrontMatterCell(cursor_.block()))
    normalized.replace(QLatin1Char('\n'), QLatin1Char(' '));  // a value stays one YAML line
  else if (cursor_.blockFormat().intProperty(RoleProperty) == RoleCode || cursor_.blockFormat().intProperty(RoleProperty) == RoleTable)
    normalized.replace(QLatin1Char('\n'), QChar::LineSeparator);
  const int insertedFrom = cursor_.position();
  cursor_.insertText(normalized, format);
  normalizeBlockImage(cursor_);
  // `[[note]]` typed out becomes a wiki link as its last bracket lands. Text
  // pasted or committed at once converts every link it closes, its own and
  // one it finishes that began before it.
  if (normalized.size() > 1 && normalized.contains(QLatin1Char(']'))) {
    const int insertedTo = cursor_.position();
    // Only the paragraphs the text landed in: a closing pair never spans two.
    const int scanFrom = qMax(0, insertedFrom - 1);
    QVector<int> ends;
    const QTextBlock last = document_->findBlock(insertedTo);
    for (QTextBlock block = document_->findBlock(scanFrom); block.isValid(); block = block.next()) {
      const QString text = block.text();
      const int base = block.position();
      for (int at = text.indexOf(QStringLiteral("]]"), qMax(0, scanFrom - base));
           at >= 0 && base + at + 2 <= insertedTo + 1; at = text.indexOf(QStringLiteral("]]"), at + 1))
        if (base + at + 2 > insertedFrom) ends.prepend(base + at + 2);
      if (block == last) break;
    }
    // Right to left: a conversion never moves the positions before it.
    for (const int end : std::as_const(ends)) {
      const bool atCaret = end == cursor_.position();
      const int linkEnd = convertWikiLinkEndingAt(end);
      if (linkEnd >= 0 && atCaret) cursor_.setPosition(linkEnd);
    }
  } else if (normalized.endsWith(QLatin1Char(']'))) {
    convertTypedWikiLink();
  }
  cursor_.endEditBlock();
  typingContinuation_ = true; lastTypingPosition_ = cursor_.position();
  finishCaretAction();
}

void DocumentView::deleteBackward() {
  clampToContent(cursor_, document_);
  // A selection of only block separators collapses to the boundary and is
  // then handled like a single Backspace there (rule removal, step into code).
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  QTextCursor affected = cursor_;
  if (!affected.hasSelection() && affected.position() == affected.block().position())
    affected.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
  if (replacesBlockStructure(affected) && protectNestedStructure(affected)) return;
  const QTextBlock block = cursor_.block();
  cursor_.beginEditBlock();
  if (cursor_.hasSelection()) {
    removeSelectionForEdit(cursor_);
  } else if (blockEditable(block) && cursor_.position() > block.position()) {
    // The character Backspace removes is the one just before the caret. (A
    // cursor selecting it backwards reports the format of the character
    // before that one, which made the last letter after a list marker
    // remove the marker instead.)
    QTextCursor previous = cursor_;
    previous.clearSelection();
    if (previous.charFormat().boolProperty(ListMarkerProperty)) {
      // An empty item between two items (Enter, then Backspace) goes away
      // with the caret at the end of the item above: lifting it out of the
      // list left an empty paragraph that split the list and was saved as
      // "&nbsp;", and a nested one became an empty outer item.
      const bool emptyItem = cursor_.position() == block.position() + block.length() - 1;
      const auto listItem = [this, &block](const QTextBlock& other) {
        if (!other.isValid() || !blockEditable(other) || segmentOf(other) != segmentOf(block)) return false;
        if (other.blockFormat().intProperty(QuoteDepthProperty) != block.blockFormat().intProperty(QuoteDepthProperty))
          return false;
        const auto first = other.begin();
        return !first.atEnd() && first.fragment().isValid() &&
               first.fragment().charFormat().boolProperty(ListMarkerProperty);
      };
      if (emptyItem && listItem(block.previous()) && listItem(block.next())) {
        const QTextBlock above = block.previous();
        const int aboveEnd = above.position() + above.length() - 1;
        QTextCursor remove(document_);
        remove.setPosition(aboveEnd);
        remove.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
        remove.removeSelectedText();
        cursor_.setPosition(aboveEnd);
        renumberOrderedList(cursor_.block());
        if (cursor_.block().next().isValid()) renumberOrderedList(cursor_.block().next());
        cursor_.endEditBlock();
        finishCaretAction();
        return;
      }
      changeListLevel(-1, block.blockFormat().intProperty(ListDepthProperty) == 0);
      cursor_.endEditBlock(); return;
    }
    cursor_.deletePreviousChar();
  } else if (blockEditable(block) && block.previous().isValid() && blockEditable(block.previous())) {
    const QTextBlock previous = block.previous();
    const int previousEnd = previous.position() + previous.length() - 1;
    if (isRuleBlock(previous) || isRuleBlock(block)) {
      if (!removeRuleBlock(document_, isRuleBlock(previous) ? previous : block)) cursor_.setPosition(previousEnd);
    } else if (keepsVerbatimText(previous) || keepsVerbatimText(block)) {
      cursor_.setPosition(previousEnd);  // step into the neighbour instead of merging
    } else {
      // An emptied item whose marker went with a selection joins the line
      // above. Leaving the list that way renumbers it the same as Backspace
      // on the marker does.
      if (segmentOf(previous) != segmentOf(block)) handOnFirstOrderedNumber(block);
      cursor_.deletePreviousChar();
    }
  }
  normalizeBlockImage(cursor_);
  renumberOrderedList(cursor_.block());
  // A join across segments leaves the list in the block after the caret's.
  if (segmentOf(cursor_.block().next()) != segmentOf(cursor_.block())) renumberOrderedList(cursor_.block().next());
  cursor_.endEditBlock();
  finishCaretAction();
}

void DocumentView::deleteForward() {
  if (cursor_.hasSelection()) {
    const int originalStart = cursor_.selectionStart();
    const SelectionEdit state = prepareSelectionEdit(cursor_);
    if (state == SelectionEdit::Refused) return;
    // Only separators were selected: act like a single Delete at their start.
    if (state == SelectionEdit::Collapsed) cursor_.setPosition(originalStart);
  }
  QTextCursor affected = cursor_;
  if (!affected.hasSelection() && affected.position() == affected.block().position() + affected.block().length() - 1)
    affected.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  if (replacesBlockStructure(affected) && protectNestedStructure(affected)) return;
  if (cursor_.hasSelection()) { deleteBackward(); return; }
  const QTextBlock block = cursor_.block();
  if (!blockEditable(block)) return;
  const bool atBlockEnd = cursor_.position() == block.position() + block.length() - 1;
  if (atBlockEnd && (!block.next().isValid() || !blockEditable(block.next()))) return;
  if (atBlockEnd) {
    const QTextBlock following = block.next();
    if (isRuleBlock(block) || isRuleBlock(following)) {
      const bool ruleIsCurrent = isRuleBlock(block);
      cursor_.beginEditBlock();
      const bool removed = removeRuleBlock(document_, ruleIsCurrent ? block : following);
      cursor_.endEditBlock();
      if (!removed || ruleIsCurrent) moveCursor(QTextCursor::NextBlock, QTextCursor::MoveAnchor);
      viewport()->update();
      return;
    }
    if (keepsVerbatimText(block) || keepsVerbatimText(following)) {
      moveCursor(QTextCursor::NextBlock, QTextCursor::MoveAnchor);
      return;
    }
  }
  QTextCursor next = cursor_; next.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  if (next.charFormat().boolProperty(ListMarkerProperty)) {
    moveCursor(QTextCursor::NextCharacter, QTextCursor::MoveAnchor); return;
  }
  cursor_.beginEditBlock();
  if (atBlockEnd && segmentOf(block.next()) != segmentOf(block)) handOnFirstOrderedNumber(block.next());
  cursor_.deleteChar();
  normalizeBlockImage(cursor_);
  renumberOrderedList(cursor_.block());
  if (segmentOf(cursor_.block().next()) != segmentOf(cursor_.block())) renumberOrderedList(cursor_.block().next());
  cursor_.endEditBlock();
  finishCaretAction();
}

void DocumentView::splitBlockAtCursor() {
  if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) return;
  if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return;
  if (cursor_.blockFormat().intProperty(RoleProperty) != RoleCode &&
      cursor_.blockFormat().intProperty(RoleProperty) != RoleTable && protectNestedStructure(cursor_)) return;
  if (!blockEditable(cursor_.block()) && !cursor_.hasSelection()) return;
  cursor_.beginEditBlock();
  if (cursor_.hasSelection()) deleteBackward();
  if (cursor_.hasSelection()) { cursor_.endEditBlock(); return; }
  normalizeBlockImage(cursor_, true);
  const QTextBlock block = cursor_.block();
  const int segment = segmentOf(block);
  if (block.blockFormat().intProperty(RoleProperty) == RoleCode ||
      block.blockFormat().intProperty(RoleProperty) == RoleTable) {
    cursor_.insertText(QString(QChar::LineSeparator));
    cursor_.endEditBlock();
    finishCaretAction();
    return;
  }
  if (block.text().isEmpty() && block.blockFormat().intProperty(QuoteDepthProperty) > 0) {
    auto lifted = block.blockFormat();
    lifted.setProperty(QuoteDepthProperty, lifted.intProperty(QuoteDepthProperty) - 1);
    lifted.setLeftMargin(qMax<qreal>(0, lifted.leftMargin() - 18));
    lifted.setProperty(StructureChangedProperty, true);
    cursor_.setBlockFormat(lifted);
    cursor_.setCharFormat(bodyFormat());
    cursor_.endEditBlock();
    if (highlighter_) highlighter_->rehighlightBlock(cursor_.block());
    finishCaretAction();
    return;
  }
  const bool splitHeading = block.blockFormat().intProperty(RoleProperty) == RoleHeading &&
                            cursor_.position() < block.position() + block.length() - 1;
  QTextBlockFormat format = splitHeading ? block.blockFormat() : bodyBlock();
  format.setProperty(NodeProperty, block.blockFormat().intProperty(NodeProperty));
  format.setProperty(FlattenProperty, block.blockFormat().boolProperty(FlattenProperty));
  format.setProperty(QuoteDepthProperty, block.blockFormat().intProperty(QuoteDepthProperty));
  if (block.blockFormat().hasProperty(QuoteNodeProperty))
    format.setProperty(QuoteNodeProperty, block.blockFormat().intProperty(QuoteNodeProperty));
  format.setProperty(QuoteListInsetsProperty, block.blockFormat().property(QuoteListInsetsProperty));
  format.setLeftMargin(block.blockFormat().leftMargin());
  format.setProperty(SegmentProperty, segment);
  const bool list = block.blockFormat().intProperty(RoleProperty) == RoleListItem;
  if (list && inlineMarkdown(block).isEmpty()) {
    changeListLevel(-1, block.blockFormat().intProperty(ListDepthProperty) == 0);
    cursor_.endEditBlock();
    finishCaretAction();
    return;
  }
  if (list) {
    format = block.blockFormat();
    format.setProperty(NewListItemProperty, true);
    format.setProperty(StructureChangedProperty, true);
    format.setProperty(ListNumberProperty, format.intProperty(ListNumberProperty) + 1);
    format.setTopMargin(4);
    if (format.hasProperty(TaskCheckedProperty)) format.setProperty(TaskCheckedProperty, false);
  }
  // Enter inside a wiki link: the part after the caret leaves the link, so
  // the two lines never hold two links with one source identity.
  QVariant splitLink;
  if (cursor_.position() > block.position() && cursor_.position() < block.position() + block.length() - 1) {
    QTextCursor left(document_), right(document_);
    left.setPosition(cursor_.position() - 1);
    left.setPosition(cursor_.position(), QTextCursor::KeepAnchor);
    right.setPosition(cursor_.position());
    right.setPosition(cursor_.position() + 1, QTextCursor::KeepAnchor);
    const QTextCharFormat leftFormat = left.charFormat(), rightFormat = right.charFormat();
    if (leftFormat.hasProperty(WikiLinkProperty) && rightFormat.hasProperty(WikiLinkProperty) &&
        leftFormat.property(LinkReferenceProperty) == rightFormat.property(LinkReferenceProperty))
      splitLink = leftFormat.property(LinkReferenceProperty);
  }
  QTextCharFormat continuation=cursor_.charFormat();
  continuation.clearProperty(ListMarkerProperty);
  if (continuation.hasProperty(WikiLinkProperty)) clearLinkFormat(continuation);
  if(!splitHeading) {
    QFont font=continuation.boolProperty(InlineCodeProperty)?theme::monoFont(kCode):theme::bodyFont(kBody);
    font.setWeight(continuation.boolProperty(MarkBoldProperty)?QFont::DemiBold:QFont::Normal);
    font.setItalic(continuation.boolProperty(MarkItalicProperty));font.setStrikeOut(continuation.boolProperty(MarkStrikeProperty));
    continuation.setFont(font);
    continuation.clearProperty(QTextFormat::ForegroundBrush);
    continuation.clearProperty(QTextFormat::TextUnderlineColor);
  }
  cursor_.insertBlock(format, continuation);
  if (splitLink.isValid()) {
    QVector<QPair<QPair<int, int>, QTextCharFormat>> pieces;
    for (auto it = cursor_.block().begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid() || fragment.charFormat().property(LinkReferenceProperty) != splitLink) break;
      QTextCharFormat piece = fragment.charFormat();
      clearLinkFormat(piece);
      pieces.append({{fragment.position(), fragment.position() + fragment.length()}, piece});
    }
    QTextCursor edit(document_);
    for (const auto& piece : pieces) {
      edit.setPosition(piece.first.first);
      edit.setPosition(piece.first.second, QTextCursor::KeepAnchor);
      edit.setCharFormat(piece.second);
    }
    cursor_.setCharFormat(continuation);
  }
  if (list) {
    const QString marker = format.hasProperty(TaskCheckedProperty) ? QStringLiteral("\u2610  ") :
        format.boolProperty(ListOrderedProperty) ? QStringLiteral("%1. ").arg(format.intProperty(ListNumberProperty)) : QStringLiteral("\u2022  ");
    QTextCharFormat markerFormat = listMarkerFormat();
    // Number the items after this one first: editing the document drops the
    // cursor's pending format, and typing must continue as body text.
    renumberOrderedList(cursor_.block());
    cursor_.insertText(marker, markerFormat); cursor_.setCharFormat(continuation);
  }
  cursor_.endEditBlock();
  finishCaretAction();
}

void DocumentView::clearPreeditLayout() {
  if (preeditBlock_.isValid() && preeditBlock_.layout()) {
    preeditBlock_.layout()->setPreeditArea(-1, QString());
    preeditBlock_.layout()->setFormats(preeditBaseFormats_);
    document_->markContentsDirty(preeditBlock_.position(), preeditBlock_.length());
  }
  preeditBlock_ = QTextBlock(); preeditBaseFormats_.clear();
  preeditPosition_ = preeditCursor_ = 0;
  preeditCursorVisible_ = true; preeditCursorColor_ = QColor();
}

void DocumentView::inputMethodEvent(QInputMethodEvent* event) {
  if (empty_ || readOnly_ || (!blockEditable(cursor_.block()) && !cursor_.hasSelection())) { event->ignore(); return; }
  if (!event->commitString().isEmpty() || event->replacementLength() > 0) {
    if (prepareSelectionEdit(cursor_) == SelectionEdit::Refused) { event->ignore(); return; }
    // A boundary selection may have collapsed out of an HTML preview whose
    // source the caret had opened. Close it before the edit block: toggling it
    // inside one calls markContentsDirty, which swallows the pending
    // contentsChange so the commit would never be marked for saving.
    if (showPreviewsAwayFromCaret()) viewport()->update();
    if (replacesBlockStructure(cursor_, event->commitString()) && protectNestedStructure(cursor_)) { event->ignore(); return; }
    if (event->replacementStart() != 0 || event->replacementLength() != 0) {
      QTextCursor affected = cursor_;
      const int start = qBound(0, cursor_.selectionStart() + event->replacementStart(), document_->characterCount() - 1);
      const int end = qBound(start, start + event->replacementLength() + (cursor_.hasSelection() ? cursor_.selectionEnd() - cursor_.selectionStart() : 0), document_->characterCount() - 1);
      affected.setPosition(start); affected.setPosition(end, QTextCursor::KeepAnchor);
      if (replacesBlockStructure(affected, event->commitString()) && protectNestedStructure(affected)) { event->ignore(); return; }
    }
  }
  const bool wasComposing = isComposing();
  clearPreeditLayout();
  preedit_ = event->preeditString();
  if (!event->commitString().isEmpty() || event->replacementLength() > 0) {
    cursor_.beginEditBlock();
    // Keep a selected range intact while composing; replace it once on commit.
    // This also makes cancelling a composition non-destructive.
    if (event->replacementStart() != 0 || event->replacementLength() != 0) {
      if (cursor_.hasSelection()) deleteBackward();
      const int start = qBound(0, cursor_.position() + event->replacementStart(), document_->characterCount() - 1);
      cursor_.setPosition(start);
      cursor_.setPosition(qBound(start, start + event->replacementLength(), document_->characterCount() - 1), QTextCursor::KeepAnchor);
    }
    clampToContent(cursor_, document_);
    if (event->commitString().isEmpty()) removeSelectionForEdit(cursor_); else insertTyped(event->commitString());
    cursor_.endEditBlock();
  }
  for (const auto& attribute : event->attributes()) if (attribute.type == QInputMethodEvent::Selection) {
    const int base = cursor_.block().position();
    const int end = document_->characterCount() - 1;
    cursor_.setPosition(qBound(0, base + attribute.start, end));
    cursor_.setPosition(qBound(0, base + attribute.start + attribute.length, end), QTextCursor::KeepAnchor);
  }
  if (!preedit_.isEmpty()) {
    const int start = cursor_.hasSelection() ? cursor_.selectionStart() : cursor_.position();
    preeditBlock_ = document_->findBlock(start);
    preeditPosition_ = start - preeditBlock_.position();
    preeditCursor_ = preedit_.size();
    auto* layout = preeditBlock_.layout();
    preeditBaseFormats_ = layout->formats();
    auto formats = preeditBaseFormats_;
    for (auto& format : formats) {
      if (format.start >= preeditPosition_) format.start += preedit_.size();
      else if (format.start + format.length > preeditPosition_) format.length += preedit_.size();
    }
    QTextLayout::FormatRange fallback;
    fallback.start = preeditPosition_; fallback.length = preedit_.size();
    fallback.format.setUnderlineStyle(QTextCharFormat::SingleUnderline);
    formats.append(fallback);
    for (const auto& attribute : event->attributes()) {
      if (attribute.type == QInputMethodEvent::Cursor) {
        preeditCursor_ = qBound(0, attribute.start, int(preedit_.size()));
        preeditCursorVisible_ = attribute.length != 0;
        if (attribute.value.canConvert<QColor>()) preeditCursorColor_ = attribute.value.value<QColor>();
      } else if (attribute.type == QInputMethodEvent::TextFormat) {
        QTextLayout::FormatRange range;
        range.start = preeditPosition_ + qBound(0, attribute.start, int(preedit_.size()));
        range.length = qMin(attribute.length, int(preedit_.size()) - (range.start - preeditPosition_));
        range.format = qvariant_cast<QTextFormat>(attribute.value).toCharFormat();
        if (range.length > 0) formats.append(range);
      }
    }
    layout->setPreeditArea(preeditPosition_, preedit_);
    layout->setFormats(formats);
    document_->markContentsDirty(preeditBlock_.position(), preeditBlock_.length());
  }
  relayout(); ensureCaretVisible();
  if (wasComposing && preedit_.isEmpty() && std::exchange(wikiRefreshPending_, false)) refreshWikiLinks();
  if (wasComposing && preedit_.isEmpty()) emit contentEdited();
  resetCaretBlink(); viewport()->update(); event->accept();
  if (auto* method = QGuiApplication::inputMethod()) method->update(Qt::ImQueryAll);
}

QVariant DocumentView::inputMethodQuery(Qt::InputMethodQuery query) const {
  switch (query) {
    case Qt::ImEnabled: return !empty_ && !readOnly_;
    case Qt::ImCursorRectangle:
    case Qt::ImAnchorRectangle: {
      QRectF caret = caretRectangle();
      if (query == Qt::ImAnchorRectangle && cursor_.hasSelection() && !isComposing()) {
        const QTextBlock block = document_->findBlock(cursor_.anchor());
        const QRectF anchorRect = caretRectangleAt(
            block, qBound(0, cursor_.anchor() - block.position(), qMax(0, block.length() - 1)));
        if (!anchorRect.isEmpty()) caret = anchorRect;
      }
      return QRect(qRound(caret.left() + contentLeft() + viewport()->x()),
                   qRound(caret.top() + topPadding() - verticalScrollBar()->value() + viewport()->y()), 1,
                   qMax(1, qRound(caret.height())));
    }
    case Qt::ImSurroundingText: return cursor_.block().text();
    case Qt::ImCursorPosition: return cursor_.position() - cursor_.block().position();
    case Qt::ImAnchorPosition: return cursor_.anchor() - cursor_.block().position();
    case Qt::ImAbsolutePosition: return cursor_.position();
    case Qt::ImCurrentSelection: return cursor_.selectedText();
    case Qt::ImFont: return cursor_.charFormat().font();
    case Qt::ImTextBeforeCursor: return cursor_.block().text().left(cursor_.positionInBlock());
    case Qt::ImTextAfterCursor: return cursor_.block().text().mid(cursor_.positionInBlock());
    case Qt::ImHints: return static_cast<int>(Qt::ImhNone);
    default: return QVariant();
  }
}

void DocumentView::hideEvent(QHideEvent* event) {
  stopHeadingScroll();
  QAbstractScrollArea::hideEvent(event);
  imageCache_.clear(); animationCache_.clear();
  for(auto& surface:rawSurfaces_) {surface.preview->imageCache_.clear();surface.preview->animationCache_.clear();}
}

bool DocumentView::applyRemoteImage(const QString& url) {
  bool changed = false;
  if (document_ == nullptr || empty_) return false;
  for (auto it = imageSources_.cbegin(); it != imageSources_.cend(); ++it) {
    if (it.value().trimmed() != url) continue;
    const QSize size = readImageSize(remote_images::Store::instance().bytes(url), true);
    if (!size.isValid()) continue;
    imageSizes_.insert(it.key(), size);
    imageCache_.remove(it.key());
    animationCache_.remove(it.key());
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
    const QJsonObject stat = bridge::statImage(documentPath_, src);
    const ImageStat current =
        stat.value("ok").toBool()
            ? ImageStat{true, stat.value("size").toInteger(0), stat.value("modifiedAt").toString()}
            : ImageStat{false, -1, QString()};
    if (imageStats_.contains(key) && imageStats_.value(key) == current) {
      continue;
    }
    imageStats_.insert(key, current);
    imageCache_.remove(key);
    animationCache_.remove(key);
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
  for (QTextBlock block = document_->findBlock(match.selectionStart());
       block.isValid() && block.position() < match.selectionEnd(); block = block.next()) {
    if (!block.isVisible()) continue;
    const QRectF bounds = document_->documentLayout()->blockBoundingRect(block);
    const qreal horizontal = horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty));
    const int start = qMax(0, match.selectionStart() - block.position());
    const int stop = qMin(block.length() - 1, match.selectionEnd() - block.position());
    for (int index = 0; index < block.layout()->lineCount(); ++index) {
      const QTextLine line = block.layout()->lineAt(index);
      const int from = qMax(start, line.textStart());
      const int to = qMin(stop, line.textStart() + line.textLength());
      if (from >= to) continue;
      const qreal left = line.cursorToX(from), right = line.cursorToX(to);
      result.append(QRectF(contentLeft() + bounds.left() + qMin(left, right) - horizontal,
                           topPadding() + bounds.top() + line.y() - scrollValue(),
                           qAbs(right - left), line.height()));
    }
  }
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
  if (headingScroll_) headingScroll_->stop();
}

void DocumentView::scrollToHeadingPosition(int position) {
  stopHeadingScroll();
  auto* scroll = verticalScrollBar();
  const int target = qBound(0, position, scroll->maximum());
  bool motion = true;
#ifdef Q_OS_WIN
  BOOL enabled = TRUE;
  if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) motion = enabled;
#endif
  // Respect Windows' reduced-motion preference, as the original respects
  // prefers-reduced-motion. Preview children do not own the outer scroll.
  if (!motion || previewMode_ || target == scroll->value()) { scroll->setValue(target); return; }
  if (!headingScroll_) {
    headingScroll_ = new QPropertyAnimation(scroll, "value", this);
    headingScroll_->setObjectName("headingScrollAnimation");
    headingScroll_->setEasingCurve(QEasingCurve::InOutCubic);
    connect(scroll, &QScrollBar::sliderPressed, this, &DocumentView::stopHeadingScroll);
    connect(scroll, &QScrollBar::actionTriggered, this, [this](int) { stopHeadingScroll(); });
  }
  headingScroll_->setDuration(qBound(180, qAbs(target - scroll->value()) / 4, theme::kDurSlow));
  headingScroll_->setStartValue(scroll->value());
  headingScroll_->setEndValue(target);
  headingScroll_->start();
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

bool DocumentView::revealHeading(int index) {
  int current = 0;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    if (format.intProperty(RoleProperty) != RoleHeading && !format.boolProperty(RawProperty)) continue;
    const QRectF rect = cachedBlockRect(block);
    const int node = format.intProperty(NodeProperty);
    if (format.boolProperty(RawProperty) && rawSurfaces_.contains(node)) {
      auto& surface = rawSurfaces_[node];
      const int count = countDocumentHeadings(surface.preview->document_);
      if (index >= current && index < current + count) {
        setRawSourceVisible(node, false);
        scrollToHeadingPosition(qRound(rect.top() + topPadding()) - 24);
        surface.preview->revealHeading(index - current); return true;
      }
      current += count;
    }
    if (format.intProperty(RoleProperty) != RoleHeading) continue;
    if (current++ != index) continue;
    cursor_ = QTextCursor(block);
    // Match .document-editor heading scroll-margin-block-start:24px.
    scrollToHeadingPosition(qRound(rect.top() + topPadding()) - 24);
    viewport()->update(); return true;
  }
  return false;
}

int DocumentView::currentHeadingIndex() const {
  int current = -1, active = -1;
  const int top = verticalScrollBar()->value();
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const auto format = block.blockFormat();
    if (format.intProperty(RoleProperty) != RoleHeading && !format.boolProperty(RawProperty)) continue;
    const QRectF rect = cachedBlockRect(block);
    const int node = format.intProperty(NodeProperty);
    if (format.boolProperty(RawProperty) && rawSurfaces_.contains(node)) {
      const auto& surface = rawSurfaces_[node];
      const int count = countDocumentHeadings(surface.preview->document_);
      if (count && rect.top() + topPadding() <= top + 100) active = current + 1 + qMax(0, surface.preview->currentHeadingIndex());
      current += count;
    }
    if (format.intProperty(RoleProperty) != RoleHeading) continue;
    ++current;
    if (rect.top() + topPadding() <= top + 100) active = current;
  }
  return active < 0 && current >= 0 ? 0 : active;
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
  if (source) { surface.preview->imageCache_.clear(); surface.preview->animationCache_.clear(); }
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
      connect(&animation->movie,&QMovie::frameChanged,this,[this](int){ viewport()->update(); });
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

void DocumentView::changeListLevel(int delta, bool exitList) {
  if (protectNestedStructure(cursor_)) return;
  QTextBlock block = cursor_.block();
  auto format = block.blockFormat();
  if (format.intProperty(RoleProperty) != RoleListItem) return;
  const int oldDepth = format.intProperty(ListDepthProperty);
  if (delta > 0) {
    const auto previous = block.previous();
    if (!previous.isValid() || segmentOf(previous) != segmentOf(block) ||
        !previous.blockFormat().hasProperty(ListDepthProperty)) return;
  }
  const int depth = qMax(0, oldDepth + delta);
  exitList = exitList || (delta < 0 && oldDepth == 0);
  cursor_.beginEditBlock();
  if (exitList) {
    handOnFirstOrderedNumber(block);
    removeLeadingListMarker(block);
    format.setProperty(RoleProperty, RoleBody);
    for (int prop : {ListDepthProperty, ListNumberProperty, ListOrderedProperty, NewListItemProperty,
                     TaskCheckedProperty, ListLooseProperty}) {
      format.clearProperty(prop);
    }
    format.setTextIndent(0);
    format.setLeftMargin(format.intProperty(QuoteDepthProperty) * 18);
  } else {
    format.setProperty(ListDepthProperty, depth);
    format.setLeftMargin(24 * (depth + 1) + format.intProperty(QuoteDepthProperty) * 18);
    if (depth > oldDepth && format.boolProperty(ListOrderedProperty)) {
      // An item indented into a list of its own starts that list at 1; one
      // indented after an existing sibling continues its numbering.
      int number = 1;
      for (auto before = block.previous(); before.isValid() && segmentOf(before) == segmentOf(block); before = before.previous()) {
        const auto beforeFormat = before.blockFormat();
        if (!beforeFormat.hasProperty(ListDepthProperty)) continue;
        const int beforeDepth = beforeFormat.intProperty(ListDepthProperty);
        if (beforeDepth < depth) break;
        if (beforeDepth == depth) { number = beforeFormat.intProperty(ListNumberProperty) + 1; break; }
      }
      format.setProperty(ListNumberProperty, number);
    }
  }
  format.setProperty(StructureChangedProperty, true);
  QTextCursor change(block); change.setBlockFormat(format);
  // Children of a nested item move with their parent until its next sibling.
  for (auto child = block.next(); child.isValid() && segmentOf(child) == segmentOf(block); child = child.next()) {
    auto childFormat = child.blockFormat();
    if (!childFormat.hasProperty(ListDepthProperty) || childFormat.intProperty(ListDepthProperty) <= oldDepth) break;
    const int childDepth = qMax(0, childFormat.intProperty(ListDepthProperty) + (exitList ? -1 : depth-oldDepth));
    childFormat.setProperty(ListDepthProperty, childDepth);
    childFormat.setLeftMargin(24*(childDepth+1)+childFormat.intProperty(QuoteDepthProperty)*18);
    QTextCursor childCursor(child); childCursor.setBlockFormat(childFormat);
  }
  renumberOrderedList(block);
  cursor_.endEditBlock();
  finishCaretAction();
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

void DocumentView::contextMenuEvent(QContextMenuEvent* event) {
  if (empty_) return;
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(event->pos()), Qt::FuzzyHit);
  if (position >= 0 && !cursor_.hasSelection()) cursor_.setPosition(position);
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("documentMenu"));
  styleMenu(&menu);
  // Each item replays the platform's own key for it, so Redo sends
  // Ctrl+Shift+Z on Linux and Cmd+Shift+Z on macOS rather than Ctrl+Y,
  // which only Windows binds to Redo.
  auto command = [&](const QString& label, QKeySequence::StandardKey standard, bool enabled) {
    const QKeySequence keys(standard);
    QAction* action = menu.addAction(label); action->setEnabled(enabled);
    action->setShortcut(keys);
    if (keys.isEmpty()) return;
    const QKeyCombination combination = keys[0];
    connect(action, &QAction::triggered, this, [this, combination] {
      QKeyEvent press(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
      keyPressEvent(&press);
    });
  };
  const bool editing = !readOnly_ && !isComposing();
  command(ui::tr("撤销"), QKeySequence::Undo, editing && document_->isUndoAvailable());
  command(ui::tr("重做"), QKeySequence::Redo, editing && document_->isRedoAvailable());
  menu.addSeparator();
  command(ui::tr("剪切"), QKeySequence::Cut, editing && cursor_.hasSelection());
  command(ui::tr("复制"), QKeySequence::Copy, cursor_.hasSelection());
  command(ui::tr("粘贴"), QKeySequence::Paste, editing && !QApplication::clipboard()->text().isEmpty());
  command(ui::tr("全选"), QKeySequence::SelectAll, true);
  const QString href = linkAtCursor(cursor_);
  if (!href.isEmpty()) {
    menu.addSeparator();
    connect(menu.addAction(ui::tr("打开链接")), &QAction::triggered, this, [this, href] { emit linkActivated(href); });
    // A wiki link copies as written ([[note|alias]]), never as the
    // internal vellora-wikilink: address.
    QString copied = href;
    if (href.startsWith(kWikiScheme)) {
      // The character the link is under: before the caret, or after it.
      QTextCharFormat format = cursor_.charFormat();
      int at = cursor_.position() - 1;
      if (format.anchorHref() != href) {
        QTextCursor probe = cursor_;
        probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        format = probe.charFormat();
        at = cursor_.position();
      }
      const QVariant identity = format.property(LinkReferenceProperty);
      const QVariantMap reference = identity.toMap();
      // As the document would write it now: the link's pieces as they read,
      // an edited text being its alias (what saving writes, too).
      const QTextBlock block = document_->findBlock(qMax(0, at));
      QString shown;
      bool found = false;
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        const bool part = fragment.isValid() && isWikiLinkFormat(fragment.charFormat()) &&
                          fragment.charFormat().property(LinkReferenceProperty) == identity;
        if (!part) {
          if (found) break;
          shown.clear();
          continue;
        }
        shown += fragment.text();
        if (at >= fragment.position() && at < fragment.position() + fragment.length()) found = true;
      }
      QString inner = reference.value(QStringLiteral("textSource")).toString();
      if (found && !inner.isEmpty())
        inner = wikiInnerAsShown(reference, shown, block.blockFormat().hasProperty(TableRowProperty));
      if (inner.isEmpty()) inner = reference.value(QStringLiteral("label")).toString();
      if (inner.isEmpty()) inner = href.mid(kWikiScheme.size());
      copied = QStringLiteral("[[") + inner + QStringLiteral("]]");
    }
    connect(menu.addAction(ui::tr("复制链接")), &QAction::triggered, this, [copied] {
      if (QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(copied);
    });
  }
  if (!previewMode_ && exportWidth_ <= 0) {
    menu.addSeparator();
    connect(menu.addAction(ui::tr("导出为 HTML…")), &QAction::triggered, this, [this] { emit exportRequested(0); });
    connect(menu.addAction(ui::tr("导出为 PDF…")), &QAction::triggered, this, [this] { emit exportRequested(1); });
    connect(menu.addAction(ui::tr("导出为 PNG…")), &QAction::triggered, this, [this] { emit exportRequested(2); });
  }
  menu.exec(event->globalPos());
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
QMap<int,QPair<qreal,qreal>> segmentBounds(QTextDocument* document,const QJsonArray& model) {
  QHash<int,int> owners;
  std::function<void(const QJsonArray&,int)> collect=[&](const QJsonArray& nodes,int inherited) {
    for(const auto& value:nodes){const auto node=value.toObject();const int segment=node.value("segment").toInt(inherited);
      owners.insert(node.value("nodeId").toInt(-1),segment);collect(node.value("blocks").toArray(),segment);
      for(const auto& item:node.value("items").toArray())collect(item.toArray(),segment);}
  };collect(model,-1);
  QMap<int,QPair<qreal,qreal>> bounds;
  for(auto block=document->begin();block.isValid();block=block.next()) {
    if(!block.isVisible())continue;
    const auto format=block.blockFormat();
    const int segment=format.hasProperty(SegmentProperty)?format.intProperty(SegmentProperty):format.hasProperty(RawPreviewOwnerProperty)?owners.value(format.intProperty(RawPreviewOwnerProperty),-1):-1;
    if(segment<0)continue;
    const auto rect=document->documentLayout()->blockBoundingRect(block);
    if(!bounds.contains(segment))bounds.insert(segment,{rect.top(),rect.bottom()});
    else{bounds[segment].first=qMin(bounds[segment].first,rect.top());bounds[segment].second=qMax(bounds[segment].second,rect.bottom());}
  }return bounds;
}
QString normalizedAnchorSource(QString source) {
  return source.replace(QStringLiteral("\r\n"),QStringLiteral("\n")).replace(QLatin1Char('\r'),QLatin1Char('\n')).trimmed();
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

// ---------------------------------------------------------------------------
// Math: `$...$` and `$$...$$` as one object character drawn by math_render.

class MathPreview final : public QWidget {
 public:
  explicit MathPreview(QWidget* parent) : QWidget(parent) {}
  void setFormula(const QString& tex, bool display, qreal pixelSize) {
    tex_ = tex; display_ = display; pixelSize_ = pixelSize;
    const auto metrics = math_render::measure(tex_, display_, pixelSize_);
    const qreal height = metrics.ok ? metrics.ascent + metrics.depth : QFontMetricsF(theme::bodyFont(13)).height();
    setFixedHeight(qMin(240, qCeil(height) + 16));
    update();
  }
 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(rect());
    const auto metrics = math_render::measure(tex_, display_, pixelSize_);
    if (!metrics.ok) {
      painter.setFont(theme::bodyFont(13));
      painter.setPen(tex_.trimmed().isEmpty() ? theme::muted() : theme::danger());
      painter.drawText(rect().adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                       tex_.trimmed().isEmpty() ? ui::tr("输入 LaTeX 公式") : metrics.error);
      return;
    }
    const qreal full = math_render::fullWidth(metrics);
    const qreal scale = full > width() - 16 ? (width() - 16) / full : 1.0;
    painter.translate(8, 8);
    painter.scale(scale, scale);
    math_render::paint(&painter, QPointF(0, metrics.ascent), tex_, display_, pixelSize_, theme::text());
  }
 private:
  QString tex_;
  bool display_ = false;
  qreal pixelSize_ = 17.5;
};

QTextCharFormat DocumentView::mathFormat(const QTextCharFormat& base, const QString& tex, bool display,
                                         const QString& source, const QJsonObject& run) {
  QTextCharFormat format = plainAfterMath(base);
  for (int property : {int(InlineCodeProperty), int(ImageSourceProperty), int(ImageAltProperty), int(ImageTitleProperty),
                       int(ImageAltSourceProperty), int(ImageAltOriginalProperty), int(ImageReferenceProperty),
                       int(ListMarkerProperty)})
    format.clearProperty(property);
  if (!run.isEmpty()) applyRunMarks(format, run);
  format.setObjectType(MathObjectType);
  format.setVerticalAlignment(QTextCharFormat::AlignBaseline);
  format.setProperty(MathTexProperty, tex);
  format.setProperty(MathDisplayProperty, display);
  if (!source.isEmpty()) format.setProperty(MathSourceProperty, source);
  return format;
}

// The scrollable mark counts only while its paragraph still is a lone
// top-level display formula (an edit can nest it or add text beside it).
bool DocumentView::mathScrolls(const QTextFormat& format, int position) const {
  // Printed PDF pages cannot scroll horizontally: shrink wide formulas to fit.
  if (exportWidth_ > 0) return false;
  if (!format.boolProperty(MathDisplayProperty) || !format.boolProperty(MathScrollableProperty)) return false;
  return position < 0 || scrollableDisplayMathBlock(document_->findBlock(position));
}

// The room a display formula has: the column less its paragraph's quote and
// list indents.
qreal DocumentView::mathAvailableWidth(int position) const {
  qreal width = contentWidth();
  if (position >= 0) {
    const QTextBlock block = document_->findBlock(position);
    if (block.isValid()) width -= block.blockFormat().leftMargin() + block.blockFormat().rightMargin();
  }
  return qMax<qreal>(1, width);
}

QSizeF DocumentView::mathObjectSize(const QTextFormat& format, int position) const {
  const QString tex = format.stringProperty(MathTexProperty);
  const bool display = format.boolProperty(MathDisplayProperty);
  const qreal size = mathPixelSize(format);
  const QFontMetricsF font(format.toCharFormat().font());
  const auto metrics = math_render::measure(tex, display, size);
  if (!metrics.ok) {
    const QFontMetricsF label(theme::monoFont(kCode));
    const QString text = mathMarkdown(format);
    return QSizeF(qMin<qreal>(display ? mathAvailableWidth(position) : contentWidth(), label.horizontalAdvance(text) + 12),
                  font.ascent() + font.descent());
  }
  const qreal full = math_render::fullWidth(metrics);
  const qreal available = display ? mathAvailableWidth(position) : contentWidth();
  const qreal scale = mathScale(full, available, mathScrolls(format, position));
  // A numbered display formula spans the line: body centered, tag at the right.
  if (display) return QSizeF(metrics.tagWidth > 0 ? qMax<qreal>(available, full * scale) : full * scale,
                             (metrics.ascent + metrics.depth) * scale + 16);
  // AlignBaseline puts font.descent() below the baseline; a deeper formula
  // (a fraction) draws its last pixels into the line gap.
  return QSizeF(full * scale, metrics.ascent * scale + font.descent());
}

void DocumentView::paintMathObject(QPainter* painter, const QRectF& rect, const QTextFormat& format, int position) const {
  const QString tex = format.stringProperty(MathTexProperty);
  const bool display = format.boolProperty(MathDisplayProperty);
  const qreal size = mathPixelSize(format);
  const auto metrics = math_render::measure(tex, display, size);
  const QColor color = format.hasProperty(QTextFormat::ForegroundBrush)
      ? format.toCharFormat().foreground().color() : theme::text();
  if (!metrics.ok) {
    // Unrenderable TeX stays visible as its Markdown, marked as an error.
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);
    const bool blank = tex.trimmed().isEmpty();
    painter->setBrush(blank ? theme::codeBg() : theme::dangerBg());
    painter->drawRoundedRect(rect.adjusted(0, 1, 0, -1), kRadiusContent, kRadiusContent);
    painter->setFont(theme::monoFont(kCode));
    painter->setPen(blank ? theme::muted() : theme::danger());
    painter->drawText(rect.adjusted(6, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                      mathMarkdown(format));
    painter->restore();
    return;
  }
  const qreal full = math_render::fullWidth(metrics);
  const qreal scale = mathScale(full, display ? mathAvailableWidth(position) : contentWidth(), mathScrolls(format, position));
  painter->save();
  painter->translate(rect.left(), rect.top() + (display ? 8 : 0));
  painter->scale(scale, scale);
  if (display && metrics.tagWidth > 0) {
    // As in LaTeX: the body is centered unless that would crowd the tag.
    const qreal span = rect.width() / scale;
    const qreal tagX = span - metrics.tagWidth;
    const qreal bodyX = qMax<qreal>(0, qMin((span - metrics.width) / 2, tagX - metrics.tagGap - metrics.width));
    math_render::paint(painter, QPointF(bodyX, metrics.ascent), tex, display, size, color, tagX);
  } else {
    math_render::paint(painter, QPointF(0, metrics.ascent), tex, display, size, color);
  }
  painter->restore();
}

QTextFragment DocumentView::singleMathFragment(const QTextBlock& block) const {
  QTextFragment found;
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const QTextFragment fragment = it.fragment();
    if (!fragment.isValid() || fragment.charFormat().boolProperty(ListMarkerProperty)) continue;
    if (found.isValid() || !isMathFormat(fragment.charFormat()) ||
        fragment.text() != QString(QChar::ObjectReplacementCharacter))
      return {};
    found = fragment;
  }
  return found;
}

QRectF DocumentView::mathObjectViewportRect(int position) const {
  const QTextBlock block = document_->findBlock(position);
  if (!block.isValid() || !block.layout()) return {};
  QTextCursor probe(document_);
  probe.setPosition(position);
  probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  const QTextCharFormat format = probe.charFormat();
  if (!isMathFormat(format) || probe.selectedText() != QString(QChar::ObjectReplacementCharacter)) return {};
  const int local = position - block.position();
  const QTextLine line = block.layout()->lineForTextPosition(local);
  if (!line.isValid()) return {};
  const QRectF bounds = document_->documentLayout()->blockBoundingRect(block);
  const QSizeF size = mathObjectSize(format, position);
  const qreal left = bounds.left() + line.cursorToX(local) - horizontalScrollForNode(block.blockFormat().intProperty(NodeProperty));
  const qreal top = bounds.top() + line.y() + line.ascent() - (size.height() - QFontMetricsF(format.font()).descent());
  return QRectF(left + contentLeft(), top + topPadding() - verticalScrollBar()->value(), size.width(), size.height());
}

int DocumentView::mathObjectAt(const QPoint& viewportPosition) const {
  const int position = document_->documentLayout()->hitTest(hitDocumentPoint(viewportPosition), Qt::FuzzyHit);
  if (position < 0) return -1;
  for (int candidate : {position, position - 1}) {
    if (candidate < 0) continue;
    const QRectF rect = mathObjectViewportRect(candidate);
    if (!rect.isEmpty() && rect.adjusted(-2, -2, 2, 2).contains(viewportPosition)) return candidate;
  }
  return -1;
}

bool DocumentView::insertMath() {
  if (readOnly_ || empty_ || isComposing() || mathEditor_) return false;
  const QTextBlock block = cursor_.block();
  if (!blockEditable(block)) return false;
  const int role = block.blockFormat().intProperty(RoleProperty);
  if (role == RoleCode || role == RoleRule || role == RoleImage || isFrontMatterBlock(block)) return false;
  if (cursor_.hasSelection()) {
    if (document_->findBlock(cursor_.selectionStart()) != document_->findBlock(cursor_.selectionEnd())) return false;
    QString selected = cursor_.selectedText();
    if (selected.contains(QChar::ObjectReplacementCharacter) || selected.contains(QChar::LineSeparator)) return false;
    if (replacesBlockStructure(cursor_) && protectNestedStructure(cursor_)) return false;
    const QTextCharFormat base = cursor_.charFormat();
    cursor_.beginEditBlock();
    letLineFitMath(cursor_);
    cursor_.insertText(QString(QChar::ObjectReplacementCharacter), mathFormat(base, selected.trimmed(), false, {}));
    cursor_.endEditBlock();
    finishCaretAction();
    return true;
  }
  const QTextBlockFormat blockFormat = block.blockFormat();
  const bool display = role == RoleBody && block.text().isEmpty() && !blockFormat.hasProperty(ListDepthProperty) &&
      !blockFormat.hasProperty(TableRowProperty) && blockFormat.intProperty(QuoteDepthProperty) == 0;
  const int position = cursor_.position();
  cursor_.beginEditBlock();
  letLineFitMath(cursor_);
  if (display) {
    QTextBlockFormat centered = blockFormat;
    centered.setAlignment(Qt::AlignHCenter);
    centered.setTextIndent(0);
    cursor_.setBlockFormat(centered);
  }
  QTextCharFormat base = cursor_.charFormat();
  if (isMathFormat(base)) base = plainAfterMath(base);
  cursor_.insertText(QString(QChar::ObjectReplacementCharacter), mathFormat(base, QString(), display, {}));
  cursor_.endEditBlock();
  mathEditorInserted_ = true;
  finishCaretAction();
  editMathAt(position);
  return true;
}

bool DocumentView::editMathAt(int position) {
  if (readOnly_ || empty_) return false;
  if (mathEditor_) commitMathEditor(true);
  const QTextBlock block = document_->findBlock(position);
  if (!blockEditable(block)) { mathEditorInserted_ = false; return false; }
  QTextCursor probe(document_);
  probe.setPosition(position);
  probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  const QTextCharFormat format = probe.charFormat();
  if (!isMathFormat(format) || probe.selectedText() != QString(QChar::ObjectReplacementCharacter)) {
    mathEditorInserted_ = false;
    return false;
  }
  const bool display = format.boolProperty(MathDisplayProperty);
  auto* frame = new QFrame(viewport());
  frame->setObjectName(QStringLiteral("MathEditor"));
  frame->setStyleSheet(QStringLiteral("#MathEditor{background:%1;border:1px solid transparent;border-radius:8px;}"
                                      "QPlainTextEdit{background:transparent;border:none;color:%2;}")
                           .arg(theme::surface().name(QColor::HexArgb), theme::text().name(QColor::HexArgb)));
  hairline::set(frame, theme::HairlineAll, theme::radiusControl());
  auto* layout = new QVBoxLayout(frame);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(4);
  auto* text = new QPlainTextEdit(frame);
  text->setFont(theme::monoFont(kCode));
  text->setTabChangesFocus(true);
  text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
  text->setPlainText(format.stringProperty(MathTexProperty));
  text->setPlaceholderText(display ? ui::tr("输入 LaTeX 公式，Ctrl+Enter 完成") : ui::tr("输入 LaTeX 公式，Enter 完成"));
  text->setAccessibleName(ui::tr("公式"));
  auto* preview = new MathPreview(frame);
  layout->addWidget(text);
  layout->addWidget(preview);
  mathEditor_ = frame;
  mathEditorText_ = text;
  mathEditorPreview_ = preview;
  mathEditorPosition_ = position;
  const qreal pixelSize = mathPixelSize(format);
  const auto refresh = [this, display, pixelSize] {
    if (!mathEditorText_ || !mathEditorPreview_) return;
    mathEditorPreview_->setFormula(mathEditorText_->toPlainText(), display, pixelSize);
    const QFontMetricsF metrics(mathEditorText_->font());
    const int lines = qBound(1, mathEditorText_->document()->blockCount(), 6);
    mathEditorText_->setFixedHeight(qCeil(metrics.lineSpacing() * lines) + 10);
    placeMathEditor();
  };
  connect(text, &QPlainTextEdit::textChanged, frame, refresh);
  text->installEventFilter(this);
  refresh();
  frame->show();
  text->setFocus(Qt::OtherFocusReason);
  text->moveCursor(QTextCursor::End);
  return true;
}

void DocumentView::placeMathEditor() {
  if (!mathEditor_) return;
  const QRectF anchor = mathObjectViewportRect(mathEditorPosition_);
  const int width = qBound(260, qMax(qCeil(anchor.width()) + 24, 360), qMax(260, viewport()->width() - 16));
  mathEditor_->setFixedWidth(width);
  mathEditor_->adjustSize();
  const QSize size = mathEditor_->size();
  int left = anchor.isEmpty() ? contentLeft() : qRound(anchor.left());
  left = qBound(8, left, qMax(8, viewport()->width() - size.width() - 8));
  int top = anchor.isEmpty() ? 8 : qRound(anchor.bottom()) + 6;
  if (!anchor.isEmpty() && top + size.height() > viewport()->height() - 8 && anchor.top() - size.height() - 6 >= 8)
    top = qRound(anchor.top()) - size.height() - 6;
  mathEditor_->move(left, top);
  mathEditor_->raise();
}

void DocumentView::setMathEditorText(const QString& tex) {
  if (mathEditorText_) mathEditorText_->setPlainText(tex);
}

void DocumentView::commitMathEditor(bool apply) {
  if (!mathEditor_) return;
  const QString tex = mathEditorText_ ? mathEditorText_->toPlainText() : QString();
  const int position = mathEditorPosition_;
  const bool inserted = mathEditorInserted_;
  QWidget* editor = mathEditor_;
  mathEditor_ = nullptr; mathEditorText_ = nullptr; mathEditorPreview_ = nullptr;
  mathEditorPosition_ = -1; mathEditorInserted_ = false;
  editor->hide();
  editor->deleteLater();
  QTextCursor target(document_);
  if (position >= 0 && position < document_->characterCount() - 1) {
    target.setPosition(position);
    target.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  }
  if (target.hasSelection() && isMathFormat(target.charFormat()) &&
      target.selectedText() == QString(QChar::ObjectReplacementCharacter)) {
    const QTextCharFormat format = target.charFormat();
    const bool remove = tex.trimmed().isEmpty() && (apply || inserted);
    if (remove) {
      // An empty formula is no formula. Inserting one and cancelling undoes it.
      if (inserted) target.joinPreviousEditBlock(); else target.beginEditBlock();
      target.removeSelectedText();
      target.endEditBlock();
      cursor_.setPosition(position);
    } else if (apply && tex != format.stringProperty(MathTexProperty)) {
      QTextCharFormat changed = format;
      changed.setProperty(MathTexProperty, tex);
      changed.clearProperty(MathSourceProperty);
      // Re-decide the scrollable mark: a formula just inserted on its own
      // top-level line gets it, one that no longer stands alone loses it.
      changed.setProperty(MathScrollableProperty, true);
      if (!scrollableDisplayMathBlock(document_->findBlock(position), false)) changed.clearProperty(MathScrollableProperty);
      if (inserted) target.joinPreviousEditBlock(); else target.beginEditBlock();
      letLineFitMath(target);
      target.setCharFormat(changed);
      target.endEditBlock();
      cursor_.setPosition(position + 1);
    } else {
      cursor_.setPosition(position + 1);
    }
  }
  setFocus(Qt::OtherFocusReason);
  finishCaretAction();
  viewport()->update();
}

DocumentView::VisibleListMarkers DocumentView::hideListMarkers(
    QAbstractTextDocumentLayout::PaintContext& context) const {
  // CSS disc/circle markers and task checkboxes are geometric shapes, not
  // font-dependent glyphs whose fallback width can clip past x=0. Hide only
  // the generated marker's ink through the transient paint context; retain
  // its document positions and list-editing semantics.
  VisibleListMarkers result;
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
    QAbstractTextDocumentLayout::Selection hidden;
    hidden.cursor = QTextCursor(document_);
    hidden.cursor.setPosition(fragment.position());
    hidden.cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
    hidden.format.setForeground(Qt::transparent);
    context.selections.append(hidden);
    const int markerEnd = fragment.position() + fragment.length() - block.position();
    const QFontMetricsF metrics(theme::bodyFont(kBody));
    const qreal centerY = bounds.top() + line.y() + line.ascent() - metrics.xHeight() / 2;
    QColor colour = format.intProperty(QuoteDepthProperty) > 0 && calloutOf(block) == 0 ? theme::muted() : theme::text();
    if (cursor_.hasSelection() && cursor_.selectionStart() <= fragment.position() &&
        cursor_.selectionEnd() > fragment.position()) colour = palette().color(QPalette::HighlightedText);
    if (format.hasProperty(TaskCheckedProperty)) {
      const qreal size = 14;
      const qreal left = qMax<qreal>(2, bounds.left() + line.cursorToX(markerEnd) - size - 6);
      result.checkboxes.append({QRectF(left, centerY - size / 2, size, size),
                                format.boolProperty(TaskCheckedProperty), colour});
    } else {
      result.bullets.append({QPointF(bounds.left() + line.cursorToX(markerEnd) - 14, centerY),
                             format.intProperty(ListDepthProperty) > 0, colour});
    }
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

// ---------------------------------------------------------------- Export (PDF)

void DocumentView::setExportWidth(qreal width) {
  exportWidth_ = qMax<qreal>(0, width);
  readOnly_ = exportWidth_ > 0 || readOnly_;
}

qreal DocumentView::exportHeight() const { return empty_ ? 0 : document_->size().height(); }

QVector<QPair<qreal, qreal>> DocumentView::exportKeepTogether() const {
  QVector<QPair<qreal, qreal>> spans;
  if (empty_) return spans;
  auto* layout = document_->documentLayout();
  bool headingOpen = false;
  qreal headingTop = 0;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    const QTextLayout* lines = block.layout();
    if (!block.isVisible() || lines == nullptr || lines->lineCount() == 0) continue;
    const QRectF rect = layout->blockBoundingRect(block);
    for (int i = 0; i < lines->lineCount(); ++i) {
      const QTextLine line = lines->lineAt(i);
      spans.append({rect.top() + line.y(), rect.top() + line.y() + line.height()});
    }
    const QTextBlockFormat format = block.blockFormat();
    // A heading, or a callout's title line, stays with the first line after it.
    if (headingOpen)
      spans.append({headingTop, rect.top() + lines->lineAt(0).y() + lines->lineAt(0).height()});
    const bool calloutStart = blockCalloutKind(block) > 0;
    if (calloutStart && lines->lineCount() > 1) {
      spans.append({qMax<qreal>(0, rect.top() + lines->lineAt(0).y() - kCalloutPadding),
                    rect.top() + lines->lineAt(1).y() + lines->lineAt(1).height()});
    }
    headingOpen = format.intProperty(RoleProperty) == RoleHeading || (calloutStart && lines->lineCount() == 1);
    if (headingOpen) headingTop = qMax<qreal>(0, rect.top() + lines->lineAt(0).y() - (calloutStart ? kCalloutPadding : 0));
    // An HTML block's preview breaks between its own lines.
    if (format.hasProperty(RawPreviewOwnerProperty)) {
      const RawSurface surface = rawSurfaces_.value(format.intProperty(RawPreviewOwnerProperty));
      if (surface.preview && !surface.source) {
        for (const auto& span : surface.preview->exportKeepTogether())
          spans.append({rect.top() + span.first, rect.top() + span.second});
      }
    }
  }
  for (const TableBox& table : tableBoxes_) {
    for (int row = 0; row + 1 < table.rows.size(); ++row) spans.append({table.rows.at(row), table.rows.at(row + 1)});
    if (table.rows.size() >= 2) {
      // A table that fits on a page stays on one; a longer one at least keeps
      // its header with the first row (pageEnd ignores spans taller than a page).
      spans.append({table.rows.first(), table.rows.last()});
      if (table.header && table.rows.size() >= 3) spans.append({table.rows.at(0), table.rows.at(2)});
    }
  }
  std::sort(spans.begin(), spans.end());
  return spans;
}

QVector<DocumentView::ExportTable> DocumentView::exportTables() const {
  QVector<ExportTable> tables;
  if (empty_) return tables;
  for (const TableBox& table : tableBoxes_) {
    if (!table.header || table.rows.size() < 3) continue;
    tables.append({table.rows.first(), table.rows.at(1), table.rows.last()});
  }
  std::sort(tables.begin(), tables.end(), [](const ExportTable& a, const ExportTable& b) { return a.top < b.top; });
  return tables;
}

QVector<DocumentView::ExportHeading> DocumentView::prepareExport(
    const std::function<ExportAnchor(int segment)>& anchorFor,
    const std::function<bool(const QString&)>& linkAllowed,
    const std::function<QString(const QString&)>& wikiHeadingAnchor) {
  QVector<ExportHeading> headings;
  if (empty_) return headings;
  const bool suppressed = std::exchange(suppressEdits_, true);
  bool calloutsBlanked = false;
  // A callout's hidden marker characters ("[!" and "]" around a default
  // title, the whole marker before a custom one) are text all the same: a PDF
  // would copy and find them ("[ Note ! ]"). Blank them, keeping the length so
  // every position stays, and keep the kind on the block, since its text no
  // longer says it. The first character becomes a space, which holds the
  // icon's room; the rest are zero-width.
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    if (block.blockFormat().hasProperty(ExportCalloutProperty)) continue;
    int markerLength = 0;
    const int kind = blockCalloutKind(block, &markerLength);
    if (kind == 0) continue;
    const QString text = block.text();
    const int lineBreak = int(text.indexOf(QChar(0x2028)));
    const int lineEnd = lineBreak < 0 ? int(text.size()) : lineBreak;
    int titleStart = markerLength;
    while (titleStart < lineEnd && text.at(titleStart).isSpace()) ++titleStart;
    const int nameEnd = int(text.indexOf(QLatin1Char(']')));
    if (nameEnd <= 2 || nameEnd >= markerLength + 1) continue;
    QTextBlockFormat marked;
    marked.setProperty(ExportCalloutProperty, kind * 1000 + markerLength);
    marked.setProperty(ExportCalloutNameEndProperty, nameEnd);
    QTextCursor(block).mergeBlockFormat(marked);
    calloutsBlanked = true;
    QVector<QPair<int, int>> hidden;
    if (titleStart < lineEnd) hidden.append({0, titleStart});
    else hidden = {{0, 2}, {nameEnd, lineEnd}};
    for (const auto& [from, to] : hidden) {
      for (int at = from; at < to; ++at) {
        QTextCursor character(document_);
        character.setPosition(block.position() + at);
        character.setPosition(block.position() + at + 1, QTextCursor::KeepAnchor);
        const QTextCharFormat format = character.charFormat();
        character.insertText(at == 0 ? QStringLiteral(" ") : QString(QChar(0x200B)), format);
      }
    }
  }
  struct Change {
    int position;
    int length;
    QTextCharFormat format;
  };
  QVector<Change> changes;
  auto* layout = document_->documentLayout();
  QSet<int> previews;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid() || !fragment.charFormat().isAnchor()) continue;
      QTextCharFormat format = fragment.charFormat();
      const QString href = format.anchorHref();
      if (format.hasProperty(WikiLinkProperty) || href.startsWith(kWikiScheme)) {
        // Same-document wiki links (`[[#heading]]`) become clickable internal
        // PDF links; cross-note links cannot be followed from a standalone PDF
        // so they render as ordinary text without dead link underlines.
        const QString label = format.hasProperty(WikiLinkProperty)
            ? format.stringProperty(WikiLinkProperty)
            : href.mid(kWikiScheme.size());
        const QString resolved = (label.startsWith(QLatin1Char('#')) && wikiHeadingAnchor)
            ? wikiHeadingAnchor(label.mid(1).trimmed())
            : QString();
        format.clearProperty(WikiLinkProperty);
        if (!resolved.isEmpty()) {
          format.setAnchorHref(QStringLiteral("#") + resolved);
        } else {
          format.clearProperty(QTextFormat::IsAnchor);
          format.clearProperty(QTextFormat::AnchorHref);
          format.clearProperty(QTextFormat::ForegroundBrush);
          format.clearProperty(QTextFormat::TextUnderlineColor);
          format.clearProperty(QTextFormat::FontUnderline);
        }
        changes.append({fragment.position(), fragment.length(), format});
        continue;
      }
      if (href.isEmpty() || !linkAllowed(href)) {
        // Not a link the PDF may carry (a script, a local file, no target): its
        // text stays. The PDF writer links any text that has an href, an empty
        // one included, so the href goes.
        format.clearProperty(QTextFormat::IsAnchor);
        format.clearProperty(QTextFormat::AnchorHref);
        changes.append({fragment.position(), fragment.length(), format});
        continue;
      }
      // The PDF writer takes a link as Latin-1: percent-encode it. A "#id"
      // link names the heading anchor itself, which may be any text.
      QString normalizedHref;
      normalizedHref.reserve(href.size());
      bool leading = true;
      for (const QChar ch : href) {
        if (leading && ch.unicode() <= 0x20) continue;
        leading = false;
        if (ch != QLatin1Char('\t') && ch != QLatin1Char('\n') && ch != QLatin1Char('\r')) normalizedHref += ch;
      }
      const QString target = normalizedHref.startsWith(QLatin1Char('#'))
          ? QStringLiteral("#") + QUrl::fromPercentEncoding(normalizedHref.mid(1).toUtf8())
          : QString::fromLatin1(QUrl(normalizedHref, QUrl::TolerantMode).toEncoded());
      if (target == href) continue;
      format.setAnchorHref(target);
      changes.append({fragment.position(), fragment.length(), format});
    }
    const QTextBlockFormat blockFormat = block.blockFormat();
    // An HTML block's preview: its headings are the outline's entries for the
    // block's segment.
    if (blockFormat.hasProperty(RawPreviewOwnerProperty)) {
      const int owner = blockFormat.intProperty(RawPreviewOwnerProperty);
      const RawSurface surface = rawSurfaces_.value(owner);
      if (surface.preview && !surface.source && !previews.contains(owner)) {
        previews.insert(owner);
        // The placeholder follows the hidden source block, which has the segment.
        const int segment = segmentOf(block) >= 0 ? segmentOf(block) : segmentOf(block.previous());
        const qreal top = layout->blockBoundingRect(block).top();
        for (ExportHeading heading :
             surface.preview->prepareExport([&anchorFor, segment](int) { return anchorFor(segment); }, linkAllowed,
                                            wikiHeadingAnchor)) {
          heading.y += top;
          headings.append(heading);
        }
      }
    }
    if (blockFormat.intProperty(RoleProperty) != RoleHeading) continue;
    // Every heading takes its outline entry, so the ones after it keep theirs.
    const ExportAnchor anchor = anchorFor(segmentOf(block));
    if (!block.isVisible()) continue;
    QString text = anchor.text.simplified();
    if (text.isEmpty()) {
      text = block.text();
      text.remove(QChar::ObjectReplacementCharacter);
      text = text.simplified();
    }
    if (text.isEmpty()) continue;
    int first = block.text().indexOf(QRegularExpression(QStringLiteral("[^\\x{FFFC}\\s]")));
    if (first < 0 && !block.text().isEmpty()) first = 0;  // formula-only or image-only heading
    if (!anchor.id.isEmpty() && first >= 0) {
      QTextCharFormat name;
      name.setAnchorNames({anchor.id});
      changes.append({block.position() + first, -1, name});
    }
    headings.append({qBound(1, blockFormat.intProperty(HeadingLevelProperty), 6), text,
                     layout->blockBoundingRect(block).top()});
  }
  for (const Change& change : changes) {
    QTextCursor range(document_);
    range.setPosition(change.position);
    range.setPosition(change.position + qAbs(change.length), QTextCursor::KeepAnchor);
    if (change.length < 0) range.mergeCharFormat(change.format);
    else range.setCharFormat(change.format);
  }
  suppressEdits_ = suppressed;
  if (calloutsBlanked || !changes.isEmpty()) rebuildDecorations();
  std::stable_sort(headings.begin(), headings.end(),
                   [](const ExportHeading& a, const ExportHeading& b) { return a.y < b.y; });
  return headings;
}

void DocumentView::paintExport(QPainter* painter, const QRectF& region) {
  if (empty_ || painter == nullptr) return;
  const QRectF clip(0, region.top(), contentWidth(), region.height());
  painter->save();
  painter->setClipRect(clip, Qt::IntersectClip);
  paintDecorations(*painter, clip);
  QAbstractTextDocumentLayout::PaintContext context;
  context.palette = palette();
  context.palette.setColor(QPalette::Text, theme::text());
  // A line that only touches the region's edge belongs to the neighbouring
  // page: drawn here too it would be clipped away yet stay in the PDF's text.
  // A sliver no taller than the trim would leave an invalid clip, which the
  // layout reads as "no clip" and draws the whole document's text again.
  if (clip.height() > 1.5) {
    context.clip = clip.adjusted(0, 0.75, 0, -0.75);
    const VisibleListMarkers listMarkers = hideListMarkers(context);
    document_->documentLayout()->draw(painter, context);
    paintListMarkers(*painter, listMarkers);
  }
  // HTML blocks: each preview paints itself where its placeholder sits.
  if (!rawSurfaces_.isEmpty()) {
    for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
      const QTextBlockFormat format = block.blockFormat();
      if (!block.isVisible() || !format.hasProperty(RawPreviewOwnerProperty)) continue;
      const RawSurface surface = rawSurfaces_.value(format.intProperty(RawPreviewOwnerProperty));
      const QRectF rect = document_->documentLayout()->blockBoundingRect(block);
      if (!surface.preview || surface.source || !rect.intersects(clip)) continue;
      painter->save();
      painter->translate(0, rect.top());
      surface.preview->paintExport(painter, clip.translated(0, -rect.top()));
      painter->restore();
    }
  }
  painter->restore();
}

bool DocumentView::eventFilter(QObject* watched, QEvent* event) {
  if (mathEditorText_ && watched == mathEditorText_) {
    if (event->type() == QEvent::KeyPress) {
      auto* key = static_cast<QKeyEvent*>(event);
      const bool display = mathEditorPosition_ >= 0 && [&] {
        QTextCursor probe(document_); probe.setPosition(mathEditorPosition_);
        probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        return probe.charFormat().boolProperty(MathDisplayProperty);
      }();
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

// ---------------------------------------------------------------------------
// Wiki links
// ---------------------------------------------------------------------------
namespace {
// Links made in this session have no source offset; distinct negative ids
// keep two equal links next to each other apart when they are saved.
qlonglong nextNewWikiLinkId() {
  static qlonglong next = -1;
  return next--;
}

bool plainTextRange(QTextDocument* document, int from, int to) {
  for (int position = from; position < to; ++position) {
    QTextCursor probe(document);
    probe.setPosition(position);
    probe.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    const QTextCharFormat format = probe.charFormat();
    if (format.isAnchor() || format.boolProperty(InlineCodeProperty) || isMathFormat(format) ||
        format.hasProperty(ImageSourceProperty) || format.boolProperty(ListMarkerProperty))
      return false;
  }
  return true;
}
}  // namespace

void DocumentView::setWikiLinkResolver(std::function<bool(const QString& label)> resolves) {
  static_cast<DocumentThemeHighlighter*>(highlighter_)->wikiResolves = std::move(resolves);
  refreshWikiLinks();
}

void DocumentView::refreshWikiLinks() {
  if (document_ == nullptr || empty_) return;
  bool any = false;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    // Redrawing the paragraph being composed would drop the input method's
    // text from its layout: it is redrawn when the composition ends.
    if (isComposing() && block == preeditBlock_) {
      wikiRefreshPending_ = true;
      continue;
    }
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      if (it.fragment().isValid() && it.fragment().charFormat().hasProperty(WikiLinkProperty)) {
        highlighter_->rehighlightBlock(block);
        any = true;
        break;
      }
    }
  }
  if (any) viewport()->update();
}

bool DocumentView::revealWikiLink(qint64 sourceId, const QString& label) {
  stopHeadingScroll();
  if (document_ == nullptr || empty_) return false;
  QTextCursor byLabel;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid() || !isWikiLinkFormat(fragment.charFormat())) continue;
      const QVariantMap reference = fragment.charFormat().property(LinkReferenceProperty).toMap();
      QTextCursor found(document_);
      found.setPosition(fragment.position());
      // A link split by marks spans several fragments: select all of it.
      int end = fragment.position() + fragment.length();
      auto next = it;
      for (++next; !next.atEnd() && isWikiLinkFormat(next.fragment().charFormat()) &&
                   next.fragment().charFormat().property(LinkReferenceProperty) ==
                       fragment.charFormat().property(LinkReferenceProperty); ++next)
        end = next.fragment().position() + next.fragment().length();
      found.setPosition(end, QTextCursor::KeepAnchor);
      // Links made in this session have negative ids: an id only ever names a
      // link the core counted.
      if (sourceId >= 0 && reference.value(QStringLiteral("sourceId"), -1).toLongLong() == sourceId) {
        byLabel = found;
        block = document_->lastBlock();
        break;
      }
      if (byLabel.isNull() && !label.isEmpty() &&
          fragment.charFormat().stringProperty(WikiLinkProperty).compare(label, Qt::CaseInsensitive) == 0)
        byLabel = found;
    }
  }
  if (byLabel.isNull()) return false;
  cursor_ = byLabel;
  const QRectF rect = document_->documentLayout()->blockBoundingRect(byLabel.block());
  const int target = qRound(rect.top() + topPadding()) - 80;
  verticalScrollBar()->setValue(qBound(0, target, verticalScrollBar()->maximum()));
  // A link far down a long paragraph: the caret itself is brought into view.
  ensureCaretVisible();
  resetCaretBlink();
  viewport()->update();
  return true;
}

bool DocumentView::wikiCompletionContext(QString* before, QRect* caretGlobal) const {
  if (document_ == nullptr || empty_ || readOnly_ || isComposing() || cursor_.hasSelection()) return false;
  const QTextBlock block = cursor_.block();
  const auto format = block.blockFormat();
  if (format.intProperty(RoleProperty) == RoleCode || format.boolProperty(RawProperty) || isFrontMatterCell(block) ||
      !blockEditable(block))
    return false;
  const QTextCharFormat charFormat = cursor_.charFormat();
  if (charFormat.boolProperty(InlineCodeProperty) || charFormat.isAnchor() || isMathFormat(charFormat) ||
      charFormat.hasProperty(ImageSourceProperty))
    return false;
  if (before) *before = block.text().left(cursor_.position() - block.position());
  if (caretGlobal) caretGlobal->setRect(0, 0, 0, 0);
  if (caretGlobal) {
    const QRect local = inputMethodQuery(Qt::ImCursorRectangle).toRect();
    *caretGlobal = QRect(mapToGlobal(local.topLeft()), local.size());
  }
  return true;
}

bool DocumentView::completeWikiLink(int typed, const QString& inner) {
  // The input method's pending text sits where the link would go.
  if (isComposing()) return false;
  if (document_ == nullptr || empty_ || readOnly_ || cursor_.hasSelection() || typed < 0 || !validWikiInner(inner))
    return false;
  const QTextBlock block = cursor_.block();
  const int local = cursor_.position() - block.position();
  if (typed < 2 || typed > local || block.text().mid(local - typed, 2) != QStringLiteral("[[")) return false;
  QTextCursor range(document_);
  range.setPosition(cursor_.position() - typed);
  range.setPosition(cursor_.position(), QTextCursor::KeepAnchor);
  if (!plainTextRange(document_, range.selectionStart(), range.selectionEnd())) return false;
  QTextCursor first(document_);
  first.setPosition(range.selectionStart());
  first.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  QTextCharFormat format = typed > 0 ? first.charFormat() : cursor_.charFormat();
  if (format.boolProperty(ListMarkerProperty) || format.hasProperty(ImageSourceProperty)) format = bodyFormat();
  if (isMathFormat(format)) format = plainAfterMath(format);
  clearLinkFormat(format);
  setWikiLinkFormat(format, inner, nextNewWikiLinkId());
  // Brackets already typed after the caret close this link.
  const QString after = block.text().mid(local);
  range.beginEditBlock();
  if (after.startsWith(QStringLiteral("]]"))) {
    QTextCursor closing(document_);
    closing.setPosition(cursor_.position());
    closing.setPosition(cursor_.position() + 2, QTextCursor::KeepAnchor);
    if (plainTextRange(document_, closing.selectionStart(), closing.selectionEnd())) closing.removeSelectedText();
  }
  range.insertText(wikiDisplay(inner), format);
  range.endEditBlock();
  cursor_ = QTextCursor(document_);
  cursor_.setPosition(range.position());
  typingContinuation_ = false;
  finishCaretAction();
  viewport()->update();
  return true;
}

void DocumentView::convertTypedWikiLink() {
  const int end = convertWikiLinkEndingAt(cursor_.position());
  if (end >= 0) cursor_.setPosition(end);
}

int DocumentView::convertWikiLinkEndingAt(int closeEnd) {
  if (closeEnd <= 0) return -1;
  const QTextBlock block = document_->findBlock(closeEnd - 1);
  if (!block.isValid()) return -1;
  const auto blockFormat = block.blockFormat();
  if (blockFormat.intProperty(RoleProperty) == RoleCode || blockFormat.boolProperty(RawProperty) ||
      isFrontMatterCell(block))
    return -1;
  const QString text = block.text();
  const int local = closeEnd - block.position();
  if (local < 5 || local > text.size() || text.mid(local - 2, 2) != QStringLiteral("]]")) return -1;
  // `[[a]]]`: a third bracket means these are not the link's closing pair.
  if (local < text.size() && text.at(local) == QLatin1Char(']')) return -1;
  const int open = text.lastIndexOf(QStringLiteral("[["), local - 4);
  if (open < 0 || open + 2 > local - 2) return -1;
  if (open > 0 && (text.at(open - 1) == QLatin1Char('!') || text.at(open - 1) == QLatin1Char('[') ||
                   text.at(open - 1) == QLatin1Char('\\')))
    return -1;
  const QString inner = text.mid(open + 2, local - 2 - (open + 2));
  if (!validWikiInner(inner)) return -1;
  if (!plainTextRange(document_, block.position() + open, block.position() + local)) return -1;
  QTextCursor first(document_);
  first.setPosition(block.position() + open);
  first.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
  QTextCharFormat format = first.charFormat();
  clearLinkFormat(format);
  setWikiLinkFormat(format, inner, nextNewWikiLinkId());
  QTextCursor range(document_);
  range.setPosition(block.position() + open);
  range.setPosition(block.position() + local, QTextCursor::KeepAnchor);
  range.insertText(wikiDisplay(inner), format);
  return range.position();
}

int DocumentView::retargetWikiLinks(const std::function<QString(const QString& label)>& retarget) {
  if (document_ == nullptr || empty_) return 0;
  struct Change {
    int start;
    int end;
    QTextCharFormat format;
    QString text;
  };
  QVector<Change> changes;
  for (QTextBlock block = document_->begin(); block.isValid(); block = block.next()) {
    for (auto it = block.begin(); !it.atEnd();) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid() || !isWikiLinkFormat(fragment.charFormat())) { ++it; continue; }
      const QVariant identity = fragment.charFormat().property(LinkReferenceProperty);
      const int start = fragment.position();
      int end = start + fragment.length();
      QString shown = fragment.text();
      for (++it; !it.atEnd() && isWikiLinkFormat(it.fragment().charFormat()) &&
                 it.fragment().charFormat().property(LinkReferenceProperty) == identity; ++it) {
        end = it.fragment().position() + it.fragment().length();
        shown += it.fragment().text();
      }
      QVariantMap reference = identity.toMap();
      const QString label = reference.value(QStringLiteral("label")).toString();
      const QString note = retarget(label);
      if (note.isEmpty()) continue;
      const QString inner = reference.value(QStringLiteral("textSource")).toString();
      const QString newInner = wikiRetarget(inner, note);
      if (newInner == inner) continue;
      QTextCharFormat format = fragment.charFormat();
      const qlonglong id = reference.value(QStringLiteral("sourceId"), -1).toLongLong();
      setWikiLinkFormat(format, newInner, id);
      // Shown text that was the old target follows the new one.
      const QString text = shown == wikiDisplay(inner) ? wikiDisplay(newInner) : shown;
      changes.append({start, end, format, text});
    }
  }
  if (changes.isEmpty()) return 0;
  const int caret = cursor_.position();
  int shift = 0;
  int inside = -1;  // a caret inside a rewritten link ends up at its end
  QTextCursor edit(document_);
  edit.beginEditBlock();
  for (int i = changes.size() - 1; i >= 0; --i) {
    const Change& change = changes.at(i);
    edit.setPosition(change.start);
    edit.setPosition(change.end, QTextCursor::KeepAnchor);
    edit.insertText(change.text, change.format);
    if (change.end <= caret) shift += int(change.text.size()) - (change.end - change.start);
    else if (change.start < caret) inside = i;
  }
  edit.endEditBlock();
  if (inside >= 0) {
    // Its end after the rewrite: the earlier changes' growth before it.
    int before = 0;
    for (int i = 0; i < inside; ++i)
      before += int(changes.at(i).text.size()) - (changes.at(i).end - changes.at(i).start);
    const Change& change = changes.at(inside);
    cursor_ = QTextCursor(document_);
    cursor_.setPosition(qBound(0, change.start + before + int(change.text.size()), document_->characterCount() - 1));
  } else {
    cursor_ = QTextCursor(document_);
    cursor_.setPosition(qBound(0, caret + shift, document_->characterCount() - 1));
  }
  // The next keystroke starts its own undo step, not this rewrite's.
  typingContinuation_ = false;
  viewport()->update();
  return int(changes.size());
}
