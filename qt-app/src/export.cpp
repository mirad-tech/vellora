#include "export.h"

#include <QBuffer>
#include <QButtonGroup>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QStyle>
#include <QSvgGenerator>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>
#include <QtMath>

#include <algorithm>

#include "bridge.h"
#include "code_highlight.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "hairline.h"
#include "math_render.h"
#include "remote_images.h"
#include "settings_page.h"
#include "theme.h"
#include "ui_text.h"
#include "wiki_index.h"

namespace exporting {
namespace {

// Work done per event-loop turn before control goes back to the window.
constexpr qint64 kStepMilliseconds = 12;
// PDF and PNG: the reading view lays out one slice of the document at a time.
constexpr qsizetype kChunkSourceChars = 24 * 1024;
constexpr int kChunkBlocks = 160;
// PNG: rendered at Options::pngScale (2x by default), capped at 32768 physical
// pixels tall.
constexpr int kMaxPngHeight = 32768;
constexpr qreal kPngPadTop = 32.0;
constexpr qreal kPngPadBottom = 40.0;
// Paint past each slice's edges: the top for glyph overhang, the bottom more,
// since a callout's box ends 12.4 px below the slice's last line when it closes
// the slice (exportHeight() stops at that line).
constexpr qreal kPngBleedTop = 8.0;
constexpr qreal kPngBleedBottom = 16.0;

QString css(const QColor& colour) { return theme::rgbaCss(colour); }

QString px(qreal value) { return QString::number(value, 'f', 2) + QStringLiteral("px"); }

QString em(qreal value) { return QString::number(value, 'f', 4) + QStringLiteral("em"); }

// The reading view's typography and colours as a style sheet, from the theme
// in use. Local font names only: nothing is fetched.
QString styleSheet(bool includePrintRule = true) {
  const QFont body = theme::bodyFont(16);
  const QFont mono = theme::monoFont(14);
  const qreal bodyPx = body.pixelSize();
  const qreal codePx = mono.pixelSize();
  const int column = theme::documentMaxWidth();
  const int pad = theme::documentPaddingInline();
  QString s;
  s += QStringLiteral(":root { color-scheme: %1; }\n").arg(theme::isDark() ? QStringLiteral("dark") : QStringLiteral("light"));
  s += QStringLiteral("html { background: %1; }\n").arg(css(theme::surface()));
  s += QStringLiteral(
           "body { margin: 0; background: %1; color: %2; font-family: %3, sans-serif; font-size: %4;"
           " line-height: %5; -webkit-text-size-adjust: 100%; text-size-adjust: 100%; overflow-wrap: break-word; }\n")
           .arg(css(theme::surface()), css(theme::text()), theme::cssFamilies(theme::uiFamilies()), px(bodyPx),
                px(theme::bodyLineHeight()));
  s += QStringLiteral("main { box-sizing: border-box; max-width: %1px; margin: 0 auto; padding: 32px %2px 80px; }\n")
           .arg(column)
           .arg(pad);
  s += QStringLiteral("@media (max-width: 760px) { main { padding: 24px 20px 64px; } }\n");
  s += QStringLiteral("main > :first-child { margin-top: 0; }\n");
  s += QStringLiteral("p, ul, ol, blockquote, .callout, table, pre, hr, .footnote-definition { margin: 16px 0 0; }\n");
  const int sizes[] = {30, 24, 20, 18, 16, 16};
  for (int level = 1; level <= 6; ++level) {
    s += QStringLiteral("h%1 { font-size: %2; font-weight: 600; line-height: 1.35; margin: %3 0 0; }\n")
             .arg(level)
             .arg(px(theme::bodyFont(sizes[level - 1]).pixelSize()))
             .arg(level <= 2 ? QStringLiteral("32px") : QStringLiteral("24px"));
  }
  s += QStringLiteral("a { color: %1; text-decoration: underline; text-decoration-color: %2; text-underline-offset: 2px; }\n")
           .arg(css(theme::accent()), css(theme::linkUnderline()));
  // An <a> whose href was unsafe and removed is plain text, as in the reading view.
  s += QStringLiteral("a:not([href]) { color: inherit; text-decoration: none; }\n");
  s += QStringLiteral("strong { font-weight: 600; }\n");
  s += QStringLiteral(
           "code { font-family: %1, monospace; font-size: %2; background: %3; border-radius: 4px; padding: 0.1em 0.35em; }\n")
           .arg(theme::cssFamilies(theme::monoFamilies()), px(codePx), css(theme::codeBg()));
  s += QStringLiteral(
           "pre { background: %1; color: %2; border-radius: 12px; padding: 16px; overflow-x: auto; line-height: %3;"
           " tab-size: 4; }\n")
           .arg(css(theme::codeBg()), css(theme::text()), px(theme::scaled(25.6)));
  s += QStringLiteral("pre code { background: none; padding: 0; border-radius: 0; font-size: %1; }\n").arg(px(codePx));
  s += QStringLiteral("blockquote { padding: 0 0 0 16px; border-left: 2px solid %1; color: %2; }\n")
           .arg(css(theme::borderStrong()), css(theme::muted()));
  s += QStringLiteral("blockquote > :first-child { margin-top: 0; }\n");
  s += QStringLiteral(".callout { padding: 10px 14px; border-radius: 6px; color: %1; }\n").arg(css(theme::text()));
  s += QStringLiteral(".callout > :first-child { margin-top: 0; }\n");
  s += QStringLiteral(".callout > :nth-child(2) { margin-top: 6px; }\n");
  s += QStringLiteral(".callout-title { display: flex; align-items: center; gap: 6px; font-weight: 600; line-height: 1.4; }\n");
  s += QStringLiteral(".callout-icon { flex: none; width: 16px; height: 16px; }\n");
  static const char* const kCalloutNames[] = {"note", "tip", "important", "warning", "caution"};
  for (int kind = 1; kind <= 5; ++kind) {
    QColor colour = theme::callout(kind);
    QColor tint = colour;
    tint.setAlphaF(0.1);
    s += QStringLiteral(".callout-%1 { background: %2; } .callout-%1 > .callout-title { color: %3; }\n")
             .arg(QLatin1String(kCalloutNames[kind - 1]), css(tint), css(colour));
  }
  s += QStringLiteral("ul, ol { padding-left: 1.6em; }\nli + li, li > ul, li > ol { margin-top: 4px; }\n");
  s += QStringLiteral("li:has(> input[type=checkbox]) { list-style: none; }\n");
  s += QStringLiteral("li > input[type=checkbox] { margin: 0 0.5em 0 -1.4em; vertical-align: -0.1em; accent-color: %1; }\n")
           .arg(css(theme::text()));
  s += QStringLiteral("hr { border: 0; border-top: 1px solid %1; margin: 24px 0; }\n").arg(css(theme::border()));
  s += QStringLiteral("img { max-width: 100%; border-radius: 6px; vertical-align: middle; }\n");
  s += QStringLiteral(
           "table { border-collapse: separate; border-spacing: 0; border: 1px solid %1; border-radius: 12px;"
           " display: block; width: max-content; max-width: 100%; overflow-x: auto; }\n")
           .arg(css(theme::border()));
  s += QStringLiteral("th, td { padding: 7px 12px; border-right: 1px solid %1; border-bottom: 1px solid %1; }\n")
           .arg(css(theme::border()));
  s += QStringLiteral("th:last-child, td:last-child { border-right: 0; }\ntr:last-child > td { border-bottom: 0; }\n");
  s += QStringLiteral("thead th { background: %1; font-weight: 600; }\n").arg(css(theme::bg()));
  s += QStringLiteral(".footnote-definition { color: %1; font-size: 0.9em; }\n").arg(css(theme::muted()));
  s += QStringLiteral(".footnote-definition > p { display: inline; }\n");
  s += QStringLiteral(".footnote-definition-label { margin-right: 0.5em; }\n");
  s += QStringLiteral(".math-display { display: block; margin: 8px 0; text-align: center; overflow-x: auto; }\n");
  s += QStringLiteral("svg.math { overflow: visible; }\n");
  if (includePrintRule) {
    // A light page prints on plain paper; a dark one keeps its background
    // (browsers drop backgrounds when printing unless told not to).
    s += theme::isDark()
        ? QStringLiteral("@media print { html, body { -webkit-print-color-adjust: exact; print-color-adjust: exact; }"
                         " main { max-width: none; padding: 0; } }\n")
        : QStringLiteral("@media print { html, body { background: none; } main { max-width: none; padding: 0; } }\n");
  }
  return s;
}

// The style sheet of the page: the theme in use on screen, and on paper the
// light theme, as the PDF export prints, so a dark page is not light grey
// text on white. Formulas follow the text colour (currentColor) and code
// tokens carry their light colour in --print. `printLight` off: a dark page
// prints dark.
QString printStyleSheet(bool printLight) {
  if (!printLight || !theme::isDark()) return styleSheet(true);
  QString s = styleSheet(false);
  theme::LightScope light;
  s += QStringLiteral("@media print {\n") + styleSheet(false);
  s += QStringLiteral("html, body { background: none; }\nmain { max-width: none; padding: 0; }\n");
  s += QStringLiteral("pre span { color: var(--print, inherit) !important; }\n}\n");
  return s;
}

QString escaped(const QString& text) { return text.toHtmlEscaped(); }

// Code coloured with the reading view's lexers and the theme's colours.
QString highlightedCode(const QString& text, const QString& language, bool printLight) {
  const QList<QTextLayout::FormatRange> ranges = codehighlight::ranges(text, language);
  if (ranges.isEmpty()) return escaped(text);
  // A dark page prints light: each token also carries its light colour,
  // which the print style sheet applies (see printStyleSheet()).
  QList<QTextLayout::FormatRange> light;
  if (printLight && theme::isDark()) {
    theme::LightScope scope;
    light = codehighlight::ranges(text, language);
    if (light.size() != ranges.size()) light.clear();
  }
  // Later ranges win, as QSyntaxHighlighter::setFormat applies them.
  QVector<int> owner(text.size(), -1);
  for (int index = 0; index < ranges.size(); ++index) {
    const auto& range = ranges.at(index);
    for (int at = qMax(0, range.start); at < qMin<qsizetype>(text.size(), range.start + range.length); ++at)
      owner[at] = index;
  }
  QString out;
  out.reserve(text.size() * 2);
  for (qsizetype start = 0; start < text.size();) {
    qsizetype end = start + 1;
    while (end < text.size() && owner.at(end) == owner.at(start)) ++end;
    const QString piece = escaped(text.mid(start, end - start));
    if (owner.at(start) < 0) {
      out += piece;
    } else {
      const QTextCharFormat& format = ranges.at(owner.at(start)).format;
      QStringList style;
      if (format.hasProperty(QTextFormat::ForegroundBrush)) {
        style << QStringLiteral("color: %1").arg(css(format.foreground().color()));
        const int index = owner.at(start);
        if (index < light.size() && light.at(index).format.hasProperty(QTextFormat::ForegroundBrush))
          style << QStringLiteral("--print: %1").arg(css(light.at(index).format.foreground().color()));
      }
      if (format.hasProperty(QTextFormat::FontWeight) && format.fontWeight() >= QFont::DemiBold)
        style << QStringLiteral("font-weight: 600");
      if (format.fontItalic()) style << QStringLiteral("font-style: italic");
      out += style.isEmpty() ? piece
                             : QStringLiteral("<span style=\"%1\">%2</span>").arg(style.join(QStringLiteral("; ")), piece);
    }
    start = end;
  }
  return out;
}

// QSvgGenerator writes every state change as a group, most of them empty, and
// glyph outlines with six significant digits. Drops what draws nothing and
// rounds path data to a tenth of a font unit (far below a pixel at any zoom):
// a formula shrinks to about half, which matters for documents with thousands.
QString compactSvg(const QString& svg) {
  static const QRegularExpression desc(QStringLiteral("<desc>[^<]*</desc>\\s*"));
  static const QRegularExpression emptyDefs(QStringLiteral("<defs>\\s*</defs>\\s*"));
  static const QRegularExpression emptyGroup(QStringLiteral("<g\\b[^>]*>\\s*</g>\\s*"));
  static const QRegularExpression noEffect(QStringLiteral(" vector-effect=\"none\""));
  static const QRegularExpression tinyProfile(QStringLiteral(" xmlns:xlink=\"[^\"]*\"| version=\"1.2\" baseProfile=\"tiny\""));
  static const QRegularExpression gaps(QStringLiteral(">\\s+<"));
  static const QRegularExpression pathData(QStringLiteral(" d=\"([^\"]*)\""));
  static const QRegularExpression number(QStringLiteral("-?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?"));
  QString s = svg;
  s.remove(desc);
  s.remove(emptyDefs);
  for (int pass = 0; pass < 4; ++pass) {
    const qsizetype before = s.size();
    s.remove(emptyGroup);
    if (s.size() == before) break;
  }
  s.remove(noEffect);
  s.remove(tinyProfile);
  s.replace(gaps, QStringLiteral("><"));
  QString out;
  out.reserve(s.size());
  qsizetype last = 0;
  for (auto it = pathData.globalMatch(s); it.hasNext();) {
    const QRegularExpressionMatch match = it.next();
    out += QStringView(s).mid(last, match.capturedStart(1) - last);
    const QString data = match.captured(1);
    qsizetype at = 0;
    for (auto n = number.globalMatch(data); n.hasNext();) {
      const QRegularExpressionMatch value = n.next();
      out += QStringView(data).mid(at, value.capturedStart() - at);
      const qreal rounded = qRound64(value.captured().toDouble() * 10) / 10.0;
      out += QString::number(rounded == 0 ? 0.0 : rounded, 'g', 12);
      at = value.capturedEnd();
    }
    out += QStringView(data).mid(at);
    last = match.capturedEnd(1);
  }
  out += QStringView(s).mid(last);
  return out;
}

// Every glyph of a formula is drawn as its own group: a transform and the
// glyph's outline in font units. The outline is the same wherever the glyph
// appears, so the page keeps each outline once (a hidden <defs> at its end)
// and formulas place it with <use>: a document with thousands of formulas
// stays a few times the size of its text instead of hundreds of megabytes.
struct GlyphTable {
  QHash<QString, int> ids;
  QString defs;
};

QString shareGlyphs(const QString& svg, GlyphTable& table) {
  static const QRegularExpression glyph(QStringLiteral(
      "<g fill=\"([^\"]*)\" fill-opacity=\"1\" stroke=\"none\" transform=\"(matrix\\([^)]*\\))\"\\s*"
      "font-family=\"[^\"]*\" font-size=\"[^\"]*\" font-weight=\"[^\"]*\" font-style=\"[^\"]*\"\\s*>"
      "<path fill-rule=\"([a-z]+)\" d=\"([^\"]*)\"/></g>"));
  QString out;
  out.reserve(svg.size() / 4);
  qsizetype last = 0;
  for (auto it = glyph.globalMatch(svg); it.hasNext();) {
    const QRegularExpressionMatch match = it.next();
    out += QStringView(svg).mid(last, match.capturedStart() - last);
    // The fill rule depends on the platform's font engine (FreeType: evenodd).
    const QString rule = match.captured(3);
    const QString outline = match.captured(4);
    const QString key = rule + QLatin1Char(' ') + outline;
    int id = table.ids.value(key, -1);
    if (id < 0) {
      id = int(table.ids.size());
      table.ids.insert(key, id);
      table.defs += QStringLiteral("<path id=\"vg%1\" fill-rule=\"%2\" d=\"%3\"/>").arg(id).arg(rule, outline);
    }
    out += QStringLiteral("<use href=\"#vg%1\" fill=\"%2\" transform=\"%3\"/>")
               .arg(id)
               .arg(match.captured(1), match.captured(2));
    last = match.capturedEnd();
  }
  out += QStringView(svg).mid(last);
  return out;
}

// A formula as inline SVG sized in em, so it follows the text around it (a
// heading's formula is a heading's size) and sits on the text's baseline.
// Empty when it cannot be drawn.
QString mathSvg(const QString& tex, bool display) {
  const qreal bodyPx = theme::bodyFont(16).pixelSize();
  // The reading view's formula size (DocumentView mathPixelSize).
  const qreal size = qRound(qMax<qreal>(8, bodyPx) * 1.1 * 4) / 4.0;
  const math_render::Metrics metrics = math_render::measure(tex, display, size);
  if (!metrics.ok) return {};
  const qreal width = qMax<qreal>(1, math_render::fullWidth(metrics));
  const qreal height = qMax<qreal>(1, metrics.ascent + metrics.depth);
  QBuffer buffer;
  buffer.open(QIODevice::WriteOnly);
  QSvgGenerator generator;
  generator.setOutputDevice(&buffer);
  generator.setSize(QSize(qCeil(width), qCeil(height)));
  generator.setViewBox(QRectF(0, 0, width, height));
  generator.setTitle(tex);
  {
    QPainter painter(&generator);
    painter.setRenderHint(QPainter::Antialiasing, true);
    math_render::paint(&painter, QPointF(0, metrics.ascent), tex, display, size, theme::text());
  }
  QString svg = QString::fromUtf8(buffer.data());
  // The text colour as currentColor (both fills and stroked lines such as
  // \boxed / \cancel), so a formula prints in the colour of the text around it
  // (dark on paper from a dark page). \color{} stays.
  const QString textColor = theme::text().name();
  svg.replace(QStringLiteral("fill=\"%1\"").arg(textColor), QStringLiteral("fill=\"currentColor\""));
  svg.replace(QStringLiteral("stroke=\"%1\"").arg(textColor), QStringLiteral("stroke=\"currentColor\""));
  const qsizetype open = svg.indexOf(QStringLiteral("<svg"));
  if (open < 0) return {};
  svg.remove(0, open);
  const qsizetype tagEnd = svg.indexOf(QLatin1Char('>'));
  if (tagEnd < 0) return {};
  // The generator's own size attributes are in millimetres: size it in em.
  QString tag = svg.left(tagEnd);
  static const QRegularExpression sizes(QStringLiteral("\\s(width|height)=\"[^\"]*\""));
  tag.remove(sizes);
  tag += QStringLiteral(" class=\"math\" role=\"img\" aria-label=\"%1\" width=\"%2\" height=\"%3\" style=\"vertical-align: %4\"")
             .arg(escaped(tex), em(width / bodyPx), em(height / bodyPx), em(-metrics.depth / bodyPx));
  return compactSvg(tag + svg.mid(tagEnd));
}

// A link the PDF may carry: http, https, mailto or a "#" heading in the file.
// The HTML export's rule (md/src/html.rs safe_link) without relative paths,
// which a PDF cannot follow: no javascript:, file: or other schemes.
bool pdfLinkAllowed(const QString& href) {
  QString cleaned;
  cleaned.reserve(href.size());
  bool leading = true;
  for (const QChar ch : href) {
    if (leading && ch.unicode() <= 0x20) continue;
    leading = false;
    if (ch != QLatin1Char('\t') && ch != QLatin1Char('\n') && ch != QLatin1Char('\r')) cleaned += ch;
  }
  if (cleaned.startsWith(QLatin1Char('#'))) return true;
  static const QRegularExpression scheme(QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*):"));
  const QRegularExpressionMatch match = scheme.match(cleaned);
  if (!match.hasMatch()) return false;
  const QString name = match.captured(1).toLower();
  return name == QStringLiteral("http") || name == QStringLiteral("https") || name == QStringLiteral("mailto");
}

bool isRemoteOrInline(const QString& src) {
  const QString trimmed = src.trimmed();
  // Protocol-relative URL (e.g. //cdn.example.com/a.png), but not ///path or Windows UNC \\host.
  if (trimmed.startsWith(QStringLiteral("//")) && !trimmed.startsWith(QStringLiteral("///"))) return true;
  static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
  // "C:/x.png" is a Windows path, not a scheme.
  return scheme.match(trimmed).hasMatch() &&
         !QRegularExpression(QStringLiteral("^[A-Za-z]:[\\\\/]")).match(trimmed).hasMatch();
}

// Strips Windows extended-length path prefixes (`\\?\` / `\\?\UNC\`) returned by
// Rust's fs::canonicalize so QDir::relativeFilePath sees the same drive root.
QString stripExtendedPathPrefix(QString path) {
  path = QDir::fromNativeSeparators(path);
  if (path.startsWith(QStringLiteral("//?/UNC/"), Qt::CaseInsensitive))
    path = QStringLiteral("//") + path.mid(8);
  else if (path.startsWith(QStringLiteral("//?/")))
    path = path.mid(4);
  return path;
}

// The MIME type of an embedded image as browsers know it.
QString imageMime(QString mime) {
  mime = mime.trimmed().toLower();
  if (!mime.startsWith(QStringLiteral("image/"))) return mime;
  const QString kind = mime.mid(6);
  if (kind == QStringLiteral("svg") || kind == QStringLiteral("svgz")) return QStringLiteral("image/svg+xml");
  if (kind == QStringLiteral("jpg") || kind == QStringLiteral("pjpeg")) return QStringLiteral("image/jpeg");
  if (kind == QStringLiteral("ico")) return QStringLiteral("image/x-icon");
  if (kind == QStringLiteral("tif")) return QStringLiteral("image/tiff");
  return mime;
}

// A source left out (unsafe, or a file that could not be read) is no src at
// all rather than src="", which browsers resolve to the page itself.
QString imageHtml(const QString& src, const QString& alt, const QString& title) {
  QString out = QStringLiteral("<img");
  if (!src.isEmpty()) out += QStringLiteral(" src=\"%1\"").arg(escaped(src));
  out += QStringLiteral(" alt=\"%1\"").arg(escaped(alt));
  if (!title.isEmpty()) out += QStringLiteral(" title=\"%1\"").arg(escaped(title));
  return out + QStringLiteral(" />");
}

// Why the export may not write `target` (empty when it may): it must carry
// the format's extension, and it must not be the open document itself, which
// the export would replace.
QString targetRefusal(Format format, const QString& documentPath, const QString& target) {
  const QString suffix = QFileInfo(target).suffix().toLower();
  const bool valid = format == Format::Pdf ? suffix == QStringLiteral("pdf")
      : format == Format::Png              ? suffix == QStringLiteral("png")
                                           : (suffix == QStringLiteral("html") || suffix == QStringLiteral("htm"));
  if (!valid) {
    const QString expected = format == Format::Pdf ? QStringLiteral(".pdf")
        : format == Format::Png                    ? QStringLiteral(".png")
                                                   : QStringLiteral(".html / .htm");
    return ui::tr("导出的文件扩展名必须是 %1。").arg(expected);
  }
  const QString source = QFileInfo(documentPath).canonicalFilePath();
  const QString existing = QFileInfo(target).canonicalFilePath();
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
  const Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
  const Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
  if (!source.isEmpty() && source.compare(existing, sensitivity) == 0)
    return ui::tr("不能覆盖当前文档，请更换文件名。");
  return {};
}

}  // namespace

QString targetRefusalFor(Format format, const QString& documentPath, const QString& target) {
  return targetRefusal(format, documentPath, target);
}

namespace {

QVector<QPair<qsizetype, qsizetype>> slicePlanBlocks(const QJsonArray& blocks) {
  QVector<QPair<qsizetype, qsizetype>> chunks;
  qsizetype from = 0, chars = 0;
  for (qsizetype index = 0; index < blocks.size(); ++index) {
    chars += blocks.at(index).toObject().value(QStringLiteral("source")).toString().size();
    if (chars >= kChunkSourceChars || index + 1 - from >= kChunkBlocks || index + 1 == blocks.size()) {
      chunks.append({from, index + 1});
      from = index + 1;
      chars = 0;
    }
  }
  return chunks;
}

}  // namespace

QString defaultTarget(const QString& documentPath, Format format) {
  const QFileInfo info(documentPath);
  const QString ext = format == Format::Pdf ? QStringLiteral(".pdf")
      : format == Format::Png               ? QStringLiteral(".png")
                                            : QStringLiteral(".html");
  const QString name = (info.completeBaseName().isEmpty() ? QStringLiteral("document") : info.completeBaseName()) + ext;
  return info.dir().filePath(name);
}

// ---------------------------------------------------------------- Job

struct Job::Target {
  QSaveFile file;
};

struct Job::Html {
  QFutureWatcher<QJsonObject>* parse = nullptr;
  bool parsed = false;
  QJsonArray parts;
  QString title;
  qsizetype next = 0;
  QString body;
  QString targetDir;
  QString documentDir;
  bool dark = false;
  GlyphTable glyphs;
  QHash<QString, QString> formulas;  // the same formula drawn once
};

struct Job::Pdf {
  QFutureWatcher<QJsonObject>* parse = nullptr;
  bool parsed = false;
  QJsonArray blocks;
  QVector<QPair<qsizetype, qsizetype>> chunks;  // [from, to) block indexes
  int nextChunk = 0;
  QBuffer buffer;
  std::unique_ptr<QPdfWriter> writer;
  std::unique_ptr<QPainter> painter;
  QPageLayout layout;
  qreal width = 0;   // page content box, device pixels (96 dpi)
  qreal height = 0;
  int page = 0;
  int pages = 0;   // once written
  qreal used = 0;  // of the current page
  // The outline's anchors by plan segment, handed out in order.
  QHash<int, QVector<DocumentView::ExportAnchor>> anchors;
  QHash<int, int> anchorsUsed;
  // Heading text / slug -> first matching outline anchor id, for `[[#heading]]` wiki links.
  QHash<QString, QString> headingIds;
  QVector<Bookmark> bookmarks;
};

struct Job::Png {
  struct Band {
    qreal y = 0;
    QImage image;
  };
  QFutureWatcher<QJsonObject>* parse = nullptr;
  bool parsed = false;
  bool dark = false;
  QJsonArray blocks;
  QVector<QPair<qsizetype, qsizetype>> chunks;
  int nextChunk = 0;
  qreal pageWidth = 0;
  qreal padX = 0;
  qreal contentWidth = 0;
  qreal totalHeight = 0;
  QVector<Band> bands;
  QImage direct;  // single-chunk fast path: painted straight into the final image
};

Job::Job(Format format, const QString& markdown, const QString& documentPath, const QString& target,
         const Options& options, QObject* parent)
    : QObject(parent),
      format_(format),
      markdown_(markdown),
      documentPath_(documentPath),
      target_(target),
      options_(options) {
  imageDeadline_.setSingleShot(true);
  connect(&imageDeadline_, &QTimer::timeout, this, [this] {
    imageBudgetExpired_ = true;
    if (waitingFor_.isEmpty()) return;
    waitingFor_.clear();
    schedule();
  });
  connect(&remote_images::Store::instance(), &remote_images::Store::settled, this, [this](const QString& url) {
    if (waitingFor_.remove(url) && waitingFor_.isEmpty()) schedule();
  });
}

// Retry the same slice once its images have settled. Share one five-second
// budget across the entire export, even for many slow or unavailable hosts.
bool Job::waitForImages(const QSet<QString>& pending) {
  if (pending.isEmpty() || imageBudgetExpired_) return false;
  if (!imageDeadline_.isActive()) imageDeadline_.start(5000);
  waitingFor_ = pending;
  return true;
}

Job::~Job() {
  cancel();
  // Wait for any in-flight Rust FFI parse worker before QObject destroys the watcher.
  if (pdf_ && pdf_->parse && pdf_->parse->isRunning()) pdf_->parse->waitForFinished();
  if (html_ && html_->parse && html_->parse->isRunning()) html_->parse->waitForFinished();
  if (png_ && png_->parse && png_->parse->isRunning()) png_->parse->waitForFinished();
}

int Job::pageCount() const {
  if (!pdf_) return 0;
  return pdf_->writer ? pdf_->page + 1 : pdf_->pages;
}

void Job::setPercent(int percent) {
  percent = qBound(0, percent, 100);
  if (percent == percent_) return;
  percent_ = percent;
  emit progressChanged(percent_);
}

bool Job::openTarget() {
  file_ = std::make_unique<Target>();
  file_->file.setFileName(target_);
  if (file_->file.open(QIODevice::WriteOnly)) return true;
  // Reported from the event loop, never from inside start(): the caller
  // connects to finished() after it has the job.
  const QString message =
      ui::tr("无法写入“%1”：%2").arg(QDir::toNativeSeparators(target_), file_->file.errorString());
  file_.reset();
  QTimer::singleShot(0, this, [this, message] { fail(message); });
  return false;
}

bool Job::commitTarget(const QByteArray& bytes) {
  if (!file_) return false;
  QSaveFile& file = file_->file;
  if (file.write(bytes) != bytes.size() || !file.commit()) {
    const QString reason = file.errorString();
    file_.reset();
    fail(ui::tr("导出失败，没有生成文件：%1").arg(reason));
    return false;
  }
  file_.reset();
  return true;
}

void Job::start() {
  if (running_) return;
  skippedImages_ = 0;
  imageDeadline_.stop();
  imageBudgetExpired_ = false;
  waitingFor_.clear();
  running_ = true;
  setPercent(0);
  const QString refusal = targetRefusal(format_, documentPath_, target_);
  if (!refusal.isEmpty()) {
    // From the event loop, as openTarget() reports.
    QTimer::singleShot(0, this, [this, refusal] { fail(refusal); });
    return;
  }
  if (!openTarget()) return;
  // Both engines leave out a YAML header by one rule (md/src/parse.rs
  // yaml_header_end_line): the HTML export itself, the PDF by its plan's
  // frontMatter flag.
  const QString markdown = markdown_;
  auto* watcher = new QFutureWatcher<QJsonObject>(this);
  connect(watcher, &QFutureWatcherBase::finished, this, [this] { schedule(); });
  if (format_ == Format::Html) {
    html_ = std::make_unique<Html>();
    html_->dark = theme::isDark();
    html_->parse = watcher;
    watcher->setFuture(QtConcurrent::run([markdown] { return bridge::exportHtml(markdown); }));
  } else if (format_ == Format::Pdf) {
    pdf_ = std::make_unique<Pdf>();
    pdf_->parse = watcher;
    watcher->setFuture(QtConcurrent::run([markdown] { return bridge::exportPlan(markdown); }));
  } else {
    png_ = std::make_unique<Png>();
    png_->dark = theme::isDark();
    png_->parse = watcher;
    watcher->setFuture(QtConcurrent::run([markdown] { return bridge::exportPlan(markdown); }));
  }
}

void Job::cancel() {
  running_ = false;
  imageDeadline_.stop();
  waitingFor_.clear();
  if (pdf_ && pdf_->painter && pdf_->painter->isActive()) pdf_->painter->end();
  if (pdf_ && pdf_->parse) pdf_->parse->disconnect(this);
  if (html_ && html_->parse) html_->parse->disconnect(this);
  if (png_ && png_->parse) png_->parse->disconnect(this);
  // An uncommitted QSaveFile removes its temporary file.
  file_.reset();
}

void Job::schedule() {
  if (!running_ || scheduled_) return;
  scheduled_ = true;
  QTimer::singleShot(0, this, [this] {
    scheduled_ = false;
    step();
  });
}

void Job::step() {
  if (!running_) return;
  const bool more = format_ == Format::Html ? stepHtml() : format_ == Format::Pdf ? stepPdf() : stepPng();
  if (more && running_) schedule();
}

void Job::fail(const QString& message) {
  if (!running_) return;
  cancel();
  emit finished(false, message);
}

void Job::succeed() {
  running_ = false;
  setPercent(100);
  emit finished(true, QString());
}

// ---------------------------------------------------------------- HTML

bool Job::stepHtml() {
  Html& h = *html_;
  if (!h.parsed) {
    if (!h.parse->isFinished()) return false;  // the watcher schedules the next step
    const QJsonObject reply = h.parse->future().takeResult();
    h.parse->deleteLater();
    h.parse = nullptr;
    h.parsed = true;
    if (!reply.value(QStringLiteral("ok")).toBool()) {
      fail(reply.value(QStringLiteral("message")).toString(ui::tr("导出失败。")));
      return false;
    }
    h.parts = reply.value(QStringLiteral("parts")).toArray();
    h.title = reply.value(QStringLiteral("title")).toString();
    skippedImages_ = reply.value(QStringLiteral("blockedImages")).toInt();
    if (h.title.trimmed().isEmpty()) h.title = QFileInfo(documentPath_).completeBaseName();
    h.targetDir = QFileInfo(target_).absolutePath();
    h.documentDir = QFileInfo(documentPath_).absolutePath();
    h.body.reserve(markdown_.size() * 2);
    setPercent(5);
    return true;
  }

  // Keep the theme consistent across slices even if the user flips theme mid-export.
  theme::ThemeScope themeSnapshot(h.dark);
  QElapsedTimer clock;
  clock.start();
  while (h.next < h.parts.size() && clock.elapsed() < kStepMilliseconds) {
    const QJsonObject part = h.parts.at(h.next++).toObject();
    if (part.contains(QStringLiteral("html"))) {
      h.body += part.value(QStringLiteral("html")).toString();
    } else if (part.contains(QStringLiteral("code"))) {
      const QString language = part.value(QStringLiteral("language")).toString();
      h.body += QStringLiteral("<pre><code");
      if (!language.isEmpty()) h.body += QStringLiteral(" class=\"language-%1\"").arg(escaped(language));
      h.body += QLatin1Char('>') +
                highlightedCode(part.value(QStringLiteral("code")).toString(), language, options_.printLight) +
                QStringLiteral("</code></pre>");
    } else if (part.contains(QStringLiteral("math"))) {
      const QString tex = part.value(QStringLiteral("math")).toString();
      const bool display = part.value(QStringLiteral("display")).toBool();
      const QString key = (display ? QLatin1Char('D') : QLatin1Char('I')) + tex;
      auto cached = h.formulas.constFind(key);
      if (cached == h.formulas.constEnd()) {
        const QString drawn = mathSvg(tex, display);
        cached = h.formulas.insert(key, drawn.isEmpty() ? drawn : shareGlyphs(drawn, h.glyphs));
      }
      const QString svg = cached.value();
      const QString fence = display ? QStringLiteral("$$") : QStringLiteral("$");
      // A formula that cannot be drawn stays as it was written.
      h.body += svg.isEmpty()
          ? QStringLiteral("<span class=\"math-source\">%1</span>").arg(escaped(fence + tex + fence))
          : QStringLiteral("<span class=\"%1\">%2</span>")
                .arg(display ? QStringLiteral("math-display") : QStringLiteral("math-inline"), svg);
    } else if (part.contains(QStringLiteral("image")) || part.contains(QStringLiteral("srcset"))) {
      const auto imageUrl = [this, &h](const QString& src) {
        if (src.isEmpty() || isRemoteOrInline(src) || src.trimmed().startsWith(QLatin1Char('#'))) return src;
        QString written = src;
        if (options_.embedImages) {
          const bridge::ImageReadResult image = bridge::readImage(documentPath_, src);
          if (image.ok() && image.size > 0) {
            QString mime = image.status.value(QStringLiteral("mime")).toString();
            if (mime.isEmpty()) {
              QBuffer probe;
              probe.setData(image.rawView());
              probe.open(QIODevice::ReadOnly);
              const QByteArray format = QImageReader::imageFormat(&probe);
              mime = format.isEmpty() ? QStringLiteral("application/octet-stream")
                                      : QStringLiteral("image/") + QString::fromLatin1(format);
            }
            written = QStringLiteral("data:%1;base64,").arg(imageMime(mime)) +
                      QString::fromLatin1(image.rawView().toBase64());
          } else {
            ++skippedImages_;  // missing, unreadable, or a source the app does not open
            written.clear();
          }
        } else {
          // Validate local path containment before writing or rewriting a relative link.
          const QJsonObject resolved = bridge::resolveImage(documentPath_, src);
          const bool ok = resolved.value(QStringLiteral("ok")).toBool();
          // IMAGE_NOT_FOUND is returned only after path containment passes:
          // a missing relative image in linked mode is not read or skipped.
          const bool missingButContained =
              !ok && resolved.value(QStringLiteral("code")).toString() == QStringLiteral("IMAGE_NOT_FOUND");
          if (!ok && !missingButContained) {
            ++skippedImages_;
            written.clear();
          } else {
            const QString targetDir = QDir::cleanPath(stripExtendedPathPrefix(h.targetDir));
            const QString documentDir = QDir::cleanPath(stripExtendedPathPrefix(h.documentDir));
            if (targetDir != documentDir) {
              const QString absolute = ok
                  ? stripExtendedPathPrefix(resolved.value(QStringLiteral("path")).toString())
                  : QDir(documentDir).absoluteFilePath(QUrl::fromPercentEncoding(src.toUtf8()));
              const QString relative = QDir::fromNativeSeparators(QDir(targetDir).relativeFilePath(absolute));
              static const QRegularExpression driveAbsolute(QStringLiteral("^[A-Za-z]:/"));
              if (QFileInfo(relative).isAbsolute() || driveAbsolute.match(relative).hasMatch()) {
                // Different drive/root: cannot express as a portable relative path.
                ++skippedImages_;
                written.clear();
              } else {
                written = QString::fromUtf8(QUrl::toPercentEncoding(relative, "/"));
              }
            }
          }
        }
        return written;
      };
      if (part.contains(QStringLiteral("srcset"))) {
        QStringList candidates;
        for (const auto& entry : part.value(QStringLiteral("srcset")).toArray()) {
          const auto pair = entry.toArray();
          const QString url = imageUrl(pair.at(0).toString());
          if (url.isEmpty()) continue;
          const QString descriptor = pair.at(1).toString();
          candidates.append(descriptor.isEmpty() ? url : url + QLatin1Char(' ') + descriptor);
        }
        if (!candidates.isEmpty())
          h.body += QStringLiteral(" srcset=\"%1\"").arg(escaped(candidates.join(QStringLiteral(", "))));
        continue;
      }
      const QString written = imageUrl(part.value(QStringLiteral("image")).toString());
      if (part.value(QStringLiteral("attribute")).toBool()) {
        if (!written.isEmpty()) h.body += QStringLiteral(" src=\"%1\"").arg(escaped(written));
      } else {
        h.body += imageHtml(written, part.value(QStringLiteral("alt")).toString(),
                           part.value(QStringLiteral("title")).toString());
      }
    }
  }
  setPercent(5 + int(90.0 * h.next / qMax<qsizetype>(1, h.parts.size())));
  if (h.next < h.parts.size()) return true;

  QString page;
  page.reserve(h.body.size() + 8192);
  page += QStringLiteral("<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n");
  // Nothing in the file runs or is fetched but images: the body is cleaned
  // already (md/src/html.rs), and this holds should anything slip through.
  page += QStringLiteral(
      "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; img-src 'self' data: https: http: file:;"
      " style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'\">\n");
  page += QStringLiteral("<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n");
  page += QStringLiteral("<meta name=\"generator\" content=\"Vellora\">\n");
  page += QStringLiteral("<title>%1</title>\n<style>\n").arg(escaped(h.title));
  page += printStyleSheet(options_.printLight);
  page += QStringLiteral("</style>\n</head>\n<body>\n<main>\n");
  page += h.body;
  if (!page.endsWith(QLatin1Char('\n'))) page += QLatin1Char('\n');
  page += QStringLiteral("</main>\n");
  if (!h.glyphs.defs.isEmpty()) {
    page += QStringLiteral(
                "<svg class=\"math-glyphs\" width=\"0\" height=\"0\" style=\"position: absolute\" aria-hidden=\"true\">"
                "<defs>%1</defs></svg>\n")
                .arg(h.glyphs.defs);
  }
  page += QStringLiteral("</body>\n</html>\n");
  h.body.clear();
  if (commitTarget(page.toUtf8())) succeed();
  return false;
}

// ---------------------------------------------------------------- PDF

namespace {

// Where to end a page that may run from `from` to `limit`: not inside any
// span that fits on a page. `spans` is sorted by top. When `allowBreakAtFrom`
// is true (continuing on a partially filled page), a span starting at `from`
// that overflows the remaining space may push the whole span to the next page.
qreal pageEnd(const QVector<QPair<qreal, qreal>>& spans, qreal from, qreal limit, qreal pageHeight,
              bool allowBreakAtFrom = false) {
  qreal end = limit;
  const qreal lower = allowBreakAtFrom ? (from - 0.01) : (from + 0.5);
  for (bool moved = true; moved;) {
    moved = false;
    auto it = std::lower_bound(spans.cbegin(), spans.cend(), QPair<qreal, qreal>(lower, -1e300));
    for (; it != spans.cend() && it->first < end; ++it) {
      if (it->second > end + 0.01 && it->second - it->first <= pageHeight) {
        end = it->first;
        moved = true;
        break;
      }
    }
  }
  return end;
}

}  // namespace

bool Job::stepPdf() {
  Pdf& p = *pdf_;
  if (!p.parsed) {
    if (!p.parse->isFinished()) return false;
    const QJsonObject reply = p.parse->future().takeResult();
    p.parse->deleteLater();
    p.parse = nullptr;
    p.parsed = true;
    if (!reply.value(QStringLiteral("ok")).toBool()) {
      fail(reply.value(QStringLiteral("message")).toString(ui::tr("导出失败。")));
      return false;
    }
    const QJsonObject plan = reply.value(QStringLiteral("plan")).toObject();
    p.blocks = plan.value(QStringLiteral("blocks")).toArray();
    // The YAML header is the plan's first segment.
    if (reply.value(QStringLiteral("frontMatter")).toBool()) {
      while (!p.blocks.isEmpty() && p.blocks.first().toObject().value(QStringLiteral("segment")).toInt(-1) == 0)
        p.blocks.removeFirst();
    }
    for (const QJsonValue& value : plan.value(QStringLiteral("outline")).toArray()) {
      const QJsonObject heading = value.toObject();
      const QString id = heading.value(QStringLiteral("id")).toString();
      const QString text = heading.value(QStringLiteral("text")).toString();
      p.anchors[heading.value(QStringLiteral("segment")).toInt(-1)].append({id, text});
      if (!id.isEmpty()) {
        const auto record = [&](const QString& key) {
          if (!key.isEmpty() && !p.headingIds.contains(key)) p.headingIds.insert(key, id);
        };
        record(text.trimmed().toCaseFolded());
        record(QStringLiteral("heading-") + WikiIndex::headingSlug(text));
        record(id.toCaseFolded());
      }
    }
    p.chunks = slicePlanBlocks(p.blocks);

    p.layout = QPageLayout(QPageSize(options_.paper == Paper::Letter ? QPageSize::Letter : QPageSize::A4),
                           QPageLayout::Portrait,
                           QMarginsF(options_.marginMillimeters, options_.marginMillimeters,
                                     options_.marginMillimeters, options_.marginMillimeters),
                           QPageLayout::Millimeter);
    p.layout.setMode(QPageLayout::StandardMode);
    p.buffer.open(QIODevice::WriteOnly);
    p.writer = std::make_unique<QPdfWriter>(&p.buffer);
    p.writer->setResolution(96);
    p.writer->setPageLayout(p.layout);
    p.writer->setCreator(QStringLiteral("Vellora"));
    p.writer->setTitle(QFileInfo(documentPath_).completeBaseName());
    p.painter = std::make_unique<QPainter>();
    if (!p.painter->begin(p.writer.get())) {
      fail(ui::tr("导出失败。"));
      return false;
    }
    p.width = p.writer->width();
    p.height = p.writer->height();
    setPercent(5);
    return true;
  }

  QElapsedTimer clock;
  clock.start();
  while (p.nextChunk < p.chunks.size() && clock.elapsed() < kStepMilliseconds) {
    const auto [from, to] = p.chunks.at(p.nextChunk++);
    QJsonArray slice;
    for (qsizetype index = from; index < to; ++index) slice.append(p.blocks.at(index));
    // Laid out and painted in the light theme, as on paper.
    theme::LightScope light;
    DocumentView view;
    view.setAttribute(Qt::WA_DontShowOnScreen, true);
    view.setExportWidth(p.width);
    view.setPlan(QJsonObject{{QStringLiteral("blocks"), slice}}, documentPath_);
    if (waitForImages(view.pendingRemoteImages())) {
      --p.nextChunk;
      return false;
    }
    skippedImages_ += view.unavailableRemoteImages();
    const QVector<DocumentView::ExportHeading> headings =
        view.prepareExport(
            [&p](int segment) {
              const QVector<DocumentView::ExportAnchor> list = p.anchors.value(segment);
              int& used = p.anchorsUsed[segment];
              return used < list.size() ? list.at(used++) : DocumentView::ExportAnchor{};
            },
            pdfLinkAllowed,
            [&p](const QString& target) -> QString {
              if (target.isEmpty()) return {};
              const QString folded = target.toCaseFolded();
              if (const auto it = p.headingIds.constFind(folded); it != p.headingIds.constEnd()) return *it;
              const QString slug = QStringLiteral("heading-") + WikiIndex::headingSlug(target);
              if (const auto it = p.headingIds.constFind(slug); it != p.headingIds.constEnd()) return *it;
              return {};
            });
    const QVector<QPair<qreal, qreal>> spans = view.exportKeepTogether();
    const QVector<DocumentView::ExportTable> tables = view.exportTables();
    const qreal total = view.exportHeight();
    // The space a block would have above it had the slices been one document.
    if (total > 0.5 && p.used > 0) p.used += 16;
    int heading = 0;
    for (qreal y = 0; y < total - 0.5;) {
      // A page that continues a table starts with the table's header row.
      bool headerOnly = false;
      if (p.used == 0) {
        for (const DocumentView::ExportTable& table : tables) {
          const qreal header = table.headerBottom - table.top;
          if (y > table.headerBottom + 0.5 && y < table.bottom - 0.5 && header > 0 && header < p.height / 3) {
            p.painter->save();
            p.painter->translate(0, -table.top);
            view.paintExport(p.painter.get(), QRectF(0, table.top, p.width, header));
            p.painter->restore();
            p.used = header;
            headerOnly = true;
            break;
          }
        }
      }
      const qreal space = p.height - p.used;
      qreal end = y + space >= total ? total : pageEnd(spans, y, y + space, p.height, p.used > 0 && !headerOnly);
      if (end <= y + 0.5) {
        if (p.used > 0 && !headerOnly) {
          p.writer->newPage();
          ++p.page;
          p.used = 0;
          continue;
        }
        end = qMin(total, y + space);  // taller than a page: cut it
      }
      p.painter->save();
      p.painter->translate(0, p.used - y);
      view.paintExport(p.painter.get(), QRectF(0, y, p.width, end - y));
      p.painter->restore();
      const QRectF paint = p.layout.paintRect(QPageLayout::Point);
      const qreal pageHeight = p.layout.fullRect(QPageLayout::Point).height();
      for (; heading < headings.size() && headings.at(heading).y < end; ++heading) {
        const auto& h = headings.at(heading);
        const qreal onPage = p.used + qMax<qreal>(0, h.y - y);
        p.bookmarks.append({h.level, h.text, p.page, pageHeight - (paint.top() + onPage * 72.0 / 96.0)});
      }
      p.used += end - y;
      y = end;
      if (y < total - 0.5) {
        p.writer->newPage();
        ++p.page;
        p.used = 0;
      }
    }
  }
  setPercent(5 + int(90.0 * p.nextChunk / qMax<qsizetype>(1, p.chunks.size())));
  if (p.nextChunk < p.chunks.size()) return true;

  p.painter->end();
  p.pages = p.page + 1;
  p.writer.reset();
  p.buffer.close();
  const QByteArray pdf = withUnifiedIdeographs(withBookmarks(p.buffer.data(), p.bookmarks));
  p.buffer.setData(QByteArray());
  if (commitTarget(pdf)) succeed();
  return false;
}

// ---------------------------------------------------------------- PNG

bool Job::stepPng() {
  Png& p = *png_;
  if (!p.parsed) {
    if (!p.parse->isFinished()) return false;
    const QJsonObject reply = p.parse->future().takeResult();
    p.parse->deleteLater();
    p.parse = nullptr;
    p.parsed = true;
    if (!reply.value(QStringLiteral("ok")).toBool()) {
      fail(reply.value(QStringLiteral("message")).toString(ui::tr("导出失败。")));
      return false;
    }
    const QJsonObject plan = reply.value(QStringLiteral("plan")).toObject();
    p.blocks = plan.value(QStringLiteral("blocks")).toArray();
    if (reply.value(QStringLiteral("frontMatter")).toBool()) {
      while (!p.blocks.isEmpty() && p.blocks.first().toObject().value(QStringLiteral("segment")).toInt(-1) == 0)
        p.blocks.removeFirst();
    }
    p.chunks = slicePlanBlocks(p.blocks);
    p.padX = theme::documentPaddingInline();
    p.pageWidth = theme::documentMaxWidth();
    p.contentWidth = qMax<qreal>(160, p.pageWidth - p.padX * 2);
    setPercent(5);
    return true;
  }

  theme::ThemeScope themeSnapshot(p.dark);
  const QColor background = theme::surface();
  const qreal pngScale = qBound<qreal>(1.0, options_.pngScale, 3.0);
  const int physW = qCeil(p.pageWidth * pngScale);
  QElapsedTimer clock;
  clock.start();
  while (p.nextChunk < p.chunks.size() && clock.elapsed() < kStepMilliseconds) {
    const auto [from, to] = p.chunks.at(p.nextChunk++);
    QJsonArray slice;
    for (qsizetype index = from; index < to; ++index) slice.append(p.blocks.at(index));
    DocumentView view;
    view.setAttribute(Qt::WA_DontShowOnScreen, true);
    view.setExportWidth(p.contentWidth);
    view.setPlan(QJsonObject{{QStringLiteral("blocks"), slice}}, documentPath_);
    if (waitForImages(view.pendingRemoteImages())) {
      --p.nextChunk;
      return false;
    }
    skippedImages_ += view.unavailableRemoteImages();
    const qreal sliceHeight = view.exportHeight();
    if (sliceHeight <= 0.5) continue;
    const qreal gap = p.totalHeight > 0 ? 16.0 : 0.0;
    const qreal nextTotal = p.totalHeight + gap + sliceHeight;
    const int neededPhysH = qCeil((kPngPadTop + nextTotal + kPngPadBottom) * pngScale);
    if (neededPhysH > kMaxPngHeight) {
      fail(ui::tr("文档过长，超出单张 PNG 上限，请改用 PDF 或 HTML。"));
      return false;
    }
    if (p.chunks.size() == 1) {
      p.direct = QImage(physW, neededPhysH, QImage::Format_RGB32);
      if (p.direct.isNull()) {
        fail(ui::tr("导出失败。"));
        return false;
      }
      p.direct.setDevicePixelRatio(pngScale);
      p.direct.fill(background);
      QPainter painter(&p.direct);
      painter.translate(p.padX, kPngPadTop);
      view.paintExport(&painter, QRectF(0, -kPngBleedTop, p.contentWidth, sliceHeight + kPngBleedTop + kPngBleedBottom));
      p.totalHeight = nextTotal;
    } else {
      // Transparent bands, so one slice's bleed never covers its neighbour;
      // the opaque background is the final image's.
      const int bandPhysH = qCeil((sliceHeight + kPngBleedTop + kPngBleedBottom) * pngScale);
      QImage band(physW, bandPhysH, QImage::Format_ARGB32_Premultiplied);
      if (band.isNull()) {
        fail(ui::tr("导出失败。"));
        return false;
      }
      band.setDevicePixelRatio(pngScale);
      band.fill(Qt::transparent);
      {
        QPainter painter(&band);
        painter.translate(p.padX, kPngBleedTop);
        view.paintExport(&painter, QRectF(0, -kPngBleedTop, p.contentWidth, sliceHeight + kPngBleedTop + kPngBleedBottom));
      }
      p.bands.append({p.totalHeight + gap, std::move(band)});
      p.totalHeight = nextTotal;
    }
  }
  setPercent(5 + int(85.0 * p.nextChunk / qMax<qsizetype>(1, p.chunks.size())));
  if (p.nextChunk < p.chunks.size()) return true;

  QImage finalImage = std::move(p.direct);
  if (finalImage.isNull()) {
    const qreal logicalH = kPngPadTop + qMax<qreal>(40.0, p.totalHeight) + kPngPadBottom;
    const int physH = qCeil(logicalH * pngScale);
    if (physH > kMaxPngHeight) {
      fail(ui::tr("文档过长，超出单张 PNG 上限，请改用 PDF 或 HTML。"));
      return false;
    }
    finalImage = QImage(physW, physH, QImage::Format_RGB32);
    if (finalImage.isNull()) {
      fail(ui::tr("导出失败。"));
      return false;
    }
    finalImage.setDevicePixelRatio(pngScale);
    finalImage.fill(background);
    QPainter painter(&finalImage);
    for (const Png::Band& band : p.bands) {
      painter.drawImage(QPointF(0, kPngPadTop + band.y - kPngBleedTop), band.image);
    }
  }
  p.bands.clear();

  QBuffer encoded;
  encoded.open(QIODevice::WriteOnly);
  if (!finalImage.save(&encoded, "PNG")) {
    fail(ui::tr("导出失败。"));
    return false;
  }
  finalImage = QImage();
  if (commitTarget(encoded.data())) succeed();
  return false;
}

// ---------------------------------------------------------------- Bookmarks

namespace {

QByteArray pdfText(const QString& text) {
  QByteArray hex("<FEFF");
  for (const QChar ch : text) hex += QByteArray::number(ch.unicode(), 16).rightJustified(4, '0').toUpper();
  return hex + '>';
}

// Offsets of objects from the classic cross-reference table QPdfWriter writes.
bool readXref(const QByteArray& pdf, qsizetype at, QVector<qint64>& offsets) {
  if (!pdf.mid(at, 4).startsWith("xref")) return false;
  qsizetype line = pdf.indexOf('\n', at) + 1;
  while (line > 0 && line < pdf.size()) {
    const qsizetype end = pdf.indexOf('\n', line);
    if (end < 0) return false;
    const QList<QByteArray> header = pdf.mid(line, end - line).trimmed().split(' ');
    if (header.size() != 2) break;  // "trailer"
    bool ok1 = false, ok2 = false;
    const int first = header.at(0).toInt(&ok1);
    const int count = header.at(1).toInt(&ok2);
    if (!ok1 || !ok2 || first < 0 || count < 0) return false;
    qsizetype entry = end + 1;
    if (entry + qsizetype(count) * 20 > pdf.size()) return false;
    if (offsets.size() < first + count) offsets.resize(first + count);
    for (int i = 0; i < count; ++i, entry += 20) offsets[first + i] = pdf.mid(entry, 10).toLongLong();
    line = entry;
  }
  return true;
}

QByteArray objectBody(const QByteArray& pdf, qint64 offset) {
  const qsizetype open = pdf.indexOf("<<", offset);
  const qsizetype close = pdf.indexOf("\nendobj", offset);
  if (open < 0 || close < 0 || close < open) return {};
  return pdf.mid(open, close - open);
}

// Chinese fonts such as DengXian and Microsoft YaHei draw a Kangxi radical
// (U+2F42 ⽂) and its ideograph (U+6587 文) with the same glyph. Qt's PDF
// engine maps each glyph back to the lowest code point that uses it, so text
// copied from or searched in the PDF would get the radicals. The ideograph is
// what the document holds: its compatibility decomposition.
//
// Fonts that ligate (Noto Sans and DejaVu on Linux) draw "fi", "ff", "ffi"
// ... as one glyph, which the engine maps to U+FB00-FB06: copied text would
// read "\uFB01le" and a search for "file" would miss it. Those map back to
// their letters (several code points for one glyph, as ToUnicode allows).
bool isLatinLigature(uint code) { return code >= 0xFB00 && code <= 0xFB06; }

QByteArray unifiedUnicode(const QByteArray& hex) {
  bool ok = false;
  const uint code = hex.toUInt(&ok, 16);
  if (ok && hex.size() == 4 && isLatinLigature(code)) {
    QByteArray letters;
    for (const QChar ch : QString(QChar(char16_t(code))).normalized(QString::NormalizationForm_KC))
      letters += QByteArray::number(ch.unicode(), 16).toUpper().rightJustified(4, '0');
    return letters.isEmpty() ? hex : letters;
  }
  if (!ok || hex.size() != 4 || code < 0x2E80 || code > 0x2FDF) return hex;
  // The CJK Radicals Supplement has no decomposition: the ideographs fonts
  // draw these simplified-form radicals with.
  static const QHash<uint, uint> supplement = {
      {0x2E81, 0x5382}, {0x2E85, 0x4EBB}, {0x2E87, 0x51E0}, {0x2E89, 0x5202}, {0x2E8B, 0x353E},
      {0x2E90, 0x5C22}, {0x2E92, 0x5DF3}, {0x2E93, 0x5E7A}, {0x2E96, 0x5FC4}, {0x2E9B, 0x65E1},
      {0x2E9D, 0x6708}, {0x2EA0, 0x6C11}, {0x2EA1, 0x6C35}, {0x2EA6, 0x4E2C}, {0x2EA8, 0x72AD},
      {0x2EA9, 0x738B}, {0x2EAB, 0x7F52}, {0x2EAC, 0x793A}, {0x2EAD, 0x793B}, {0x2EAF, 0x7CF8},
      {0x2EB0, 0x7E9F}, {0x2EBB, 0x8080}, {0x2EBE, 0x8279}, {0x2EC1, 0x864E}, {0x2EC2, 0x8864},
      {0x2EC3, 0x8980}, {0x2EC4, 0x897F}, {0x2EC5, 0x89C1}, {0x2EC6, 0x89D2}, {0x2EC8, 0x8BA0},
      {0x2EC9, 0x8D1D}, {0x2ECB, 0x8F66}, {0x2ECD, 0x8FB6}, {0x2ECF, 0x961D}, {0x2ED0, 0x9485},
      {0x2ED1, 0x9577}, {0x2ED3, 0x957F}, {0x2ED4, 0x95E8}, {0x2ED6, 0x961D}, {0x2ED7, 0x96E8},
      {0x2ED8, 0x9752}, {0x2ED9, 0x97E6}, {0x2EDA, 0x9875}, {0x2EDB, 0x98CE}, {0x2EDC, 0x98DE},
      {0x2EDD, 0x98DF}, {0x2EDF, 0x98E0}, {0x2EE0, 0x9963}, {0x2EE2, 0x9A6C}, {0x2EE3, 0x9AA8},
      {0x2EE4, 0x9B3C}, {0x2EE5, 0x9C7C}, {0x2EE6, 0x9E1F}, {0x2EE7, 0x5364}, {0x2EE8, 0x9EA6},
      {0x2EE9, 0x9EC4}, {0x2EEC, 0x9F50}, {0x2EEE, 0x9F7F}, {0x2EF0, 0x9F99}};
  uint unified = supplement.value(code, 0);
  if (unified == 0) {
    const QString ideograph = QString(QChar(char16_t(code))).normalized(QString::NormalizationForm_KC);
    if (ideograph.size() == 1 && ideograph.at(0).unicode() >= 0x3400) unified = ideograph.at(0).unicode();
  }
  if (unified == 0) return hex;
  return QByteArray::number(unified, 16).toUpper().rightJustified(4, '0');
}

// The CMap with each destination code point passed through unifiedUnicode.
QByteArray unifiedCMap(const QByteArray& cmap, bool* changed) {
  static const QRegularExpression hexToken(QStringLiteral("<([0-9A-Fa-f]+)>"));
  auto mapAll = [&](const QByteArray& text) {
    QByteArray out;
    qsizetype last = 0;
    const QString source = QString::fromLatin1(text);
    for (auto it = hexToken.globalMatch(source); it.hasNext();) {
      const QRegularExpressionMatch m = it.next();
      out += text.mid(last, m.capturedStart(1) - last);
      const QByteArray hex = m.captured(1).toLatin1();
      const QByteArray mapped = unifiedUnicode(hex);
      if (mapped != hex) *changed = true;
      out += mapped;
      last = m.capturedEnd(1);
    }
    return out + text.mid(last);
  };
  QByteArray out;
  enum { None, Char, Range } section = None;
  for (const QByteArray& line : cmap.split('\n')) {
    const QByteArray t = line.trimmed();
    QByteArray result = line;
    if (t.endsWith("beginbfchar")) section = Char;
    else if (t.endsWith("beginbfrange")) section = Range;
    else if (t == "endbfchar" || t == "endbfrange") section = None;
    else if (section == Char && t.startsWith('<')) {
      const qsizetype split = line.indexOf('>') + 1;  // after the source code
      result = line.left(split) + mapAll(line.mid(split));
    } else if (section == Range && t.startsWith('<')) {
      const qsizetype second = line.indexOf('>', line.indexOf('>') + 1) + 1;  // after <start> <end>
      const QByteArray rest = line.mid(second);
      if (rest.contains('[')) {
        result = line.left(second) + mapAll(rest);
      } else {
        // <start> <end> <first>: consecutive code points; spelled out when
        // any of them is a radical or a ligature.
        QList<QByteArray> parts;
        for (const QByteArray& token : t.simplified().split(' '))
          if (!token.isEmpty()) parts.append(token);
        bool ok1 = false, ok2 = false, ok3 = false;
        const uint from = parts.value(0).mid(1, parts.value(0).size() - 2).toUInt(&ok1, 16);
        const uint to = parts.value(1).mid(1, parts.value(1).size() - 2).toUInt(&ok2, 16);
        const QByteArray firstHex = parts.value(2).mid(1, parts.value(2).size() - 2);
        const uint first = firstHex.toUInt(&ok3, 16);
        const auto touches = [&](uint low, uint high) { return first <= high && first + (to - from) >= low; };
        if (ok1 && ok2 && ok3 && firstHex.size() == 4 && to >= from &&
            (touches(0x2E80, 0x2FDF) || touches(0xFB00, 0xFB06))) {
          QByteArray array = "[";
          for (uint i = 0; i <= to - from; ++i)
            array += '<' + QByteArray::number(first + i, 16).toUpper().rightJustified(4, '0') + "> ";
          array += ']';
          result = line.left(second) + ' ' + mapAll(array);
        }
      }
    }
    out += result + '\n';
  }
  out.chop(1);
  return out;
}

}  // namespace

QByteArray withUnifiedIdeographs(const QByteArray& pdf) {
  const qsizetype startxref = pdf.lastIndexOf("startxref");
  const qsizetype trailerAt = pdf.lastIndexOf("trailer");
  if (startxref < 0 || trailerAt < 0 || trailerAt > startxref) return pdf;
  const qint64 previous = pdf.mid(startxref + 9, 24).trimmed().split('\n').value(0).trimmed().toLongLong();
  const QString trailer = QString::fromLatin1(pdf.mid(trailerAt, startxref - trailerAt));
  static const QRegularExpression toUnicode(QStringLiteral("/ToUnicode (\\d+) 0 R"));
  static const QRegularExpression lengthRe(QStringLiteral("^<<\\s*/Length (\\d+)\\s*>>\\s*stream\\r?\\n"));
  static const QRegularExpression keep(QStringLiteral("/(Size|Root|Info) [^/>]*|/ID \\[[^\\]]*\\]"));
  if (previous <= 0) return pdf;
  QVector<int> seen;
  QByteArray update;
  QVector<QPair<int, qint64>> written;
  const qint64 base = pdf.size() + (pdf.endsWith('\n') ? 0 : 1);
  for (auto it = toUnicode.globalMatch(QString::fromLatin1(pdf)); it.hasNext();) {
    const int id = it.next().captured(1).toInt();
    if (seen.contains(id)) continue;
    seen.append(id);
    const QByteArray header = "\n" + QByteArray::number(id) + " 0 obj";
    qsizetype at = pdf.indexOf(header);
    if (at < 0) continue;
    at += header.size();
    while (at < pdf.size() && (pdf.at(at) == '\n' || pdf.at(at) == '\r' || pdf.at(at) == ' ')) ++at;
    // Only a plain (unfiltered) stream, as QPdfWriter writes its CMaps.
    const QRegularExpressionMatch m = lengthRe.match(QString::fromLatin1(pdf.mid(at, 96)));
    if (!m.hasMatch()) continue;
    const qsizetype length = m.captured(1).toLongLong();
    const QByteArray cmap = pdf.mid(at + m.capturedLength(), length);
    if (cmap.size() != length) continue;
    bool changed = false;
    const QByteArray fixed = unifiedCMap(cmap, &changed);
    if (!changed) continue;
    written.append({id, base + update.size()});
    update += QByteArray::number(id) + " 0 obj\n<<\n/Length " + QByteArray::number(fixed.size()) + "\n>>\nstream\n" +
              fixed + "\nendstream\nendobj\n";
  }
  if (written.isEmpty()) return pdf;
  std::sort(written.begin(), written.end());
  const qint64 xref = base + update.size();
  update += "xref\n0 1\n0000000000 65535 f \n";
  for (const auto& [id, offset] : written)
    update += QByteArray::number(id) + " 1\n" + QByteArray::number(offset).rightJustified(10, '0') + " 00000 n \n";
  update += "trailer\n<<\n";
  for (auto it = keep.globalMatch(trailer); it.hasNext();) update += it.next().captured(0).trimmed().toLatin1() + '\n';
  update += "/Prev " + QByteArray::number(previous) + "\n>>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
  QByteArray out = pdf;
  if (!out.endsWith('\n')) out += '\n';
  return out + update;
}

QByteArray withBookmarks(const QByteArray& pdf, const QVector<Bookmark>& bookmarks) {
  if (bookmarks.isEmpty()) return pdf;
  const qsizetype startxref = pdf.lastIndexOf("startxref");
  const qsizetype trailerAt = pdf.lastIndexOf("trailer");
  if (startxref < 0 || trailerAt < 0) return pdf;
  const qint64 previous = pdf.mid(startxref + 9, 24).trimmed().split('\n').value(0).trimmed().toLongLong();
  const QByteArray trailer = pdf.mid(trailerAt, startxref - trailerAt);
  static const QRegularExpression sizeRe(QStringLiteral("/Size (\\d+)"));
  static const QRegularExpression rootRe(QStringLiteral("/Root (\\d+) 0 R"));
  static const QRegularExpression infoRe(QStringLiteral("/Info (\\d+) 0 R"));
  static const QRegularExpression idRe(QStringLiteral("/ID \\[[^\\]]*\\]"));
  static const QRegularExpression pagesRe(QStringLiteral("/Pages (\\d+) 0 R"));
  static const QRegularExpression refRe(QStringLiteral("(\\d+) 0 R"));
  const QString trailerText = QString::fromLatin1(trailer);
  const auto size = sizeRe.match(trailerText), root = rootRe.match(trailerText);
  if (!size.hasMatch() || !root.hasMatch() || previous <= 0) return pdf;
  QVector<qint64> offsets;
  if (!readXref(pdf, previous, offsets)) return pdf;
  const int rootObject = root.captured(1).toInt();
  if (rootObject <= 0 || rootObject >= offsets.size()) return pdf;
  QByteArray catalog = objectBody(pdf, offsets.at(rootObject));
  const auto pagesMatch = pagesRe.match(QString::fromLatin1(catalog));
  if (catalog.isEmpty() || !pagesMatch.hasMatch() || catalog.contains("/Outlines")) return pdf;
  const int pagesObject = pagesMatch.captured(1).toInt();
  if (pagesObject <= 0 || pagesObject >= offsets.size()) return pdf;
  const QByteArray pagesBody = objectBody(pdf, offsets.at(pagesObject));
  const qsizetype kids = pagesBody.indexOf("/Kids");
  const qsizetype kidsOpen = pagesBody.indexOf('[', kids), kidsClose = pagesBody.indexOf(']', kids);
  if (kids < 0 || kidsOpen < 0 || kidsClose < kidsOpen) return pdf;
  QVector<int> pages;
  auto refs = refRe.globalMatch(QString::fromLatin1(pagesBody.mid(kidsOpen, kidsClose - kidsOpen)));
  while (refs.hasNext()) pages.append(refs.next().captured(1).toInt());
  if (pages.isEmpty()) return pdf;

  // The outline tree: each heading under the last heading of a higher level.
  const int count = bookmarks.size();
  const int first = size.captured(1).toInt();  // the outline root's number
  auto number = [first](int index) { return first + 1 + index; };
  QVector<int> parent(count, -1), next(count, -1), previousSibling(count, -1), firstChild(count, -1),
      lastChild(count, -1), descendants(count, 0);
  QVector<int> stack;
  int rootFirst = -1, rootLast = -1;
  for (int i = 0; i < count; ++i) {
    while (!stack.isEmpty() && bookmarks.at(stack.constLast()).level >= bookmarks.at(i).level) stack.removeLast();
    parent[i] = stack.isEmpty() ? -1 : stack.constLast();
    int& last = parent[i] < 0 ? rootLast : lastChild[parent[i]];
    if (last >= 0) {
      next[last] = i;
      previousSibling[i] = last;
    } else if (parent[i] < 0) {
      rootFirst = i;
    } else {
      firstChild[parent[i]] = i;
    }
    last = i;
    for (int up = parent[i]; up >= 0; up = parent[up]) ++descendants[up];
    stack.append(i);
  }

  QByteArray update;
  QVector<QPair<int, qint64>> written;
  qint64 at = pdf.size();
  if (!pdf.endsWith('\n')) {
    update += '\n';
    ++at;
  }
  auto object = [&](int id, const QByteArray& body) {
    written.append({id, at + update.size()});
    update += QByteArray::number(id) + " 0 obj\n" + body + "\nendobj\n";
  };
  object(first, "<<\n/Type /Outlines\n/First " + QByteArray::number(number(rootFirst)) + " 0 R\n/Last " +
                    QByteArray::number(number(rootLast)) + " 0 R\n/Count " + QByteArray::number(count) + "\n>>");
  for (int i = 0; i < count; ++i) {
    const Bookmark& b = bookmarks.at(i);
    const int page = pages.at(qBound(0, b.page, int(pages.size()) - 1));
    QByteArray body = "<<\n/Title " + pdfText(b.title) + "\n/Parent " +
                      QByteArray::number(parent[i] < 0 ? first : number(parent[i])) + " 0 R\n";
    if (previousSibling[i] >= 0) body += "/Prev " + QByteArray::number(number(previousSibling[i])) + " 0 R\n";
    if (next[i] >= 0) body += "/Next " + QByteArray::number(number(next[i])) + " 0 R\n";
    if (firstChild[i] >= 0) {
      body += "/First " + QByteArray::number(number(firstChild[i])) + " 0 R\n/Last " +
              QByteArray::number(number(lastChild[i])) + " 0 R\n/Count " + QByteArray::number(descendants[i]) +
              "\n";
    }
    body += "/Dest [" + QByteArray::number(page) + " 0 R /XYZ null " + QByteArray::number(b.top, 'f', 2) +
            " null]\n>>";
    object(number(i), body);
  }
  // The catalog again, now with the outline, shown when the file opens.
  catalog.chop(2);  // ">>"
  while (catalog.endsWith('\n')) catalog.chop(1);
  object(rootObject, catalog + "\n/Outlines " + QByteArray::number(first) + " 0 R\n/PageMode /UseOutlines\n>>");

  const qint64 xref = at + update.size();
  std::sort(written.begin(), written.end());
  update += "xref\n0 1\n0000000000 65535 f \n";
  for (qsizetype i = 0; i < written.size();) {
    qsizetype j = i + 1;
    while (j < written.size() && written.at(j).first == written.at(j - 1).first + 1) ++j;
    update += QByteArray::number(written.at(i).first) + ' ' + QByteArray::number(j - i) + '\n';
    for (qsizetype k = i; k < j; ++k)
      update += QByteArray::number(written.at(k).second).rightJustified(10, '0') + " 00000 n \n";
    i = j;
  }
  update += "trailer\n<<\n/Size " + QByteArray::number(number(count - 1) + 1) + "\n/Root " +
            QByteArray::number(rootObject) + " 0 R\n";
  const auto info = infoRe.match(trailerText);
  if (info.hasMatch()) update += "/Info " + info.captured(1).toLatin1() + " 0 R\n";
  const auto id = idRe.match(trailerText);
  if (id.hasMatch()) update += id.captured(0).toLatin1() + '\n';
  update += "/Prev " + QByteArray::number(previous) + "\n>>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
  return pdf + update;
}

namespace {

int marginIndexFor(qreal mm) {
  if (mm < 16.0) return 0;
  if (mm > 22.5) return 2;
  return 1;
}

qreal marginForIndex(int index) {
  if (index == 0) return 12.7;
  if (index == 2) return 25.4;
  return 20.0;
}

int pngScaleIndexFor(qreal scale) {
  if (scale < 1.5) return 0;
  if (scale > 2.5) return 2;
  return 1;
}

qreal pngScaleForIndex(int index) {
  if (index == 0) return 1.0;
  if (index == 2) return 3.0;
  return 2.0;
}

constexpr qsizetype kMaxExportPreviewChars = 24 * 1024;
constexpr int kMaxPdfPreviewPages = 4;
constexpr qreal kMaxContinuousPreviewHeight = 2400.0;

QString previewMarkdownSlice(const QString& markdown, bool& truncated) {
  truncated = false;
  if (markdown.size() <= kMaxExportPreviewChars) return markdown;
  truncated = true;
  qsizetype cut = markdown.lastIndexOf(QStringLiteral("\n\n"), kMaxExportPreviewChars);
  if (cut < kMaxExportPreviewChars / 2) cut = markdown.lastIndexOf(QLatin1Char('\n'), kMaxExportPreviewChars);
  if (cut <= 0) cut = kMaxExportPreviewChars;
  return markdown.left(cut);
}

QString formatSuffix(Format format) {
  if (format == Format::Pdf) return QStringLiteral("pdf");
  if (format == Format::Png) return QStringLiteral("png");
  return QStringLiteral("html");
}

QString formatFileFilter(Format format) {
  if (format == Format::Pdf) return ui::tr("PDF 文件 (*.pdf)");
  if (format == Format::Png) return ui::tr("PNG 图片 (*.png)");
  return ui::tr("HTML 文件 (*.html *.htm)");
}

QString formatDialogTitle(Format format) {
  if (format == Format::Pdf) return ui::tr("导出为 PDF");
  if (format == Format::Png) return ui::tr("导出为 PNG");
  return ui::tr("导出为 HTML");
}

QString swapTargetExtension(const QString& currentPath, const QString& documentPath, Format format) {
  const QString trimmed = currentPath.trimmed();
  if (trimmed.isEmpty()) return QDir::toNativeSeparators(defaultTarget(documentPath, format));
  const QFileInfo info(QFileInfo(documentPath).absoluteDir(), trimmed);
  const QString base = info.completeBaseName().isEmpty()
                           ? QFileInfo(documentPath).completeBaseName()
                           : info.completeBaseName();
  return QDir::toNativeSeparators(info.dir().filePath(base + QLatin1Char('.') + formatSuffix(format)));
}

class ExportPreviewCanvas final : public QWidget {
 public:
  explicit ExportPreviewCanvas(QWidget* parent = nullptr) : QWidget(parent) {
    setObjectName(QStringLiteral("exportPreviewCanvas"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  }

  void setPages(QVector<QImage> pages, QVector<QString> captions) {
    pages_ = std::move(pages);
    captions_ = std::move(captions);
    updateCanvasSize();
    update();
  }

  void setAvailableWidth(int width) {
    if (availableWidth_ == width) return;
    availableWidth_ = width;
    updateCanvasSize();
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    if (pages_.isEmpty()) return;

    const int padX = 16;
    const int padY = 12;
    const int gap = theme::kSpaceLg;
    const int captionH = 20;
    const int maxW = qMax(180, availableWidth_ - padX * 2);
    int y = padY;

    const QColor shadowColor = theme::isDark() ? QColor(0, 0, 0, 96) : QColor(0, 0, 0, 26);
    const QColor borderColor = theme::border();
    painter.setFont(theme::fontCaption());

    for (int i = 0; i < pages_.size(); ++i) {
      const QImage& img = pages_.at(i);
      if (img.isNull()) continue;
      const QSize logical = img.deviceIndependentSize().toSize();
      const qreal scale = logical.width() > maxW ? qreal(maxW) / qMax(1, logical.width()) : 1.0;
      const int drawW = qMax(1, qRound(logical.width() * scale));
      const int drawH = qMax(1, qRound(logical.height() * scale));
      const int x = qMax(padX, (width() - drawW) / 2);
      const QRect target(x, y, drawW, drawH);

      // Subtle card shadow + border around each preview sheet.
      painter.setPen(Qt::NoPen);
      painter.setBrush(shadowColor);
      painter.drawRoundedRect(target.adjusted(0, 2, 0, 4), 6, 6);

      QPainterPath clipPath;
      clipPath.addRoundedRect(target, 4, 4);
      painter.save();
      painter.setClipPath(clipPath);
      painter.drawImage(target, img);
      painter.restore();

      painter.setPen(QPen(borderColor, 1.0));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(QRectF(target).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);

      y += drawH;
      if (i < captions_.size() && !captions_.at(i).isEmpty()) {
        painter.setPen(theme::muted());
        painter.drawText(QRect(padX, y + 4, width() - padX * 2, captionH), Qt::AlignCenter, captions_.at(i));
        y += captionH + 4;
      }
      if (i + 1 < pages_.size()) y += gap;
    }
  }

 private:
  void updateCanvasSize() {
    const int padX = 16;
    const int padY = 12;
    const int gap = theme::kSpaceLg;
    const int captionH = 20;
    const int maxW = qMax(180, availableWidth_ - padX * 2);
    int totalH = padY * 2;
    for (int i = 0; i < pages_.size(); ++i) {
      const QImage& img = pages_.at(i);
      if (img.isNull()) continue;
      const QSize logical = img.deviceIndependentSize().toSize();
      const qreal scale = logical.width() > maxW ? qreal(maxW) / qMax(1, logical.width()) : 1.0;
      totalH += qMax(1, qRound(logical.height() * scale));
      if (i < captions_.size() && !captions_.at(i).isEmpty()) totalH += captionH + 4;
      if (i + 1 < pages_.size()) totalH += gap;
    }
    setMinimumSize(availableWidth_, qMax(260, totalH));
    resize(availableWidth_, qMax(260, totalH));
  }

  QVector<QImage> pages_;
  QVector<QString> captions_;
  int availableWidth_ = 540;
};

struct PreviewCacheKey {
  bool isPaged = false;
  int contentW = 0;
  int contentH = 0;
  int fullW = 0;
  int fullH = 0;
  int paintLeft = 0;
  int paintTop = 0;
  bool darkTheme = false;
  int dprMilli = 1000;
  int previewScaleMilli = 1000;

  bool operator==(const PreviewCacheKey& other) const {
    return isPaged == other.isPaged && contentW == other.contentW && contentH == other.contentH &&
           fullW == other.fullW && fullH == other.fullH && paintLeft == other.paintLeft &&
           paintTop == other.paintTop && darkTheme == other.darkTheme && dprMilli == other.dprMilli &&
           previewScaleMilli == other.previewScaleMilli;
  }
};

struct PreviewCacheEntry {
  QVector<QImage> pages;
  QVector<QString> captions;
  int totalPages = 0;
  int shownPages = 0;
  qreal pageWidth = 0.0;
  qreal rawLogicalH = 0.0;
  bool heightClipped = false;
};

qint64 previewEntryBytes(const PreviewCacheEntry& entry) {
  qint64 total = 0;
  for (const QImage& img : entry.pages) {
    if (img.sizeInBytes() > kMaxPreviewCacheBytes - total) return kMaxPreviewCacheBytes + 1;
    total += img.sizeInBytes();
  }
  return total;
}

class ExportDialog final : public QDialog {
 public:
  ExportDialog(QWidget* parent, const QString& documentPath, const QString& markdown,
               const Options& defaults, Format initialFormat)
      : QDialog(parent),
        documentPath_(documentPath),
        markdown_(markdown),
        options_(defaults),
        format_(initialFormat) {
    setObjectName(QStringLiteral("exportDialog"));
    setWindowTitle(ui::tr("导出"));
    setModal(true);

    previewCache_.reserve(kMaxPreviewCacheEntries);

    const QRect avail = currentAvailableGeometry();
    if (parent) {
      if (QWidget* host = parent->window(); host && host->isVisible()) {
        preferredCenter_ = host->frameGeometry().center();
      }
    }
    const DialogGeometry geom = computeDialogGeometry(avail, preferredCenter_);
    setMinimumSize(geom.minimumSize);
    resize(geom.size);

    // Parse only a bounded prefix once for fast, low-memory live preview.
    const QString previewSource = previewMarkdownSlice(markdown_, previewTruncated_);
    const QJsonObject planned = bridge::planFor(previewSource);
    if (planned.value(QStringLiteral("ok")).toBool()) {
      const QJsonObject plan = planned.value(QStringLiteral("plan")).toObject();
      previewBlocks_ = plan.value(QStringLiteral("blocks")).toArray();
      if (planned.value(QStringLiteral("frontMatter")).toBool()) {
        while (!previewBlocks_.isEmpty() &&
               previewBlocks_.first().toObject().value(QStringLiteral("segment")).toInt(-1) == 0) {
          previewBlocks_.removeFirst();
        }
      }
    }

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---------------- Left: Native Preview Pane ----------------
    previewPane_ = new QWidget(this);
    previewPane_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    previewPane_->setObjectName(QStringLiteral("exportPreviewPane"));
    auto* previewLayout = new QVBoxLayout(previewPane_);
    previewLayout->setContentsMargins(theme::kSpaceLg, theme::kSpaceMd, theme::kSpaceLg, theme::kSpaceMd);
    previewLayout->setSpacing(theme::kSpaceSm);

    auto* previewHeader = new QHBoxLayout;
    previewHeader->setContentsMargins(0, 0, 0, 0);
    previewHeader->setSpacing(theme::kSpaceSm);
    previewMetaLabel_ = new QLabel(previewPane_);
    previewMetaLabel_->setObjectName(QStringLiteral("exportPreviewMeta"));
    previewMetaLabel_->setFont(theme::fontCaption(QFont::Medium));
    previewMetaLabel_->setWordWrap(true);
    previewHeader->addWidget(previewMetaLabel_, 1);

    previewNoteLabel_ = new QLabel(previewPane_);
    previewNoteLabel_->setWordWrap(true);
    previewNoteLabel_->setObjectName(QStringLiteral("exportPreviewNote"));
    previewNoteLabel_->setFont(theme::fontCaption());
    previewNoteLabel_->hide();
    previewHeader->addWidget(previewNoteLabel_);
    previewLayout->addLayout(previewHeader);

    previewScroll_ = new QScrollArea(previewPane_);
    previewScroll_->setObjectName(QStringLiteral("exportPreviewScroll"));
    previewScroll_->setFrameShape(QFrame::NoFrame);
    previewScroll_->setWidgetResizable(false);
    previewScroll_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    previewCanvas_ = new ExportPreviewCanvas(previewScroll_);
    previewScroll_->setWidget(previewCanvas_);
    previewCanvas_->setAutoFillBackground(false);
    previewScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    previewScroll_->installEventFilter(this);
    previewLayout->addWidget(previewScroll_, 1);

    root->addWidget(previewPane_, 1);

    // ---------------- Right: Settings & Export Controls ----------------
    sidePane_ = new QFrame(this);
    sidePane_->setObjectName(QStringLiteral("exportSidePane"));
    sidePane_->setFixedWidth(qMin(344, geom.size.width()));
    hairline::set(sidePane_, theme::HairlineLeft);
    auto* sideRoot = new QVBoxLayout(sidePane_);
    sideRoot->setContentsMargins(0, 0, 0, 0);
    sideRoot->setSpacing(0);

    sideScroll_ = new QScrollArea(sidePane_);
    sideScroll_->setObjectName(QStringLiteral("exportSideScroll"));
    sideScroll_->setWidgetResizable(true);
    sideScroll_->setFrameShape(QFrame::NoFrame);
    sideScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sideScroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    sideScroll_->setMinimumHeight(0);
    sideScroll_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);

    auto* sideContent = new QWidget(sideScroll_);
    sideContent->setObjectName(QStringLiteral("exportSideContent"));
    auto* side = new QVBoxLayout(sideContent);
    side->setContentsMargins(theme::kSpaceXl, theme::kSpaceLg, theme::kSpaceXl, theme::kSpaceMd);
    side->setSpacing(theme::kSpaceLg);

    // Window title already says "导出": anchor the sidebar directly with the document name.
    auto* docName = new ElidedLabel(QFileInfo(documentPath_).fileName(), sideContent);
    docName->setObjectName(QStringLiteral("exportDocName"));
    docName->setTextFormat(Qt::PlainText);
    docName->setFont(theme::fontTitle());
    docName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    docName->setToolTip(docName->text());
    side->addWidget(docName);

    // Format switcher: unified segmented track matching Toolbar & HistoryDialog.
    auto* formatTrack = new QFrame(sideContent);
    formatTrack->setProperty("segmentTrack", true);
    auto* formatRow = new QHBoxLayout(formatTrack);
    formatRow->setContentsMargins(2, 2, 2, 2);
    formatRow->setSpacing(2);
    formatGroup_ = new QButtonGroup(this);
    formatGroup_->setExclusive(true);

    auto addFormatButton = [&](const QString& label, const char* objName, Format fmt) {
      auto* btn = new QPushButton(label, formatTrack);
      btn->setObjectName(QString::fromLatin1(objName));
      btn->setProperty("formatTab", true);
      btn->setProperty("segment", true);
      btn->setCheckable(true);
      btn->setFont(theme::fontControl(QFont::Medium));
      btn->setFixedHeight(28);
      btn->setCursor(Qt::PointingHandCursor);
      formatGroup_->addButton(btn, int(fmt));
      formatRow->addWidget(btn, 1);
      return btn;
    };
    addFormatButton(QStringLiteral("HTML"), "exportFormatHtml", Format::Html);
    addFormatButton(QStringLiteral("PDF"), "exportFormatPdf", Format::Pdf);
    addFormatButton(QStringLiteral("PNG"), "exportFormatPng", Format::Png);
    side->addWidget(formatTrack);

    // Format-specific options card
    auto* card = new QFrame(sideContent);
    card->setObjectName(QStringLiteral("exportOptionsCard"));
    hairline::set(card, theme::HairlineAll, theme::radiusCard());
    // Only the visible format contributes to the card's height.
    optionsLayout_ = new QVBoxLayout(card);
    optionsLayout_->setContentsMargins(theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceLg);
    optionsLayout_->setSpacing(0);

    auto addToggleRow = [&](QVBoxLayout* parentLayout, const QString& labelText, const QString& hintText,
                            const char* objName, bool initialChecked, const QFont& labelFont) {
      QWidget* host = parentLayout->parentWidget();
      auto* block = new QVBoxLayout;
      block->setContentsMargins(0, 0, 0, 0);
      block->setSpacing(theme::kSpaceXs);

      auto* row = new QHBoxLayout;
      row->setContentsMargins(0, 0, 0, 0);
      row->setSpacing(theme::kSpaceSm);
      auto* lbl = new QLabel(labelText, host);
      lbl->setFont(labelFont);
      lbl->setWordWrap(true);
      auto* toggle = new ToggleSwitch(host);
      toggle->setObjectName(QString::fromLatin1(objName));
      toggle->setAccessibleName(labelText);
      toggle->setChecked(initialChecked);
      lbl->setBuddy(toggle);
      row->addWidget(lbl, 1);
      row->addWidget(toggle, 0, Qt::AlignRight | Qt::AlignVCenter);
      block->addLayout(row);

      if (!hintText.isEmpty()) {
        auto* hint = new QLabel(hintText, host);
        hint->setProperty("hint", true);
        hint->setFont(theme::fontCaption());
        hint->setWordWrap(true);
        block->addWidget(hint);
      }

      parentLayout->addLayout(block);
      return toggle;
    };

    // HTML options (redundant "HTML" prefix removed inside HTML tab)
    auto* htmlPage = new QWidget(card);
    auto* htmlLayout = new QVBoxLayout(htmlPage);
    htmlLayout->setContentsMargins(0, 0, 0, 0);
    htmlLayout->setSpacing(theme::kSpaceMd);
    embedImagesToggle_ = addToggleRow(
        htmlLayout, ui::tr("内嵌本地图片"),
        ui::tr("关闭时仅保留相对路径"),
        "exportEmbedImagesCheck", options_.embedImages, theme::fontControl());
    printLightToggle_ = addToggleRow(
        htmlLayout, ui::tr("深色主题打印为浅色"), QString(),
        "exportPrintLightCheck", options_.printLight, theme::fontControl());
    optionsLayout_->addWidget(htmlPage);

    // PDF and PNG share a grid so each format's fields line up.
    auto addSelectPage = [&] {
      auto* page = new QWidget(card);
      auto* grid = new QGridLayout(page);
      grid->setContentsMargins(0, 0, 0, 0);
      grid->setSpacing(theme::kSpaceMd);
      grid->setColumnMinimumWidth(0, theme::kSpace3Xl);
      grid->setColumnStretch(1, 1);
      optionsLayout_->addWidget(page);
      return grid;
    };
    auto addSelectRow = [](QGridLayout* grid, int row, const QString& labelText, const char* objName,
                           const QStringList& items, int initialIndex) {
      auto* lbl = new QLabel(labelText, grid->parentWidget());
      lbl->setFont(theme::fontControl());
      auto* select = new SelectBox(items, grid->parentWidget());
      select->setObjectName(QString::fromLatin1(objName));
      select->setAccessibleName(labelText);
      select->setCurrent(initialIndex, false);
      lbl->setBuddy(select);
      grid->addWidget(lbl, row, 0);
      grid->addWidget(select, row, 1, Qt::AlignRight | Qt::AlignVCenter);
      return select;
    };

    auto* pdfLayout = addSelectPage();
    paperSelect_ = addSelectRow(pdfLayout, 0, ui::tr("纸张"), "exportPaperCombo",
                                {QStringLiteral("A4"), QStringLiteral("Letter")},
                                options_.paper == Paper::Letter ? 1 : 0);
    marginSelect_ = addSelectRow(pdfLayout, 1, ui::tr("页边距"), "exportMarginCombo",
                                 {ui::tr("窄（%1 毫米）").arg(QStringLiteral("12.7")),
                                  ui::tr("标准（%1 毫米）").arg(20),
                                  ui::tr("宽（%1 毫米）").arg(QStringLiteral("25.4"))},
                                 marginIndexFor(options_.marginMillimeters));
    pngScaleSelect_ = addSelectRow(addSelectPage(), 0, ui::tr("清晰度"), "exportPngScaleCombo",
                                   {QStringLiteral("1×"), QStringLiteral("2×"), QStringLiteral("3×")},
                                   pngScaleIndexFor(options_.pngScale));
    const int selectWidth = qMax(paperSelect_->sizeHint().width(),
                                 qMax(marginSelect_->sizeHint().width(), pngScaleSelect_->sizeHint().width()));
    paperSelect_->setFixedWidth(selectWidth);
    marginSelect_->setFixedWidth(selectWidth);
    pngScaleSelect_->setFixedWidth(selectWidth);
    side->addWidget(card);

    // Destination file row
    auto* targetBox = new QVBoxLayout;
    targetBox->setContentsMargins(0, 0, 0, 0);
    targetBox->setSpacing(theme::kSpaceSm);
    auto* targetLabel = new QLabel(ui::tr("导出位置"), sideContent);
    targetLabel->setObjectName(QStringLiteral("exportSectionLabel"));
    targetLabel->setFont(theme::fontCaption(QFont::DemiBold));
    targetBox->addWidget(targetLabel);

    auto* targetRow = new QHBoxLayout;
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(theme::kSpaceSm);
    targetEdit_ = new QLineEdit(QDir::toNativeSeparators(defaultTarget(documentPath_, format_)), sideContent);
    targetEdit_->setObjectName(QStringLiteral("exportTargetEdit"));
    targetEdit_->setFont(theme::fontCaption());
    targetEdit_->setFixedHeight(theme::controlHeight());
    targetRow->addWidget(targetEdit_, 1);

    browseButton_ = new QPushButton(ui::tr("浏览…"), sideContent);
    browseButton_->setObjectName(QStringLiteral("exportBrowseButton"));
    browseButton_->setFont(theme::fontControl(QFont::Medium));
    browseButton_->setFixedHeight(theme::controlHeight());
    browseButton_->setCursor(Qt::PointingHandCursor);
    targetRow->addWidget(browseButton_);
    targetBox->addLayout(targetRow);

    targetErrorLabel_ = new QLabel(sideContent);
    targetErrorLabel_->setObjectName(QStringLiteral("exportTargetError"));
    targetErrorLabel_->setFont(theme::fontCaption());
    targetErrorLabel_->setWordWrap(true);
    targetErrorLabel_->hide();
    targetBox->addWidget(targetErrorLabel_);
    side->addLayout(targetBox);

    side->addStretch(1);
    sideScroll_->setWidget(sideContent);
    if (sideScroll_->viewport()) sideScroll_->viewport()->setAutoFillBackground(false);
    sideRoot->addWidget(sideScroll_, 1);

    // Fixed footer outside the scroll area so confirm/cancel are always reachable.
    auto* footerPane = new QFrame(sidePane_);
    footerPane->setObjectName(QStringLiteral("exportSideFooter"));
    hairline::set(footerPane, theme::HairlineTop);
    auto* footerRoot = new QVBoxLayout(footerPane);
    footerRoot->setContentsMargins(theme::kSpaceXl, theme::kSpaceMd, theme::kSpaceXl, theme::kSpaceLg);
    footerRoot->setSpacing(theme::kSpaceSm);

    saveDefaultsToggle_ = addToggleRow(footerRoot, ui::tr("记住为默认导出设置"), QString(),
                                       "exportSaveDefaultsCheck", false, theme::fontCaption());

    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(0, theme::kSpaceXs, 0, 0);
    footer->setSpacing(theme::kSpaceSm);
    footer->addStretch(1);

    auto* cancelButton = new QPushButton(ui::tr("取消"), footerPane);
    cancelButton->setObjectName(QStringLiteral("exportCancelButton"));
    cancelButton->setFont(theme::fontControl(QFont::Medium));
    cancelButton->setFixedHeight(theme::controlHeight());
    cancelButton->setCursor(Qt::PointingHandCursor);
    footer->addWidget(cancelButton);

    confirmButton_ = new QPushButton(footerPane);
    confirmButton_->setObjectName(QStringLiteral("exportConfirmButton"));
    confirmButton_->setProperty("primary", true);
    confirmButton_->setFont(theme::fontControl(QFont::Medium));
    confirmButton_->setFixedHeight(theme::controlHeight());
    confirmButton_->setCursor(Qt::PointingHandCursor);
    confirmButton_->setDefault(true);
    footer->addWidget(confirmButton_);
    footerRoot->addLayout(footer);

    sideRoot->addWidget(footerPane);
    root->addWidget(sidePane_);

    // Parented (and named) so the pending re-render can be observed; as a
    // member it is destroyed before the dialog deletes its children.
    previewTimer_.setParent(this);
    previewTimer_.setObjectName(QStringLiteral("exportPreviewTimer"));
    previewTimer_.setSingleShot(true);
    previewTimer_.setInterval(120);
    connect(&previewTimer_, &QTimer::timeout, this, [this] { renderPreview(); });

    connect(formatGroup_, &QButtonGroup::idClicked, this, [this](int id) {
      setFormat(static_cast<Format>(id));
    });
    // Options that do not affect the rendered preview bitmap update metadata only.
    connect(embedImagesToggle_, &QAbstractButton::toggled, this, [this] { updatePreviewMeta(); });
    connect(printLightToggle_, &QAbstractButton::toggled, this, [this] { updatePreviewMeta(); });
    connect(pngScaleSelect_, &SelectBox::currentChanged, this, [this] { updatePreviewMeta(); });
    // Options that change pagination trigger a debounced (or cached) preview update.
    connect(paperSelect_, &SelectBox::currentChanged, this, [this] { schedulePreview(); });
    connect(marginSelect_, &SelectBox::currentChanged, this, [this] { schedulePreview(); });
    connect(targetEdit_, &QLineEdit::textChanged, this, [this] { validateTarget(); });
    connect(browseButton_, &QPushButton::clicked, this, [this] { browseTarget(); });
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(confirmButton_, &QPushButton::clicked, this, [this] {
      if (validateTarget() && !(format_ == Format::Png && pngTooTall_)) accept();
    });

    if (auto* btn = formatGroup_->button(int(format_))) btn->setChecked(true);
    setFormat(format_, true);
    applyTheme();
    theme::onColorSchemeChanged(this, [this] {
      applyTheme();
      schedulePreview();
    });

    if (geom.hasPosition) {
      move(geom.position);
    }
  }

  DialogResult resultData() const {
    return {format_, currentOptions(), resolvedTarget(), saveDefaultsToggle_->isChecked()};
  }

 protected:
  void showEvent(QShowEvent* event) override {
    QDialog::showEvent(event);
    if (!initialPreviewDone_) {
      if (auto* handle = windowHandle()) {
        // Moving to another screen (or another scale) only re-renders the
        // preview at the new pixel density. Geometry is left alone: the move
        // may still be in progress, and the user's size and position stay.
        connect(handle, &QWindow::screenChanged, this, [this] { schedulePreview(false); });
      }
      constrainToAvailableScreen();
      QTimer::singleShot(0, this, [this] { constrainToAvailableScreen(); });
    }
    syncCanvasWidth();
    if (!initialPreviewDone_) {
      initialPreviewDone_ = true;
      renderPreview();
    }
  }

  void resizeEvent(QResizeEvent* event) override {
    QDialog::resizeEvent(event);
    if (sidePane_) sidePane_->setFixedWidth(qMin(344, qMax(1, width())));
    syncCanvasWidth();
    if (initialPreviewDone_) schedulePreview(false);
  }

  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Resize && watched == previewScroll_) syncCanvasWidth();
    return QDialog::eventFilter(watched, event);
  }

#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  bool event(QEvent* event) override {
    const bool handled = QDialog::event(event);
    if (event->type() == QEvent::DevicePixelRatioChange && initialPreviewDone_) schedulePreview(false);
    return handled;
  }
#endif

 private:
  QRect currentAvailableGeometry() const {
    QScreen* s = !isVisible() && parentWidget() ? parentWidget()->screen() : screen();
    if (!s) s = QGuiApplication::primaryScreen();
    return s ? s->availableGeometry() : QRect();
  }

  void constrainToAvailableScreen() {
    const QRect avail = currentAvailableGeometry();
    if (!avail.isValid()) return;
    const QMargins margins = windowHandle() ? windowHandle()->frameMargins() : QMargins();
    if (margins == appliedFrameMargins_ && avail.contains(frameGeometry())) return;

    const DialogGeometry geom = computeDialogGeometry(avail, preferredCenter_, margins);
    appliedFrameMargins_ = margins;
    setMinimumSize(geom.minimumSize);
    resize(geom.size);
    if (geom.hasPosition) move(geom.position);
  }

  Options currentOptions() const {
    Options out = options_;
    out.embedImages = embedImagesToggle_->isChecked();
    out.printLight = printLightToggle_->isChecked();
    out.paper = paperSelect_->current() == 1 ? Paper::Letter : Paper::A4;
    out.marginMillimeters = marginForIndex(marginSelect_->current());
    out.pngScale = pngScaleForIndex(pngScaleSelect_->current());
    return out;
  }

  void setFormat(Format format, bool initial = false) {
    format_ = format;
    for (int i = 0; i < optionsLayout_->count(); ++i)
      optionsLayout_->itemAt(i)->widget()->setVisible(i == int(format));
    confirmButton_->setText(formatDialogTitle(format));
    if (!initial) {
      targetEdit_->setText(swapTargetExtension(targetEdit_->text(), documentPath_, format));
    }
    validateTarget();
    if (isVisible()) {
      schedulePreview(true);
    } else {
      updateConfirmEnabled();
    }
  }

  void updateConfirmEnabled() {
    const bool blockedByPngHeight = format_ == Format::Png &&
        (pngTooTall_ || !hasCurrentPreview_ || currentPreviewKey_.isPaged);
    confirmButton_->setEnabled(targetValid_ && !blockedByPngHeight);
  }

  QString resolvedTarget() const {
    const QString raw = targetEdit_->text().trimmed();
    return raw.isEmpty() ? QString() : QFileInfo(documentPath_).absoluteDir().absoluteFilePath(raw);
  }

  bool validateTarget() {
    const QString resolved = resolvedTarget();
    if (resolved.isEmpty()) {
      targetErrorLabel_->setText(ui::tr("请选择有效的导出文件路径。"));
      targetErrorLabel_->show();
      targetValid_ = false;
      updateConfirmEnabled();
      return false;
    }
    const QString refusal = targetRefusalFor(format_, documentPath_, resolved);
    if (!refusal.isEmpty()) {
      targetErrorLabel_->setText(refusal);
      targetErrorLabel_->show();
      targetValid_ = false;
      updateConfirmEnabled();
      return false;
    }
    targetErrorLabel_->hide();
    targetValid_ = true;
    updateConfirmEnabled();
    return true;
  }

  void browseTarget() {
    QString current = resolvedTarget();
    if (current.isEmpty()) current = defaultTarget(documentPath_, format_);
    QFileDialog dialog(this, formatDialogTitle(format_), current, formatFileFilter(format_));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setDefaultSuffix(formatSuffix(format_));
    dialog.setOption(QFileDialog::DontConfirmOverwrite, true);
    dialog.resize(qMax(dialog.width(), 720), qMax(dialog.height(), 460));
    if (dialog.exec() == QDialog::Accepted) {
      const QString picked = dialog.selectedFiles().value(0);
      if (!picked.isEmpty()) targetEdit_->setText(QDir::toNativeSeparators(picked));
    }
  }

  int previewContentWidth() const {
    // Keep the sheet scale stable when the vertical scrollbar appears. The
    // scroll area centers the canvas in the spare space when it is hidden.
    return qMax(240, previewScroll_->contentsRect().width() - previewScroll_->verticalScrollBar()->sizeHint().width());
  }

  void syncCanvasWidth() {
    previewCanvas_->setAvailableWidth(previewContentWidth());
  }

  struct RenderSpec {
    PreviewCacheKey key;
    qreal previewScale = 1.0;
    qreal dpr = 1.0;
    qreal contentW = 0.0;
    qreal contentH = 0.0;
    qreal fullW = 0.0;
    qreal fullH = 0.0;
    qreal paintLeft = 0.0;
    qreal paintTop = 0.0;
    bool darkTheme = false;
  };

  RenderSpec buildRenderSpec(const Options& opts) const {
    RenderSpec spec;
    spec.dpr = qBound<qreal>(1.0, devicePixelRatioF(), 2.0);
    const int targetLogicalW = qBound(320, previewContentWidth() - 2 * theme::kSpaceLg, 620);

    if (format_ == Format::Pdf) {
      QPageLayout layout(QPageSize(opts.paper == Paper::Letter ? QPageSize::Letter : QPageSize::A4),
                         QPageLayout::Portrait,
                         QMarginsF(opts.marginMillimeters, opts.marginMillimeters,
                                   opts.marginMillimeters, opts.marginMillimeters),
                         QPageLayout::Millimeter);
      layout.setMode(QPageLayout::StandardMode);
      const QRect fullPx = layout.fullRectPixels(96);
      const QRect paintPx = layout.paintRectPixels(96);
      spec.fullW = fullPx.width();
      spec.fullH = fullPx.height();
      spec.contentW = qMax<qreal>(160.0, paintPx.width());
      spec.contentH = qMax<qreal>(160.0, paintPx.height());
      spec.paintLeft = paintPx.left();
      spec.paintTop = paintPx.top();
      spec.darkTheme = false;
      spec.previewScale = qreal(targetLogicalW) / qMax<qreal>(1.0, spec.fullW);
      spec.key = {true,
                  qRound(spec.contentW),
                  qRound(spec.contentH),
                  qRound(spec.fullW),
                  qRound(spec.fullH),
                  qRound(spec.paintLeft),
                  qRound(spec.paintTop),
                  false,
                  qRound(spec.dpr * 1000.0),
                  qRound(spec.previewScale * 1000.0)};
    } else {
      spec.darkTheme = theme::isDark();
      spec.fullW = theme::documentMaxWidth();
      spec.fullH = 0.0;
      spec.paintLeft = theme::documentPaddingInline();
      spec.paintTop = kPngPadTop;
      spec.contentW = qMax<qreal>(160.0, spec.fullW - spec.paintLeft * 2.0);
      spec.contentH = 0.0;
      spec.previewScale = qreal(targetLogicalW) / qMax<qreal>(1.0, spec.fullW);
      spec.key = {false,
                  qRound(spec.contentW),
                  0,
                  qRound(spec.fullW),
                  0,
                  qRound(spec.paintLeft),
                  qRound(spec.paintTop),
                  spec.darkTheme,
                  qRound(spec.dpr * 1000.0),
                  qRound(spec.previewScale * 1000.0)};
    }
    return spec;
  }

  const PreviewCacheEntry* findCachedPreview(const PreviewCacheKey& key) {
    for (int i = 0; i < previewCache_.size(); ++i) {
      if (previewCache_.at(i).first == key) {
        if (i != previewCache_.size() - 1) {
          std::rotate(previewCache_.begin() + i, previewCache_.begin() + i + 1, previewCache_.end());
        }
        return &previewCache_.constLast().second;
      }
    }
    return nullptr;
  }

  const PreviewCacheEntry* storeCachedPreview(const PreviewCacheKey& key, PreviewCacheEntry& entry) {
    QVector<qint64> sizes;
    sizes.reserve(previewCache_.size());
    int existingIndex = -1;
    for (int i = 0; i < previewCache_.size(); ++i) {
      if (previewCache_.at(i).first == key) existingIndex = i;
      sizes.push_back(previewEntryBytes(previewCache_.at(i).second));
    }

    const auto plan = planPreviewCacheInsert(sizes, existingIndex, previewEntryBytes(entry));
    if (plan.removeExisting) previewCache_.removeAt(existingIndex);
    if (!plan.shouldCache) return nullptr;
    if (plan.evictCount) previewCache_.remove(0, plan.evictCount);
    previewCache_.push_back({key, std::move(entry)});
    return &previewCache_.constLast().second;
  }

  void applyCachedEntry(const PreviewCacheKey& key, const PreviewCacheEntry& entry) {
    currentPreviewKey_ = key;
    currentPreview_ = entry;
    hasCurrentPreview_ = true;
    syncCanvasWidth();
    previewCanvas_->setPages(entry.pages, entry.captions);
    updatePreviewMeta();
  }

  void schedulePreview(bool preferCachedImmediate = true) {
    if (!isVisible()) return;
    if (preferCachedImmediate) {
      const RenderSpec spec = buildRenderSpec(currentOptions());
      if (hasCurrentPreview_ && currentPreviewKey_ == spec.key) {
        previewTimer_.stop();
        findCachedPreview(spec.key);
        updatePreviewMeta();
        return;
      }
      if (const PreviewCacheEntry* cached = findCachedPreview(spec.key)) {
        previewTimer_.stop();
        applyCachedEntry(spec.key, *cached);
        return;
      }
    }
    if (format_ != Format::Png && pngTooTall_) {
      pngTooTall_ = false;
      updateConfirmEnabled();
    }
    previewTimer_.start();
  }

  void setMetaWarningState(bool warning) {
    if (previewMetaLabel_->property("warning").toBool() == warning) return;
    previewMetaLabel_->setProperty("warning", warning);
    if (previewMetaLabel_->style()) {
      previewMetaLabel_->style()->unpolish(previewMetaLabel_);
      previewMetaLabel_->style()->polish(previewMetaLabel_);
    }
    previewMetaLabel_->update();
  }

  void updatePreviewMeta() {
    if (!hasCurrentPreview_) {
      pngTooTall_ = false;
      setMetaWarningState(false);
      updateConfirmEnabled();
      return;
    }

    const Options opts = currentOptions();
    const bool wantPaged = format_ == Format::Pdf;
    // Wait for matching bitmap render if format mode differs from the cached entry.
    if (currentPreviewKey_.isPaged != wantPaged) {
      pngTooTall_ = false;
      setMetaWarningState(false);
      updateConfirmEnabled();
      return;
    }

    QString note;
    bool warning = false;

    if (format_ == Format::Pdf) {
      pngTooTall_ = false;
      const int totalPages = currentPreview_.totalPages;
      const int showPages = currentPreview_.shownPages;
      const QString paperName = opts.paper == Paper::Letter ? QStringLiteral("Letter") : QStringLiteral("A4");
      const QString pageCountText =
          previewTruncated_ ? ui::tr("至少 %n 页", totalPages) : ui::tr("约 %n 页", totalPages);
      previewMetaLabel_->setText(
          ui::tr("PDF · %1 · 页边距 %2 mm · %3")
              .arg(paperName, QString::number(opts.marginMillimeters, 'g', 4), pageCountText));
      if (previewTruncated_) {
        note = ui::tr("预览前段 · 导出全文");
      } else if (totalPages > showPages) {
        note = ui::tr("预览前 %1 页 · 共 %2 页").arg(showPages).arg(totalPages);
      }
    } else if (format_ == Format::Png) {
      const qreal pngScale = qBound<qreal>(1.0, opts.pngScale, 3.0);
      const int physW = qCeil(currentPreview_.pageWidth * pngScale);
      const int rawPhysH = qCeil(currentPreview_.rawLogicalH * pngScale);
      const QString scaleText = QStringLiteral("%1×").arg(QString::number(pngScale, 'g', 2));
      if (rawPhysH > kMaxPngHeight) {
        pngTooTall_ = true;
        warning = true;
        previewMetaLabel_->setText(
            ui::tr("PNG %1 · %2 × %3 px（超出高度上限 %4 px，请降低清晰度或改用 PDF）")
                .arg(scaleText)
                .arg(physW)
                .arg(rawPhysH)
                .arg(kMaxPngHeight));
        if (previewTruncated_) note = ui::tr("仅预览前段");
      } else if (previewTruncated_) {
        pngTooTall_ = false;
        previewMetaLabel_->setText(ui::tr("PNG %1 · 宽度 %2 px").arg(scaleText).arg(physW));
        note = ui::tr("仅预览前段");
      } else {
        pngTooTall_ = false;
        previewMetaLabel_->setText(ui::tr("PNG %1 · 约 %2 × %3 px").arg(scaleText).arg(physW).arg(rawPhysH));
        if (currentPreview_.heightClipped) note = ui::tr("预览顶部 · 导出全文");
      }
    } else {
      pngTooTall_ = false;
      const bool dark = currentPreviewKey_.darkTheme;
      const QString imgMode = opts.embedImages ? ui::tr("内嵌图片") : ui::tr("相对路径");
      const QString printMode =
          dark ? (opts.printLight ? ui::tr("打印浅色") : ui::tr("打印深色")) : ui::tr("浅色");
      previewMetaLabel_->setText(ui::tr("HTML · %1 · %2").arg(imgMode, printMode));
      if (previewTruncated_) {
        note = ui::tr("预览前段 · 导出全文");
      } else if (currentPreview_.heightClipped) {
        note = ui::tr("预览顶部 · 导出全文");
      }
    }

    setMetaWarningState(warning);
    updateConfirmEnabled();
    if (note.isEmpty()) {
      previewNoteLabel_->hide();
    } else {
      previewNoteLabel_->setText(note);
      previewNoteLabel_->show();
    }
  }

  void renderPreview() {
    previewTimer_.stop();
    const Options opts = currentOptions();
    const RenderSpec spec = buildRenderSpec(opts);
    if (hasCurrentPreview_ && currentPreviewKey_ == spec.key) {
      findCachedPreview(spec.key);
      updatePreviewMeta();
      return;
    }
    if (const PreviewCacheEntry* cached = findCachedPreview(spec.key)) {
      applyCachedEntry(spec.key, *cached);
      return;
    }

    PreviewCacheEntry entry;
    if (spec.key.isPaged) {
      theme::LightScope light;
      DocumentView view;
      view.setAttribute(Qt::WA_DontShowOnScreen, true);
      view.setExportWidth(spec.contentW);
      view.setPlan(QJsonObject{{QStringLiteral("blocks"), previewBlocks_}}, documentPath_);
      const QVector<QPair<qreal, qreal>> spans = view.exportKeepTogether();
      const qreal total = view.exportHeight();

      struct PageSlice {
        qreal start = 0;
        qreal end = 0;
      };
      QVector<PageSlice> slices;
      for (qreal y = 0; y < qMax<qreal>(total, 1.0) - 0.5;) {
        qreal end = y + spec.contentH >= total ? total : pageEnd(spans, y, y + spec.contentH, spec.contentH, false);
        if (end <= y + 0.5) end = qMin(total, y + spec.contentH);
        slices.push_back({y, end});
        y = end;
        if (slices.size() >= 64) break;
      }
      if (slices.isEmpty()) slices.push_back({0, 0});

      const int totalPages = int(slices.size());
      const int showPages = qMin(totalPages, kMaxPdfPreviewPages);
      const int imgLogicalW = qMax(1, qRound(spec.fullW * spec.previewScale));
      const int imgLogicalH = qMax(1, qRound(spec.fullH * spec.previewScale));
      entry.pages.reserve(showPages);
      entry.captions.reserve(showPages);

      for (int i = 0; i < showPages; ++i) {
        QImage page(qRound(imgLogicalW * spec.dpr), qRound(imgLogicalH * spec.dpr),
                    QImage::Format_ARGB32_Premultiplied);
        page.setDevicePixelRatio(spec.dpr);
        page.fill(Qt::white);
        QPainter p(&page);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.scale(spec.previewScale, spec.previewScale);
        const PageSlice s = slices.at(i);
        if (s.end > s.start + 0.5) {
          p.translate(spec.paintLeft, spec.paintTop - s.start);
          view.paintExport(&p, QRectF(0, s.start, spec.contentW, s.end - s.start));
        }
        p.end();
        entry.pages.push_back(std::move(page));
        entry.captions.push_back(previewTruncated_ ? ui::tr("第 %1 页").arg(i + 1)
                                                   : ui::tr("第 %1 / %2 页").arg(i + 1).arg(totalPages));
      }
      entry.totalPages = totalPages;
      entry.shownPages = showPages;
    } else {
      theme::ThemeScope themeSnapshot(spec.darkTheme);
      DocumentView view;
      view.setAttribute(Qt::WA_DontShowOnScreen, true);
      view.setExportWidth(spec.contentW);
      view.setPlan(QJsonObject{{QStringLiteral("blocks"), previewBlocks_}}, documentPath_);

      const qreal rawContentH = view.exportHeight();
      const qreal rawFullH = kPngPadTop + qMax<qreal>(40.0, rawContentH) + kPngPadBottom;
      const qreal visualContentH = qMax<qreal>(120.0, rawContentH);
      const qreal visualFullH = visualContentH + kPngPadTop + kPngPadBottom;
      const bool heightClipped = visualFullH > kMaxContinuousPreviewHeight;
      const qreal renderH = qMin(visualFullH, kMaxContinuousPreviewHeight);
      const int imgLogicalW = qMax(1, qRound(spec.fullW * spec.previewScale));
      const int imgLogicalH = qMax(1, qRound(renderH * spec.previewScale));

      QImage sheet(qRound(imgLogicalW * spec.dpr), qRound(imgLogicalH * spec.dpr),
                   QImage::Format_ARGB32_Premultiplied);
      sheet.setDevicePixelRatio(spec.dpr);
      sheet.fill(theme::surface());
      QPainter p(&sheet);
      p.setRenderHint(QPainter::Antialiasing, true);
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      p.scale(spec.previewScale, spec.previewScale);
      p.translate(spec.paintLeft, spec.paintTop);
      view.paintExport(&p, QRectF(0, 0, spec.contentW, qMax<qreal>(0.0, renderH - spec.paintTop)));
      p.end();

      entry.pages.reserve(1);
      entry.pages.push_back(std::move(sheet));
      entry.pageWidth = spec.fullW;
      entry.rawLogicalH = rawFullH;
      entry.heightClipped = heightClipped;
    }

    if (const PreviewCacheEntry* stored = storeCachedPreview(spec.key, entry)) {
      applyCachedEntry(spec.key, *stored);
    } else {
      applyCachedEntry(spec.key, entry);
    }
  }

  void applyTheme() {
    setPalette(theme::appPalette(palette()));
    const QString style =
        QStringLiteral(
            "QDialog { background: %1; color: %2; }"
            "#exportPreviewPane { background: %3; }"
            "#exportPreviewScroll, #exportSideScroll, #exportSideContent { background: transparent; }"
            "#exportSidePane { background: %1; border-left: 1px solid transparent; }"
            "#exportSideFooter { background: %1; border-top: 1px solid transparent; }"
            "QLabel { color: %2; background: transparent; }"
            "#exportPreviewMeta { color: %2; }"
            "#exportPreviewNote, #exportSectionLabel, QLabel[hint=\"true\"] { color: %5; }"
            "#exportTargetError, #exportPreviewMeta[warning=\"true\"] { color: %6; }"
            "#exportOptionsCard { background: %4; border: 1px solid transparent; border-radius: %7px; }"
            "QPushButton#exportBrowseButton { padding: 0 12px; }")
            .arg(theme::raised().name(), theme::text().name(), theme::bg().name(), theme::surface().name(),
                 theme::muted().name(), theme::dangerText().name())
            .arg(theme::radiusCard()) +
        theme::dialogControlsCss() +
        theme::verticalScrollBarCss(true);
    setStyleSheet(style);
  }

  QString documentPath_;
  QString markdown_;
  QJsonArray previewBlocks_;
  bool previewTruncated_ = false;
  bool initialPreviewDone_ = false;
  bool targetValid_ = true;
  bool pngTooTall_ = false;
  Options options_;
  Format format_ = Format::Html;
  std::optional<QPoint> preferredCenter_;
  QMargins appliedFrameMargins_;

  QVector<QPair<PreviewCacheKey, PreviewCacheEntry>> previewCache_;
  PreviewCacheKey currentPreviewKey_;
  PreviewCacheEntry currentPreview_;
  bool hasCurrentPreview_ = false;

  QWidget* previewPane_ = nullptr;
  QLabel* previewMetaLabel_ = nullptr;
  QLabel* previewNoteLabel_ = nullptr;
  QScrollArea* previewScroll_ = nullptr;
  ExportPreviewCanvas* previewCanvas_ = nullptr;

  QFrame* sidePane_ = nullptr;
  QScrollArea* sideScroll_ = nullptr;
  QButtonGroup* formatGroup_ = nullptr;
  QVBoxLayout* optionsLayout_ = nullptr;
  ToggleSwitch* embedImagesToggle_ = nullptr;
  ToggleSwitch* printLightToggle_ = nullptr;
  SelectBox* paperSelect_ = nullptr;
  SelectBox* marginSelect_ = nullptr;
  SelectBox* pngScaleSelect_ = nullptr;
  QLineEdit* targetEdit_ = nullptr;
  QPushButton* browseButton_ = nullptr;
  QLabel* targetErrorLabel_ = nullptr;
  ToggleSwitch* saveDefaultsToggle_ = nullptr;
  QPushButton* confirmButton_ = nullptr;
  QTimer previewTimer_;
};

}  // namespace

PreviewCachePlan planPreviewCacheInsert(const QVector<qint64>& existingBytesOldestFirst,
                                        int existingIndex, qint64 incomingBytes,
                                        int maxEntries, qint64 maxBytes) {
  PreviewCachePlan plan;
  const bool hasExisting = existingIndex >= 0 && existingIndex < existingBytesOldestFirst.size();
  plan.removeExisting = hasExisting;

  if (maxEntries <= 0 || maxBytes <= 0 || incomingBytes < 0 || incomingBytes > maxBytes) {
    return plan;
  }

  // Keep the newest suffix that fits alongside the incoming preview.
  qint64 available = maxBytes - incomingBytes;
  int kept = 0;
  for (int i = int(existingBytesOldestFirst.size()) - 1; i >= 0 && kept < maxEntries - 1; --i) {
    if (i == existingIndex) continue;
    const qint64 bytes = existingBytesOldestFirst.at(i);
    if (bytes < 0 || bytes > available) break;
    available -= bytes;
    ++kept;
  }

  plan.shouldCache = true;
  plan.evictCount = int(existingBytesOldestFirst.size()) - int(hasExisting) - kept;
  return plan;
}

DialogGeometry computeDialogGeometry(const QRect& availableGeometry,
                                     const std::optional<QPoint>& preferredCenter,
                                     const QMargins& frameMargins) {
  const int frameLeft = qMax(0, frameMargins.left());
  const int frameTop = qMax(0, frameMargins.top());
  const int frameRight = qMax(0, frameMargins.right());
  const int frameBottom = qMax(0, frameMargins.bottom());
  const int frameW = frameLeft + frameRight;
  const int frameH = frameTop + frameBottom;

  DialogGeometry geom;
  if (availableGeometry.isValid() && availableGeometry.width() > 0 && availableGeometry.height() > 0) {
    const int availClientW = qMax(1, availableGeometry.width() - frameW);
    const int availClientH = qMax(1, availableGeometry.height() - frameH);
    const int maxW = qMax(1, availClientW - 32);
    const int maxH = qMax(1, availClientH - 32);
    geom.minimumSize = QSize(qMin(780, maxW), qMin(520, maxH));
    const int targetW = qBound(qMin(860, maxW), qMin(1080, qRound(availClientW * 0.72)), maxW);
    const int targetH = qBound(qMin(640, maxH), qRound(availClientH * 0.88), maxH);
    geom.size = QSize(targetW, targetH);

    const int outerW = targetW + frameW;
    const int outerH = targetH + frameH;
    const QPoint center = preferredCenter.value_or(availableGeometry.center());
    const int maxX = qMax(availableGeometry.left(), availableGeometry.right() - outerW + 1);
    const int maxY = qMax(availableGeometry.top(), availableGeometry.bottom() - outerH + 1);
    const int x = qBound(availableGeometry.left(), center.x() - outerW / 2, maxX);
    const int y = qBound(availableGeometry.top(), center.y() - outerH / 2, maxY);
    geom.position = QPoint(x, y);
    geom.hasPosition = true;
  } else {
    geom.minimumSize = QSize(780, 520);
    geom.size = QSize(780, 560);
    if (preferredCenter.has_value()) {
      const int outerW = geom.size.width() + frameW;
      const int outerH = geom.size.height() + frameH;
      geom.position = *preferredCenter - QPoint(outerW / 2, outerH / 2);
      geom.hasPosition = true;
    }
  }
  return geom;
}

std::optional<DialogResult> chooseOptions(QWidget* parent, const QString& documentPath,
                                          const QString& markdown, const Options& defaults,
                                          Format initialFormat) {
  ExportDialog dialog(parent, documentPath, markdown, defaults, initialFormat);
  if (dialog.exec() != QDialog::Accepted) return std::nullopt;
  return dialog.resultData();
}

}  // namespace exporting
