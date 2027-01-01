#include "source_view.h"
#include "document_view.h"
#include "motion.h"
#include "share_card.h"
#include "theme.h"
#include "ui_text.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPalette>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QHash>
#include <QTextBlock>
#include <QTextBlockUserData>
#include <QTextLayout>
#include <QTimer>
#include <QToolTip>
#include <QtMath>
#include <utility>

namespace {
constexpr int kMinBase64FoldLength = 32;
constexpr int kMaxMimeHeaderLength = 96;
constexpr int kTransientLayoutCacheMinBlockLength = 16384;

inline bool isBase64Char(QChar ch) {
  const ushort c = ch.unicode();
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
         c == '+' || c == '/' || c == '=' || c == '-' || c == '_';
}

inline bool isWordCharBeforeUri(QChar ch) {
  const ushort c = ch.unicode();
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

inline bool isMimeHeaderChar(QChar ch) {
  const ushort c = ch.unicode();
  if (c <= 0x20 || c >= 0x7f) return false;
  return c != '(' && c != ')' && c != '<' && c != '>' && c != '"' && c != '\'' && c != ',';
}

struct Base64Span {
  int uriStart = 0;
  int payloadStart = 0;
  int payloadEnd = 0;
  int decodedBytes = 0;
  quint64 key = 0;
  qreal chipWidth = 0.0;
  mutable QRectF cachedLocalRect;
};

struct Base64FoldData final : public QTextBlockUserData {
  QVector<Base64Span> spans;
  QSet<quint64> overrides;  // spans whose folded state differs from highlighter's default
  int blockTextLength = 0;
  mutable int rectCacheRevision = -1;
  mutable int rectCacheWrapWidth = -2;
  mutable int rectCacheLineCount = -1;
  mutable int rectCachePreeditPos = -1;
  mutable QString rectCachePreeditText;

  void invalidateRectCache() const {
    rectCacheRevision = -1;
    for (const Base64Span& span : spans) span.cachedLocalRect = {};
  }
};

inline QFont foldChipFont() {
  return theme::monoFont(12);
}

QString formatFoldChipLabel(int decodedBytes) {
  if (decodedBytes < 1024) {
    return QStringLiteral("\u2026 %1 B").arg(decodedBytes);
  }
  if (decodedBytes < 1024 * 1024) {
    const double kb = decodedBytes / 1024.0;
    return QStringLiteral("\u2026 %1 KB").arg(QString::number(kb, 'f', kb < 10.0 ? 1 : 0));
  }
  const double mb = decodedBytes / (1024.0 * 1024.0);
  return QStringLiteral("\u2026 %1 MB").arg(QString::number(mb, 'f', 1));
}

qreal measureFoldChipWidth(int decodedBytes) {
  const QFont font = foldChipFont();
  const qreal textW = QFontMetricsF(font).horizontalAdvance(formatFoldChipLabel(decodedBytes));
  return qCeil(textW + theme::scaled(14.0)) + theme::scaled(4.0);
}

quint64 computeSpanFingerprint(QStringView payload, int occurrence) {
  constexpr quint64 kOffsetBasis = 14695981039346656037ULL;
  constexpr quint64 kPrime = 1099511628211ULL;
  quint64 h = kOffsetBasis;
  auto mix = [&](quint64 v) {
    h ^= v;
    h *= kPrime;
  };
  const int len = int(payload.size());
  mix(quint64(len));
  const int head = qMin(len, 24);
  for (int i = 0; i < head; ++i) mix(payload[i].unicode());
  const int tailStart = qMax(head, len - 24);
  for (int i = tailStart; i < len; ++i) mix(payload[i].unicode());
  mix(quint64(occurrence) + 1);
  return h;
}

QVector<Base64Span> findBase64Spans(QStringView text, int minLength = kMinBase64FoldLength) {
  QVector<Base64Span> spans;
  QHash<quint64, int> occurrences;
  static constexpr QStringView kPrefix = u"data:image/";
  static constexpr QStringView kMarker = u";base64,";
  qsizetype pos = text.indexOf(kPrefix, 0, Qt::CaseInsensitive);
  if (pos < 0) return spans;

  const qsizetype size = text.size();
  while (pos >= 0 && pos < size) {
    if (pos > 0 && isWordCharBeforeUri(text[pos - 1])) {
      pos = text.indexOf(kPrefix, pos + kPrefix.size(), Qt::CaseInsensitive);
      continue;
    }
    const qsizetype subtypeStart = pos + kPrefix.size();
    const qsizetype headerLimit = qMin(size, subtypeStart + kMaxMimeHeaderLength);
    qsizetype markerPos = -1;
    bool validHeader = false;
    for (qsizetype i = subtypeStart; i < headerLimit; ++i) {
      if (i + kMarker.size() <= size &&
          text.sliced(i, kMarker.size()).compare(kMarker, Qt::CaseInsensitive) == 0) {
        markerPos = i;
        validHeader = (i > subtypeStart);
        break;
      }
      if (!isMimeHeaderChar(text[i])) break;
    }
    if (!validHeader || markerPos < 0) {
      pos = text.indexOf(kPrefix, subtypeStart, Qt::CaseInsensitive);
      continue;
    }

    const qsizetype payloadStart = markerPos + kMarker.size();
    qsizetype payloadEnd = payloadStart;
    while (payloadEnd < size && isBase64Char(text[payloadEnd])) ++payloadEnd;
    const qsizetype payloadLen = payloadEnd - payloadStart;
    if (payloadLen >= minLength) {
      int pad = 0;
      if (payloadLen >= 1 && text[payloadEnd - 1] == QLatin1Char('=')) ++pad;
      if (payloadLen >= 2 && text[payloadEnd - 2] == QLatin1Char('=')) ++pad;
      const int decodedBytes = qMax(0, int((payloadLen * 3) / 4) - pad);
      const QStringView payload = text.sliced(payloadStart, payloadLen);
      const quint64 first = computeSpanFingerprint(payload, 0);
      const int occurrence = occurrences[first]++;
      const quint64 key = occurrence ? computeSpanFingerprint(payload, occurrence) : first;
      spans.append(Base64Span{int(pos), int(payloadStart), int(payloadEnd), decodedBytes, key, 0.0});
    }
    pos = text.indexOf(kPrefix, qMax(payloadEnd, subtypeStart), Qt::CaseInsensitive);
  }
  return spans;
}

struct FoldFontMetrics {
  QFont slotFont;
  QFont zeroFont;
  QFont::SpacingType zeroSpacingType = QFont::AbsoluteSpacing;
  qreal zeroSpacing = 0.0;
  qreal slotBaseAdvance = 0.0;
  QTextCharFormat slotBaseFormat;
  QTextCharFormat hiddenFormat;
  qreal chipFontHeight = 0.0;
};

FoldFontMetrics computeFoldFontMetrics(const QFont& baseMono) {
  static const QString kAlphabet =
      QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=_-");
  const QString sample256(256, QLatin1Char('A'));

  auto evaluate = [&](const QFont& font, QFont::SpacingType type, qreal spacing) -> qreal {
    QFont probe = font;
    probe.setLetterSpacing(type, spacing);
    const QFontMetricsF fm(probe);
    for (QChar ch : kAlphabet) {
      if (fm.horizontalAdvance(ch) < -1e-4) return -1.0;
    }
    const qreal total = fm.horizontalAdvance(sample256);
    if (total < -1e-4) return -1.0;
    return total;
  };

  auto buildCandidate = [&](bool noFontMerging) {
    FoldFontMetrics metrics;
    auto configure = [&](QFont& font) {
      font.setKerning(false);
      // Skip HarfBuzz OpenType shaping (and multi-font fallback when valid)
      // for invisible ASCII Base64 fold runs.
      int strategy = int(font.styleStrategy()) | int(QFont::PreferNoShaping);
      if (noFontMerging) strategy |= int(QFont::NoFontMerging);
      font.setStyleStrategy(static_cast<QFont::StyleStrategy>(strategy));
    };

    QFont tiny = baseMono;
    tiny.setPixelSize(1);
    configure(tiny);

    const QFontMetricsF tinyFm(tiny);
    qreal minTiny = 1e9;
    qreal maxTiny = 0.0;
    for (QChar ch : kAlphabet) {
      const qreal adv = tinyFm.horizontalAdvance(ch);
      minTiny = qMin(minTiny, adv);
      maxTiny = qMax(maxTiny, adv);
    }
    if (minTiny > maxTiny) minTiny = 0.0;
    metrics.slotFont = tiny;
    metrics.slotBaseAdvance = maxTiny;

    qreal bestTotal = 1e9;
    QFont bestFont = tiny;
    QFont::SpacingType bestType = QFont::PercentageSpacing;
    qreal bestSpacing = 0.02;

    if (const qreal t = evaluate(tiny, QFont::PercentageSpacing, 0.02); t >= 0.0 && t < bestTotal) {
      bestTotal = t;
      bestFont = tiny;
      bestType = QFont::PercentageSpacing;
      bestSpacing = 0.02;
    }

    if (bestTotal > 0.01 && minTiny > 0.0) {
      for (int step = 0; step <= 4; ++step) {
        const qreal sp = -(minTiny - step / 64.0);
        if (const qreal t = evaluate(tiny, QFont::AbsoluteSpacing, sp); t >= 0.0 && t < bestTotal) {
          bestTotal = t;
          bestFont = tiny;
          bestType = QFont::AbsoluteSpacing;
          bestSpacing = sp;
          break;
        }
      }
    }

    if (bestTotal > 0.01) {
      QFont normal = baseMono;
      configure(normal);
      const QFontMetricsF normalFm(normal);
      qreal minNorm = 1e9;
      for (QChar ch : kAlphabet) minNorm = qMin(minNorm, normalFm.horizontalAdvance(ch));
      if (minNorm > 0.0 && minNorm < 1e8) {
        for (int step = 0; step <= 4; ++step) {
          const qreal sp = -(minNorm - step / 64.0);
          if (const qreal t = evaluate(normal, QFont::AbsoluteSpacing, sp); t >= 0.0 && t < bestTotal) {
            bestTotal = t;
            bestFont = normal;
            bestType = QFont::AbsoluteSpacing;
            bestSpacing = sp;
            break;
          }
        }
      }
    }

    metrics.zeroFont = bestFont;
    metrics.zeroSpacingType = bestType;
    metrics.zeroSpacing = bestSpacing;
    return std::pair<FoldFontMetrics, qreal>{std::move(metrics), bestTotal};
  };

  auto [metrics, bestTotal] = buildCandidate(true);
  if (bestTotal > 0.01) {
    auto [fallback, fallbackTotal] = buildCandidate(false);
    if (fallbackTotal < bestTotal) metrics = std::move(fallback);
  }

  metrics.slotBaseFormat.setFont(metrics.slotFont, QTextCharFormat::FontPropertiesAll);
  metrics.slotBaseFormat.setForeground(Qt::transparent);
  metrics.slotBaseFormat.setFontLetterSpacingType(QFont::AbsoluteSpacing);

  metrics.hiddenFormat.setFont(metrics.zeroFont, QTextCharFormat::FontPropertiesAll);
  metrics.hiddenFormat.setForeground(Qt::transparent);
  metrics.hiddenFormat.setFontLetterSpacingType(metrics.zeroSpacingType);
  metrics.hiddenFormat.setFontLetterSpacing(metrics.zeroSpacing);

  metrics.chipFontHeight = QFontMetricsF(foldChipFont()).height();
  return metrics;
}

inline bool rangesIntersect(int aStart, int aEnd, int bStart, int bEnd) {
  return aStart < bEnd && bStart < aEnd;
}

bool formatRangesEqual(const QList<QTextLayout::FormatRange>& a,
                       const QList<QTextLayout::FormatRange>& b) {
  if (a.size() != b.size()) return false;
  for (int i = 0; i < a.size(); ++i) {
    if (a[i].start != b[i].start || a[i].length != b[i].length || a[i].format != b[i].format) {
      return false;
    }
  }
  return true;
}

// QPlainTextDocumentLayout ignores QTextBlockFormat::lineHeight. Keep the
// native plain-text editor (IME, undo, selection) while assigning CSS line boxes.
class SourceDocumentLayout final : public QPlainTextDocumentLayout {
 public:
  explicit SourceDocumentLayout(QTextDocument* document) : QPlainTextDocumentLayout(document) {}
  std::function<void(const QTextBlock&)> beforeBlockLayout;
  std::function<void(int, int, int)> beforeDocumentChanged;
  void syncSize() { emit documentSizeChanged(documentSize()); }
  QRectF blockBoundingRect(const QTextBlock& block) const override {
    if (beforeBlockLayout) beforeBlockLayout(block);
    QRectF bounds = QPlainTextDocumentLayout::blockBoundingRect(block);
    if (!block.isVisible()) return bounds;
    QTextLayout* layout = block.layout();
    const qreal lineBox = theme::scaled(23.8);
    for (int index = 0; index < layout->lineCount(); ++index) {
      QTextLine line = layout->lineAt(index);
      line.setPosition(QPointF(line.x(), index * lineBox + (lineBox - line.height()) / 2));
    }
    bounds.setHeight(qMax(1, layout->lineCount()) * lineBox);
    return bounds;
  }

 protected:
  void documentChanged(int from, int charsRemoved, int charsAdded) override {
    if (beforeDocumentChanged) beforeDocumentChanged(from, charsRemoved, charsAdded);
    QPlainTextDocumentLayout::documentChanged(from, charsRemoved, charsAdded);
  }
};
}  // namespace

// Store two layout ranges per image. QSyntaxHighlighter would allocate a
// QTextCharFormat for every character of a potentially multi-MiB payload.
class SourceView::Base64FoldHighlighter final : public QObject {
 public:
  explicit Base64FoldHighlighter(QTextDocument* document) : QObject(document) {}

  void updateMetrics(const QFont& baseMono) {
    metrics_ = computeFoldFontMetrics(baseMono);
    metricsReady_ = true;
  }

  qreal chipFontHeight() const { return metricsReady_ ? metrics_.chipFontHeight : 0.0; }

  bool defaultFolded() const { return defaultFolded_; }
  void setDefaultFolded(bool folded) { defaultFolded_ = folded; }

  bool isSpanFolded(const Base64FoldData* data, quint64 key) const {
    const bool overridden = data && data->overrides.contains(key);
    return overridden ? !defaultFolded_ : defaultFolded_;
  }

  bool hasFoldedSpan(const Base64FoldData* data) const {
    if (!data || data->spans.isEmpty()) return false;
    for (const Base64Span& span : data->spans) {
      if (isSpanFolded(data, span.key)) return true;
    }
    return false;
  }

  QList<QTextLayout::FormatRange> buildFoldFormats(const QTextBlock& block,
                                                   int preeditPos = -1,
                                                   int preeditLen = 0) {
    QList<QTextLayout::FormatRange> formats;
    const auto* data = static_cast<const Base64FoldData*>(block.userData());
    if (!data || data->spans.isEmpty()) return formats;
    if (!metricsReady_) updateMetrics(block.document()->defaultFont());

    const bool hasPreedit = preeditPos >= 0 && preeditLen > 0;
    for (const Base64Span& span : std::as_const(data->spans)) {
      if (!isSpanFolded(data, span.key)) continue;
      const int payloadLen = span.payloadEnd - span.payloadStart;
      if (payloadLen <= 0) continue;

      const int shift = (hasPreedit && span.payloadStart >= preeditPos) ? preeditLen : 0;
      const int layoutStart = span.payloadStart + shift;

      QTextCharFormat slotFmt = metrics_.slotBaseFormat;
      slotFmt.setFontLetterSpacing(qMax<qreal>(0.0, span.chipWidth - metrics_.slotBaseAdvance));
      formats.append({layoutStart, 1, slotFmt});

      if (payloadLen > 1) {
        if (hasPreedit && preeditPos > span.payloadStart && preeditPos < span.payloadEnd) {
          const int beforeLen = preeditPos - (span.payloadStart + 1);
          if (beforeLen > 0) formats.append({span.payloadStart + 1, beforeLen, metrics_.hiddenFormat});
          const int afterLen = span.payloadEnd - preeditPos;
          if (afterLen > 0) formats.append({preeditPos + preeditLen, afterLen, metrics_.hiddenFormat});
        } else {
          formats.append({layoutStart + 1, payloadLen - 1, metrics_.hiddenFormat});
        }
      }
    }
    return formats;
  }

  void applyFoldFormats(QTextBlock block, bool preservePreeditFormats = true) {
    QTextLayout* layout = block.layout();
    if (!layout) return;
    const int preeditPos = layout->preeditAreaPosition();
    const int preeditLen = int(layout->preeditAreaText().size());
    const auto existing = layout->formats();

    QList<QTextLayout::FormatRange> preeditFormats;
    if (preservePreeditFormats && preeditPos >= 0 && preeditLen > 0) {
      const int preeditEnd = preeditPos + preeditLen;
      for (const auto& range : existing) {
        if (range.length <= 0) continue;
        if (range.start >= preeditPos && range.start + range.length <= preeditEnd) {
          preeditFormats.append(range);
        }
      }
    }

    QList<QTextLayout::FormatRange> combined = buildFoldFormats(block, preeditPos, preeditLen);
    combined.append(preeditFormats);
    if (!formatRangesEqual(combined, existing)) {
      layout->setFormats(combined);
      layout->clearLayout();
    }
  }

  void rehighlightBlock(QTextBlock block) {
    auto* data = static_cast<Base64FoldData*>(block.userData());
    const QString text = block.text();
    QVector<Base64Span> spans = findBase64Spans(text);
    if (spans.isEmpty()) {
      if (data) {
        block.setUserData(nullptr);
        applyFoldFormats(block, true);
      }
      return;
    }
    if (!metricsReady_) updateMetrics(block.document()->defaultFont());
    if (!data) {
      data = new Base64FoldData();
      block.setUserData(data);
    }

    QSet<quint64> nextOverrides;
    const bool sameCount = data->spans.size() == spans.size();
    for (int i = 0; i < spans.size(); ++i) {
      spans[i].chipWidth = measureFoldChipWidth(spans[i].decodedBytes);
      const quint64 key = spans[i].key;
      if (data->overrides.contains(key)) {
        nextOverrides.insert(key);
      } else if (sameCount) {
        const quint64 oldKey = data->spans[i].key;
        if (oldKey != key && data->overrides.contains(oldKey)) {
          // Preserve explicit fold/unfold state while the user edits an image.
          nextOverrides.insert(key);
        }
      }
    }
    data->spans = std::move(spans);
    data->overrides = std::move(nextOverrides);
    data->blockTextLength = int(text.size());
    data->invalidateRectCache();

    applyFoldFormats(block, true);
  }

 private:
  bool defaultFolded_ = true;
  bool metricsReady_ = false;
  FoldFontMetrics metrics_;
};

SourceView::SourceView(QWidget* parent) : QPlainTextEdit(parent) {
  transientCacheReleaseTimer_ = new QTimer(this);
  transientCacheReleaseTimer_->setSingleShot(true);
  connect(transientCacheReleaseTimer_, &QTimer::timeout, this, [this] {
    disarmTransientLayoutCache();
  });
  auto* docLayout = new SourceDocumentLayout(document());
  docLayout->beforeBlockLayout = [this](const QTextBlock& block) {
    if (inInputMethodEvent_ && base64Highlighter_ && block.isValid() && block.userData()) {
      base64Highlighter_->applyFoldFormats(block, true);
    }
    if (base64Highlighter_ && block.isValid() && block.layout() && block.layout()->lineCount() == 0) {
      armTransientLayoutCache(block);
    }
  };
  docLayout->beforeDocumentChanged = [this](int from, int /*charsRemoved*/, int charsAdded) {
    if (!base64Highlighter_ || !isVisible()) return;
    const QTextBlock block = document()->findBlock(from);
    if (block.isValid() && from + charsAdded <= block.position() + block.length()) {
      armTransientLayoutCache(block);
    }
  };
  document()->setDocumentLayout(docLayout);
  connect(document(), &QTextDocument::contentsChange, this, [this](int start, int charsRemoved, int charsAdded) {
    if (signalsBlocked()) return; // setMarkdown handles bulk replacement below.
    if (tryFastUpdateBase64OnEdit(start, charsRemoved, charsAdded)) return;
    if (transientCachedBlockNumber_ >= 0) disarmTransientLayoutCache();
    for (auto block = document()->findBlock(start); block.isValid() && block.position() <= start + charsAdded;
         block = block.next()) {
      if (charsRemoved == 0) {
        if (const auto* data = static_cast<const Base64FoldData*>(block.userData())) {
          const int newBlockLen = qMax(0, block.length() - 1);
          if (start - block.position() == newBlockLen && newBlockLen == data->blockTextLength) {
            // Newline-leading insertion right after this block left its text untouched.
            continue;
          }
        }
      }
      if (!block.userData() && (block.length() < kMinBase64FoldLength ||
          !block.text().contains(QLatin1String("data:image/"), Qt::CaseInsensitive))) continue;
      if (!base64Highlighter_) base64Highlighter_ = new Base64FoldHighlighter(document());
      base64Highlighter_->rehighlightBlock(block);
    }
  });
  viewport()->setMouseTracking(true);
  setFrameShape(QFrame::NoFrame);
  setLineWrapMode(QPlainTextEdit::WidgetWidth);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  document()->setDocumentMargin(0);
  applyTextSize();
  theme::onColorSchemeChanged(this, &SourceView::applyTheme);
  connect(this, &QPlainTextEdit::selectionChanged, this, &SourceView::updateSelectionPalette);
  connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
    QTimer::singleShot(0, this, [this] { rebuildMargins(); });
  });
  connect(verticalScrollBar(), &QScrollBar::actionTriggered, this, [this] {
    if (verticalScrollBar()->sliderPosition() == 0 && topInset_ != 32) restoreTopInset(32);
  });
}

void SourceView::applyTheme() {
  setStyleSheet(QStringLiteral(
                    "QPlainTextEdit { background: %1; color: %2; border: 0;"
                    "  font-family: %3; font-size: %4px; }")
                    .arg(theme::surface().name(), theme::text().name(),
                         theme::cssFamilies(theme::monoFamilies()))
                    .arg(theme::monoFont(14).pixelSize()) +
                theme::verticalScrollBarCss(true) + theme::horizontalScrollBarCss());
  updateSelectionPalette();
  viewport()->update();
}

void SourceView::applyTextSize() {
  const QFont mono = theme::monoFont(14);
  setTabStopDistance(QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')) * tabSpaces_);
  document()->setDefaultFont(mono);
  if (base64Highlighter_) {
    disarmTransientLayoutCache();
    base64Highlighter_->updateMetrics(mono);
    bool touched = false;
    for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
      if (auto* data = static_cast<Base64FoldData*>(block.userData())) {
        if (data->blockTextLength == qMax(0, block.length() - 1)) {
          for (Base64Span& span : data->spans) {
            span.chipWidth = measureFoldChipWidth(span.decodedBytes);
          }
          data->invalidateRectCache();
          base64Highlighter_->applyFoldFormats(block, true);
        } else {
          base64Highlighter_->rehighlightBlock(block);
        }
        touched = true;
      }
    }
    if (touched) {
      if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout())) {
        static_cast<SourceDocumentLayout*>(plain)->syncSize();
      }
    }
  }
  setFont(mono);
  applyTheme();
  rebuildMargins();
}

void SourceView::setTabSpaces(int spaces) {
  if (spaces == tabSpaces_) return;
  tabSpaces_ = spaces;
  setTabStopDistance(QFontMetricsF(theme::monoFont(14)).horizontalAdvance(QLatin1Char(' ')) * tabSpaces_);
}

void SourceView::setWrapLines(bool wrap) {
  if (wrap == (lineWrapMode() == QPlainTextEdit::WidgetWidth)) return;
  setLineWrapMode(wrap ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
  setHorizontalScrollBarPolicy(wrap ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
  rebuildMargins();
}

void SourceView::setExtraSelections(const QList<QTextEdit::ExtraSelection>& selections) {
  currentSearchMatch_ = QTextCursor();
  for (const auto& selection : selections) {
    if (selection.format.background().color() == theme::searchCurrentBg() &&
        selection.format.foreground().color() == theme::searchCurrentText()) {
      currentSearchMatch_ = selection.cursor;
      break;
    }
  }
  QPlainTextEdit::setExtraSelections(selections);
  updateSelectionPalette();
}

QVector<QRectF> SourceView::activeSearchMatchRects() const {
  QVector<QRectF> result;
  if (currentSearchMatch_.isNull() || !currentSearchMatch_.hasSelection()) return result;
  doc_layout::forEachLineSliceRect(
      document(), currentSearchMatch_.selectionStart(), currentSearchMatch_.selectionEnd(),
      [this](const QTextBlock& block) { return blockBoundingGeometry(block).translated(contentOffset()); },
      [&](const QTextBlock&, const QRectF& rect) { result.append(rect); });
  if (base64Highlighter_) {
    const int matchStart = currentSearchMatch_.selectionStart();
    const int matchEnd = currentSearchMatch_.selectionEnd();
    for (QTextBlock block = document()->findBlock(matchStart);
         block.isValid() && block.position() < matchEnd; block = block.next()) {
      const auto* data = static_cast<const Base64FoldData*>(block.userData());
      if (!data) continue;
      for (int i = 0; i < data->spans.size(); ++i) {
        const auto& span = data->spans.at(i);
        if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
        const int absStart = block.position() + span.payloadStart;
        const int absEnd = block.position() + span.payloadEnd;
        if (!rangesIntersect(matchStart, matchEnd, absStart, absEnd)) continue;
        const QRectF chip = chipRectForSpan(block, i);
        if (!chip.isValid()) continue;
        bool covered = false;
        for (const QRectF& existing : result) {
          if (existing.width() >= 4.0 && existing.intersects(chip)) {
            covered = true;
            break;
          }
        }
        if (!covered) result.append(chip);
      }
    }
  }
  return result;
}

void SourceView::scrollSearchMatchDown(int pixels) {
  // The native scrollbar counts visual lines; SourceDocumentLayout spaces them at 23.8px.
  verticalScrollBar()->setValue(verticalScrollBar()->value() - qCeil(pixels / theme::scaled(23.8)));
}

void SourceView::updateSelectionPalette() {
  // Native selection paints over ExtraSelections. Preserve the active search
  // colour only for its exact range; unrelated user selections stay warm neutral.
  const QTextCursor selected = textCursor();
  const bool active = selected.hasSelection() && !currentSearchMatch_.isNull() &&
      selected.document() == currentSearchMatch_.document() &&
      selected.selectionStart() == currentSearchMatch_.selectionStart() &&
      selected.selectionEnd() == currentSearchMatch_.selectionEnd();
  QPalette colours = theme::selectionPalette(
      palette(), active ? theme::searchCurrentBg() : theme::selectionBg(),
      active ? theme::searchCurrentText() : theme::selectionText());
  colours.setColor(QPalette::Text, theme::text());
  colours.setColor(QPalette::Base, theme::surface());
  if (colours != palette()) setPalette(colours);
}

void SourceView::rebuildMargins() {
  // Same column model as the reading view: the 800px column is centred in the
  // window. Bottom padding must not shorten the editable viewport itself:
  // the user's source workspace extends to the application's lower edge.
  const int layoutWidth = width() - (verticalScrollBar()->isVisible() ? verticalScrollBar()->width() : 0);
  const int side = theme::readingColumn(layoutWidth, window()->width() < 760).side;
  // Unwrapped, long lines run on to the window's edge rather than stopping
  // short at the reading column's.
  const bool wrap = lineWrapMode() != QPlainTextEdit::NoWrap;
  const QMargins wanted(side, topInset_, wrap ? side : 0, 0);
  if (wanted == viewportMargins()) return;
  setViewportMargins(wanted.left(), wanted.top(), wanted.right(), wanted.bottom());
}

void SourceView::resizeEvent(QResizeEvent* event) {
  QPlainTextEdit::resizeEvent(event);
  if (!marginPending_) {
    marginPending_ = true;
    QTimer::singleShot(0, this, [this] {
      marginPending_ = false;
      rebuildMargins();
    });
  }
}

void SourceView::setMarkdown(const QString& text) {
  const QSignalBlocker blocker(this);
  restoreTopInset(32);
  hoveredChip_ = {};
  pressedChip_ = {};
  preeditBlockNumber_ = -1;
  disarmTransientLayoutCache();
  delete base64Highlighter_;
  base64Highlighter_ = nullptr;
  setPlainText(text);
  if (text.contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
    base64Highlighter_ = new Base64FoldHighlighter(document());
    syncBase64FoldsNow();
  }

  document()->setModified(false);
  verticalScrollBar()->setValue(0);
}

void SourceView::replaceAllUndoable(const QString& text) {
  if (text == toPlainText()) return;
  const int prevScroll = verticalScrollBar() ? verticalScrollBar()->value() : 0;
  const int prevPos = textCursor().position();
  const int prevAnchor = textCursor().anchor();
  hoveredChip_ = {};
  pressedChip_ = {};
  preeditBlockNumber_ = -1;
  disarmTransientLayoutCache();

  QTextCursor edit(document());
  edit.beginEditBlock();
  edit.select(QTextCursor::Document);
  edit.insertText(text);
  edit.endEditBlock();

  if (!base64Highlighter_ && text.contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
    base64Highlighter_ = new Base64FoldHighlighter(document());
  }
  syncBase64FoldsNow();
  rebuildMargins();

  const int maxPos = qMax(0, document()->characterCount() - 1);
  QTextCursor restored(document());
  restored.setPosition(qBound(0, prevAnchor, maxPos));
  restored.setPosition(qBound(0, prevPos, maxPos),
                       prevAnchor == prevPos ? QTextCursor::MoveAnchor : QTextCursor::KeepAnchor);
  if (!restored.hasSelection()) {
    clampCursorOutsideFoldedSpan(restored, 0);
  }
  setTextCursor(restored);

  if (QScrollBar* bar = verticalScrollBar()) {
    bar->setValue(qBound(bar->minimum(), prevScroll, bar->maximum()));
  }
  viewport()->update();
}

void SourceView::cut() {
  if (!isReadOnly() && base64Highlighter_) {
    QTextCursor cursor = textCursor();
    if (expandSelectionToCoverFoldedSpans(cursor)) {
      setTextCursor(cursor);
    }
  }
  QPlainTextEdit::cut();
}

bool SourceView::prepareForInsertion() {
  return prepareForInsertion({}, false);
}

bool SourceView::prepareForInsertion(QStringView text, bool allowPreedit) {
  return canInsertAtCursor(textCursor(), text, allowPreedit ? Insertion::Preedit : Insertion::Edit);
}

// Where `text` inserted at the collapsed `cursor` lands, judged against the
// folds as they are now, without touching the live cursor: -1 when a folded
// payload refuses it.
int SourceView::resolveInsertionPosition(const QTextCursor& cursor, QStringView text, Insertion mode) const {
  const int position = cursor.position();
  if (!base64Highlighter_) return position;
  const QTextBlock block = cursor.block();
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data) return position;
  const int rel = cursor.positionInBlock();
  for (const Base64Span& span : data->spans) {
    if (rel < span.payloadStart || rel > span.payloadEnd ||
        !base64Highlighter_->isSpanFolded(data, span.key)) continue;
    // Both visual edges still belong to the URL. Even appending a Base64 char
    // would silently extend the folded payload on the next scan.
    const int end = block.position() + span.payloadEnd;
    if (document()->characterAt(end) == QLatin1Char(')')) return end + 1;
    // At a non-')' trailing edge, preedit or non-Base64-leading text
    // (space, Enter, Chinese, punctuation, etc.) cannot extend the payload.
    if (rel == span.payloadEnd && (mode == Insertion::Preedit || (!text.isEmpty() && !isBase64Char(text.front())))) {
      return position;
    }
    return -1;
  }
  return position;
}

bool SourceView::canInsertAtCursor(QTextCursor cursor, QStringView text, Insertion mode) {
  if (isReadOnly()) return false;
  if (!base64Highlighter_) return true;
  const bool edit = mode == Insertion::Edit || mode == Insertion::Preedit;
  if (cursor.hasSelection()) {
    if (edit && expandSelectionToCoverFoldedSpans(cursor)) {
      setTextCursor(cursor);
    }
    return true;
  }
  const int target = resolveInsertionPosition(cursor, text, mode);
  if (target < 0) {
    if (mode != Insertion::Drag) {
      QToolTip::showText(viewport()->mapToGlobal(cursorRect(cursor).bottomLeft()),
                         ui::tr("请先展开 Base64 图片再编辑。"), this);
    }
    return false;
  }
  if (edit && target != cursor.position()) {
    cursor.setPosition(target);
    setTextCursor(cursor);
  }
  return true;
}

void SourceView::dragEnterEvent(QDragEnterEvent* event) {
  if (isReadOnly() || !event->mimeData() || !event->mimeData()->hasText() ||
      event->mimeData()->text().isEmpty()) {
    return event->ignore();
  }
  QPlainTextEdit::dragEnterEvent(event);
}

void SourceView::dragMoveEvent(QDragMoveEvent* event) {
  handleDrop(event, Insertion::Drag);
}

void SourceView::dropEvent(QDropEvent* event) {
  handleDrop(event, Insertion::Drop);
}

// Moving text within the view. Qt removes the dragged selection first and
// then inserts at the drop point, but the folds still hold the offsets from
// before the removal, so on the same line as a folded image the insertion
// could land inside its Base64 or be refused after the text was already gone.
// Here the destination is resolved before anything changes, and the removal
// and insertion form one undo step.
void SourceView::handleDrop(QDropEvent* event, Insertion mode) {
  const auto* mime = event->mimeData();
  if (isReadOnly() || !mime || !mime->hasText()) return event->ignore();
  QString text = mime->text();
  if (text.isEmpty()) return event->ignore();
  auto* drag = mode == Insertion::Drag ? static_cast<QDragMoveEvent*>(event) : nullptr;
  QTextCursor edit = textCursor();
  const auto dest = cursorForPosition(event->position().toPoint());
  if (!base64Highlighter_ || event->proposedAction() != Qt::MoveAction || !edit.hasSelection() ||
      (event->source() != this && event->source() != viewport())) {
    if (!canInsertAtCursor(dest, text, mode)) return event->ignore();
    if (drag) return QPlainTextEdit::dragMoveEvent(drag);
    return QPlainTextEdit::dropEvent(event);
  }

  if (!drag) {
    QDragLeaveEvent leave;
    QPlainTextEdit::dragLeaveEvent(&leave);
  }
  const bool expanded = expandSelectionToCoverFoldedSpans(edit);
  const auto inPlace = [&](int pos) { return pos >= edit.selectionStart() && pos <= edit.selectionEnd(); };
  if (inPlace(dest.position())) return event->ignore();
  // Only the leading character matters at a bare URI boundary. Don't copy
  // megabytes of expanded Base64 on every mouse move.
  const QChar first = expanded ? document()->characterAt(edit.selectionStart()) : text.front();
  const int target = resolveInsertionPosition(dest, QStringView(&first, 1), mode);
  if (inPlace(target)) return event->ignore();
  if (drag) {
    if (target < 0) return event->ignore();
    return QPlainTextEdit::dragMoveEvent(drag);
  }
  if (target < 0) {
    QToolTip::showText(viewport()->mapToGlobal(cursorRect(dest).bottomLeft()),
                       ui::tr("请先展开 Base64 图片再编辑。"), this);
    return event->ignore();
  }
  if (expanded) text = edit.selectedText();
  text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
  // Follows the removal: text taken from before the target shifts it left.
  QTextCursor insertion(document());
  insertion.setPosition(target);
  edit.beginEditBlock();
  edit.removeSelectedText();
  edit.setPosition(insertion.position());
  edit.insertText(text);
  edit.endEditBlock();
  setTextCursor(edit);
  ensureCursorVisible();
  event->setDropAction(Qt::MoveAction);
  event->accept();
}

void SourceView::insertFromMimeData(const QMimeData* source) {
  const QString text = source ? source->text() : QString();
  if (!prepareForInsertion(text, false)) return;
  QPlainTextEdit::insertFromMimeData(source);
}

bool SourceView::tryFastUpdateBase64OnEdit(int start, int charsRemoved, int charsAdded) {
  if (!base64Highlighter_) return false;
  QTextBlock block = document()->findBlock(start);
  if (!block.isValid()) return false;
  auto* data = static_cast<Base64FoldData*>(block.userData());
  if (!data || data->spans.isEmpty()) return false;

  const int blockPos = block.position();
  const int newBlockLen = qMax(0, block.length() - 1);
  const int relStart = start - blockPos;
  if (relStart < 0 || relStart + charsAdded > newBlockLen) return false;
  if (data->blockTextLength - charsRemoved + charsAdded != newBlockLen) return false;

  const int relOldEnd = relStart + charsRemoved;
  const int delta = charsAdded - charsRemoved;

  for (const Base64Span& span : std::as_const(data->spans)) {
    if (relOldEnd <= span.uriStart) {
      if (relOldEnd == span.uriStart) {
        const int newUriStart = span.uriStart + delta;
        if (newUriStart > 0 && isWordCharBeforeUri(document()->characterAt(blockPos + newUriStart - 1))) {
          return false;
        }
      }
    } else if (relStart >= span.payloadEnd) {
      if (relStart == span.payloadEnd) {
        if (span.payloadEnd < newBlockLen &&
            isBase64Char(document()->characterAt(blockPos + span.payloadEnd))) {
          return false;
        }
      }
    } else {
      return false;
    }
  }

  // Check only the tiny neighborhood around the edit for newly formed "data:image/".
  const int probeStart = qMax(0, relStart - 16);
  const int probeEnd = qMin(newBlockLen, relStart + charsAdded + 16);
  if (probeEnd > probeStart) {
    QString local;
    local.reserve(probeEnd - probeStart);
    for (int i = probeStart; i < probeEnd; ++i) {
      local.append(document()->characterAt(blockPos + i));
    }
    static constexpr QStringView kPrefix = u"data:image/";
    qsizetype hit = local.indexOf(kPrefix, 0, Qt::CaseInsensitive);
    while (hit >= 0) {
      const int relHit = probeStart + int(hit);
      bool matchesExisting = false;
      for (const Base64Span& span : std::as_const(data->spans)) {
        const int shiftedUriStart = (relOldEnd <= span.uriStart) ? (span.uriStart + delta) : span.uriStart;
        if (relHit == shiftedUriStart) {
          matchesExisting = true;
          break;
        }
      }
      if (!matchesExisting) return false;
      hit = local.indexOf(kPrefix, hit + kPrefix.size(), Qt::CaseInsensitive);
    }
  }

  for (Base64Span& span : data->spans) {
    if (relOldEnd <= span.uriStart) {
      span.uriStart += delta;
      span.payloadStart += delta;
      span.payloadEnd += delta;
    }
  }
  data->blockTextLength = newBlockLen;
  data->invalidateRectCache();
  base64Highlighter_->applyFoldFormats(block, true);
  return true;
}

bool SourceView::clampCursorOutsideFoldedSpan(QTextCursor& cursor, int direction) const {
  if (!base64Highlighter_) return false;
  const QTextBlock block = cursor.block();
  if (!block.isValid()) return false;
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data || data->spans.isEmpty()) return false;

  const int rel = cursor.positionInBlock();
  for (const Base64Span& span : data->spans) {
    if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
    if (rel > span.payloadStart && rel < span.payloadEnd) {
      int targetRel = span.payloadEnd;
      if (direction < 0) {
        targetRel = span.payloadStart;
      } else if (direction == 0) {
        targetRel = (rel - span.payloadStart <= span.payloadEnd - rel) ? span.payloadStart : span.payloadEnd;
      }
      cursor.setPosition(block.position() + targetRel,
                         cursor.hasSelection() ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
      return true;
    }
  }
  return false;
}

bool SourceView::expandSelectionToCoverFoldedSpans(QTextCursor& cursor) const {
  if (!base64Highlighter_ || !cursor.hasSelection()) return false;
  const int origStart = cursor.selectionStart();
  const int origEnd = cursor.selectionEnd();
  int newStart = origStart;
  int newEnd = origEnd;

  for (QTextBlock block = document()->findBlock(origStart);
       block.isValid() && block.position() < origEnd; block = block.next()) {
    const auto* data = static_cast<const Base64FoldData*>(block.userData());
    if (!data || data->spans.isEmpty()) continue;
    for (const Base64Span& span : data->spans) {
      if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
      const int absUriStart = block.position() + span.uriStart;
      const int absPayloadStart = block.position() + span.payloadStart;
      const int absPayloadEnd = block.position() + span.payloadEnd;
      if (rangesIntersect(newStart, newEnd, absPayloadStart, absPayloadEnd)) {
        newStart = qMin(newStart, absUriStart);
        newEnd = qMax(newEnd, absPayloadEnd);
      }
    }
  }

  if (newStart == origStart && newEnd == origEnd) return false;
  const bool forward = cursor.anchor() <= cursor.position();
  cursor.setPosition(forward ? newStart : newEnd);
  cursor.setPosition(forward ? newEnd : newStart, QTextCursor::KeepAnchor);
  return true;
}

bool SourceView::trySelectFoldedSpanForDeletion(const QTextCursor& cursor, bool backward, bool byWord) {
  if (!base64Highlighter_ || cursor.hasSelection()) return false;

  auto selectSpan = [this](const QTextBlock& block, const Base64Span& span) {
    QTextCursor sel(document());
    sel.setPosition(block.position() + span.uriStart);
    sel.setPosition(block.position() + span.payloadEnd, QTextCursor::KeepAnchor);
    setTextCursor(sel);
    ensureCursorVisible();
  };

  if (!byWord) {
    const QTextBlock block = cursor.block();
    if (!block.isValid()) return false;
    const auto* data = static_cast<const Base64FoldData*>(block.userData());
    if (!data || data->spans.isEmpty()) return false;
    const int rel = cursor.positionInBlock();
    for (const Base64Span& span : data->spans) {
      if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
      if (backward ? (rel > span.payloadStart && rel <= span.payloadEnd)
                   : (rel >= span.payloadStart && rel < span.payloadEnd)) {
        selectSpan(block, span);
        return true;
      }
    }
    return false;
  }

  QTextCursor probe = cursor;
  probe.movePosition(backward ? QTextCursor::PreviousWord : QTextCursor::NextWord, QTextCursor::KeepAnchor);
  if (!probe.hasSelection()) return false;
  const int delStart = probe.selectionStart();
  const int delEnd = probe.selectionEnd();

  QTextBlock hitBlock;
  Base64Span hitSpan;
  bool found = false;
  for (QTextBlock block = document()->findBlock(delStart);
       block.isValid() && block.position() < delEnd; block = block.next()) {
    const auto* data = static_cast<const Base64FoldData*>(block.userData());
    if (!data || data->spans.isEmpty()) continue;
    for (const Base64Span& span : data->spans) {
      if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
      const int absPayloadStart = block.position() + span.payloadStart;
      const int absPayloadEnd = block.position() + span.payloadEnd;
      if (rangesIntersect(delStart, delEnd, absPayloadStart, absPayloadEnd)) {
        hitBlock = block;
        hitSpan = span;
        found = true;
        if (!backward) break;  // Forward word-delete stops at the nearest span ahead.
      }
    }
    if (found && !backward) break;
  }
  if (!found) return false;
  selectSpan(hitBlock, hitSpan);
  return true;
}

void SourceView::syncBase64FoldsNow() {
  if (!base64Highlighter_) return;
  int first = -1, end = 0;
  for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
    const QString text = block.text();
    if (block.userData() || text.contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
      base64Highlighter_->rehighlightBlock(block);
      if (first < 0) first = block.position();
      end = block.position() + block.length();
    }
  }
  if (first >= 0) {
    // setFormats queues a document change. Flush it before the first keystroke
    // can merge with it and invalidate every block between distant images.
    document()->markContentsDirty(first, end - first);
    if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout())) {
      static_cast<SourceDocumentLayout*>(plain)->syncSize();
    }
    viewport()->update();
  }
}

void SourceView::armTransientLayoutCache(const QTextBlock& block) {
  if (!isVisible() || !base64Highlighter_ || !block.isValid() ||
      block.length() < kTransientLayoutCacheMinBlockLength) {
    return;
  }
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!base64Highlighter_->hasFoldedSpan(data)) return;
  const int blockNumber = block.blockNumber();
  if (transientCachedBlockNumber_ >= 0 && transientCachedBlockNumber_ != blockNumber) {
    disarmTransientLayoutCache();
  }
  if (QTextLayout* layout = block.layout()) {
    layout->setCacheEnabled(true);
    transientCachedBlockNumber_ = blockNumber;
    if (transientCacheReleaseTimer_) transientCacheReleaseTimer_->start(120);
  }
}

void SourceView::disarmTransientLayoutCache() {
  if (transientCacheReleaseTimer_) transientCacheReleaseTimer_->stop();
  const int blockNumber = std::exchange(transientCachedBlockNumber_, -1);
  if (blockNumber < 0) return;
  const QTextBlock block = document()->findBlockByNumber(blockNumber);
  if (block.isValid()) {
    if (QTextLayout* layout = block.layout()) {
      layout->setCacheEnabled(false);
    }
  }
}

void SourceView::refreshBase64BlockLayout(const QTextBlock& block) {
  if (!block.isValid()) return;
  armTransientLayoutCache(block);
  if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout())) {
    plain->ensureBlockLayout(block);
    plain->blockBoundingRect(block);
    static_cast<SourceDocumentLayout*>(plain)->syncSize();
  }
  rebuildMargins();
  viewport()->update();
}

QRectF SourceView::chipRectForSpan(const QTextBlock& block, int spanIndex) const {
  if (!block.isValid() || !block.isVisible()) return QRectF();
  const QPointF origin = blockBoundingGeometry(block).translated(contentOffset()).topLeft();
  const QTextLayout* layout = block.layout();
  if (!layout || layout->lineCount() <= 0) return QRectF();

  const int preeditPos = layout->preeditAreaPosition();
  const QString preeditText = layout->preeditAreaText();
  const int preeditLen = int(preeditText.size());
  const int wrapWidth = lineWrapMode() == QPlainTextEdit::WidgetWidth ? viewport()->width() : -1;

  // Edits, font changes and fold toggles explicitly invalidate the cache.
  // Scrolling only changes the origin, so reuse the block-local coordinates.
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data || spanIndex >= data->spans.size()) return {};
  if (data->rectCacheRevision != block.revision() || data->rectCacheWrapWidth != wrapWidth ||
      data->rectCacheLineCount != layout->lineCount() || data->rectCachePreeditPos != preeditPos ||
      data->rectCachePreeditText != preeditText) {
    data->invalidateRectCache();
    data->rectCacheRevision = block.revision();
    data->rectCacheWrapWidth = wrapWidth;
    data->rectCacheLineCount = layout->lineCount();
    data->rectCachePreeditPos = preeditPos;
    data->rectCachePreeditText = preeditText;
  }
  const auto& span = data->spans.at(spanIndex);
  if (span.cachedLocalRect.isValid()) return span.cachedLocalRect.translated(origin);
  const int payloadStart = span.payloadStart;

  const int layoutPos = payloadStart +
      (preeditPos >= 0 && preeditLen > 0 && payloadStart >= preeditPos ? preeditLen : 0);
  const QTextLine line = layout->lineForTextPosition(layoutPos);
  if (!line.isValid()) return QRectF();

  const qreal x0Local = line.cursorToX(layoutPos);
  const int nextPos = qMin(layoutPos + 1, line.textStart() + line.textLength());
  const qreal x1Local = line.cursorToX(nextPos);
  const qreal slotW = qMax(span.chipWidth, x1Local - x0Local);
  const qreal lineBox = theme::scaled(23.8);
  const qreal lineTopLocal = line.lineNumber() * lineBox;
  const qreal cachedFontH = base64Highlighter_ ? base64Highlighter_->chipFontHeight() : 0.0;
  const qreal fontH = cachedFontH > 0.0 ? cachedFontH : QFontMetricsF(foldChipFont()).height();
  const qreal pillH = qMin(lineBox - theme::scaled(4.0), qMax<qreal>(theme::scaled(17.0), fontH + theme::scaled(3.0)));
  const qreal insetX = theme::scaled(2.0);
  const QRectF localRect(x0Local + insetX, lineTopLocal + (lineBox - pillH) / 2.0,
                         qMax<qreal>(8.0, slotW - insetX * 2.0), pillH);
  span.cachedLocalRect = localRect;
  return localRect.translated(origin);
}

SourceView::ChipRef SourceView::chipAtViewportPos(const QPoint& viewportPos, QTextBlock* blockOut) const {
  if (!base64Highlighter_) return {};
  const QPointF pt(viewportPos);
  QTextBlock block = firstVisibleBlock();
  const qreal maxY = viewport()->height() + theme::scaled(48.0);
  while (block.isValid()) {
    const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
    if (geom.top() > maxY) break;
    if (geom.bottom() >= pt.y() - 2.0 && geom.top() <= pt.y() + 2.0) {
      const auto* data = static_cast<const Base64FoldData*>(block.userData());
      if (data) {
        for (int i = 0; i < data->spans.size(); ++i) {
          const auto& span = data->spans.at(i);
          if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
          const QRectF rect = chipRectForSpan(block, i);
          if (rect.isValid() && rect.adjusted(-1.0, -1.0, 1.0, 1.0).contains(pt)) {
            if (blockOut) *blockOut = block;
            return ChipRef{block.blockNumber(), span.key};
          }
        }
      }
    }
    block = block.next();
  }
  return {};
}

bool SourceView::findBase64Target(const QPoint& viewportPos, bool fromKeyboard,
                                  QTextBlock* blockOut, quint64* keyOut, bool* foldedOut) const {
  if (!base64Highlighter_) return false;
  if (!fromKeyboard) {
    QTextBlock chipBlock;
    const ChipRef chip = chipAtViewportPos(viewportPos, &chipBlock);
    if (chip.isValid() && chipBlock.isValid()) {
      if (blockOut) *blockOut = chipBlock;
      if (keyOut) *keyOut = chip.key;
      if (foldedOut) *foldedOut = true;
      return true;
    }
  }

  const QTextCursor probe = fromKeyboard ? textCursor() : cursorForPosition(viewportPos);
  const QTextBlock block = probe.block();
  if (!block.isValid()) return false;
  if (!block.userData() && block.text().contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
    base64Highlighter_->rehighlightBlock(block);
  }
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data || data->spans.isEmpty()) return false;

  const int rel = probe.positionInBlock();
  for (const Base64Span& span : data->spans) {
    if (rel >= span.uriStart && rel <= span.payloadEnd) {
      if (blockOut) *blockOut = block;
      if (keyOut) *keyOut = span.key;
      if (foldedOut) *foldedOut = base64Highlighter_->isSpanFolded(data, span.key);
      return true;
    }
  }
  if (data->spans.size() == 1) {
    const Base64Span& only = data->spans.first();
    if (blockOut) *blockOut = block;
    if (keyOut) *keyOut = only.key;
    if (foldedOut) *foldedOut = base64Highlighter_->isSpanFolded(data, only.key);
    return true;
  }
  return false;
}

void SourceView::setSpanFolded(const QTextBlock& block, quint64 key, bool folded) {
  if (!base64Highlighter_ || !block.isValid()) return;
  auto* data = static_cast<Base64FoldData*>(block.userData());
  if (!data) return;
  bool exists = false;
  for (const Base64Span& span : std::as_const(data->spans)) {
    if (span.key == key) {
      exists = true;
      break;
    }
  }
  if (!exists) return;
  if (folded == base64Highlighter_->defaultFolded()) {
    data->overrides.remove(key);
  } else {
    data->overrides.insert(key);
  }
  if (hoveredChip_.blockNumber == block.blockNumber() && hoveredChip_.key == key) {
    hoveredChip_ = {};
    viewport()->setCursor(Qt::IBeamCursor);
  }
  if (!folded && transientCachedBlockNumber_ == block.blockNumber()) {
    disarmTransientLayoutCache();
  }
  if (data->blockTextLength == qMax(0, block.length() - 1)) {
    data->invalidateRectCache();
    base64Highlighter_->applyFoldFormats(block, true);
  } else {
    base64Highlighter_->rehighlightBlock(block);
  }
  refreshBase64BlockLayout(block);
}

bool SourceView::hasFoldableBase64Images() const {
  return base64ImageCount() > 0;
}

int SourceView::base64ImageCount() const {
  if (!base64Highlighter_) return 0;
  int count = 0;
  for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
    if (const auto* data = static_cast<const Base64FoldData*>(block.userData())) {
      count += int(data->spans.size());
    }
  }
  return count;
}

int SourceView::collapsedBase64ImageCount() const {
  if (!base64Highlighter_) return 0;
  int count = 0;
  for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
    if (const auto* data = static_cast<const Base64FoldData*>(block.userData())) {
      for (const Base64Span& span : data->spans) {
        if (base64Highlighter_->isSpanFolded(data, span.key)) ++count;
      }
    }
  }
  return count;
}

bool SourceView::isBase64ImageFoldedAt(int position) const {
  if (!base64Highlighter_) return false;
  const int pos = qBound(0, position, qMax(0, document()->characterCount() - 1));
  const QTextBlock block = document()->findBlock(pos);
  if (!block.isValid()) return false;
  if (!block.userData() && block.text().contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
    base64Highlighter_->rehighlightBlock(block);
  }
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data || data->spans.isEmpty()) return false;
  const int rel = pos - block.position();
  for (const Base64Span& span : data->spans) {
    if (rel >= span.uriStart && rel <= span.payloadEnd) {
      return base64Highlighter_->isSpanFolded(data, span.key);
    }
  }
  if (data->spans.size() == 1) {
    return base64Highlighter_->isSpanFolded(data, data->spans.first().key);
  }
  return false;
}

bool SourceView::toggleBase64ImageAtPosition(int position) {
  if (!base64Highlighter_) return false;
  const int pos = qBound(0, position, qMax(0, document()->characterCount() - 1));
  const QTextBlock block = document()->findBlock(pos);
  if (!block.isValid()) return false;
  if (!block.userData() && block.text().contains(QLatin1String("data:image/"), Qt::CaseInsensitive)) {
    base64Highlighter_->rehighlightBlock(block);
  }
  const auto* data = static_cast<const Base64FoldData*>(block.userData());
  if (!data || data->spans.isEmpty()) return false;
  const int rel = pos - block.position();
  for (const Base64Span& span : data->spans) {
    if (rel >= span.uriStart && rel <= span.payloadEnd) {
      setSpanFolded(block, span.key, !base64Highlighter_->isSpanFolded(data, span.key));
      return true;
    }
  }
  if (data->spans.size() == 1) {
    const Base64Span& only = data->spans.first();
    setSpanFolded(block, only.key, !base64Highlighter_->isSpanFolded(data, only.key));
    return true;
  }
  return false;
}

void SourceView::setAllBase64ImagesFolded(bool folded) {
  if (!base64Highlighter_) return;
  disarmTransientLayoutCache();
  base64Highlighter_->setDefaultFolded(folded);
  hoveredChip_ = {};
  pressedChip_ = {};
  bool touched = false;
  auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout());
  for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
    if (auto* data = static_cast<Base64FoldData*>(block.userData())) {
      data->overrides.clear();
      if (data->blockTextLength == qMax(0, block.length() - 1)) {
        data->invalidateRectCache();
        base64Highlighter_->applyFoldFormats(block, true);
      } else {
        base64Highlighter_->rehighlightBlock(block);
      }
      if (plain) {
        plain->ensureBlockLayout(block);
        plain->blockBoundingRect(block);
      }
      touched = true;
    }
  }
  if (touched) {
    if (plain) static_cast<SourceDocumentLayout*>(plain)->syncSize();
    rebuildMargins();
    viewport()->update();
  }
}

void SourceView::paintEvent(QPaintEvent* event) {
  if (!base64Highlighter_) {
    if (transientCachedBlockNumber_ >= 0) disarmTransientLayoutCache();
    return QPlainTextEdit::paintEvent(event);
  }
  // cursorToX shapes the entire block. Measure before Qt draws it so the
  // non-caching text layout can discard the glyph buffer at the end of draw().
  struct Pill {
    QRectF rect;
    int start, end, bytes;
    ChipRef ref;
  };
  QVector<Pill> pills;
  const QRect clip = event->rect();
  bool paintedTransientBlock = false;
  QRect textClip = clip;
  for (QTextBlock probe = firstVisibleBlock(); probe.isValid(); probe = probe.next()) {
    const QRectF geom = blockBoundingGeometry(probe).translated(contentOffset());
    if (geom.top() > clip.bottom() + 2) break;
    if (geom.bottom() < clip.top() - 2) continue;
    if (transientCachedBlockNumber_ >= 0 && probe.blockNumber() == transientCachedBlockNumber_ &&
        geom.bottom() >= clip.top() && geom.top() <= clip.bottom()) {
      paintedTransientBlock = true;
    }
    if (const auto* data = static_cast<const Base64FoldData*>(probe.userData())) {
      // Qt expands a line update into its neighbours' vertical padding. Even
      // a single pixel makes QPlainTextEdit shape the entire hidden payload.
      // Trim only blank padding at the edges of the native text pass. Chips
      // are still painted against the original damage region below.
      const auto* layout = probe.layout();
      if (probe.length() >= kTransientLayoutCacheMinBlockLength && layout->lineCount() == 1 &&
          base64Highlighter_->hasFoldedSpan(data) && layout->preeditAreaText().isEmpty() &&
          probe.blockFormat().background().style() == Qt::NoBrush) {
        const auto line = layout->lineAt(0).rect().translated(geom.topLeft());
        if (line.bottom() + 1 <= clip.top() && geom.bottom() >= clip.top())
          textClip.setTop(qFloor(geom.bottom()) + 1);
        if (line.top() - 1 >= clip.bottom() + 1 && geom.top() <= clip.bottom())
          textClip.setBottom(qCeil(geom.top()) - 1);
      }
      for (int i = 0; i < data->spans.size(); ++i) {
        const auto& span = data->spans.at(i);
        if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
        const QRectF rect = chipRectForSpan(probe, i);
        if (!rect.intersects(clip)) continue;
        pills.append({rect, probe.position() + span.payloadStart, probe.position() + span.payloadEnd,
                      span.decodedBytes, {probe.blockNumber(), span.key}});
      }
    }
  }
  if (paintedTransientBlock) {
    // Keep layoutData warm into QPlainTextEdit::paintEvent's draw(), which
    // will immediately free it once drawing finishes.
    disarmTransientLayoutCache();
  }
  if (textClip == clip) {
    QPlainTextEdit::paintEvent(event);
  } else if (textClip.isValid()) {
    QPaintEvent textEvent(textClip);
    QPlainTextEdit::paintEvent(&textEvent);
  }
  if (pills.isEmpty()) return;
  const QTextCursor cursor = textCursor();
  const bool hasSelection = cursor.hasSelection();
  const int selStart = hasSelection ? cursor.selectionStart() : -1;
  const int selEnd = hasSelection ? cursor.selectionEnd() : -1;
  const bool hasActiveSearch = !currentSearchMatch_.isNull() && currentSearchMatch_.hasSelection();
  const int activeSearchStart = hasActiveSearch ? currentSearchMatch_.selectionStart() : -1;
  const int activeSearchEnd = hasActiveSearch ? currentSearchMatch_.selectionEnd() : -1;
  const QList<QTextEdit::ExtraSelection> extras = extraSelections();

  QPainter painter(viewport());
  painter.setRenderHint(QPainter::Antialiasing, true);
  const QFont chipFont = foldChipFont();
  painter.setFont(chipFont);
  const qreal hairline = theme::hairlineWidth(painter);
  const qreal radius = qMin<qreal>(theme::radiusRow(), theme::scaled(5.0));

  for (const auto& pill : std::as_const(pills)) {
    const bool activeHit = hasActiveSearch && rangesIntersect(activeSearchStart, activeSearchEnd, pill.start, pill.end);
    bool anyHit = activeHit;
    for (const auto& extra : extras) {
      if (extra.cursor.hasSelection() &&
          rangesIntersect(extra.cursor.selectionStart(), extra.cursor.selectionEnd(), pill.start, pill.end)) {
        anyHit = true;
        break;
      }
    }
    QColor bg = theme::codeBg(), border = theme::border(), fg = theme::muted();
    if (activeHit) {
      bg = theme::searchCurrentBg();
      border = bg;
      fg = theme::searchCurrentText();
    } else if (anyHit) {
      bg = theme::hit();
      border = theme::borderStrong();
      fg = theme::text();
    } else if (hasSelection && rangesIntersect(selStart, selEnd, pill.start, pill.end)) {
      bg = theme::selectionBg();
      border = theme::borderStrong();
      fg = theme::selectionText();
    } else if (hoveredChip_ == pill.ref) {
      bg = theme::secondaryFillHover();
      border = theme::borderStrong();
      fg = theme::text();
    }
    const QRectF snapped = theme::snapToDevice(painter, pill.rect, true);
    const QRectF strokeRect = snapped.adjusted(hairline / 2, hairline / 2, -hairline / 2, -hairline / 2);
    QPainterPath path;
    path.addRoundedRect(strokeRect, radius, radius);
    painter.fillPath(path, theme::surface());
    painter.fillPath(path, bg);
    painter.setPen(QPen(border, hairline));
    painter.drawPath(path);
    painter.setPen(fg);
    painter.drawText(snapped, Qt::AlignCenter | Qt::TextSingleLine, formatFoldChipLabel(pill.bytes));
  }
}

void SourceView::mousePressEvent(QMouseEvent* event) {
  pressedChip_ = {};
  if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier) {
    const ChipRef hit = chipAtViewportPos(event->pos());
    if (hit.isValid()) {
      pressedChip_ = hit;
      pressPos_ = event->pos();
    }
  }
  QPlainTextEdit::mousePressEvent(event);
  if (base64Highlighter_) {
    QTextCursor cursor = textCursor();
    if (!cursor.hasSelection() && clampCursorOutsideFoldedSpan(cursor, 0)) {
      setTextCursor(cursor);
    }
  }
}

void SourceView::mouseDoubleClickEvent(QMouseEvent* event) {
  QPlainTextEdit::mouseDoubleClickEvent(event);
  if (base64Highlighter_) {
    QTextCursor cursor = textCursor();
    if (cursor.hasSelection()) {
      if (expandSelectionToCoverFoldedSpans(cursor)) {
        setTextCursor(cursor);
      }
    } else if (clampCursorOutsideFoldedSpan(cursor, 0)) {
      setTextCursor(cursor);
    }
  }
}

void SourceView::mouseMoveEvent(QMouseEvent* event) {
  if (pressedChip_.isValid() && (event->buttons() & Qt::LeftButton)) {
    if ((event->pos() - pressPos_).manhattanLength() >= QApplication::startDragDistance()) {
      pressedChip_ = {};
    }
  }
  QPlainTextEdit::mouseMoveEvent(event);
  if (event->buttons() == Qt::NoButton) {
    const ChipRef hit = chipAtViewportPos(event->pos());
    if (hit != hoveredChip_) {
      hoveredChip_ = hit;
      viewport()->update();
    }
    viewport()->setCursor(hit.isValid() ? Qt::PointingHandCursor : Qt::IBeamCursor);
  }
}

void SourceView::mouseReleaseEvent(QMouseEvent* event) {
  const ChipRef candidate = pressedChip_;
  const QPoint downPos = pressPos_;
  pressedChip_ = {};
  QPlainTextEdit::mouseReleaseEvent(event);

  if (event->button() == Qt::LeftButton && candidate.isValid() && !textCursor().hasSelection() &&
      (event->pos() - downPos).manhattanLength() < QApplication::startDragDistance()) {
    QTextBlock block;
    const ChipRef hit = chipAtViewportPos(event->pos(), &block);
    if (hit == candidate && block.isValid()) {
      int targetOffset = -1;
      if (const auto* data = static_cast<const Base64FoldData*>(block.userData())) {
        for (const Base64Span& span : data->spans) {
          if (span.key == candidate.key) {
            targetOffset = block.position() + span.payloadStart;
            break;
          }
        }
      }
      setSpanFolded(block, candidate.key, false);
      if (targetOffset >= 0) {
        QTextCursor cursor(document());
        cursor.setPosition(qBound(0, targetOffset, qMax(0, document()->characterCount() - 1)));
        setTextCursor(cursor);
      }
      return;
    }
  }
  if (base64Highlighter_) {
    QTextCursor cursor = textCursor();
    if (!cursor.hasSelection() && clampCursorOutsideFoldedSpan(cursor, 0)) {
      setTextCursor(cursor);
    }
  }
}

void SourceView::leaveEvent(QEvent* event) {
  if (hoveredChip_.isValid()) {
    hoveredChip_ = {};
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->update();
  }
  QPlainTextEdit::leaveEvent(event);
}

void SourceView::restoreTopInset(int inset) {
  topInset_ = qBound(0, inset, 32);
  rebuildMargins();
}

void SourceView::revealOffset(int offset) {
  restoreTopInset(32);
  QTextCursor target(document());
  target.setPosition(qBound(0, offset, qMax(0, document()->characterCount() - 1)));
  setTextCursor(target);
  ensureCursorVisible();
  // QPlainTextEdit scroll values count visual lines, including soft wraps.
  // Aim 24px below the outer content edge. The fixed top padding may make
  // that position unavailable; use the nearest visible line rather than
  // clipping its caret into the padding. Scrollbar bounds govern EOF/BOF.
  const int desiredY = qMax(0, 24 - viewport()->geometry().top());
  QScrollBar* bar = verticalScrollBar();
  for (int pass = 0; pass < 3; ++pass) {
    const int lines = qRound((cursorRect().top() - desiredY) / theme::scaled(23.8));
    if (lines == 0) break;
    const int before = bar->value();
    bar->setValue(before + lines);
    if (bar->value() == before) break;
  }
  if (cursorRect().top() >= 0 && cursorRect().top() <= 24) restoreTopInset(24 - cursorRect().top());
}

int SourceView::visibleTopOffset() const {
  const QScrollBar* bar = verticalScrollBar();
  if (!bar || bar->value() <= bar->minimum()) return 0;
  const QTextBlock block = firstVisibleBlock();
  if (!block.isValid()) return 0;
  if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(document()->documentLayout())) {
    plain->ensureBlockLayout(block);
    plain->blockBoundingRect(block);
  }
  const QTextLayout* layout = block.layout();
  const int lineCount = layout ? layout->lineCount() : 0;
  if (lineCount <= 0) return qMax(0, block.position());
  const int lineInBlock = qBound(0, bar->value() - block.firstLineNumber(), lineCount - 1);
  const QTextLine line = layout->lineAt(lineInBlock);
  return line.isValid() ? qMax(0, block.position() + line.textStart()) : qMax(0, block.position());
}

void SourceView::restoreReadingOffset(int offset, qreal fallbackRatio) {
  restoreTopInset(32);
  QScrollBar* bar = verticalScrollBar();
  if (!bar) return;
  if (offset == 0) {
    bar->setValue(bar->minimum());
    return;
  }
  if (offset > 0) {
    QTextDocument* doc = document();
    const int maxPos = qMax(0, doc->characterCount() - 1);
    const int pos = qBound(0, offset, maxPos);
    auto* plain = qobject_cast<QPlainTextDocumentLayout*>(doc->documentLayout());
    if (!plain) {
      if (fallbackRatio >= 0.0) {
        bar->setValue(bar->maximum() > 0
                          ? qRound(qBound<qreal>(0.0, fallbackRatio, 1.0) * bar->maximum())
                          : bar->minimum());
      }
      return;
    }
    int targetVisualLine = 0;
    // Showing the scrollbar after laying out soft-wrapped blocks can narrow the
    // viewport margin, so converge layout width, line count, and range together
    // without moving the caret or stealing focus.
    for (int pass = 0; pass < 3; ++pass) {
      const int prevWidth = viewport()->width();
      const bool prevBarVisible = bar->isVisible();
      const QTextBlock targetBlock = doc->findBlock(pos);
      if (!targetBlock.isValid()) break;

      for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        plain->ensureBlockLayout(b);
        if (b == targetBlock) break;
      }
      const qreal targetHeight = plain->blockBoundingRect(targetBlock).height();
      const qreal neededHeight = qMax<qreal>(0.0, viewport()->height()) + targetHeight;
      qreal coveredHeight = 0.0;
      for (QTextBlock b = targetBlock; b.isValid() && coveredHeight < neededHeight; b = b.next()) {
        plain->ensureBlockLayout(b);
        coveredHeight += plain->blockBoundingRect(b).height();
      }
      static_cast<SourceDocumentLayout*>(plain)->syncSize();

      const QTextLayout* layout = targetBlock.layout();
      const int lineCount = layout ? layout->lineCount() : 0;
      int lineInBlock = 0;
      if (lineCount > 0) {
        const int relPos = qBound(0, pos - targetBlock.position(), qMax(0, targetBlock.length() - 1));
        const QTextLine line = layout->lineForTextPosition(relPos);
        if (line.isValid()) lineInBlock = qBound(0, line.lineNumber(), lineCount - 1);
      }
      targetVisualLine = targetBlock.firstLineNumber() + lineInBlock;

      rebuildMargins();
      if (viewport()->width() == prevWidth && bar->isVisible() == prevBarVisible) break;
    }
    bar->setValue(qBound(bar->minimum(), targetVisualLine, bar->maximum()));
    return;
  }
  if (fallbackRatio >= 0.0) {
    bar->setValue(bar->maximum() > 0
                      ? qRound(qBound<qreal>(0.0, fallbackRatio, 1.0) * bar->maximum())
                      : bar->minimum());
  }
}

QString SourceView::selectedShareCardText() const {
  const QTextCursor selection = textCursor();
  const int end = selection.selectionEnd();
  int pos = selection.selectionStart();
  constexpr int limit = share_card::Limits::kMaxTextChars + 1;
  QString text;
  auto appendUntil = [&](int to) {
    if (pos >= to || text.size() >= limit) return;
    QTextCursor part(document());
    part.setPosition(pos);
    part.setPosition(qMin(to, pos + limit - int(text.size())), QTextCursor::KeepAnchor);
    text += part.selectedText();
    pos = to;
  };
  // Skip image data before truncation, even when only part of the URI was
  // selected. Never copy a multi-megabyte payload into a menu action.
  for (QTextBlock block = document()->findBlock(pos); block.isValid() && block.position() < end &&
       text.size() < limit; block = block.next()) {
    if (const auto* data = static_cast<const Base64FoldData*>(block.userData())) {
      for (const auto& span : data->spans) {
        const int start = block.position() + span.uriStart;
        const int after = block.position() + span.payloadEnd;
        if (after <= pos || start >= end) continue;
        appendUntil(start);
        pos = qMin(end, after);
      }
    }
    appendUntil(qMin(end, block.position() + block.length()));
  }
  text.replace(QChar::ParagraphSeparator, '\n');
  // Small data URIs don't have a fold. Check just the bounded card text.
  const auto remaining = findBase64Spans(text, 1);
  for (auto it = remaining.crbegin(); it != remaining.crend(); ++it)
    text.remove(it->uriStart, it->payloadEnd - it->uriStart);
  static const QRegularExpression emptyImage(QStringLiteral(R"(!\[([^\]\n]*)\]\(\))"));
  static const QRegularExpression marker(QStringLiteral(R"((?m)^[ \t]*(?:[-+*]|\d+[.)])[ \t]+(?:\[[ xX]\][ \t]+)?)"));
  return text.replace(emptyImage, QStringLiteral("\\1")).remove(marker);
}

// The same menu as the reading view (labels, shortcuts and theme), not Qt's
// standard one, which follows the system language and style.
void SourceView::contextMenuEvent(QContextMenuEvent* event) {
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("sourceMenu"));
  styleMenu(&menu);
  const bool editing = !isReadOnly() && !composing_;
  const bool selection = textCursor().hasSelection();
  static constexpr void (SourceView::*kSlots[])() = {
      &SourceView::undo, &SourceView::redo, &SourceView::cut,
      &SourceView::copy, &SourceView::paste, &SourceView::selectAll};
  doc_layout::addStandardEditActions(
      menu, {editing && document()->isUndoAvailable(), editing && document()->isRedoAvailable(),
             editing && selection, selection, editing && canPaste(), !document()->isEmpty()},
      [this](QAction* action, QKeySequence::StandardKey, int index) {
        connect(action, &QAction::triggered, this, kSlots[index]);
      });
  menu.addSeparator();
  const QString picked = selection && !composing_ ? selectedShareCardText() : QString();
  if (!picked.trimmed().isEmpty()) {
    connect(menu.addAction(ui::tr("生成分享卡片")), &QAction::triggered, this, [this, picked] {
      emit shareCardRequested(picked);
    });
    menu.addSeparator();
  }

  QTextBlock targetBlock;
  quint64 targetKey = 0;
  bool targetFolded = false;
  const bool hasTarget = findBase64Target(event->pos(), event->reason() == QContextMenuEvent::Keyboard,
                                          &targetBlock, &targetKey, &targetFolded);
  const int totalImages = base64ImageCount();
  const int collapsedImages = totalImages > 0 ? collapsedBase64ImageCount() : 0;
  const int expandedImages = totalImages - collapsedImages;
  if (hasTarget || totalImages > 0) {
    if (hasTarget) {
      const QString label = targetFolded ? ui::tr("展开 Base64 图片") : ui::tr("折叠 Base64 图片");
      connect(menu.addAction(label), &QAction::triggered, this,
              [this, targetBlock, targetKey, nextFolded = !targetFolded] {
                setSpanFolded(targetBlock, targetKey, nextFolded);
              });
    }
    if (collapsedImages > 0 && (!hasTarget || totalImages > 1)) {
      connect(menu.addAction(ui::tr("展开全部 Base64 图片")), &QAction::triggered, this,
              [this] { setAllBase64ImagesFolded(false); });
    }
    if (expandedImages > 0 && (!hasTarget || totalImages > 1)) {
      connect(menu.addAction(ui::tr("折叠全部 Base64 图片")), &QAction::triggered, this,
              [this] { setAllBase64ImagesFolded(true); });
    }
    menu.addSeparator();
  }

  connect(menu.addAction(ui::tr("文档统计")), &QAction::triggered, this,
          [this] { emit documentStatsRequested(); });
  menu.addSeparator();
  connect(menu.addAction(ui::tr("导出…")), &QAction::triggered, this, &SourceView::exportRequested);
  emit documentToolsRequested(&menu);
  menu.exec(event->globalPos());
}

void SourceView::keyPressEvent(QKeyEvent* event) {
  if (keyInterceptor && !composing_ && keyInterceptor(event)) return;
  if (!composing_ && event->matches(QKeySequence::MoveToStartOfDocument)) restoreTopInset(32);
  if (!composing_ && base64Highlighter_) {
    if (event->matches(QKeySequence::Cut)) {
      if (!isReadOnly()) cut();
      return;
    }
    if (!isReadOnly()) {
      const bool isDelStartWord = event->matches(QKeySequence::DeleteStartOfWord) ||
          (event->key() == Qt::Key_Backspace && (event->modifiers() & Qt::ControlModifier));
      const bool isDelEndWord = event->matches(QKeySequence::DeleteEndOfWord) ||
          (event->key() == Qt::Key_Delete && (event->modifiers() & Qt::ControlModifier));
      const bool isBackspace = !isDelStartWord && event->key() == Qt::Key_Backspace &&
          !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
      const bool isDelete = !isDelEndWord && event->key() == Qt::Key_Delete &&
          !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
      if (isBackspace || isDelete || isDelStartWord || isDelEndWord) {
        QTextCursor cursor = textCursor();
        if (cursor.hasSelection()) {
          if (expandSelectionToCoverFoldedSpans(cursor)) {
            setTextCursor(cursor);
          }
        } else if (trySelectFoldedSpanForDeletion(cursor, isBackspace || isDelStartWord,
                                                  isDelStartWord || isDelEndWord)) {
          return;
        }
      } else {
        // AltGr can be reported as Ctrl+Alt on Windows. Option on macOS
        // also produces printable characters.
        const auto mods = event->modifiers();
        const bool isPrintable = !event->text().isEmpty() && event->text().front().unicode() >= 0x20 &&
            !(mods & Qt::MetaModifier) && (!(mods & Qt::ControlModifier) || (mods & Qt::AltModifier));
        const bool isEditKey = isPrintable || event->key() == Qt::Key_Return ||
            event->key() == Qt::Key_Enter || event->key() == Qt::Key_Tab ||
            event->key() == Qt::Key_Backtab;
        if (isEditKey) {
          QString inserted = event->text();
          if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            inserted = QStringLiteral("\n");
          } else if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
            inserted = QStringLiteral("\t");
          }
          if (!prepareForInsertion(inserted, false)) { event->accept(); return; }
        }
      }
    }
    if ((event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) &&
        (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier)) {
      const bool keepAnchor = (event->modifiers() & Qt::ShiftModifier) != 0;
      QTextCursor cursor = textCursor();
      if (keepAnchor || !cursor.hasSelection()) {
        const QTextBlock block = cursor.block();
        const auto* data = static_cast<const Base64FoldData*>(block.userData());
        if (data && !data->spans.isEmpty()) {
          const int rel = cursor.positionInBlock();
          for (const Base64Span& span : data->spans) {
            if (!base64Highlighter_->isSpanFolded(data, span.key)) continue;
            if (event->key() == Qt::Key_Right && rel >= span.payloadStart && rel < span.payloadEnd) {
              cursor.setPosition(block.position() + span.payloadEnd,
                                 keepAnchor ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
              setTextCursor(cursor);
              ensureCursorVisible();
              return;
            }
            if (event->key() == Qt::Key_Left && rel > span.payloadStart && rel <= span.payloadEnd) {
              cursor.setPosition(block.position() + span.payloadStart,
                                 keepAnchor ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
              setTextCursor(cursor);
              ensureCursorVisible();
              return;
            }
          }
        }
      }
    }
  }
  const int oldPos = textCursor().position();
  QPlainTextEdit::keyPressEvent(event);
  if (!composing_ && base64Highlighter_) {
    QTextCursor after = textCursor();
    int dir = 0;
    if (event->key() == Qt::Key_Right) {
      dir = 1;
    } else if (event->key() == Qt::Key_Left) {
      dir = -1;
    } else if (after.hasSelection()) {
      dir = after.position() >= oldPos ? 1 : -1;
    } else if (event->key() != Qt::Key_Up && event->key() != Qt::Key_Down &&
               event->key() != Qt::Key_PageUp && event->key() != Qt::Key_PageDown) {
      dir = after.position() > oldPos ? 1 : (after.position() < oldPos ? -1 : 0);
    }
    if (clampCursorOutsideFoldedSpan(after, dir)) {
      setTextCursor(after);
      ensureCursorVisible();
    }
  }
}

QString SourceView::selectedText() const {
  const QTextCursor cursor = textCursor();
  if (!cursor.hasSelection()) return QString();
  return cursor.selectedText().replace(QChar(0x2029), '\n');
}

// Strip at most the enclosing quote depth: a '>' inside code is literal.
static int quotePrefix(QStringView line, int limit, int& depth) {
  int pos = 0;
  depth = 0;
  while (depth < limit) {
    int i = pos;
    while (i < line.size() && i - pos < 3 && line[i] == ' ') ++i;
    if (i == line.size() || line[i] != '>') break;
    pos = i + 1;
    if (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
    ++depth;
  }
  return pos;
}

// Width of a list marker and its padding, relative to its parent container.
static int listPadding(QStringView line) {
  if (line.isEmpty()) return 0;
  int n = 0;
  if (line.front() == '-' || line.front() == '+' || line.front() == '*') {
    n = 1;
  } else {
    while (n < line.size() && n < 9 && line[n] >= '0' && line[n] <= '9') ++n;
    if (!n || n == line.size() || (line[n] != '.' && line[n] != ')')) return 0;
    ++n;
  }
  if (n == line.size()) return n + 1;
  if (line[n] != ' ' && line[n] != '\t') return 0;
  int end = n;
  while (end < line.size() && line[end] == ' ') ++end;
  return end == n || end - n > 4 ? n + 1 : end;
}

bool SourceView::insideCodeBlock(QString* selectedCode) const {
  const QTextCursor cursor = textCursor();
  const int start = cursor.selectionStart();
  const int last = qMax(start, cursor.selectionEnd() - 1);
  QString fence;
  int depth = 0, fenceIndent = 0;
  QList<int> listIndents;
  bool indented = false, canIndent = true;
  QString literal;
  for (auto block = document()->begin(); block.isValid() && block.position() <= last; block = block.next()) {
    const QString text = block.text();
    const bool selected = block.position() + block.length() > start;
    int quotes = 0;
    int prefix = quotePrefix(text, fence.isEmpty() ? 128 : depth, quotes);
    if (quotes != depth) {
      if (block.position() > start) return false;
      fence.clear();
      listIndents.clear();
      indented = false;
      canIndent = true;
      depth = quotes;
    }
    auto line = QStringView(text).mid(prefix);
    if (!listIndents.isEmpty() && !line.trimmed().isEmpty()) {
      int indent = 0;
      while (indent < line.size() && line[indent] == ' ') ++indent;
      while (!listIndents.isEmpty() && listIndents.last() > indent) {
        listIndents.removeLast();
        fence.clear();
        indented = false;
      }
      if (!listIndents.isEmpty()) {
        prefix += listIndents.last();
        line = line.mid(listIndents.last());
      }
    }
    int spaces = 0;
    while (spaces < line.size() && spaces < 4 && line[spaces] == ' ') ++spaces;
    auto body = line.mid(spaces);
    if (!fence.isEmpty()) {
      const auto marker = body.trimmed();
      if (spaces < 4 && body.startsWith(fence) && marker.count(fence.front()) == marker.size()) {
        if (selected) return false;
        fence.clear();
        canIndent = true;
        continue;
      }
      prefix += qMin(spaces, fenceIndent);
    } else if ((canIndent || indented) && (spaces == 4 || body.startsWith('\t'))) {
      indented = true;
      prefix += spaces == 4 ? 4 : spaces + 1;
    } else if (indented && body.trimmed().isEmpty()) {
      prefix += spaces;
    } else {
      // Fence lines and mixed selections go through the Markdown parser.
      if (selected) {
        // A whole continuation line, parsed alone, would look like indented code.
        if (selectedCode && !listIndents.isEmpty() && start >= block.position() &&
            last < block.position() + text.size() && start < block.position() + prefix)
          *selectedCode = text.mid(prefix, qMax(0, cursor.selectionEnd() - block.position() - prefix));
        return false;
      }
      indented = false;
      canIndent = body.trimmed().isEmpty();
      if (spaces < 4) {
        const int padding = listPadding(body);
        if (padding) {
          listIndents.append(listIndents.value(listIndents.size() - 1) + spaces + padding);
          body = body.mid(qMin(padding, int(body.size())));
          spaces = 0;
        }
      }
      if (spaces < 4 && (body.startsWith(u"```") || body.startsWith(u"~~~"))) {
        int length = 3;
        while (length < body.size() && body[length] == body.front()) ++length;
        if (body.front() == '`' && body.mid(length).contains('`')) continue;
        fence = body.left(length).toString();
        fenceIndent = spaces;
      }
      continue;
    }
    if (selected && selectedCode) {
      const int begin = qMax(prefix, start - block.position());
      const int end = qMin(int(text.size()), cursor.selectionEnd() - block.position());
      if (block.position() > start) literal += '\n';
      if (end > begin) literal += QStringView(text).mid(begin, end - begin);
    }
  }
  if (selectedCode) *selectedCode = literal;
  return !fence.isEmpty() || indented;
}

void SourceView::inputMethodEvent(QInputMethodEvent* event) {
  if (isReadOnly()) { event->ignore(); return; }
  bool composing = !event->preeditString().isEmpty();
  const bool hasCommitOrReplace = !event->commitString().isEmpty() || event->replacementLength() > 0;

  QInputMethodEvent adjustedEvent(event->preeditString(), event->attributes());
  QInputMethodEvent cancelPreedit;
  QInputMethodEvent* effectiveEvent = event;

  if (base64Highlighter_) {
    QTextCursor cursor = textCursor();
    if (cursor.hasSelection()) {
      if (composing || hasCommitOrReplace) {
        if (expandSelectionToCoverFoldedSpans(cursor)) {
          setTextCursor(cursor);
        }
      }
    } else if (event->replacementLength() > 0) {
      const int maxPos = qMax(0, document()->characterCount() - 1);
      const int basePos = cursor.position();
      const int repStart = qBound(0, basePos + event->replacementStart(), maxPos);
      const int repEnd = qBound(repStart, repStart + event->replacementLength(), maxPos);
      if (repEnd > repStart) {
        QTextCursor repCursor(document());
        repCursor.setPosition(repStart);
        repCursor.setPosition(repEnd, QTextCursor::KeepAnchor);
        if (expandSelectionToCoverFoldedSpans(repCursor)) {
          adjustedEvent.setCommitString(event->commitString(),
                                        repCursor.selectionStart() - basePos,
                                        repCursor.selectionEnd() - repCursor.selectionStart());
          effectiveEvent = &adjustedEvent;
        }
      }
    } else if (composing || hasCommitOrReplace) {
      const bool allowPreedit = composing && !hasCommitOrReplace;
      if (!prepareForInsertion(event->commitString(), allowPreedit)) {
        if (!composing_) { event->accept(); return; }
        // End the existing composition via the usual cleanup path, without
        // committing characters that would extend the folded payload.
        effectiveEvent = &cancelPreedit;
        composing = false;
      }
    }
  }

  const int prevPreeditBlock = preeditBlockNumber_;
  // Mark composition before the edit emits textChanged, and clear it only
  // after the committed text has reached the document.
  if (composing && !composing_) {
    composing_ = true;
    emit compositionStateChanged(true);
  }
  inInputMethodEvent_ = true;
  const auto resetImeFlag = qScopeGuard([this] { inInputMethodEvent_ = false; });
  QPlainTextEdit::inputMethodEvent(effectiveEvent);
  if (effectiveEvent != event) {
    event->setAccepted(effectiveEvent->isAccepted());
  }
  inInputMethodEvent_ = false;

  if (base64Highlighter_) {
    const QTextBlock curBlock = textCursor().block();
    auto restoreBlock = [this](const QTextBlock& block) {
      if (!block.isValid() || !block.userData()) return;
      base64Highlighter_->applyFoldFormats(block, true);
      refreshBase64BlockLayout(block);
    };
    if (prevPreeditBlock >= 0 && prevPreeditBlock != curBlock.blockNumber()) {
      restoreBlock(document()->findBlockByNumber(prevPreeditBlock));
    }
    restoreBlock(curBlock);
  }
  preeditBlockNumber_ = composing ? textCursor().blockNumber() : -1;

  if (!composing && composing_) {
    composing_ = false;
    emit compositionStateChanged(false);
  }
}
