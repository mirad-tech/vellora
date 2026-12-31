#include "document_stats.h"

#include <QApplication>
#include <QDateTime>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainterPath>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <algorithm>
#include <cmath>

#include "bridge.h"
#include "hairline.h"
#include "motion.h"
#include "theme.h"
#include "ui_text.h"

#if defined(Q_OS_LINUX) && __has_include(<qpa/qplatformnativeinterface.h>)
#include <QGuiApplication>
#include <qpa/qplatformnativeinterface.h>
#define VELLORA_STATS_ASK_COMPOSITOR 1
#endif

namespace doc_stats {
namespace {

constexpr int kMaxWalkDepth = 128;
constexpr double kCjkPerMinute = 300.0;
constexpr double kWordsPerMinute = 200.0;

bool isCjkIdeograph(char32_t cp) {
  return (cp >= 0x3400 && cp <= 0x4DBF) ||    // CJK Unified Ideographs Extension A
         (cp >= 0x4E00 && cp <= 0x9FFF) ||    // CJK Unified Ideographs
         (cp >= 0xF900 && cp <= 0xFAFF) ||    // CJK Compatibility Ideographs
         (cp >= 0x20000 && cp <= 0x2CEAF) ||  // Extensions B-E
         (cp >= 0x2CEB0 && cp <= 0x2EBEF) ||  // Extension F
         (cp >= 0x30000 && cp <= 0x323AF);    // Extensions G-H
}

bool isLatinLetter(char32_t cp) {
  if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
  if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00F6) ||
      (cp >= 0x00F8 && cp <= 0x024F)) {
    return true;
  }
  return false;
}

bool isAsciiDigit(char32_t cp) {
  return cp >= '0' && cp <= '9';
}

bool isWordJoiner(char32_t cp) {
  return cp == '-' || cp == '\'' || cp == 0x2019;  // Hyphen, ASCII apostrophe, right single quote.
}

struct TextAccumulator {
  qint64 cjk = 0;
  qint64 words = 0;
  qint64 chars = 0;
  bool inWord = false;
  bool wordHasLetter = false;
  bool pendingJoiner = false;

  void flushWord() {
    if (inWord && wordHasLetter) ++words;
    inWord = false;
    wordHasLetter = false;
    pendingJoiner = false;
  }

  void feed(const QString& text) {
    const qsizetype len = text.size();
    for (qsizetype i = 0; i < len; ++i) {
      const QChar first = text.at(i);
      char32_t cp = first.unicode();
      if (first.isHighSurrogate() && i + 1 < len && text.at(i + 1).isLowSurrogate()) {
        cp = QChar::surrogateToUcs4(first, text.at(i + 1));
        ++i;
      }
      if (cp != '\r' && cp != '\n' && cp != 0x2029) {
        ++chars;
      }
      if (isCjkIdeograph(cp)) {
        flushWord();
        ++cjk;
      } else if (isLatinLetter(cp)) {
        inWord = true;
        wordHasLetter = true;
        pendingJoiner = false;
      } else if (isAsciiDigit(cp)) {
        inWord = true;
        pendingJoiner = false;
      } else if (inWord && !pendingJoiner && isWordJoiner(cp)) {
        pendingJoiner = true;
      } else {
        flushWord();
      }
    }
  }
};

void walkRuns(const QJsonArray& runs, TextAccumulator& acc) {
  for (const QJsonValue& value : runs) {
    const QJsonObject run = value.toObject();
    const QString kind = run.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("text")) {
      acc.feed(run.value(QStringLiteral("text")).toString());
    } else {
      // Inline code, math, images, breaks, and footnote refs break adjacent words.
      acc.flushWord();
    }
  }
  acc.flushWord();
}

void walkBlocks(const QJsonArray& blocks, int depth, TextAccumulator& acc,
                qint64& tasksDone, qint64& tasksTotal) {
  if (depth > kMaxWalkDepth) return;
  for (const QJsonValue& value : blocks) {
    const QJsonObject block = value.toObject();
    const QString type = block.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("paragraph") || type == QLatin1String("heading")) {
      walkRuns(block.value(QStringLiteral("runs")).toArray(), acc);
    } else if (type == QLatin1String("quote") || type == QLatin1String("footnote")) {
      walkBlocks(block.value(QStringLiteral("blocks")).toArray(), depth + 1, acc, tasksDone, tasksTotal);
    } else if (type == QLatin1String("list")) {
      const QJsonArray items = block.value(QStringLiteral("items")).toArray();
      const QJsonArray tasks = block.value(QStringLiteral("tasks")).toArray();
      for (int i = 0; i < items.size(); ++i) {
        if (i < tasks.size() && tasks.at(i).isBool()) {
          ++tasksTotal;
          if (tasks.at(i).toBool()) ++tasksDone;
        }
        walkBlocks(items.at(i).toArray(), depth + 1, acc, tasksDone, tasksTotal);
      }
    } else if (type == QLatin1String("table")) {
      const QJsonArray header = block.value(QStringLiteral("header")).toArray();
      for (const QJsonValue& cell : header) {
        walkRuns(cell.toArray(), acc);
      }
      const QJsonArray rows = block.value(QStringLiteral("rows")).toArray();
      for (const QJsonValue& rowValue : rows) {
        const QJsonArray row = rowValue.toArray();
        for (const QJsonValue& cell : row) {
          walkRuns(cell.toArray(), acc);
        }
      }
    } else if (type == QLatin1String("raw")) {
      // Skip YAML front matter, HTML comments, wrapper tags, and suppressed blocks.
      if (block.value(QStringLiteral("frontMatter")).toBool() ||
          block.value(QStringLiteral("hidden")).toBool()) {
        continue;
      }
      const QJsonArray previewBlocks = block.value(QStringLiteral("preview"))
                                           .toObject()
                                           .value(QStringLiteral("blocks"))
                                           .toArray();
      if (!previewBlocks.isEmpty()) {
        walkBlocks(previewBlocks, depth + 1, acc, tasksDone, tasksTotal);
      }
    }
    // Code blocks (fenced/indented) and horizontal rules are intentionally excluded.
    acc.flushWord();
  }
}

}  // namespace

void countTextMetrics(const QString& text, qint64* cjkChars, qint64* englishWords, qint64* chars) {
  TextAccumulator acc;
  acc.feed(text);
  acc.flushWord();
  if (cjkChars) *cjkChars = acc.cjk;
  if (englishWords) *englishWords = acc.words;
  if (chars) *chars = acc.chars;
}

double estimateReadingMinutes(qint64 cjkChars, qint64 englishWords) {
  return qMax<qint64>(0, cjkChars) / kCjkPerMinute +
         qMax<qint64>(0, englishWords) / kWordsPerMinute;
}

DocumentStats calculateFromPlan(const QJsonObject& plan, const QString& markdown) {
  DocumentStats stats;
  stats.fileBytes = markdown.toUtf8().size();
  stats.parsedWithPlan = true;
  stats.headingCount = plan.value(QStringLiteral("outline")).toArray().size();

  TextAccumulator acc;
  walkBlocks(plan.value(QStringLiteral("blocks")).toArray(), 0, acc, stats.tasksDone, stats.tasksTotal);
  acc.flushWord();
  stats.cjkChars = acc.cjk;
  stats.englishWords = acc.words;
  stats.readingMinutes = estimateReadingMinutes(stats.cjkChars, stats.englishWords);
  return stats;
}

SelectionStats calculateSelectionStats(const QString& selection, bool selectionIsMarkdown) {
  SelectionStats stats;
  if (selection.isEmpty()) return stats;
  // Character count reflects the selected visible text without line breaks.
  countTextMetrics(selection, nullptr, nullptr, &stats.chars);
  if (selectionIsMarkdown) {
    const QJsonObject result = bridge::planFor(selection);
    if (result.value(QStringLiteral("ok")).toBool()) {
      const auto blocks = result.value(QStringLiteral("plan")).toObject().value(QStringLiteral("blocks")).toArray();
      // A code-only selection represents literal text in both editors.
      auto nested = blocks;
      while (nested.size() == 1 && nested.first().toObject().value("type").toString() == "quote") {
        nested = nested.first().toObject().value("blocks").toArray();
      }
      if (nested.size() == 1 && nested.first().toObject().value("type").toString() == "code") {
        return calculateSelectionStats(nested.first().toObject().value("text").toString(), false);
      }
      TextAccumulator acc;
      qint64 dummyDone = 0;
      qint64 dummyTotal = 0;
      walkBlocks(blocks, 0, acc, dummyDone, dummyTotal);
      acc.flushWord();
      stats.cjkChars = acc.cjk;
      stats.englishWords = acc.words;
      stats.readingMinutes = estimateReadingMinutes(stats.cjkChars, stats.englishWords);
      return stats;
    }
  }
  countTextMetrics(selection, &stats.cjkChars, &stats.englishWords, nullptr);
  stats.readingMinutes = estimateReadingMinutes(stats.cjkChars, stats.englishWords);
  return stats;
}

DocumentStats calculateDocumentStats(const QString& markdown, qint64 headingCountFallback) {
  DocumentStats stats;
  const QJsonObject result = bridge::planFor(markdown);
  if (result.value(QStringLiteral("ok")).toBool()) {
    stats = calculateFromPlan(result.value(QStringLiteral("plan")).toObject(), markdown);
  } else {
    stats.fileBytes = markdown.toUtf8().size();
    stats.headingCount = headingCountFallback;
    countTextMetrics(markdown, &stats.cjkChars, &stats.englishWords, nullptr);
    stats.readingMinutes = estimateReadingMinutes(stats.cjkChars, stats.englishWords);
  }
  return stats;
}

QString formatFileSize(qint64 bytes) {
  bytes = qMax<qint64>(0, bytes);
  if (bytes < 1024) {
    return QStringLiteral("%1 B").arg(bytes);
  }
  if (bytes < 1024LL * 1024LL) {
    const double kb = bytes / 1024.0;
    return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', kb < 10.0 ? 2 : 1));
  }
  const double mb = bytes / (1024.0 * 1024.0);
  return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
}

QString formatReadingTime(double minutes, qint64 cjkChars, qint64 englishWords) {
  if (cjkChars <= 0 && englishWords <= 0) {
    return ui::tr("0 分钟");
  }
  if (minutes < 1.0) {
    return ui::tr("不足 1 分钟");
  }
  const int rounded = qMax(1, int(std::ceil(minutes)));
  return ui::tr("约 %n 分钟", rounded);
}

}  // namespace doc_stats

namespace {
constexpr int kCardWidth = 296;
constexpr int kCardMaxHeight = 520;
constexpr int kCardPadX = theme::kSpaceLg;
constexpr int kCardPadY = theme::kSpaceLg;
constexpr int kCardBorder = 1;
constexpr int kShadowX = 24;
constexpr int kShadowTop = 16;
constexpr int kShadowBottom = 32;
constexpr int kWindowEdge = theme::kSpaceSm;

bool windowsComposite(const QWidget* widget) {
#ifdef VELLORA_STATS_ASK_COMPOSITOR
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return true;
  QPlatformNativeInterface* native = QGuiApplication::platformNativeInterface();
  QScreen* screen = widget->screen();
  if (native == nullptr || screen == nullptr) return true;
  return native->nativeResourceForScreen(QByteArrayLiteral("compositingenabled"), screen) != nullptr;
#else
  Q_UNUSED(widget);
  return true;
#endif
}

QColor popupShadowColor() {
  return theme::popoverShadowColor();
}

int scrollBarInset() {
  return theme::radiusCard() - kCardBorder;
}
}  // namespace

DocumentStatsPopup::DocumentStatsPopup(QWidget* parent)
    : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint) {
  setObjectName(QStringLiteral("documentStatsPopup"));
  setAttribute(Qt::WA_TranslucentBackground, true);
  setAttribute(Qt::WA_NoSystemBackground, true);
  setFocusPolicy(Qt::StrongFocus);
  setAccessibleName(ui::tr("文档统计"));

  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(kShadowX, kShadowTop, kShadowX, kShadowBottom);
  outer->setSpacing(0);

  card_ = new QFrame(this);
  card_->setObjectName(QStringLiteral("documentStatsCard"));
  card_->setAttribute(Qt::WA_StyledBackground, true);
  auto* shadow = new QGraphicsDropShadowEffect(card_);
  shadow->setBlurRadius(32);
  shadow->setOffset(0, 8);
  card_->setGraphicsEffect(shadow);
  outer->addWidget(card_);

  auto* cardLayout = new QVBoxLayout(card_);
  cardLayout->setContentsMargins(0, 0, 0, 0);
  cardLayout->setSpacing(0);

  scroll_ = new QScrollArea(card_);
  scroll_->setObjectName(QStringLiteral("documentStatsScroll"));
  scroll_->setWidgetResizable(true);
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setFocusPolicy(Qt::NoFocus);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_->viewport()->setAutoFillBackground(false);

  content_ = new QWidget(scroll_);
  content_->setObjectName(QStringLiteral("documentStatsContent"));
  content_->setAutoFillBackground(false);
  auto* layout = new QVBoxLayout(content_);
  layout->setContentsMargins(kCardPadX, kCardPadY, kCardPadX, kCardPadY);
  layout->setSpacing(theme::kSpaceSm);

  titleLabel_ = new QLabel(ui::tr("文档统计"), content_);
  titleLabel_->setObjectName(QStringLiteral("statsTitleLabel"));
  titleLabel_->setFont(theme::fontControl(QFont::DemiBold));
  layout->addWidget(titleLabel_);
  layout->addSpacing(theme::kSpaceXs);

  auto addRow = [&](QVBoxLayout* target, const QString& labelText, const char* valueObjectName) {
    auto* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::kSpaceMd);
    auto* label = new QLabel(labelText, content_);
    label->setTextFormat(Qt::PlainText);
    label->setFont(theme::fontCaption());
    auto* value = new QLabel(QStringLiteral("0"), content_);
    value->setObjectName(QLatin1String(valueObjectName));
    value->setTextFormat(Qt::PlainText);
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    value->setFont(theme::fontControl(QFont::Medium));
    row->addWidget(label, 1);
    row->addWidget(value, 0);
    target->addLayout(row);
    rowLabels_.append(label);
    valueLabels_.append(value);
    return value;
  };

  auto addSection = [&](QWidget*& section, const QString& name) {
    section = new QWidget(content_);
    section->setObjectName(name);
    auto* rows = new QVBoxLayout(section);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(theme::kSpaceSm);
    layout->addWidget(section);
    return rows;
  };
  auto* docLayout = addSection(documentSection_, QStringLiteral("statsDocumentSection"));
  cjkValue_ = addRow(docLayout, ui::tr("中文字数"), "statsCjkValue");
  wordsValue_ = addRow(docLayout, ui::tr("英文单词"), "statsWordsValue");
  readingValue_ = addRow(docLayout, ui::tr("预计阅读"), "statsReadingValue");
  headingsValue_ = addRow(docLayout, ui::tr("标题数量"), "statsHeadingsValue");
  tasksValue_ = addRow(docLayout, ui::tr("任务进度"), "statsTasksValue");
  sizeValue_ = addRow(docLayout, ui::tr("文件大小"), "statsSizeValue");

  auto* selLayout = addSection(selectionSection_, QStringLiteral("statsSelectionSection"));
  selectionCjkValue_ = addRow(selLayout, ui::tr("中文字数"), "statsSelectionCjkValue");
  selectionWordsValue_ = addRow(selLayout, ui::tr("英文单词"), "statsSelectionWordsValue");
  selectionReadingValue_ = addRow(selLayout, ui::tr("预计阅读"), "statsSelectionReadingValue");
  selectionCharsValue_ = addRow(selLayout, ui::tr("字符数"), "statsSelectionCharsValue");
  selectionSection_->hide();

  scroll_->setWidget(content_);
  cardLayout->addWidget(scroll_, 1);

  entrance_ = new motion::SpringAnimation(this, motion::kMorph);
  connect(entrance_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    const qreal t = value.toReal();
    setWindowOpacity(qBound<qreal>(0.0, t, 1.0));
    entranceLift_ = qRound(4 * (1.0 - t));
    move(placed_.x(), placed_.y() - entranceLift_);
  });
  connect(entrance_, &QVariantAnimation::finished, this, [this] {
    setWindowOpacity(1.0);
    entranceLift_ = 0;
    move(placed_);
    update();
  });

  applyTheme();
  theme::onColorSchemeChanged(this, &DocumentStatsPopup::applyTheme);
}

void DocumentStatsPopup::applyTheme() {
  card_->setStyleSheet(
      QStringLiteral(
          "#documentStatsCard { background: %1; border: 1px solid transparent; border-radius: %2px; }"
          "QScrollArea#documentStatsScroll, QWidget#documentStatsContent { background: transparent; border: 0; }"
          "QScrollArea#documentStatsScroll > QWidget { background: transparent; }"
          "QScrollArea::corner { background: transparent; border: 0; }")
          .arg(theme::popover().name())
          .arg(theme::radiusCard()) +
      theme::verticalScrollBarCss(true) +
      QStringLiteral("QScrollArea#documentStatsScroll QScrollBar:vertical { margin: %1px 0 %1px 0; }")
          .arg(scrollBarInset()));
  hairline::set(card_, theme::HairlineAll, theme::radiusCard());
  if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(card_->graphicsEffect())) {
    shadow->setColor(popupShadowColor());
  }

  titleLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(theme::text().name()));

  const QString labelCss = QStringLiteral("color: %1; background: transparent;").arg(theme::muted().name());
  const QString valueCss = QStringLiteral("color: %1; background: transparent;").arg(theme::text().name());
  for (QLabel* label : std::as_const(rowLabels_)) label->setStyleSheet(labelCss);
  for (QLabel* value : std::as_const(valueLabels_)) value->setStyleSheet(valueCss);

  update();
}

void DocumentStatsPopup::setStats(const doc_stats::DocumentStats& stats) {
  stats_ = stats;
  titleLabel_->setText(stats.hasSelection ? ui::tr("选区统计") : ui::tr("文档统计"));
  setAccessibleName(titleLabel_->text());
  documentSection_->setVisible(!stats.hasSelection);
  selectionSection_->setVisible(stats.hasSelection);
  if (stats.hasSelection) {
    selectionCjkValue_->setText(QString::number(stats.selection.cjkChars));
    selectionWordsValue_->setText(QString::number(stats.selection.englishWords));
    selectionReadingValue_->setText(
        doc_stats::formatReadingTime(stats.selection.readingMinutes,
                                     stats.selection.cjkChars, stats.selection.englishWords));
    selectionCharsValue_->setText(QString::number(stats.selection.chars));
  } else {
    cjkValue_->setText(QString::number(stats.cjkChars));
    wordsValue_->setText(QString::number(stats.englishWords));
    readingValue_->setText(doc_stats::formatReadingTime(stats.readingMinutes, stats.cjkChars, stats.englishWords));
    headingsValue_->setText(QString::number(stats.headingCount));
    tasksValue_->setText(QStringLiteral("%1 / %2").arg(stats.tasksDone).arg(stats.tasksTotal));
    sizeValue_->setText(doc_stats::formatFileSize(stats.fileBytes));
    sizeValue_->setToolTip(QStringLiteral("%1 B").arg(stats.fileBytes));
  }

  if (isVisible()) reposition();
}

QRect DocumentStatsPopup::cardGeometry() const {
  return QRect(mapToGlobal(card_->pos()), card_->size());
}

void DocumentStatsPopup::open(QWidget* anchor, QWidget* returnFocus) {
  anchor_ = anchor;
  returnFocus_ = returnFocus;
  anchorPressAt_ = -1;
  closedByEscape_ = false;
  scroll_->verticalScrollBar()->setValue(0);
  reposition();
  const bool motion = surfaceMotionEnabled();
  setWindowOpacity(motion ? 0.0 : 1.0);
  show();
  raise();
  activateWindow();
  setFocus(Qt::PopupFocusReason);
  if (motion) {
    entranceLift_ = 4;
    move(placed_.x(), placed_.y() - entranceLift_);
    entrance_->animate(0.0, 1.0);
  }
}

void DocumentStatsPopup::reposition() {
  if (!anchor_) return;
  QWidget* host = anchor_->window();
  if (!host) return;
  QRect bounds(host->mapToGlobal(QPoint(0, 0)), host->size());
  if (QScreen* screen = host->screen()) {
    const QRect visible = bounds.intersected(screen->availableGeometry());
    if (!visible.isEmpty()) bounds = visible;
  }

  const int cardWidth = qMin(kCardWidth, qMax(180, bounds.width() - 2 * kWindowEdge));
  const int innerWidth = qMax(120, cardWidth - 2 * kCardBorder);
  auto measureHeight = [this](int width) {
    content_->setFixedWidth(width);
    if (content_->layout()) content_->layout()->activate();
    const int byWidth = content_->layout() && content_->layout()->hasHeightForWidth()
                            ? content_->layout()->totalHeightForWidth(width)
                            : content_->sizeHint().height();
    return qMax(byWidth, content_->sizeHint().height());
  };
  int contentHeight = measureHeight(innerWidth);
  int wanted = contentHeight + 2 * kCardBorder;

  const QPoint below = anchor_->mapToGlobal(QPoint(0, anchor_->height()));
  const int top = below.y() + 6;
  const int room = qMax(80, bounds.bottom() - kWindowEdge - top);
  const int maxCardHeight = qMin(kCardMaxHeight, room);
  const bool needsScroll = wanted > maxCardHeight;
  if (needsScroll) {
    auto* bar = scroll_->verticalScrollBar();
    bar->ensurePolished();
    const int barWidth = qMax(10, bar->sizeHint().width());
    contentHeight = measureHeight(qMax(100, innerWidth - barWidth));
    wanted = contentHeight + 2 * kCardBorder;
  }
  scroll_->setVerticalScrollBarPolicy(needsScroll ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
  content_->setMinimumHeight(contentHeight);
  const int cardHeight = qMin(wanted, maxCardHeight);

  const int maxLeft = qMax(bounds.left() + kWindowEdge, bounds.right() - kWindowEdge - cardWidth);
  const int left = qBound(bounds.left() + kWindowEdge, below.x(), maxLeft);
  placed_ = QPoint(left - kShadowX, top - kShadowTop);
  setGeometry(placed_.x(), placed_.y() - entranceLift_,
              cardWidth + 2 * kShadowX, cardHeight + kShadowTop + kShadowBottom);
}

void DocumentStatsPopup::dismiss() {
  if (isVisible()) close();
}

bool DocumentStatsPopup::takeClosedByAnchorPress() {
  const bool recent = anchorPressAt_ >= 0 && QDateTime::currentMSecsSinceEpoch() - anchorPressAt_ < 400;
  anchorPressAt_ = -1;
  return recent;
}

void DocumentStatsPopup::restoreFocusIfRequested() {
  if (!closedByEscape_) return;
  closedByEscape_ = false;
  if (returnFocus_ && returnFocus_->isVisible()) {
    returnFocus_->setFocus(Qt::OtherFocusReason);
  }
}

void DocumentStatsPopup::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
    closedByEscape_ = true;
    dismiss();
    return;
  }
  QWidget::keyPressEvent(event);
}

void DocumentStatsPopup::mousePressEvent(QMouseEvent* event) {
  const QPoint global = event->globalPosition().toPoint();
  if (!cardGeometry().contains(global)) {
    if (anchor_ && QRect(anchor_->mapToGlobal(QPoint(0, 0)), anchor_->size()).contains(global)) {
      anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
    }
    dismiss();
    return;
  }
  QWidget::mousePressEvent(event);
}

void DocumentStatsPopup::watch(bool on) {
  watched_.clear();
  qApp->removeEventFilter(this);
  if (!on) return;
  for (QWidget* widget = anchor_; widget; widget = widget->parentWidget()) {
    watched_.append(widget);
    if (widget->isWindow()) break;
  }
  qApp->installEventFilter(this);
}

bool DocumentStatsPopup::eventFilter(QObject* watched, QEvent* event) {
  switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
      auto* widget = qobject_cast<QWidget*>(watched);
      if (!widget || !isVisible() || widget->window() == this) break;
      if (anchor_ && (widget == anchor_ || anchor_->isAncestorOf(widget))) {
        anchorPressAt_ = QDateTime::currentMSecsSinceEpoch();
      }
      dismiss();
      break;
    }
    case QEvent::Move:
    case QEvent::Resize:
      if (isVisible() && watched_.contains(qobject_cast<QWidget*>(watched))) {
        QTimer::singleShot(0, this, [this] { if (isVisible()) reposition(); });
      }
      break;
    case QEvent::Hide:
      if (watched_.contains(qobject_cast<QWidget*>(watched))) {
        QTimer::singleShot(0, this, [this] { dismiss(); });
      }
      break;
    default:
      break;
  }
  return QWidget::eventFilter(watched, event);
}

void DocumentStatsPopup::updateMask() {
  const bool composite = windowsComposite(this);
  if (QGraphicsEffect* shadow = card_->graphicsEffect()) shadow->setEnabled(composite);
  if (composite) {
    clearMask();
    return;
  }
  QPainterPath cardPath;
  cardPath.addRoundedRect(QRectF(rect().adjusted(kShadowX, kShadowTop, -kShadowX, -kShadowBottom)),
                          theme::radiusCard(), theme::radiusCard());
  setMask(QRegion(cardPath.toFillPolygon().toPolygon()));
}

void DocumentStatsPopup::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateMask();
}

void DocumentStatsPopup::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  updateMask();
  watch(true);
  emit visibilityChanged(true);
}

void DocumentStatsPopup::hideEvent(QHideEvent* event) {
  QWidget::hideEvent(event);
  entrance_->stop();
  entranceLift_ = 0;
  setWindowOpacity(1.0);
  watch(false);
  emit visibilityChanged(false);
  restoreFocusIfRequested();
}
