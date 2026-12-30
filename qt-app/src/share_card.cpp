#include "share_card.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QStandardPaths>
#include <QStringList>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "hairline.h"
#include "theme.h"
#include "ui_text.h"

namespace share_card {
namespace {

struct CardStyle {
  QColor canvasTop;
  QColor canvasBottom;
  QColor cardFill;
  QColor cardBorder;
  QColor shadowColor;
  QColor textColor;
  QColor mutedColor;
  QColor dividerColor;
  QColor accentColor;
  QColor chromeBg;
  qreal cardRadius = 14.0;
  qreal padTop = 36.0;
  qreal padBottom = 36.0;
  qreal padLeft = 36.0;
  qreal padRight = 36.0;
  int bodyFontSize = 17;
  qreal lineHeight = 30.0;
  qreal paragraphGap = 12.0;
  bool monospace = false;
  bool showWindowBar = false;
  bool showLineNumbers = false;
  bool showQuoteDecoration = false;
  bool showTopBookmarkRule = false;
  bool darkSurface = false;
};

CardStyle styleFor(Template tmpl) {
  CardStyle s;
  switch (tmpl) {
    case Template::MinimalWhite:
      s.canvasTop = QColor(QStringLiteral("#f5f5f2"));
      s.canvasBottom = QColor(QStringLiteral("#efefe9"));
      s.cardFill = QColor(QStringLiteral("#ffffff"));
      s.cardBorder = QColor(11, 11, 11, 22);
      s.shadowColor = QColor(11, 11, 11, 22);
      s.textColor = QColor(QStringLiteral("#141413"));
      s.mutedColor = QColor(QStringLiteral("#7a7872"));
      s.dividerColor = QColor(11, 11, 11, 20);
      s.accentColor = QColor(QStringLiteral("#141413"));
      s.cardRadius = 14.0;
      s.padTop = 36.0;
      s.padBottom = 34.0;
      s.padLeft = 36.0;
      s.padRight = 36.0;
      s.bodyFontSize = 17;
      s.lineHeight = 30.0;
      s.paragraphGap = 12.0;
      break;

    case Template::WarmPaper:
      s.canvasTop = QColor(QStringLiteral("#f0e9da"));
      s.canvasBottom = QColor(QStringLiteral("#e5dbc6"));
      s.cardFill = QColor(QStringLiteral("#fbf7ef"));
      s.cardBorder = QColor(QStringLiteral("#ddd2bc"));
      s.shadowColor = QColor(72, 54, 30, 26);
      s.textColor = QColor(QStringLiteral("#2b231a"));
      s.mutedColor = QColor(QStringLiteral("#85735c"));
      s.dividerColor = QColor(QStringLiteral("#e2d8c5"));
      s.accentColor = QColor(QStringLiteral("#be8954"));
      s.cardRadius = 10.0;
      s.padTop = 44.0;
      s.padBottom = 36.0;
      s.padLeft = 38.0;
      s.padRight = 38.0;
      s.bodyFontSize = 17;
      s.lineHeight = 31.0;
      s.paragraphGap = 13.0;
      s.showTopBookmarkRule = true;
      break;

    case Template::DarkReading:
      s.canvasTop = QColor(QStringLiteral("#141413"));
      s.canvasBottom = QColor(QStringLiteral("#0c0c0b"));
      s.cardFill = QColor(QStringLiteral("#1d1d1b"));
      s.cardBorder = QColor(255, 255, 255, 26);
      s.shadowColor = QColor(0, 0, 0, 76);
      s.textColor = QColor(QStringLiteral("#ecece8"));
      s.mutedColor = QColor(QStringLiteral("#94928b"));
      s.dividerColor = QColor(255, 255, 255, 24);
      s.accentColor = QColor(QStringLiteral("#c7c5bc"));
      s.cardRadius = 14.0;
      s.padTop = 36.0;
      s.padBottom = 34.0;
      s.padLeft = 36.0;
      s.padRight = 36.0;
      s.bodyFontSize = 17;
      s.lineHeight = 30.0;
      s.paragraphGap = 12.0;
      s.darkSurface = true;
      break;

    case Template::CodeShare:
      s.canvasTop = QColor(QStringLiteral("#2a303c"));
      s.canvasBottom = QColor(QStringLiteral("#1a1e26"));
      s.cardFill = QColor(QStringLiteral("#15181e"));
      s.cardBorder = QColor(255, 255, 255, 28);
      s.shadowColor = QColor(0, 0, 0, 88);
      s.textColor = QColor(QStringLiteral("#e3e7ee"));
      s.mutedColor = QColor(QStringLiteral("#848d9b"));
      s.dividerColor = QColor(255, 255, 255, 18);
      s.accentColor = QColor(QStringLiteral("#6a7384"));
      s.chromeBg = QColor(QStringLiteral("#1c2028"));
      s.cardRadius = 12.0;
      s.padTop = 22.0;
      s.padBottom = 24.0;
      s.padLeft = 24.0;
      s.padRight = 24.0;
      s.bodyFontSize = 14;
      s.lineHeight = 23.0;
      s.paragraphGap = 0.0;
      s.monospace = true;
      s.showWindowBar = true;
      s.showLineNumbers = true;
      s.darkSurface = true;
      break;

    case Template::QuoteCard:
    case Template::Count:
      s.canvasTop = QColor(QStringLiteral("#ece9e2"));
      s.canvasBottom = QColor(QStringLiteral("#e2ded5"));
      s.cardFill = QColor(QStringLiteral("#fcfbf8"));
      s.cardBorder = QColor(QStringLiteral("#dcd7cd"));
      s.shadowColor = QColor(36, 30, 22, 24);
      s.textColor = QColor(QStringLiteral("#1d1a16"));
      s.mutedColor = QColor(QStringLiteral("#786b5d"));
      s.dividerColor = QColor(QStringLiteral("#e5dfd4"));
      s.accentColor = QColor(QStringLiteral("#9e6d4b"));
      s.cardRadius = 12.0;
      s.padTop = 36.0;
      s.padBottom = 36.0;
      s.padLeft = 42.0;
      s.padRight = 38.0;
      s.bodyFontSize = 18;
      s.lineHeight = 33.0;
      s.paragraphGap = 14.0;
      s.showQuoteDecoration = true;
      break;
  }
  return s;
}

// Card fonts use Vellora's font stacks at fixed designed pixel sizes so card
// typography stays stable regardless of the user's reading zoom preference.
QFont cardBodyFont(const CardStyle& style) {
  QFont font;
  font.setFamilies(theme::withoutEmpty(style.monospace ? theme::monoFamilies() : theme::uiFamilies()));
  font.setPixelSize(style.bodyFontSize);
  font.setWeight(QFont::Normal);
  font.setHintingPreference(theme::textHinting(true, style.bodyFontSize));
  return font;
}

QFont cardMetaFont(bool monospace, int pixelSize = 12) {
  QFont font;
  font.setFamilies(theme::withoutEmpty(monospace ? theme::monoFamilies() : theme::uiFamilies()));
  font.setPixelSize(pixelSize);
  font.setWeight(QFont::Normal);
  font.setHintingPreference(theme::textHinting(false, pixelSize));
  return font;
}

QString effectiveSignature(const Options& options) {
  if (!options.showSignature) return {};
  QString text = options.signature;
  text.replace(QChar::ParagraphSeparator, QLatin1Char(' '));
  text.replace(QChar::LineSeparator, QLatin1Char(' '));
  text.replace(QLatin1Char('\r'), QLatin1Char(' '));
  text.replace(QLatin1Char('\n'), QLatin1Char(' '));
  text = text.trimmed();
  if (text.size() > Limits::kMaxSignatureChars) {
    int cut = Limits::kMaxSignatureChars;
    if (cut > 0 && text.at(cut - 1).isHighSurrogate()) --cut;
    text = text.left(cut).trimmed() + QStringLiteral("…");
  }
  return text.isEmpty() ? QStringLiteral("Vellora") : text;
}

struct LaidOutParagraph {
  std::unique_ptr<QTextLayout> layout;
  int lineNumber = 0;  // 1-based logical line number (used in CodeShare)
  qreal y = 0.0;       // top offset relative to body origin
  int visibleLines = 0;
};

void paintSoftShadow(QPainter& painter, const QRectF& card, qreal radius, const QColor& baseColor) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  struct Layer {
    qreal offsetY;
    qreal blur;
    qreal alphaScale;
  };
  const Layer layers[] = {{2.0, 6.0, 0.55}, {8.0, 22.0, 1.0}};
  for (const Layer& layer : layers) {
    const int steps = qMax(4, qRound(layer.blur / 2.0));
    QColor step = baseColor;
    const qreal targetAlpha = qBound<qreal>(0.0, baseColor.alphaF() * layer.alphaScale, 0.55);
    step.setAlphaF(1.0 - std::pow(1.0 - targetAlpha, 1.0 / steps));
    painter.setBrush(step);
    for (int i = 0; i < steps; ++i) {
      const qreal grow = layer.blur * 0.5 - (i + 0.5) * layer.blur / steps;
      const QRectF rect = card.translated(0.0, layer.offsetY).adjusted(-grow, -grow, grow, grow);
      const qreal r = qMax<qreal>(0.0, radius + grow);
      painter.drawRoundedRect(rect, r, r);
    }
  }
  painter.restore();
}

void paintDecorativeQuotes(QPainter& painter, const QPointF& origin, const QColor& color) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(Qt::NoPen);
  painter.setBrush(color);
  // Two crisp geometric quotation drops that render identically on every OS.
  for (int i = 0; i < 2; ++i) {
    const qreal x = origin.x() + i * 13.0;
    const qreal y = origin.y();
    QPainterPath glyph;
    glyph.addEllipse(QRectF(x, y + 7.0, 9.0, 9.0));
    glyph.moveTo(x + 1.0, y + 10.0);
    glyph.quadTo(x + 1.0, y + 1.0, x + 8.5, y);
    glyph.lineTo(x + 9.5, y + 2.6);
    glyph.quadTo(x + 5.0, y + 4.0, x + 5.5, y + 8.5);
    glyph.closeSubpath();
    painter.drawPath(glyph);
  }
  painter.restore();
}

QSize computeOutputPixelSize(const QSize& logicalSize, Quality quality, qreal previewDpr = 1.0,
                             qreal* appliedScaleOut = nullptr, bool* clampedOut = nullptr) {
  const int logicalW = qMax(1, logicalSize.width());
  const int logicalH = qMax(1, logicalSize.height());
  const qreal clampedDpr = qBound<qreal>(1.0, previewDpr, 3.0);
  const qreal desiredScale =
      quality == Quality::HighRes ? Limits::kExportScale : Limits::kPreviewScale * clampedDpr;
  const qreal maxScaleW = qreal(Limits::kMaxPixelWidth) / qreal(logicalW);
  const qreal maxScaleH = qreal(Limits::kMaxPixelHeight) / qreal(logicalH);
  const double maxPixels = double(Limits::kMaxImageBytes / 4LL);
  const double logicalArea = double(logicalW) * double(logicalH);
  const qreal maxScaleMem = logicalArea > 0.0 ? qreal(std::sqrt(maxPixels / logicalArea)) : desiredScale;

  qreal scale = qMin(desiredScale, qMin(qMin(maxScaleW, maxScaleH), maxScaleMem));
  scale = qMax<qreal>(0.25, scale);

  int physW = qBound(1, qCeil(logicalW * scale), Limits::kMaxPixelWidth);
  int physH = qBound(1, qCeil(logicalH * scale), Limits::kMaxPixelHeight);
  if (static_cast<qint64>(physW) * static_cast<qint64>(physH) * 4LL > Limits::kMaxImageBytes) {
    physH = qMax(1, static_cast<int>(Limits::kMaxImageBytes / (4LL * static_cast<qint64>(physW))));
    if (clampedOut) *clampedOut = true;
  }
  if (appliedScaleOut) *appliedScaleOut = scale;
  return QSize(physW, physH);
}

QIcon makeTemplateSwatch(Template tmpl) {
  const CardStyle style = styleFor(tmpl);
  constexpr int size = 20;
  QPixmap pixmap(size * 2, size * 2);
  pixmap.setDevicePixelRatio(2.0);
  pixmap.fill(Qt::transparent);
  QPainter p(&pixmap);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRectF outer(1.0, 1.0, size - 2.0, size - 2.0);
  QLinearGradient bg(outer.topLeft(), outer.bottomRight());
  bg.setColorAt(0.0, style.canvasTop);
  bg.setColorAt(1.0, style.canvasBottom);
  p.setBrush(bg);
  p.setPen(QPen(style.darkSurface ? QColor(255, 255, 255, 48) : QColor(0, 0, 0, 32), 1.0));
  p.drawRoundedRect(outer, 4.5, 4.5);

  const QRectF inner = outer.adjusted(3.5, 3.5, -3.5, -3.5);
  p.setPen(Qt::NoPen);
  p.setBrush(style.cardFill);
  p.drawRoundedRect(inner, 2.0, 2.0);

  if (style.showWindowBar) {
    p.setBrush(QColor(QStringLiteral("#ff5f56")));
    p.drawEllipse(QRectF(inner.left() + 1.8, inner.top() + 1.8, 2.0, 2.0));
    p.setBrush(QColor(QStringLiteral("#ffbd2e")));
    p.drawEllipse(QRectF(inner.left() + 4.6, inner.top() + 1.8, 2.0, 2.0));
  } else if (style.showQuoteDecoration) {
    p.setBrush(style.accentColor);
    p.drawRoundedRect(QRectF(inner.left() + 2.0, inner.top() + 2.0, 1.8, inner.height() - 4.0), 0.9, 0.9);
  } else if (style.showTopBookmarkRule) {
    p.setBrush(style.accentColor);
    p.drawRoundedRect(QRectF(inner.left() + 2.5, inner.top() + 1.8, inner.width() - 5.0, 1.5), 0.75, 0.75);
  } else {
    p.setBrush(style.textColor);
    p.setOpacity(0.55);
    p.drawRoundedRect(QRectF(inner.left() + 2.0, inner.top() + 3.0, inner.width() - 4.0, 1.4), 0.7, 0.7);
    p.drawRoundedRect(QRectF(inner.left() + 2.0, inner.top() + 6.0, inner.width() - 6.0, 1.4), 0.7, 0.7);
  }
  p.end();
  return QIcon(pixmap);
}

// Lightweight toggle matching ToggleSwitch tokens in settings_page.cpp,
// kept local to share_card.cpp so test_lib_docview stays independent of the app layer.
class CardToggleSwitch final : public QAbstractButton {
 public:
  explicit CardToggleSwitch(QWidget* parent = nullptr) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover, true);
    setFixedSize(sizeHint());
    theme::onColorSchemeChanged(this, [this] { update(); });
    theme::onWindowActivityChanged(this, [this] { update(); });
  }

  QSize sizeHint() const override { return QSize(40, 24); }

 protected:
  bool event(QEvent* event) override {
    switch (event->type()) {
      case QEvent::Enter:
      case QEvent::Leave:
      case QEvent::FocusIn:
      case QEvent::FocusOut:
        update();
        break;
      default:
        break;
    }
    return QAbstractButton::event(event);
  }

  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      click();
      event->accept();
      return;
    }
    QAbstractButton::keyPressEvent(event);
  }

  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (!isEnabled()) painter.setOpacity(0.4);
    const QRectF track(2, 2, 36, 20);
    const bool on = isChecked();
    painter.setPen(Qt::NoPen);
    QColor trackColor;
    if (on) {
      trackColor = underMouse() ? theme::primaryFillHover() : theme::primaryFill();
    } else {
      trackColor = theme::faint();
      if (underMouse()) trackColor = theme::isDark() ? trackColor.lighter(115) : trackColor.darker(115);
    }
    painter.setBrush(trackColor);
    painter.drawRoundedRect(track, 10, 10);
    const qreal knobX = on ? (track.right() - 18) : (track.left() + 2);
    const QRectF knob(knobX, track.top() + 2, 16, 16);
    painter.setBrush(on ? theme::surface() : (theme::isDark() ? theme::text() : theme::raised()));
    painter.drawEllipse(knob);
  }
};

class PreviewCanvas final : public QWidget {
 public:
  explicit PreviewCanvas(QWidget* parent = nullptr) : QWidget(parent) {
    setObjectName(QStringLiteral("shareCardPreviewCanvas"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }

  void setPreviewImage(const QImage& image) {
    image_ = image;
    updateGeometryForViewport(viewportWidth_);
    update();
  }

  void updateGeometryForViewport(int viewportWidth) {
    viewportWidth_ = qMax(160, viewportWidth);
    const int pad = 20;
    const int availW = qMax(120, viewportWidth_ - pad * 2);
    const QSizeF logical = image_.deviceIndependentSize();
    if (image_.isNull() || logical.width() <= 0.0 || logical.height() <= 0.0) {
      setMinimumSize(viewportWidth_, 240);
      resize(viewportWidth_, 240);
      return;
    }
    const qreal scale = qMin<qreal>(1.0, qreal(availW) / logical.width());
    const int drawW = qMax(1, qRound(logical.width() * scale));
    const int drawH = qMax(1, qRound(logical.height() * scale));
    const int totalW = qMax(viewportWidth_, drawW + pad * 2);
    const int totalH = qMax(240, drawH + pad * 2);
    setMinimumSize(totalW, totalH);
    resize(totalW, totalH);
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QSizeF logical = image_.deviceIndependentSize();
    if (image_.isNull() || logical.width() <= 0.0 || logical.height() <= 0.0) return;

    const int pad = 20;
    const int availW = qMax(120, width() - pad * 2);
    const qreal scale = qMin<qreal>(1.0, qreal(availW) / logical.width());
    const qreal drawW = logical.width() * scale;
    const qreal drawH = logical.height() * scale;
    const qreal x = (width() - drawW) * 0.5;
    const qreal y = height() > drawH + pad * 2 ? (height() - drawH) * 0.5 : qreal(pad);
    const QRectF target(x, y, drawW, drawH);

    painter.drawImage(target, image_);
    theme::paintHairline(painter, target, theme::HairlineAll, 0.0, theme::border());
  }

 private:
  QImage image_;
  int viewportWidth_ = 460;
};

}  // namespace

QString templateName(Template tmpl) {
  switch (tmpl) {
    case Template::MinimalWhite:
      return ui::tr("极简白");
    case Template::WarmPaper:
      return ui::tr("暖色纸张");
    case Template::DarkReading:
      return ui::tr("深色阅读");
    case Template::CodeShare:
      return ui::tr("代码分享");
    case Template::QuoteCard:
    case Template::Count:
      return ui::tr("引用卡片");
  }
  return ui::tr("极简白");
}

PreparedText prepareText(const QString& raw) {
  PreparedText out;
  if (raw.isEmpty()) return out;

  // Bounded normalization: stop scanning once we exceed hard character or line
  // limits after the first non-blank line so multi-megabyte selections cannot
  // allocate unbounded intermediate strings.
  QStringList lines;
  QString currentLine;
  bool seenContent = false;
  bool stoppedEarly = false;
  int totalChars = 0;

  auto flushLine = [&](bool force) {
    if (!seenContent) {
      if (currentLine.trimmed().isEmpty()) {
        currentLine.clear();
        return;
      }
      seenContent = true;
    }
    if (lines.size() >= Limits::kMaxLines) {
      if (!currentLine.trimmed().isEmpty()) stoppedEarly = true;
      currentLine.clear();
      return;
    }
    if (!lines.isEmpty()) ++totalChars;
    totalChars += currentLine.size();
    lines.append(std::move(currentLine));
    currentLine.clear();
    if (!force && totalChars > Limits::kMaxTextChars + 16) {
      stoppedEarly = true;
    }
  };

  const qsizetype n = raw.size();
  for (qsizetype i = 0; i < n && !stoppedEarly; ++i) {
    const QChar ch = raw.at(i);
    if (ch == QLatin1Char('\r')) {
      if (i + 1 < n && raw.at(i + 1) == QLatin1Char('\n')) ++i;
      flushLine(false);
    } else if (ch == QLatin1Char('\n') || ch == QChar::ParagraphSeparator || ch == QChar::LineSeparator) {
      flushLine(false);
    } else if (ch == QChar::ObjectReplacementCharacter) {
      continue;
    } else if (ch == QLatin1Char('\t')) {
      if (lines.size() >= Limits::kMaxLines) {
        continue;
      }
      currentLine.append(ch);
    } else if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
      continue;
    } else {
      if (lines.size() >= Limits::kMaxLines) {
        if (!ch.isSpace()) stoppedEarly = true;
        continue;
      }
      currentLine.append(ch);
      if (seenContent && totalChars + currentLine.size() > Limits::kMaxTextChars + 16) {
        stoppedEarly = true;
      } else if (!seenContent && !ch.isSpace()) {
        seenContent = true;
      }
    }
  }
  if (!currentLine.isEmpty()) flushLine(true);

  while (!lines.isEmpty() && lines.last().trimmed().isEmpty()) lines.removeLast();
  if (lines.isEmpty()) return out;

  // Trim trailing whitespace on the last line without disturbing leading code indentation.
  QString& last = lines.last();
  while (!last.isEmpty() && last.back().isSpace()) last.chop(1);

  out.originalLines = lines.size();
  int measuredChars = 0;
  for (int i = 0; i < lines.size(); ++i) {
    measuredChars += lines.at(i).size();
    if (i > 0) ++measuredChars;
  }
  out.originalChars = measuredChars;
  out.longText = stoppedEarly || out.originalChars > Limits::kSoftLongTextChars ||
                 out.originalLines > Limits::kSoftLongTextLines;
  out.truncated = stoppedEarly;

  if (lines.size() > Limits::kMaxLines) {
    lines = lines.mid(0, Limits::kMaxLines);
    out.truncated = true;
  }

  QString joined = lines.join(QLatin1Char('\n'));
  if (joined.size() > Limits::kMaxTextChars) {
    int cut = Limits::kMaxTextChars;
    if (cut > 0 && joined.at(cut - 1).isHighSurrogate()) --cut;
    joined = joined.left(cut);
    while (!joined.isEmpty() && joined.back().isSpace()) joined.chop(1);
    out.truncated = true;
  }

  if (out.truncated && !joined.endsWith(QStringLiteral("…"))) {
    joined.append(QStringLiteral("…"));
  }
  out.text = std::move(joined);
  return out;
}

RenderResult render(const QString& rawText, const Options& options, Quality quality, qreal previewDpr) {
  RenderResult result;
  const PreparedText prepared = prepareText(rawText);
  result.longText = prepared.longText;
  result.textTruncated = prepared.truncated;
  if (prepared.text.isEmpty()) {
    result.error = ui::tr("没有可用于生成卡片的文本。");
    return result;
  }

  const CardStyle style = styleFor(options.tmpl);
  const int margin = qBound(Limits::kMinMargin, options.margin, Limits::kMaxMargin);
  const QString sig = effectiveSignature(options);
  const bool hasSignature = !sig.isEmpty();

  const qreal cardWidth = Limits::kCardInnerWidth;
  const qreal logicalWidth = cardWidth + 2.0 * margin;

  const QFont bodyFont = cardBodyFont(style);
  const QFont metaFont = cardMetaFont(style.monospace, style.showQuoteDecoration ? 13 : 12);
  const QFont lineNumFont = cardMetaFont(true, 12);
  const QFontMetricsF bodyMetrics(bodyFont);
  const QFontMetricsF metaMetrics(metaFont);

  const QStringList paragraphs = prepared.text.split(QLatin1Char('\n'));
  qreal gutterWidth = 0.0;
  if (style.showLineNumbers) {
    const int digits = qMax(2, QString::number(paragraphs.size()).size());
    const QFontMetricsF numMetrics(lineNumFont);
    gutterWidth = std::ceil(numMetrics.horizontalAdvance(QString(digits, QLatin1Char('9')))) + 20.0;
  }

  const qreal windowBarHeight = style.showWindowBar ? 38.0 : 0.0;
  const qreal quoteHeaderHeight = style.showQuoteDecoration ? 28.0 : 0.0;
  const qreal quoteBarInset = style.showQuoteDecoration ? 18.0 : 0.0;

  qreal footerHeight = 0.0;
  if (hasSignature) {
    if (style.showWindowBar) {
      footerHeight = 36.0;
    } else if (style.showQuoteDecoration) {
      footerHeight = 20.0 + std::ceil(metaMetrics.height());
    } else {
      footerHeight = 22.0 + 14.0 + std::ceil(metaMetrics.height());
    }
  }

  const qreal textWidth = qMax<qreal>(
      120.0, cardWidth - style.padLeft - style.padRight - gutterWidth - quoteBarInset);

  const qreal chromeHeight = 2.0 * margin + windowBarHeight + style.padTop + quoteHeaderHeight +
                             style.padBottom + footerHeight;
  const qreal maxBodyHeight = qMax<qreal>(style.lineHeight * 2.0, Limits::kMaxLogicalHeight - chromeHeight);

  QTextOption textOption;
  textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  const qreal spaceWidth = qMax<qreal>(4.0, bodyMetrics.horizontalAdvance(QLatin1Char(' ')));
  textOption.setTabStopDistance(spaceWidth * 4.0);

  std::vector<LaidOutParagraph> laidOut;
  laidOut.reserve(static_cast<size_t>(paragraphs.size()));

  qreal y = 0.0;
  for (int i = 0; i < paragraphs.size(); ++i) {
    if (i > 0) {
      if (y + style.paragraphGap + style.lineHeight > maxBodyHeight) {
        result.heightClamped = true;
        break;
      }
      y += style.paragraphGap;
    }

    auto layout = std::make_unique<QTextLayout>(paragraphs.at(i), bodyFont);
    layout->setTextOption(textOption);
    layout->beginLayout();
    int visible = 0;
    qreal localY = 0.0;
    while (true) {
      QTextLine line = layout->createLine();
      if (!line.isValid()) break;
      if (y + localY + style.lineHeight > maxBodyHeight && (i > 0 || visible > 0)) {
        result.heightClamped = true;
        break;
      }
      line.setLineWidth(textWidth);
      line.setPosition(QPointF(0.0, localY));
      localY += style.lineHeight;
      ++visible;
    }
    layout->endLayout();

    if (visible == 0) {
      // Blank line between paragraphs still occupies one line rhythm.
      if (y + style.lineHeight > maxBodyHeight && i > 0) {
        result.heightClamped = true;
        break;
      }
      localY = style.lineHeight;
    }

    LaidOutParagraph item;
    item.layout = std::move(layout);
    item.lineNumber = i + 1;
    item.y = y;
    item.visibleLines = visible;
    laidOut.push_back(std::move(item));
    y += localY;

    if (result.heightClamped) break;
  }

  const qreal bodyHeight = qMax<qreal>(style.lineHeight, y);
  const qreal cardHeight =
      windowBarHeight + style.padTop + quoteHeaderHeight + bodyHeight + style.padBottom + footerHeight;
  const int logicalW = qCeil(logicalWidth);
  const int logicalH = qMin(Limits::kMaxLogicalHeight, qCeil(cardHeight + 2.0 * margin));
  result.logicalSize = QSize(logicalW, logicalH);

  qreal scale = 1.0;
  const QSize pixelSize =
      computeOutputPixelSize(result.logicalSize, quality, previewDpr, &scale, &result.heightClamped);
  const int physW = pixelSize.width();
  const int physH = pixelSize.height();
  result.appliedScale = scale;

  QImage image(physW, physH, QImage::Format_RGB32);
  if (image.isNull()) {
    result.error = ui::tr("图片尺寸超出内存上限，渲染失败。");
    return result;
  }

  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::TextAntialiasing, true);
  painter.scale(qreal(physW) / qreal(logicalW), qreal(physH) / qreal(logicalH));

  // 1. Outer canvas background
  const QRectF canvasRect(0.0, 0.0, logicalW, logicalH);
  QLinearGradient canvasGrad(canvasRect.topLeft(), canvasRect.bottomRight());
  canvasGrad.setColorAt(0.0, style.canvasTop);
  canvasGrad.setColorAt(1.0, style.canvasBottom);
  painter.fillRect(canvasRect, canvasGrad);

  // 2. Card shadow + rounded surface
  const QRectF cardRect(margin, margin, cardWidth, logicalH - 2.0 * margin);
  paintSoftShadow(painter, cardRect, style.cardRadius, style.shadowColor);

  QPainterPath cardPath;
  cardPath.addRoundedRect(cardRect, style.cardRadius, style.cardRadius);
  painter.fillPath(cardPath, style.cardFill);

  // Clipped interior chrome
  painter.save();
  painter.setClipPath(cardPath);

  if (style.showWindowBar) {
    const QRectF barRect(cardRect.left(), cardRect.top(), cardRect.width(), windowBarHeight);
    painter.fillRect(barRect, style.chromeBg);
    painter.setPen(QPen(style.dividerColor, 1.0));
    painter.drawLine(QPointF(barRect.left(), barRect.bottom() - 0.5),
                     QPointF(barRect.right(), barRect.bottom() - 0.5));
    const QColor dots[3] = {QColor(QStringLiteral("#ff5f56")), QColor(QStringLiteral("#ffbd2e")),
                            QColor(QStringLiteral("#27c93f"))};
    painter.setPen(Qt::NoPen);
    const qreal dotY = barRect.center().y() - 5.0;
    for (int i = 0; i < 3; ++i) {
      painter.setBrush(dots[i]);
      painter.drawEllipse(QRectF(barRect.left() + 18.0 + i * 18.0, dotY, 10.0, 10.0));
    }
  }

  if (style.showTopBookmarkRule) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(style.accentColor);
    const qreal ruleW = 48.0;
    painter.drawRoundedRect(
        QRectF(cardRect.left() + style.padLeft, cardRect.top() + 20.0, ruleW, 3.0), 1.5, 1.5);
  }

  const qreal bodyOriginX = cardRect.left() + style.padLeft + gutterWidth + quoteBarInset;
  const qreal bodyOriginY = cardRect.top() + windowBarHeight + style.padTop + quoteHeaderHeight;

  if (style.showQuoteDecoration) {
    QColor quoteMarkColor = style.accentColor;
    quoteMarkColor.setAlpha(78);
    paintDecorativeQuotes(painter, QPointF(bodyOriginX, cardRect.top() + style.padTop - 2.0), quoteMarkColor);

    painter.setPen(Qt::NoPen);
    painter.setBrush(style.accentColor);
    const qreal barX = cardRect.left() + style.padLeft;
    const qreal barTop = bodyOriginY + 4.0;
    const qreal barHeight = qMax<qreal>(24.0, bodyHeight - 8.0);
    painter.drawRoundedRect(QRectF(barX, barTop, 3.5, barHeight), 1.75, 1.75);
  }

  if (style.showLineNumbers) {
    const qreal sepX = cardRect.left() + style.padLeft + gutterWidth - 8.0;
    painter.setPen(QPen(style.dividerColor, 1.0));
    painter.drawLine(QPointF(sepX, bodyOriginY - 2.0), QPointF(sepX, bodyOriginY + bodyHeight + 2.0));
  }

  // 3. Body text & line numbers
  const qreal ascentOffset = (style.lineHeight - bodyMetrics.height()) * 0.5;
  for (const LaidOutParagraph& item : laidOut) {
    if (style.showLineNumbers) {
      painter.setFont(lineNumFont);
      painter.setPen(style.accentColor);
      const QRectF numRect(cardRect.left() + style.padLeft, bodyOriginY + item.y, gutterWidth - 16.0,
                           style.lineHeight);
      painter.drawText(numRect, Qt::AlignRight | Qt::AlignVCenter, QString::number(item.lineNumber));
    }
    painter.setPen(style.textColor);
    for (int li = 0; li < item.visibleLines; ++li) {
      const QTextLine line = item.layout->lineAt(li);
      line.draw(&painter, QPointF(bodyOriginX, bodyOriginY + item.y + ascentOffset));
    }
  }

  // Soft fade cue if height reached the hard limit.
  if (result.heightClamped) {
    const qreal fadeH = 44.0;
    const qreal fadeTop = qMax(bodyOriginY, bodyOriginY + bodyHeight - fadeH);
    QLinearGradient fade(QPointF(0.0, fadeTop), QPointF(0.0, fadeTop + fadeH));
    QColor transparentCard = style.cardFill;
    transparentCard.setAlpha(0);
    fade.setColorAt(0.0, transparentCard);
    fade.setColorAt(0.85, style.cardFill);
    fade.setColorAt(1.0, style.cardFill);
    painter.fillRect(QRectF(cardRect.left() + 1.0, fadeTop, cardRect.width() - 2.0, fadeH + 2.0), fade);
    painter.setFont(metaFont);
    painter.setPen(style.mutedColor);
    painter.drawText(QRectF(bodyOriginX, fadeTop + fadeH - 20.0, textWidth, 20.0),
                     Qt::AlignCenter, QStringLiteral("…"));
  }

  // 4. Optional signature footer
  if (hasSignature) {
    painter.setFont(metaFont);
    if (style.showWindowBar) {
      const QRectF statusRect(cardRect.left(), cardRect.bottom() - footerHeight, cardRect.width(), footerHeight);
      painter.fillRect(statusRect, style.chromeBg);
      painter.setPen(QPen(style.dividerColor, 1.0));
      painter.drawLine(QPointF(statusRect.left(), statusRect.top() + 0.5),
                       QPointF(statusRect.right(), statusRect.top() + 0.5));
      painter.setPen(style.mutedColor);
      const QRectF textRect = statusRect.adjusted(style.padLeft, 0.0, -style.padRight, 0.0);
      const QString elided = metaMetrics.elidedText(sig, Qt::ElideRight, textRect.width());
      painter.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, elided);
    } else if (style.showQuoteDecoration) {
      const qreal sigTop = cardRect.bottom() - style.padBottom - std::ceil(metaMetrics.height());
      const QRectF textRect(bodyOriginX, sigTop, textWidth, std::ceil(metaMetrics.height()) + 2.0);
      painter.setPen(style.mutedColor);
      const QString formatted = QStringLiteral("— ") + sig;
      const QString elided = metaMetrics.elidedText(formatted, Qt::ElideRight, textRect.width());
      painter.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, elided);
    } else {
      const qreal lineY = cardRect.bottom() - style.padBottom - std::ceil(metaMetrics.height()) - 14.0;
      painter.setPen(QPen(style.dividerColor, 1.0));
      painter.drawLine(QPointF(cardRect.left() + style.padLeft, lineY),
                       QPointF(cardRect.right() - style.padRight, lineY));
      const QRectF textRect(cardRect.left() + style.padLeft, lineY + 14.0,
                            cardRect.width() - style.padLeft - style.padRight,
                            std::ceil(metaMetrics.height()) + 2.0);
      painter.setPen(style.mutedColor);
      const QString formatted =
          options.tmpl == Template::WarmPaper ? QStringLiteral("— ") + sig : sig;
      const QString elided = metaMetrics.elidedText(formatted, Qt::ElideRight, textRect.width());
      painter.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, elided);
    }
  }

  painter.restore();

  // Crisp card border stroked above interior fills.
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(style.cardBorder, 1.0));
  painter.drawRoundedRect(cardRect.adjusted(0.5, 0.5, -0.5, -0.5), style.cardRadius, style.cardRadius);
  painter.end();

  if (quality == Quality::Preview) {
    // Preview keeps devicePixelRatio so PreviewCanvas maps physical pixels 1:1
    // onto HiDPI screens at unchanged logical size. HighRes keeps 1.0 so saved
    // PNGs and clipboard payloads preserve their full physical pixel dimensions.
    image.setDevicePixelRatio(scale);
  }

  result.image = std::move(image);
  return result;
}

QString validateSavePath(const QString& target) {
  const QString cleaned = target.trimmed();
  if (cleaned.isEmpty()) return ui::tr("请指定有效的文件路径。");
  const QFileInfo info(cleaned);
  if (info.isDir()) return ui::tr("目标位置是一个文件夹，无法保存。");
  if (info.suffix().compare(QLatin1String("png"), Qt::CaseInsensitive) != 0) {
    return ui::tr("保存的文件扩展名必须是 .png。");
  }
  if (!info.dir().exists()) return ui::tr("目标文件夹不存在。");
  return {};
}

SaveResult savePng(const QString& target, const QImage& image) {
  if (image.isNull()) return {false, ui::tr("PNG 编码失败。")};
  const QString refusal = validateSavePath(target);
  if (!refusal.isEmpty()) return {false, refusal};

  QSaveFile file(target.trimmed());
  if (!file.open(QIODevice::WriteOnly)) {
    return {false, file.errorString()};
  }
  if (!image.save(&file, "PNG")) {
    file.cancelWriting();
    return {false, ui::tr("PNG 编码失败。")};
  }
  if (!file.commit()) return {false, file.errorString()};
  return {true, {}};
}

bool copyImageToClipboard(const QImage& image) {
  if (image.isNull()) return false;
  QClipboard* clipboard = QGuiApplication::clipboard();
  if (!clipboard) return false;

  auto* mime = new QMimeData;
  mime->setImageData(image);
  QBuffer encoded;
  if (encoded.open(QIODevice::WriteOnly) && image.save(&encoded, "PNG")) {
    mime->setData(QStringLiteral("image/png"), encoded.data());
  }
  clipboard->setMimeData(mime);
  return true;
}

void show(QWidget* parent, const QString& text) {
  if (prepareText(text).text.isEmpty()) return;
  Dialog dialog(text, parent);
  dialog.exec();
}

// ---------------------------------------------------------------- Dialog UI

struct Dialog::Ui {
  QWidget* previewPane = nullptr;
  QLabel* noticeBanner = nullptr;
  QScrollArea* scrollArea = nullptr;
  PreviewCanvas* previewCanvas = nullptr;

  QWidget* sidePane = nullptr;
  QButtonGroup* templateGroup = nullptr;
  QVector<QPushButton*> templateButtons;
  QLabel* marginTitle = nullptr;
  QLabel* marginValue = nullptr;
  QSlider* marginSlider = nullptr;
  CardToggleSwitch* signatureToggle = nullptr;
  QLineEdit* signatureEdit = nullptr;
  QLabel* statusLabel = nullptr;
  QPushButton* copyButton = nullptr;
  QPushButton* saveButton = nullptr;

  QTimer* previewTimer = nullptr;
  QTimer* statusTimer = nullptr;
  bool statusIsError = false;
  qreal lastPreviewDpr = 1.0;
};

Dialog::Dialog(const QString& text, QWidget* parent)
    : QDialog(parent), sourceText_(text), ui_(std::make_unique<Ui>()) {
  setObjectName(QStringLiteral("shareCardDialog"));
  setWindowTitle(ui::tr("生成分享卡片"));
  setModal(true);
  setMinimumSize(680, 460);

  QSize initial(860, 600);
  if (parent) {
    const QSize host = parent->window() ? parent->window()->size() : parent->size();
    if (host.width() > 300 && host.height() > 300) {
      initial.setWidth(qBound(680, host.width() - 80, 920));
      initial.setHeight(qBound(460, host.height() - 80, 660));
    }
  }
  resize(initial);

  buildUi();
  applyTheme();
  theme::onColorSchemeChanged(this, [this] { applyTheme(); });
  theme::onWindowActivityChanged(this, [this] { applyTheme(); });
  refreshPreview();
}

Dialog::~Dialog() = default;

void Dialog::buildUi() {
  auto* root = new QHBoxLayout(this);
  root->setContentsMargins(0, 0, 0, 0);
  root->setSpacing(0);

  // Left: real-time low-resolution preview + long-text advisory banner.
  ui_->previewPane = new QWidget(this);
  ui_->previewPane->setObjectName(QStringLiteral("shareCardPreviewPane"));
  auto* previewLayout = new QVBoxLayout(ui_->previewPane);
  previewLayout->setContentsMargins(0, 0, 0, 0);
  previewLayout->setSpacing(0);

  ui_->noticeBanner = new QLabel(ui_->previewPane);
  ui_->noticeBanner->setObjectName(QStringLiteral("shareCardNotice"));
  ui_->noticeBanner->setWordWrap(true);
  ui_->noticeBanner->setFont(theme::uiFont(12));
  ui_->noticeBanner->setContentsMargins(16, 10, 16, 10);
  ui_->noticeBanner->setVisible(false);
  hairline::set(ui_->noticeBanner, theme::HairlineBottom);
  previewLayout->addWidget(ui_->noticeBanner);

  ui_->scrollArea = new QScrollArea(ui_->previewPane);
  ui_->scrollArea->setObjectName(QStringLiteral("shareCardScroll"));
  ui_->scrollArea->setFrameShape(QFrame::NoFrame);
  ui_->scrollArea->setWidgetResizable(false);
  ui_->scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  ui_->scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

  ui_->previewCanvas = new PreviewCanvas(ui_->scrollArea);
  ui_->scrollArea->setWidget(ui_->previewCanvas);
  previewLayout->addWidget(ui_->scrollArea, 1);
  root->addWidget(ui_->previewPane, 1);

  // Right: controls & primary export actions.
  ui_->sidePane = new QWidget(this);
  ui_->sidePane->setObjectName(QStringLiteral("shareCardSidePane"));
  ui_->sidePane->setFixedWidth(280);
  hairline::set(ui_->sidePane, theme::HairlineLeft);
  auto* side = new QVBoxLayout(ui_->sidePane);
  side->setContentsMargins(20, 20, 20, 20);
  side->setSpacing(16);

  // Section 1: 5 templates
  auto* templateSection = new QVBoxLayout;
  templateSection->setSpacing(8);
  auto* templateTitle = new QLabel(ui::tr("模板"), ui_->sidePane);
  templateTitle->setObjectName(QStringLiteral("shareCardSectionTitle"));
  templateTitle->setFont(theme::uiFont(12, QFont::DemiBold));
  templateSection->addWidget(templateTitle);

  auto* grid = new QGridLayout;
  grid->setContentsMargins(0, 0, 0, 0);
  grid->setHorizontalSpacing(8);
  grid->setVerticalSpacing(8);

  ui_->templateGroup = new QButtonGroup(this);
  ui_->templateGroup->setExclusive(true);
  for (int i = 0; i < static_cast<int>(Template::Count); ++i) {
    const auto tmpl = static_cast<Template>(i);
    auto* button = new QPushButton(templateName(tmpl), ui_->sidePane);
    button->setObjectName(QStringLiteral("shareCardTemplateButton"));
    button->setCheckable(true);
    button->setAutoDefault(false);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(36);
    button->setFont(theme::uiFont(13));
    button->setIcon(makeTemplateSwatch(tmpl));
    button->setIconSize(QSize(20, 20));
    button->setChecked(tmpl == options_.tmpl);
    ui_->templateGroup->addButton(button, i);
    ui_->templateButtons.append(button);
    const int row = i / 2;
    const int col = i % 2;
    if (i == static_cast<int>(Template::Count) - 1 && col == 0) {
      grid->addWidget(button, row, 0, 1, 2);
    } else {
      grid->addWidget(button, row, col);
    }
  }
  connect(ui_->templateGroup, &QButtonGroup::idClicked, this, [this](int id) {
    if (id < 0 || id >= static_cast<int>(Template::Count)) return;
    options_.tmpl = static_cast<Template>(id);
    schedulePreviewUpdate(true);
  });
  templateSection->addLayout(grid);
  side->addLayout(templateSection);

  // Section 2: Adjustable margin
  auto* marginSection = new QVBoxLayout;
  marginSection->setSpacing(6);
  auto* marginHeader = new QHBoxLayout;
  marginHeader->setContentsMargins(0, 0, 0, 0);
  ui_->marginTitle = new QLabel(ui::tr("边距"), ui_->sidePane);
  ui_->marginTitle->setObjectName(QStringLiteral("shareCardSectionTitle"));
  ui_->marginTitle->setFont(theme::uiFont(12, QFont::DemiBold));
  ui_->marginValue = new QLabel(QStringLiteral("%1 px").arg(options_.margin), ui_->sidePane);
  ui_->marginValue->setObjectName(QStringLiteral("shareCardMeta"));
  ui_->marginValue->setFont(theme::uiFont(12));
  marginHeader->addWidget(ui_->marginTitle);
  marginHeader->addStretch(1);
  marginHeader->addWidget(ui_->marginValue);
  marginSection->addLayout(marginHeader);

  ui_->marginSlider = new QSlider(Qt::Horizontal, ui_->sidePane);
  ui_->marginSlider->setObjectName(QStringLiteral("shareCardMarginSlider"));
  ui_->marginSlider->setRange(Limits::kMinMargin, Limits::kMaxMargin);
  ui_->marginSlider->setSingleStep(4);
  ui_->marginSlider->setPageStep(8);
  ui_->marginSlider->setValue(options_.margin);
  ui_->marginSlider->setAccessibleName(ui::tr("边距"));
  connect(ui_->marginSlider, &QSlider::valueChanged, this, [this](int value) {
    options_.margin = qBound(Limits::kMinMargin, value, Limits::kMaxMargin);
    ui_->marginValue->setText(QStringLiteral("%1 px").arg(options_.margin));
    schedulePreviewUpdate(false);
  });
  marginSection->addWidget(ui_->marginSlider);
  side->addLayout(marginSection);

  // Section 3: Optional signature
  auto* sigSection = new QVBoxLayout;
  sigSection->setSpacing(8);
  auto* sigRow = new QHBoxLayout;
  sigRow->setContentsMargins(0, 0, 0, 0);
  sigRow->setSpacing(10);
  auto* sigLabel = new QLabel(ui::tr("显示署名"), ui_->sidePane);
  sigLabel->setObjectName(QStringLiteral("shareCardSignatureLabel"));
  sigLabel->setFont(theme::uiFont(13));
  ui_->signatureToggle = new CardToggleSwitch(ui_->sidePane);
  ui_->signatureToggle->setObjectName(QStringLiteral("shareCardSignatureCheck"));
  ui_->signatureToggle->setAccessibleName(ui::tr("显示署名"));
  ui_->signatureToggle->setChecked(options_.showSignature);
  sigRow->addWidget(sigLabel, 1);
  sigRow->addWidget(ui_->signatureToggle, 0, Qt::AlignRight | Qt::AlignVCenter);
  sigSection->addLayout(sigRow);

  ui_->signatureEdit = new QLineEdit(ui_->sidePane);
  ui_->signatureEdit->setObjectName(QStringLiteral("shareCardSignatureEdit"));
  ui_->signatureEdit->setFont(theme::uiFont(13));
  ui_->signatureEdit->setFixedHeight(theme::controlHeight());
  ui_->signatureEdit->setMaxLength(Limits::kMaxSignatureChars);
  ui_->signatureEdit->setPlaceholderText(ui::tr("署名或来源（可选）"));
  ui_->signatureEdit->setEnabled(options_.showSignature);
  sigSection->addWidget(ui_->signatureEdit);

  connect(ui_->signatureToggle, &QAbstractButton::toggled, this, [this](bool checked) {
    options_.showSignature = checked;
    ui_->signatureEdit->setEnabled(checked);
    schedulePreviewUpdate(true);
  });
  connect(ui_->signatureEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
    options_.signature = text;
    if (options_.showSignature) schedulePreviewUpdate(false);
  });
  side->addLayout(sigSection);

  side->addStretch(1);

  // Status line (output dimensions or transient copy/save feedback)
  ui_->statusLabel = new QLabel(ui_->sidePane);
  ui_->statusLabel->setObjectName(QStringLiteral("shareCardStatus"));
  ui_->statusLabel->setWordWrap(true);
  ui_->statusLabel->setFont(theme::uiFont(12));
  side->addWidget(ui_->statusLabel);

  // Bottom action buttons
  auto* actions = new QHBoxLayout;
  actions->setContentsMargins(0, 0, 0, 0);
  actions->setSpacing(8);

  ui_->copyButton = new QPushButton(ui::tr("复制图片"), ui_->sidePane);
  ui_->copyButton->setObjectName(QStringLiteral("shareCardCopyButton"));
  ui_->copyButton->setAutoDefault(false);
  ui_->copyButton->setCursor(Qt::PointingHandCursor);
  ui_->copyButton->setFixedHeight(theme::controlHeight());
  ui_->copyButton->setFont(theme::uiFont(13));
  connect(ui_->copyButton, &QPushButton::clicked, this, [this] { copyHighResImage(); });

  ui_->saveButton = new QPushButton(ui::tr("保存 PNG…"), ui_->sidePane);
  ui_->saveButton->setObjectName(QStringLiteral("shareCardSaveButton"));
  ui_->saveButton->setDefault(true);
  ui_->saveButton->setCursor(Qt::PointingHandCursor);
  ui_->saveButton->setFixedHeight(theme::controlHeight());
  ui_->saveButton->setFont(theme::uiFont(13, QFont::DemiBold));
  connect(ui_->saveButton, &QPushButton::clicked, this, [this] { chooseAndSavePng(); });

  actions->addWidget(ui_->copyButton, 1);
  actions->addWidget(ui_->saveButton, 1);
  side->addLayout(actions);

  root->addWidget(ui_->sidePane);

  // Timers for debounced live preview and transient feedback reset.
  ui_->previewTimer = new QTimer(this);
  ui_->previewTimer->setSingleShot(true);
  ui_->previewTimer->setInterval(35);
  connect(ui_->previewTimer, &QTimer::timeout, this, [this] { refreshPreview(); });

  ui_->statusTimer = new QTimer(this);
  ui_->statusTimer->setSingleShot(true);
  ui_->statusTimer->setInterval(2600);
  connect(ui_->statusTimer, &QTimer::timeout, this, [this] { updateStatus(); });
}

void Dialog::applyTheme() {
  setPalette(theme::appPalette(palette()));
  const QColor noticeBg = theme::pick(QColor(QStringLiteral("#faf3df")), QColor(QStringLiteral("#2d2719")));
  const QColor noticeFg = theme::pick(QColor(QStringLiteral("#7a5612")), QColor(QStringLiteral("#e5c47a")));
  const QString statusColor = ui_->statusIsError ? theme::dangerText().name() : theme::muted().name();
  const QString radius = QString::number(theme::radiusControl());

  const QString baseCss =
      QStringLiteral(
          "QDialog#shareCardDialog { background: %1; color: %2; }"
          "QWidget#shareCardPreviewPane { background: %1; }"
          "QScrollArea#shareCardScroll, QWidget#shareCardPreviewCanvas { background: transparent; border: 0; }"
          "QLabel#shareCardNotice { background: %7; color: %8; }"
          "QWidget#shareCardSidePane { background: %3; }"
          "QLabel#shareCardSectionTitle { color: %4; background: transparent; }"
          "QLabel#shareCardMeta { color: %5; background: transparent; }"
          "QLabel#shareCardStatus { color: %9; background: transparent; }"
          "QLabel#shareCardSignatureLabel { color: %2; background: transparent; }"
          "QSlider#shareCardMarginSlider::groove:horizontal {"
          "  height: 4px; background: %6; border-radius: 2px; }"
          "QSlider#shareCardMarginSlider::handle:horizontal {"
          "  width: 14px; height: 14px; margin: -5px 0; border-radius: 7px; background: %2; }")
          .arg(theme::bg().name(), theme::text().name(), theme::raised().name(), theme::muted().name(),
               theme::faint().name(), theme::rgbaCss(theme::borderStrong()), noticeBg.name(),
               noticeFg.name(), statusColor);

  const QString controlsCss =
      QStringLiteral(
          "QLineEdit#shareCardSignatureEdit {"
          "  background: %1; color: %2; border: 1px solid %4; border-radius: %9px; padding: 0 10px; }"
          "QLineEdit#shareCardSignatureEdit:focus { outline: 0; }"
          "QLineEdit#shareCardSignatureEdit:disabled { color: %5; background: %3; }"
          "QPushButton#shareCardTemplateButton {"
          "  background: %6; color: %2; border: 1px solid transparent; border-radius: %9px;"
          "  padding: 0 10px; text-align: left; }"
          "QPushButton#shareCardTemplateButton:hover { background: %7; }"
          "QPushButton#shareCardTemplateButton:checked {"
          "  background: %1; border: 1px solid %2; font-weight: 600; }"
          "QPushButton#shareCardCopyButton {"
          "  background: %6; color: %2; border: 0; border-radius: %9px; padding: 0 12px; }"
          "QPushButton#shareCardCopyButton:hover { background: %7; }"
          "QPushButton#shareCardSaveButton {"
          "  background: %8; color: %3; border: 0; border-radius: %9px; padding: 0 12px; }")
          .arg(theme::bg().name(), theme::text().name(), theme::raised().name(),
               theme::rgbaCss(theme::borderStrong()), theme::disabled().name(),
               theme::rgbaCss(theme::secondaryFill()), theme::rgbaCss(theme::secondaryFillHover()),
               theme::primaryFill().name(), radius);

  const QString saveHoverCss =
      QStringLiteral("QPushButton#shareCardSaveButton:hover { background: %1; }")
          .arg(theme::primaryFillHover().name());

  setStyleSheet(baseCss + controlsCss + saveHoverCss +
                theme::verticalScrollBarCss(true) + theme::horizontalScrollBarCss());

  if (ui_->scrollArea && ui_->scrollArea->viewport()) {
    ui_->scrollArea->viewport()->setAutoFillBackground(false);
  }
  if (ui_->previewCanvas) ui_->previewCanvas->update();
}

Options Dialog::options() const { return options_; }

void Dialog::setTemplate(Template tmpl) {
  const int id = static_cast<int>(tmpl);
  if (id < 0 || id >= static_cast<int>(Template::Count)) return;
  options_.tmpl = tmpl;
  if (auto* button = ui_->templateGroup->button(id)) button->setChecked(true);
  refreshPreview();
}

void Dialog::setMargin(int margin) {
  const int clamped = qBound(Limits::kMinMargin, margin, Limits::kMaxMargin);
  options_.margin = clamped;
  {
    const QSignalBlocker block(ui_->marginSlider);
    ui_->marginSlider->setValue(clamped);
  }
  ui_->marginValue->setText(QStringLiteral("%1 px").arg(clamped));
  refreshPreview();
}

void Dialog::setShowSignature(bool enabled) {
  options_.showSignature = enabled;
  {
    const QSignalBlocker block(ui_->signatureToggle);
    ui_->signatureToggle->setChecked(enabled);
  }
  ui_->signatureEdit->setEnabled(enabled);
  refreshPreview();
}

void Dialog::setSignature(const QString& signature) {
  options_.signature = signature;
  {
    const QSignalBlocker block(ui_->signatureEdit);
    ui_->signatureEdit->setText(signature);
  }
  refreshPreview();
}

QString Dialog::statusText() const { return ui_->statusLabel ? ui_->statusLabel->text() : QString(); }

QString Dialog::noticeText() const { return ui_->noticeBanner ? ui_->noticeBanner->text() : QString(); }

bool Dialog::isNoticeVisible() const { return ui_->noticeBanner && !ui_->noticeBanner->isHidden(); }

void Dialog::schedulePreviewUpdate(bool immediate) {
  if (immediate) {
    ui_->previewTimer->stop();
    refreshPreview();
  } else {
    ui_->previewTimer->start();
  }
}

void Dialog::syncPreviewDpr() {
  if (!ui_ || !ui_->previewTimer) return;
  const qreal dpr = qBound<qreal>(1.0, devicePixelRatioF(), 3.0);
  if (qAbs(dpr - ui_->lastPreviewDpr) > 0.01) {
    schedulePreviewUpdate(true);
  }
}

void Dialog::refreshPreview() {
  ui_->previewTimer->stop();
  const qreal dpr = qBound<qreal>(1.0, devicePixelRatioF(), 3.0);
  ui_->lastPreviewDpr = dpr;
  previewResult_ = share_card::render(sourceText_, options_, Quality::Preview, dpr);
  if (ui_->previewCanvas && ui_->scrollArea && ui_->scrollArea->viewport()) {
    ui_->previewCanvas->updateGeometryForViewport(ui_->scrollArea->viewport()->width());
    ui_->previewCanvas->setPreviewImage(previewResult_.image);
  }
  const bool ready = previewResult_.isOk();
  ui_->copyButton->setEnabled(ready);
  ui_->saveButton->setEnabled(ready);
  updateNotice();
  if (!ready) {
    updateStatus(ui::tr("生成失败：%1").arg(previewResult_.error), true);
  } else if (!ui_->statusTimer->isActive()) {
    updateStatus();
  }
}

void Dialog::updateNotice() {
  QString message;
  if (previewResult_.textTruncated || previewResult_.heightClamped) {
    message = ui::tr("选区内容较长，已自动截取前部分以保证卡片清晰与性能。");
  } else if (previewResult_.longText) {
    message = ui::tr("选区内容较长，生成的卡片会偏高，建议精简选区以获得更佳阅读效果。");
  }
  ui_->noticeBanner->setText(message);
  ui_->noticeBanner->setVisible(!message.isEmpty());
}

void Dialog::updateStatus(const QString& transientMessage, bool isError) {
  ui_->statusTimer->stop();
  ui_->statusIsError = isError;
  if (!transientMessage.isEmpty()) {
    ui_->statusLabel->setText(transientMessage);
    ui_->statusLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(isError ? theme::dangerText().name() : theme::muted().name()));
    if (!isError) ui_->statusTimer->start();
    return;
  }
  if (previewResult_.isOk()) {
    const QSize exportSize = computeOutputPixelSize(previewResult_.logicalSize, Quality::HighRes);
    ui_->statusLabel->setText(
        ui::tr("输出尺寸：%1 × %2 px").arg(exportSize.width()).arg(exportSize.height()));
  } else {
    ui_->statusLabel->clear();
  }
  ui_->statusLabel->setStyleSheet(
      QStringLiteral("color: %1; background: transparent;").arg(theme::muted().name()));
}

bool Dialog::copyHighResImage() {
  const RenderResult hd = share_card::render(sourceText_, options_, Quality::HighRes);
  if (!hd.isOk()) {
    updateStatus(ui::tr("生成失败：%1").arg(hd.error), true);
    return false;
  }
  if (!copyImageToClipboard(hd.image)) {
    updateStatus(ui::tr("复制图片失败，请重试"), true);
    return false;
  }
  updateStatus(ui::tr("已复制图片"), false);
  return true;
}

SaveResult Dialog::saveHighResPngTo(const QString& target) {
  const QString refusal = validateSavePath(target);
  if (!refusal.isEmpty()) {
    updateStatus(ui::tr("保存失败：%1").arg(refusal), true);
    return {false, refusal};
  }
  const RenderResult hd = share_card::render(sourceText_, options_, Quality::HighRes);
  if (!hd.isOk()) {
    updateStatus(ui::tr("生成失败：%1").arg(hd.error), true);
    return {false, hd.error};
  }
  const SaveResult saved = savePng(target, hd.image);
  if (!saved.ok) {
    updateStatus(ui::tr("保存失败：%1").arg(saved.error), true);
    return saved;
  }
  updateStatus(ui::tr("已保存 PNG 图片"), false);
  return saved;
}

QString Dialog::defaultSaveFilePath() const {
  QString dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  if (dir.isEmpty() || !QDir(dir).exists()) {
    dir = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
  }
  if (dir.isEmpty()) dir = QDir::currentPath();
  return QDir(dir).filePath(QStringLiteral("vellora-card.png"));
}

void Dialog::chooseAndSavePng() {
  QFileDialog dialog(this, ui::tr("保存分享卡片"), defaultSaveFilePath(), ui::tr("PNG 图片 (*.png)"));
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setFileMode(QFileDialog::AnyFile);
  dialog.setDefaultSuffix(QStringLiteral("png"));
#ifdef Q_OS_LINUX
  dialog.resize(dialog.size().expandedTo(QSize(760, 480)));
#endif
  if (dialog.exec() != QDialog::Accepted) return;
  const QString target = dialog.selectedFiles().value(0);
  if (target.isEmpty()) return;
  saveHighResPngTo(target);
}

bool Dialog::event(QEvent* event) {
  const bool handled = QDialog::event(event);
  if (event) {
    switch (event->type()) {
      case QEvent::Show:
      case QEvent::ScreenChangeInternal:
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
      case QEvent::DevicePixelRatioChange:
#endif
        syncPreviewDpr();
        break;
      default:
        break;
    }
  }
  return handled;
}

void Dialog::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape) {
    reject();
    return;
  }
  QDialog::keyPressEvent(event);
}

void Dialog::resizeEvent(QResizeEvent* event) {
  QDialog::resizeEvent(event);
  syncPreviewDpr();
  if (ui_->previewCanvas && ui_->scrollArea && ui_->scrollArea->viewport()) {
    ui_->previewCanvas->updateGeometryForViewport(ui_->scrollArea->viewport()->width());
  }
}

}  // namespace share_card
