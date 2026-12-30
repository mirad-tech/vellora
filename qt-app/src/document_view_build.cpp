#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QCryptographicHash>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QPair>
#include <QScrollBar>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QTextTableCell>
#include <QTextTableFormat>
#include <QVector>
#include <QtMath>
#include <cmath>
#include <utility>

#include "bridge.h"
#include "math_render.h"
#include "remote_images.h"
#include "theme.h"

using namespace docview;

namespace {

Qt::Alignment parseAlignment(const QString& align, Qt::Alignment fallback = Qt::Alignment()) {
  if (align == QStringLiteral("center")) return Qt::AlignHCenter;
  if (align == QStringLiteral("right")) return Qt::AlignRight;
  return fallback;
}

// One front matter line split into what the key/value table shows (key and
// value) and what it keeps aside (separator, quotes, trailing blanks).
struct FrontMatterLine {
  QString keyQuote, key, separator, quote, value, trail;
};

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
    if (!plainYamlScalarSafe(out.key, true)) return false;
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
  return plainYamlScalarSafe(out.value, false);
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

QString runText(const QJsonArray& runs) {
  QString text;
  for (const QJsonValue& value : runs) {
    text += value.toObject().value("text").toString();
  }
  return text;
}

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

void DocumentView::setPlan(QJsonObject plan, const QString& documentPath) {
  resetDocumentState();
  unavailableRemoteImages_ = 0;
  pendingRemoteImages_.clear();
  // Follows Settings > Text size; blocks set their own fonts from the same scale.
  document_->setDefaultFont(theme::bodyFont(kBody));
  setAccessibleName(ui::tr("文档编辑器"));
  setAccessibleDescription(QString());
  if (normalizedImagePath(documentPath_) != normalizedImagePath(documentPath)) {
    // A different file owns a different working set. Keep same-file reparses
    // reusable, but do not carry the previous file's peak vector capacities.
    releaseLayoutVectors();
    matchCount_ = 0;
    activeMatch_ = -1;
  }
  documentPath_ = documentPath;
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
  cachedDocumentHeight_ = -1;
  empty_ = false;
  building_ = true;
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
    if (QStringView(src).trimmed().startsWith(u"data:", Qt::CaseInsensitive)) {
      const auto data = bridge::readImage(view.documentPath_, src);
      if (!data.ok()) return false;
      const QString modifiedAt = data.status.value(QStringLiteral("modifiedAt")).toString();
      if (!modifiedAt.startsWith(QLatin1String("inline:"))) return false;
      const QString path = QStringLiteral("data-image:") + modifiedAt.mid(7);
      const QString key = normalizedImagePath(path);
      QSize size = view.imageSizes_.value(key);
      if (!size.isValid()) {
        size = readImageSize(data.rawView());
        if (!size.isValid()) return false;
      }
      view.authorizedImages_.insert(key);
      view.imageSources_.insert(key, src);
      view.imageSizes_.insert(key, size);
      view.imageStats_.insert(
          key, ImageStat{true, data.status.value(QStringLiteral("size")).toInteger(data.size), modifiedAt});
      outPath = path;
      outSize = size;
      return true;
    }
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
    relaxFixedLineHeight(into);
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
      else if (remote_images::enabled()) {
        ++view.unavailableRemoteImages_;
        if (view.exportWidth_ > 0 && remote_images::Store::instance().pending(src))
          view.pendingRemoteImages_.insert(src.trimmed());
      }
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
    relaxFixedLineHeight(into);
    into.insertText(QString(QChar::ObjectReplacementCharacter),
                    mathFormat(base, run.value(QStringLiteral("tex")).toString(),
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

  QTextTableFormat baseTableFormat(int segment, bool headerIsBody) const {
    QTextTableFormat tableFormat;
    tableFormat.setBorder(0);
    tableFormat.setMargin(0);
    tableFormat.setAlignment(Qt::AlignLeft);
    tableFormat.setBorderBrush(Qt::NoBrush);
    tableFormat.setCellSpacing(0);
    tableFormat.setCellPadding(0);
    tableFormat.setProperty(RoleProperty, RoleTable);
    tableFormat.setProperty(NodeProperty, currentNode);
    tableFormat.setProperty(SegmentProperty, segment);
    tableFormat.setProperty(HeaderIsBodyProperty, headerIsBody);
    return tableFormat;
  }

  void finishTable(QTextTable* table) {
    cursor = table->lastCursorPosition();
    cursor.movePosition(QTextCursor::NextBlock);
    insertSpacerBlock(cursor, 16);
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

    QTextTableFormat tableFormat = baseTableFormat(segment, true);
    // The full reading column, so long values wrap instead of scrolling.
    tableFormat.setWidth(QTextLength(QTextLength::PercentageLength, 100));
    tableFormat.setColumnWidthConstraints({QTextLength(QTextLength::FixedLength, keyWidth),
                                           QTextLength(QTextLength::VariableLength, 0)});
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
    finishTable(table);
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
      view.unavailableRemoteImages_ += surface.preview->unavailableRemoteImages();
      view.pendingRemoteImages_.unite(surface.preview->pendingRemoteImages());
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
          listMarkerText(ordered, start + index, depth, task, task && tasks.at(index).toBool());
      format.setTextIndent(listMarkerIndent(marker, task));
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
    cellBlock.setLineHeight(theme::bodyLineHeight(), QTextBlockFormat::FixedHeight);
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

    QTextTableFormat tableFormat =
        baseTableFormat(segment, block.value(QStringLiteral("headerIsBody")).toBool());
    tableFormat.setWidth(QTextLength(QTextLength::FixedLength, total));
    QList<QTextLength> constraints;
    for (qreal width : natural) constraints.append(QTextLength(QTextLength::FixedLength, width));
    tableFormat.setColumnWidthConstraints(constraints);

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
    finishTable(table);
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

