#include "document_view.h"
#include "document_view_internal.h"

#include <QAbstractTextDocumentLayout>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QVariantMap>
#include <QVector>
#include <QtMath>
#include <utility>

using namespace docview;

namespace {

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
// Links made in this session have no source offset; distinct negative ids
// keep two equal links next to each other apart when they are saved.
qlonglong nextNewWikiLinkId() {
  static qlonglong next = -1;
  return next--;
}
bool plainTextRange(QTextDocument* document, int from, int to) {
  for (int position = from; position < to; ++position) {
    const QTextCharFormat format = charFormatAt(document, position);
    if (format.isAnchor() || format.boolProperty(InlineCodeProperty) || isMathFormat(format) ||
        format.hasProperty(ImageSourceProperty) || format.boolProperty(ListMarkerProperty))
      return false;
  }
  return true;
}
int replaceWithWikiLink(QTextDocument* document, int start, int end, const QString& inner) {
  if (!plainTextRange(document, start, end)) return -1;
  QTextCharFormat format = charFormatAt(document, start);
  clearLinkFormat(format);
  setWikiLinkFormat(format, inner, nextNewWikiLinkId());
  QTextCursor range(document);
  range.setPosition(start);
  range.setPosition(end, QTextCursor::KeepAnchor);
  range.insertText(wikiDisplay(inner), format);
  return range.position();
}

}  // namespace

// ---------------------------------------------------------------------------
// Wiki links
// ---------------------------------------------------------------------------

bool DocumentView::isValidWikiInner(const QString& inner) {
  return validWikiInner(inner);
}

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
    bool exact = false;
    forEachWikiLinkSpan(block, [&](const WikiLinkSpan& span) {
      const QVariantMap reference = span.identity.toMap();
      QTextCursor found(document_);
      found.setPosition(span.start);
      found.setPosition(span.end, QTextCursor::KeepAnchor);
      // Links made in this session have negative ids: an id only ever names a
      // link the core counted.
      if (sourceId >= 0 && reference.value(QStringLiteral("sourceId"), -1).toLongLong() == sourceId) {
        byLabel = found;
        exact = true;
        return false;
      }
      if (byLabel.isNull() && !label.isEmpty() &&
          span.format.stringProperty(WikiLinkProperty).compare(label, Qt::CaseInsensitive) == 0)
        byLabel = found;
      return true;
    });
    if (exact) break;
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
  const int start = cursor_.position() - typed;
  int end = cursor_.position();
  if (!plainTextRange(document_, start, end)) return false;
  // Brackets already typed after the caret close this link.
  if (block.text().mid(local).startsWith(QStringLiteral("]]")) && plainTextRange(document_, end, end + 2))
    end += 2;
  QTextCursor edit(document_);
  edit.beginEditBlock();
  const int linkEnd = replaceWithWikiLink(document_, start, end, inner);
  edit.endEditBlock();
  if (linkEnd < 0) return false;
  cursor_ = QTextCursor(document_);
  cursor_.setPosition(linkEnd);
  typingContinuation_ = false;
  finishCaretAction();
  viewport()->update();
  return true;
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
  return replaceWithWikiLink(document_, block.position() + open, block.position() + local, inner);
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
    forEachWikiLinkSpan(block, [&](const WikiLinkSpan& span) {
      const QVariantMap reference = span.identity.toMap();
      const QString label = reference.value(QStringLiteral("label")).toString();
      const QString note = retarget(label);
      if (note.isEmpty()) return true;
      const QString inner = reference.value(QStringLiteral("textSource")).toString();
      const QString newInner = wikiRetarget(inner, note);
      if (newInner == inner) return true;
      QTextCharFormat format = span.format;
      const qlonglong id = reference.value(QStringLiteral("sourceId"), -1).toLongLong();
      setWikiLinkFormat(format, newInner, id);
      // Shown text that was the old target follows the new one.
      const QString text = span.shown == wikiDisplay(inner) ? wikiDisplay(newInner) : span.shown;
      changes.append({span.start, span.end, format, text});
      return true;
    });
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
