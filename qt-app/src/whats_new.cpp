#include "whats_new.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>

#include "hairline.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "update_check.h"

namespace whats_new {

// ---------------------------------------------------------------- The notes
//
// Each release's notes are one JSON file in qt-app/whats-new/ (see the README
// there), compiled in through resources.qrc and read from kNotesDir. A
// release with no file shows no card after the update.

namespace {

constexpr char kNotesDir[] = ":/vellora/whats-new";

// One language's half of a notes file; an invalid entry when it is incomplete.
Entry parseLanguage(const QString& version, const QJsonObject& notes) {
  Entry entry;
  entry.title = notes.value(QLatin1String("title")).toString();
  entry.more = notes.value(QLatin1String("extra")).toString();
  for (const QJsonValue& item : notes.value(QLatin1String("items")).toArray()) {
    const QJsonObject feature = item.toObject();
    entry.features.append({feature.value(QLatin1String("title")).toString(),
                           feature.value(QLatin1String("description")).toString()});
    if (entry.features.last().title.isEmpty() || entry.features.last().text.isEmpty()) return {};
  }
  if (entry.title.isEmpty() || entry.features.isEmpty()) return {};
  entry.version = version;
  return entry;
}

struct Notes {
  Entry chinese, english;
};

// Every notes file, newest first, read once.
const QVector<Notes>& allNotes() {
  static const QVector<Notes> notes = [] {
    QVector<Notes> list;
    const QDir dir(QString::fromLatin1(kNotesDir));
    for (const QString& name : dir.entryList({QStringLiteral("*.json")}, QDir::Files)) {
      const QString version = name.chopped(5);
      QFile file(dir.filePath(name));
      const QJsonObject root = file.open(QIODevice::ReadOnly)
                                   ? QJsonDocument::fromJson(file.readAll()).object()
                                   : QJsonObject();
      const Notes entry{parseLanguage(version, root.value(QLatin1String("zh")).toObject()),
                        parseLanguage(version, root.value(QLatin1String("en")).toObject())};
      // test_release_policy.py keeps the shipped files whole; skip one that is not.
      if (update_check::parseVersion(version).isEmpty() || !entry.chinese.isValid() || !entry.english.isValid()) {
        qWarning("whats_new: skipping incomplete notes %s", qPrintable(name));
        continue;
      }
      list.append(entry);
    }
    std::sort(list.begin(), list.end(), [](const Notes& a, const Notes& b) {
      return update_check::compareVersions(a.chinese.version, b.chinese.version) > 0;
    });
    return list;
  }();
  return notes;
}

}  // namespace

QVector<Entry> entries() {
  const bool english = ui_language::applied() == ui_language::Language::English;
  QVector<Entry> list;
  for (const Notes& notes : allNotes()) list.append(english ? notes.english : notes.chinese);
  return list;
}

// Versions compare as the update check compares them: "v0.5" is 0.5.0, and a
// pre-release ("0.5.0-rc1") is older than its release, so it has no notes yet.
Entry entryFor(const QString& version) {
  if (update_check::parseVersion(version).isEmpty()) return {};
  for (const Entry& entry : entries())
    if (update_check::compareVersions(entry.version, version) == 0) return entry;
  return {};
}

// Never notes for a later release than `version`: a build older than every
// entry has nothing to show.
Entry latestUpTo(const QString& version) {
  if (update_check::parseVersion(version).isEmpty()) return {};
  for (const Entry& entry : entries())
    if (update_check::compareVersions(entry.version, version) <= 0) return entry;
  return {};
}

QUrl releaseNotesUrl(const QString& version) {
  // Release tags are "v" + the version (v0.4.2).
  return QUrl(QStringLiteral("https://github.com/mirad-tech/vellora/releases/tag/v%1").arg(version));
}

QString lastSeen(const QSettings& settings) { return settings.value(QLatin1String(kLastSeenKey)).toString(); }

void markSeen(QSettings& settings, const QString& version) {
  settings.setValue(QLatin1String(kLastSeenKey), version);
  settings.sync();
}

bool checkAtStartup(QSettings& settings, const QString& version) {
  if (version.isEmpty()) return false;
  const QString seen = lastSeen(settings);
  if (seen.isEmpty()) {
    // Only the store's own keys: with fallbacks on, allKeys() also lists the
    // fallback stores' (on macOS the system's NSGlobalDomain), and a fresh
    // install would look like an update. The caller's setting comes back after.
    const bool fallbacks = settings.fallbacksEnabled();
    settings.setFallbacksEnabled(false);
    const auto restoreFallbacks = qScopeGuard([&settings, fallbacks] { settings.setFallbacksEnabled(fallbacks); });
    // Nothing stored at all: a fresh install. Start counting from here.
    if (settings.allKeys().isEmpty()) {
      markSeen(settings, version);
      return false;
    }
    // Settings from a version before "what's new" existed: an update.
  } else if (update_check::compareVersions(seen, version) >= 0) {
    return false;
  }
  return entryFor(version).isValid();
}

Result show(QWidget* parent, const Entry& entry) {
  const int result = ModalCard::run(
      parent, [&](QWidget* backdrop) { return new WhatsNewDialog(backdrop, entry); }, Closed);
  return result == DontShowAgain ? DontShowAgain : Closed;
}

}  // namespace whats_new

// ---------------------------------------------------------------- The card

namespace {

constexpr int kCardWidth = 480;
constexpr int kInset = 28;                       // the card's side padding
constexpr int kHeaderTop = 28, kHeaderBottom = 4;
constexpr int kEyebrowGap = 8;                   // eyebrow to title
constexpr int kBodyTop = 20, kBodyBottom = 8;
constexpr int kDotColumn = 18, kDotGap = 10;     // the dot's column, then the words
constexpr int kDot = 6, kDotLeft = 4;
constexpr int kTitleToText = 2;
constexpr int kFeatureGap = 16;                  // between features
constexpr int kMoreAbove = 20, kMoreRule = 14, kMoreBelow = 4;
constexpr int kFooterTop = 16, kFooterBottom = 22;
constexpr int kCloseInset = 14;

QLabel* wrapped(QWidget* parent, const char* name) {
  auto* label = new QLabel(parent);
  label->setObjectName(QString::fromLatin1(name));
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  label->setFocusPolicy(Qt::NoFocus);
  return label;
}

int fitHeight(QLabel* label, int width) {
  label->ensurePolished();
  const int height = qMax(label->fontMetrics().height(), label->heightForWidth(qMax(1, width)));
  label->setFixedHeight(height);
  return height;
}

// A fractional pixel size (12.5 px) for text the int pixel sizes can't give,
// as points at `widget`'s own logical DPI (its screen's, not the primary one).
QFont uiFontF(const QWidget* widget, qreal pixelSize, int weight = QFont::Normal) {
  QFont font = theme::uiFont(qRound(pixelSize), weight);
  const int dpi = widget->logicalDpiY();
  if (dpi > 0) font.setPointSizeF(pixelSize * 72.0 / dpi);
  return font;
}

// The small solid dot before each feature, in the text colour, centred on
// the first line of its title.
class FeatureDot final : public QWidget {
 public:
  explicit FeatureDot(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("whatsNewDot"));
    setFixedWidth(kDotColumn);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::text());
    // A pixel below the line's middle: the glyphs' optical centre sits there.
    painter.drawEllipse(QRectF(kDotLeft, (height() - kDot) / 2.0 + 1, kDot, kDot));
  }
};

}  // namespace

WhatsNewDialog::WhatsNewDialog(QWidget* parent, const whats_new::Entry& entry)
    : ModalCard(parent), entry_(entry) {
  setObjectName(QStringLiteral("whatsNew"));
  setAttribute(Qt::WA_NoMousePropagation, true);
  setFocusPolicy(Qt::NoFocus);

  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);

  // Header: "Vellora <version> 更新内容" small and quiet, the title under it.
  header_ = new QWidget(this);
  header_->setObjectName(QStringLiteral("whatsNewHeader"));
  auto* head = new QVBoxLayout(header_);
  head->setContentsMargins(kInset, kHeaderTop, kInset, kHeaderBottom);
  head->setSpacing(0);
  eyebrow_ = wrapped(header_, "whatsNewEyebrow");
  eyebrow_->setFont(theme::uiFont(12));
  head->addWidget(eyebrow_);
  head->addSpacing(kEyebrowGap);
  title_ = wrapped(header_, "whatsNewTitle");
  QFont titleFont = theme::uiFont(20, QFont::DemiBold);
  titleFont.setLetterSpacing(QFont::AbsoluteSpacing, -0.2);
  title_->setFont(titleFont);
  head->addWidget(title_);
  outer->addWidget(header_);

  close_ = new QToolButton(header_);
  close_->setObjectName(QStringLiteral("whatsNewClose"));
  close_->setFixedSize(28, 28);
  close_->setIconSize(QSize(14, 14));
  close_->setCursor(Qt::PointingHandCursor);
  close_->setAttribute(Qt::WA_Hover, true);
  connect(close_, &QToolButton::clicked, this, [this] { finish(whats_new::Closed); });

  // The features, scrolling when the window is short.
  body_ = new QScrollArea(this);
  body_->setObjectName(QStringLiteral("whatsNewBody"));
  body_->setFrameShape(QFrame::NoFrame);
  body_->setWidgetResizable(true);
  body_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  body_->setFocusPolicy(Qt::NoFocus);
  bodyContent_ = new QWidget;
  bodyContent_->setObjectName(QStringLiteral("whatsNewBodyContent"));
  bodyContent_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  auto* list = new QVBoxLayout(bodyContent_);
  list->setContentsMargins(kInset, kBodyTop, kInset, kBodyBottom);
  list->setSpacing(0);
  for (int i = 0; i < entry_.features.size(); ++i) {
    if (i > 0) list->addSpacing(kFeatureGap);
    auto* row = new QWidget(bodyContent_);
    row->setObjectName(QStringLiteral("whatsNewFeature"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(kDotGap);
    auto* dot = new FeatureDot(row);
    dots_ << dot;
    rowLayout->addWidget(dot, 0, Qt::AlignTop);
    auto* words = new QWidget(row);
    auto* wordsLayout = new QVBoxLayout(words);
    wordsLayout->setContentsMargins(0, 0, 0, 0);
    wordsLayout->setSpacing(kTitleToText);
    auto* title = wrapped(words, "whatsNewFeatureTitle");
    title->setFont(theme::uiFont(14, QFont::DemiBold));
    auto* text = wrapped(words, "whatsNewFeatureText");
    text->setFont(theme::uiFont(13));
    wordsLayout->addWidget(title);
    wordsLayout->addWidget(text);
    featureTitles_ << title;
    featureTexts_ << text;
    rowLayout->addWidget(words, 1);
    list->addWidget(row);
  }
  if (!entry_.more.isEmpty()) {
    // A hairline, then one quiet line of the smaller changes.
    list->addSpacing(kMoreAbove);
    more_ = wrapped(bodyContent_, "whatsNewMore");
    // At the card's DPI: the card is already on the dimming over the window,
    // but bodyContent_ has no parent until setWidget() below, so more_ itself
    // would answer with the primary screen's DPI.
    more_->setFont(uiFontF(this, 12.5));
    more_->setContentsMargins(0, kMoreRule, 0, 0);
    hairline::set(more_, theme::HairlineTop);
    list->addWidget(more_);
    list->addSpacing(kMoreBelow);
  }
  list->addStretch(1);
  body_->setWidget(bodyContent_);
  outer->addWidget(body_);

  // Footer: the release notes on GitHub, and "不再显示".
  footer_ = new QWidget(this);
  footer_->setObjectName(QStringLiteral("whatsNewFooter"));
  auto* foot = new QHBoxLayout(footer_);
  foot->setContentsMargins(kInset, kFooterTop, kInset, kFooterBottom);
  foot->setSpacing(10);
  link_ = new QPushButton(footer_);
  link_->setObjectName(QStringLiteral("whatsNewLink"));
  link_->setCursor(Qt::PointingHandCursor);
  link_->setFlat(true);
  link_->setAutoDefault(false);
  link_->setFixedHeight(32);
  link_->setFont(theme::uiFont(13));
  // The notes' own release, which a patch without notes of its own shows.
  link_->setToolTip(whats_new::releaseNotesUrl(entry_.version).toString());
  connect(link_, &QPushButton::clicked, this,
          [this] { openUrlOrExplain(this, whats_new::releaseNotesUrl(entry_.version)); });
  foot->addWidget(link_);
  foot->addStretch(1);
  primary_ = new QPushButton(footer_);
  primary_->setObjectName(QStringLiteral("whatsNewPrimary"));
  primary_->setProperty("primary", true);
  primary_->setCursor(Qt::PointingHandCursor);
  primary_->setFixedHeight(theme::controlHeight());
  primary_->setMinimumWidth(96);
  primary_->setFont(theme::uiFont(13, QFont::DemiBold));
  primary_->setDefault(true);
  primary_->setAttribute(Qt::WA_Hover, true);
  connect(primary_, &QPushButton::clicked, this, [this] { finish(whats_new::DontShowAgain); });
  foot->addWidget(primary_);
  outer->addWidget(footer_);

  for (auto* button : {static_cast<QWidget*>(close_), static_cast<QWidget*>(link_), static_cast<QWidget*>(primary_)}) {
    button->setFocusPolicy(Qt::StrongFocus);
    button->installEventFilter(this);
  }

  // Up from just below its place as it fades in; out by fading (the session).
  setProperty("velloraCardRadius", theme::radiusCard());
  setGraphicsEffect(createSurfaceEffect(this, theme::Elevation::Card, QPointF(0, 8), 0.98));
  hairline::set(this, theme::HairlineAll, theme::radiusCard());
  refreshTexts();
  applyTheme();
  theme::onColorSchemeChanged(this, &WhatsNewDialog::applyTheme);
  theme::onWindowActivityChanged(this, [this] { primary_->update(); });
  // The 12.5 px line is set in points for its screen's DPI: set it again, and
  // re-measure, when the window moves to a screen with another DPI.
  if (QWindow* handle = window()->windowHandle()) {
    connect(handle, &QWindow::screenChanged, this, [this] {
      if (!more_) return;
      more_->setFont(uiFontF(this, 12.5));
      fitToParent();
    });
  }
  fitToParent();
}

void WhatsNewDialog::refreshTexts() {
  eyebrow_->setText(ui::tr("Vellora %1 更新内容").arg(entry_.version));
  title_->setText(entry_.title);
  setAccessibleName(entry_.title);
  close_->setAccessibleName(ui::tr("关闭更新内容"));
  close_->setToolTip(ui::tr("关闭更新内容"));
  for (int i = 0; i < entry_.features.size(); ++i) {
    featureTitles_.at(i)->setText(entry_.features.at(i).title);
    featureTexts_.at(i)->setText(entry_.features.at(i).text);
  }
  if (more_) more_->setText(entry_.more);
  link_->setText(ui::tr("查看完整更新日志"));
  link_->setAccessibleName(link_->text());
  primary_->setText(ui::tr("不再显示"));
  primary_->setAccessibleName(primary_->text());
}

void WhatsNewDialog::applyTheme() {
  setStyleSheet(QStringLiteral(
                    "QLabel { background: transparent; }"
                    "QLabel#whatsNewEyebrow, QLabel#whatsNewMore { color: %1; }"
                    "QLabel#whatsNewTitle, QLabel#whatsNewFeatureTitle { color: %2; }"
                    "QLabel#whatsNewFeatureText { color: %3; }"
                    "QToolButton#whatsNewClose { border: 0; border-radius: 6px; background: transparent; }"
                    "QToolButton#whatsNewClose:hover { background: %4; }"
                    "QToolButton#whatsNewClose:focus { outline: 0; }"
                    "QPushButton#whatsNewLink { border: 0; background: transparent; padding: 0; color: %3;"
                    "  text-align: left; }"
                    "QPushButton#whatsNewLink:hover { color: %2; text-decoration: underline; }"
                    "QPushButton#whatsNewLink:focus, QPushButton#whatsNewPrimary:focus { outline: 0; }"
                    // The primary fill is painted (eventFilter), on whole device pixels.
                    "QPushButton#whatsNewPrimary { border: 0; background: transparent; padding: 0 16px; color: %5; }"
                    "QPushButton#whatsNewPrimary:hover { background: transparent; }"
                    "QScrollArea#whatsNewBody, QWidget#whatsNewBodyContent { background: transparent; border: 0; }")
                    .arg(theme::faint().name(), theme::text().name(), theme::muted().name(),
                         theme::rgbaCss(theme::secondaryFill()), theme::raised().name()) +
                theme::verticalScrollBarCss(true));
  if (body_->viewport()) body_->viewport()->setAutoFillBackground(false);
  close_->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M4 4l8 8M12 4l-8 8'/>"),
                                   close_->underMouse() ? theme::text() : theme::faint(), 16));
  for (QWidget* dot : std::as_const(dots_)) dot->update();
  update();
}

void WhatsNewDialog::fitToParent() {
  ensurePolished();
  QWidget* host = parentWidget();
  const int hostWidth = host ? host->width() : 800;
  const int hostHeight = host ? host->height() : 800;
  // 24 px of the dimming shows round the card; 12 in a very small window.
  const int gutter = hostWidth < 360 || hostHeight < 360 ? 12 : 24;
  const int cardWidth = qMax(1, qMin(kCardWidth, hostWidth - 2 * gutter));
  const int available = qMax(1, hostHeight - 2 * gutter);
  setFixedWidth(cardWidth);
  const int textWidth = qMax(1, cardWidth - 2 * kInset);

  // Header: the eyebrow keeps clear of × on the right, measured and drawn at
  // the same width (wider, its lines would run in under ×).
  const int headWidth = qMax(1, qMin(textWidth, cardWidth - kInset - kCloseInset - close_->width() - 8));
  eyebrow_->setFixedWidth(headWidth);
  const int headerHeight = kHeaderTop + fitHeight(eyebrow_, headWidth) + kEyebrowGap + fitHeight(title_, textWidth) +
                           kHeaderBottom;
  header_->setFixedHeight(headerHeight);
  close_->move(cardWidth - kCloseInset - close_->width(), kCloseInset);
  close_->raise();

  // Footer: neither button narrower than its words.
  link_->setMinimumWidth(link_->fontMetrics().horizontalAdvance(link_->text()) + 12);
  primary_->setMinimumWidth(qMax(96, primary_->fontMetrics().horizontalAdvance(primary_->text()) + 32));
  const int footerHeight = kFooterTop + theme::controlHeight() + kFooterBottom;
  footer_->setFixedHeight(footerHeight);

  auto measureBody = [&](int width) {
    int height = kBodyTop + kBodyBottom;
    const int wordsWidth = qMax(1, width - kDotColumn - kDotGap);
    for (int i = 0; i < featureTitles_.size(); ++i) {
      if (i > 0) height += kFeatureGap;
      QLabel* title = featureTitles_.at(i);
      // The dot sits on the middle of the title's first line.
      title->ensurePolished();
      dots_.at(i)->setFixedHeight(title->fontMetrics().height());
      height += fitHeight(title, wordsWidth) + kTitleToText + fitHeight(featureTexts_.at(i), wordsWidth);
    }
    if (more_) height += kMoreAbove + fitHeight(more_, width) + kMoreBelow;
    return height;
  };
  int bodyHeight = measureBody(textWidth);
  const int maximumBody = qMax(48, available - headerHeight - footerHeight);
  const bool scroll = bodyHeight > maximumBody;
  if (scroll) {
    auto* bar = body_->verticalScrollBar();
    bar->ensurePolished();
    bodyHeight = measureBody(qMax(1, textWidth - bar->sizeHint().width()));
  }
  body_->setVerticalScrollBarPolicy(scroll ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
  bodyContent_->setMinimumHeight(bodyHeight);
  body_->setFixedHeight(qMin(bodyHeight, maximumBody));
  layout()->invalidate();
  setFixedHeight(headerHeight + body_->height() + footerHeight);
  layout()->activate();
  if (host) move(qMax(0, (hostWidth - width()) / 2), qMax(0, (hostHeight - height()) / 2));
}

void WhatsNewDialog::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  const qreal radius = theme::radiusCard();
  QPainterPath card;
  card.addRoundedRect(QRectF(rect()), radius, radius);
  painter.fillPath(card, theme::raised());
}

bool WhatsNewDialog::scrollBodyForKey(QKeyEvent* event) {
  auto* bar = body_->verticalScrollBar();
  if (bar->maximum() <= 0 || event->modifiers() != Qt::NoModifier) return false;
  QAbstractSlider::SliderAction action;
  switch (event->key()) {
    case Qt::Key_PageUp: action = QAbstractSlider::SliderPageStepSub; break;
    case Qt::Key_PageDown: action = QAbstractSlider::SliderPageStepAdd; break;
    case Qt::Key_Up: action = QAbstractSlider::SliderSingleStepSub; break;
    case Qt::Key_Down: action = QAbstractSlider::SliderSingleStepAdd; break;
    case Qt::Key_Home: action = QAbstractSlider::SliderToMinimum; break;
    case Qt::Key_End: action = QAbstractSlider::SliderToMaximum; break;
    default: return false;
  }
  bar->triggerAction(action);
  event->accept();
  return true;
}

bool WhatsNewDialog::eventFilter(QObject* watched, QEvent* event) {
  if (watched == primary_ && event->type() == QEvent::Paint) {
    // Under the button's own text: the near-black primary fill, round
    // theme::radiusControl() on whole device pixels (as ModalDialog's).
    QPainter painter(primary_);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(primary_->underMouse() ? theme::primaryFillHover() : theme::primaryFill());
    const qreal radius = theme::radiusControl();
    painter.drawRoundedRect(theme::snapToDevice(painter, QRectF(primary_->rect()), true), radius, radius);
  } else if (watched == close_ && (event->type() == QEvent::Enter || event->type() == QEvent::Leave)) {
    close_->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M4 4l8 8M12 4l-8 8'/>"),
                                     event->type() == QEvent::Enter ? theme::text() : theme::faint(), 16));
  } else if (event->type() == QEvent::KeyPress && scrollBodyForKey(static_cast<QKeyEvent*>(event))) {
    return true;
  }
  return ModalCard::eventFilter(watched, event);
}

void WhatsNewDialog::keyPressEvent(QKeyEvent* event) {
  if (scrollBodyForKey(event)) return;
  if (event->key() == Qt::Key_Escape) {
    finish(whats_new::Closed);
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    auto* button = qobject_cast<QAbstractButton*>(QApplication::focusWidget());
    if (button && isAncestorOf(button)) button->click();
    else primary_->click();
    return;
  }
  // Keep window shortcuts behind the modal inert.
  event->accept();
}

bool WhatsNewDialog::focusNextPrevChild(bool next) {
  const QList<QWidget*> order{close_, link_, primary_};
  int current = order.indexOf(QApplication::focusWidget());
  if (current < 0) current = next ? order.size() - 1 : 0;
  const int index = (current + (next ? 1 : -1) + order.size()) % order.size();
  order.at(index)->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
  return true;
}
