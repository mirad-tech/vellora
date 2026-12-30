#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextLayout>
#include <QUrl>
#include <algorithm>
#include <utility>

#include "theme.h"

using namespace docview;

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
    const VisibleListMarkers listMarkers = hideListMarkers(context, true);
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

