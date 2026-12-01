#include "settings_dialog.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QStyleHints>
#include <QVBoxLayout>

#include <utility>

#include "chrome.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"

namespace {

const QString kHomepage = QStringLiteral("https://github.com/mirad-tech/vellora");
const QString kIssues = QStringLiteral("https://github.com/mirad-tech/vellora/issues");
const QString kLicense = QStringLiteral("https://github.com/mirad-tech/vellora/blob/main/LICENSE");

// Language names are shown in their own language whatever the UI language,
// so they are not translated. Escaped to keep literal Chinese out of the code.
const QString kChineseName = QStringLiteral(u"\u4e2d\u6587");
const QString kEnglishName = QStringLiteral("English");

QString languageTag(app_settings::LanguageChoice choice) {
  return choice == app_settings::LanguageChoice::Chinese ? QStringLiteral("zh")
         : choice == app_settings::LanguageChoice::English ? QStringLiteral("en")
                                                           : QString();
}

}  // namespace

// ---------------------------------------------------------------- ToggleSwitch

ToggleSwitch::ToggleSwitch(QWidget* parent) : QAbstractButton(parent) {
  setCheckable(true);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setAttribute(Qt::WA_Hover, true);
  setFixedSize(sizeHint());
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, [this] { update(); });
  }
}

QSize ToggleSwitch::sizeHint() const { return QSize(40, 24); }

void ToggleSwitch::enterEvent(QEnterEvent* event) {
  QAbstractButton::enterEvent(event);
  update();
}

void ToggleSwitch::leaveEvent(QEvent* event) {
  QAbstractButton::leaveEvent(event);
  update();
}

void ToggleSwitch::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    click();
    event->accept();
    return;
  }
  QAbstractButton::keyPressEvent(event);
}

void ToggleSwitch::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  if (!isEnabled()) painter.setOpacity(0.4);
  // 36 x 20 track centred in the 40 x 24 box, leaving room for the focus ring.
  const QRectF track(2, 2, 36, 20);
  if (hasFocus()) {
    painter.setPen(QPen(theme::focusRing(), 2));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(track.adjusted(-1, -1, 1, 1), 11, 11);
  }
  const bool on = isChecked();
  painter.setPen(on ? Qt::NoPen : QPen(theme::borderStrong(), 1));
  painter.setBrush(on ? (underMouse() ? theme::primaryHover() : theme::text())
                      : (underMouse() ? theme::pressed() : theme::hover()));
  painter.drawRoundedRect(track.adjusted(0.5, 0.5, -0.5, -0.5), 9.5, 9.5);
  const QRectF knob(on ? track.right() - 18 : track.left() + 2, track.top() + 2, 16, 16);
  painter.setPen(on ? Qt::NoPen : QPen(theme::border(), 0.5));
  painter.setBrush(on ? theme::surface() : theme::raised());
  painter.drawEllipse(knob);
}

// ---------------------------------------------------------------- SettingsDialog

SettingsDialog::SettingsDialog(QWidget* host, const app_settings::Preferences& preferences)
    : QFrame(host), preferences_(preferences) {
  setObjectName(QStringLiteral("settingsDialog"));
  setAccessibleName(ui::tr("设置"));
  setAttribute(Qt::WA_NoMousePropagation, true);
  setAttribute(Qt::WA_StyledBackground, true);

  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);

  // Header: title and close.
  auto* header = new QWidget(this);
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(24, 20, 16, 12);
  headerLayout->setSpacing(8);
  auto* title = new QLabel(ui::tr("设置"), header);
  title->setObjectName(QStringLiteral("title"));
  title->setTextFormat(Qt::PlainText);
  headerLayout->addWidget(title, 1);
  auto* close = new QPushButton(header);
  close->setObjectName(QStringLiteral("closeButton"));
  close->setAccessibleName(ui::tr("关闭设置"));
  close->setToolTip(ui::tr("关闭设置"));
  close->setText(QStringLiteral("\u2715"));
  close->setFixedSize(32, 32);
  close->setCursor(Qt::PointingHandCursor);
  connect(close, &QPushButton::clicked, this, &SettingsDialog::closeRequested);
  headerLayout->addWidget(close);
  outer->addWidget(header);

  scroll_ = new QScrollArea(this);
  scroll_->setObjectName(QStringLiteral("settingsScroll"));
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setWidgetResizable(true);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_->setFocusPolicy(Qt::NoFocus);
  body_ = new QWidget;
  body_->setObjectName(QStringLiteral("settingsBody"));
  auto* layout = new QVBoxLayout(body_);
  layout->setContentsMargins(24, 0, 24, 8);
  layout->setSpacing(0);

  // Appearance.
  layout->addWidget(section(ui::tr("外观")));
  theme_ = new SegmentedControl({ui::tr("跟随系统"), ui::tr("浅色"), ui::tr("深色")}, body_);
  theme_->setObjectName(QStringLiteral("themeChoice"));
  theme_->setAccessibleName(ui::tr("主题"));
  theme_->setFocusRingVisible(true);
  connect(theme_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.theme = static_cast<app_settings::ThemeChoice>(index);
    publish();
  });
  layout->addWidget(row(ui::tr("主题"), theme_));

  // Top bar.
  layout->addWidget(section(ui::tr("顶部栏")));
  autoHide_ = new ToggleSwitch(body_);
  autoHide_->setObjectName(QStringLiteral("autoHideToggle"));
  autoHide_->setAccessibleName(ui::tr("阅读时自动隐藏顶部栏"));
  connect(autoHide_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.autoHideToolbar = on;
    publish();
  });
  layout->addWidget(row(ui::tr("阅读时自动隐藏顶部栏"), autoHide_));
  layout->addWidget(hint(ui::tr("向下滚动或片刻不操作后隐藏；指针移到顶部、向上滚动或按 Alt 时显示。")));

  // Language.
  layout->addWidget(section(ui::tr("语言")));
  language_ = new SegmentedControl({ui::tr("跟随系统"), kChineseName, kEnglishName}, body_);
  language_->setObjectName(QStringLiteral("languageChoice"));
  language_->setAccessibleName(ui::tr("界面语言"));
  language_->setFocusRingVisible(true);
  connect(language_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.language = static_cast<app_settings::LanguageChoice>(index);
    refreshLanguageHint();
    publish();
  });
  layout->addWidget(row(ui::tr("界面语言"), language_));
  languageHint_ = hint(ui::tr("重新启动 Vellora 后生效。"));
  languageHint_->setObjectName(QStringLiteral("languageHint"));
  layout->addWidget(languageHint_);

  // Updates.
  layout->addWidget(section(ui::tr("更新")));
  auto* checkRow = new QWidget(body_);
  auto* checkLayout = new QHBoxLayout(checkRow);
  checkLayout->setContentsMargins(0, 6, 0, 6);
  checkLayout->setSpacing(12);
  checkButton_ = new QPushButton(ui::tr("检查更新"), checkRow);
  checkButton_->setObjectName(QStringLiteral("checkUpdatesButton"));
  checkButton_->setFixedHeight(32);
  checkButton_->setCursor(Qt::PointingHandCursor);
  connect(checkButton_, &QPushButton::clicked, this, &SettingsDialog::checkForUpdatesRequested);
  checkLayout->addWidget(checkButton_);
  updateStatus_ = new QLabel(checkRow);
  updateStatus_->setObjectName(QStringLiteral("updateStatus"));
  updateStatus_->setTextFormat(Qt::PlainText);
  updateStatus_->setWordWrap(true);
  updateStatus_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  checkLayout->addWidget(updateStatus_, 1);
  releaseButton_ = new QPushButton(ui::tr("查看新版本"), checkRow);
  releaseButton_->setObjectName(QStringLiteral("openReleaseButton"));
  releaseButton_->setProperty("primary", true);
  releaseButton_->setFixedHeight(32);
  releaseButton_->setCursor(Qt::PointingHandCursor);
  releaseButton_->hide();
  connect(releaseButton_, &QPushButton::clicked, this, [this] {
    if (releasePage_.isValid()) QDesktopServices::openUrl(releasePage_);
  });
  checkLayout->addWidget(releaseButton_);
  layout->addWidget(checkRow);
  startupCheck_ = new ToggleSwitch(body_);
  startupCheck_->setObjectName(QStringLiteral("startupCheckToggle"));
  startupCheck_->setAccessibleName(ui::tr("启动时自动检查更新"));
  connect(startupCheck_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.checkUpdatesAtStartup = on;
    publish();
  });
  layout->addWidget(row(ui::tr("启动时自动检查更新"), startupCheck_));
  layout->addWidget(hint(ui::tr("只在有新版本时提示，不会自动下载或安装。")));

  // About.
  layout->addWidget(section(ui::tr("关于")));
  QString version = QCoreApplication::applicationVersion();
  auto* versionLabel = new QLabel(
      QStringLiteral("Vellora %1 \u00b7 %2")
          .arg(version.isEmpty() ? QStringLiteral("-") : version,
               app_settings::isPortable() ? ui::tr("便携版") : ui::tr("安装版")),
      body_);
  versionLabel->setObjectName(QStringLiteral("versionLabel"));
  versionLabel->setTextFormat(Qt::PlainText);
  versionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  versionLabel->setContentsMargins(0, 6, 0, 2);
  layout->addWidget(versionLabel);
  auto* storageTitle = hint(ui::tr("设置保存位置"));
  storageTitle->setContentsMargins(0, 6, 0, 0);
  layout->addWidget(storageTitle);
  auto* storage = new QLabel(app_settings::storageLocation(), body_);
  storage->setObjectName(QStringLiteral("storageLocation"));
  storage->setTextFormat(Qt::PlainText);
  storage->setWordWrap(true);
  storage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  storage->setTextInteractionFlags(Qt::TextSelectableByMouse);
  storage->setAccessibleName(ui::tr("设置保存位置"));
  layout->addWidget(storage);
  auto* links = new QWidget(body_);
  auto* linksLayout = new QHBoxLayout(links);
  linksLayout->setContentsMargins(0, 8, 0, 0);
  linksLayout->setSpacing(4);
  const QList<QPair<QString, QString>> targets{{ui::tr("项目主页"), kHomepage},
                                               {ui::tr("问题反馈"), kIssues},
                                               {ui::tr("许可证 (MIT)"), kLicense}};
  for (const auto& target : targets) {
    auto* link = new QPushButton(target.first, links);
    link->setProperty("link", true);
    link->setFixedHeight(28);
    link->setCursor(Qt::PointingHandCursor);
    link->setToolTip(target.second);
    const QUrl url(target.second);
    connect(link, &QPushButton::clicked, this, [url] { QDesktopServices::openUrl(url); });
    linksLayout->addWidget(link);
  }
  linksLayout->addStretch(1);
  layout->addWidget(links);
  layout->addStretch(1);

  scroll_->setWidget(body_);
  outer->addWidget(scroll_, 1);

  // Footer: reset and done.
  auto* footer = new QWidget(this);
  footer->setObjectName(QStringLiteral("settingsFooter"));
  auto* footerLayout = new QHBoxLayout(footer);
  footerLayout->setContentsMargins(24, 12, 24, 20);
  footerLayout->setSpacing(8);
  auto* reset = new QPushButton(ui::tr("恢复默认"), footer);
  reset->setObjectName(QStringLiteral("resetButton"));
  reset->setFixedHeight(32);
  reset->setCursor(Qt::PointingHandCursor);
  connect(reset, &QPushButton::clicked, this, [this] {
    const app_settings::Preferences defaults;
    if (preferences_ == defaults) return;
    setPreferences(defaults);
    publish();
  });
  footerLayout->addWidget(reset);
  footerLayout->addStretch(1);
  auto* done = new QPushButton(ui::tr("完成"), footer);
  done->setObjectName(QStringLiteral("doneButton"));
  done->setProperty("primary", true);
  done->setFixedHeight(32);
  done->setCursor(Qt::PointingHandCursor);
  connect(done, &QPushButton::clicked, this, &SettingsDialog::closeRequested);
  footerLayout->addWidget(done);
  outer->addWidget(footer);

  auto* shadow = new QGraphicsDropShadowEffect(this);
  shadow->setBlurRadius(48);
  shadow->setOffset(0, 16);
  setGraphicsEffect(shadow);

  setPreferences(preferences_);
  applyTheme();
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, &SettingsDialog::applyTheme);
  }
  if (host) host->installEventFilter(this);
  fitToParent();
}

QLabel* SettingsDialog::section(const QString& text) {
  auto* label = new QLabel(text, body_);
  label->setProperty("section", true);
  label->setTextFormat(Qt::PlainText);
  label->setContentsMargins(0, 16, 0, 4);
  return label;
}

QLabel* SettingsDialog::hint(const QString& text) {
  auto* label = new QLabel(text, body_);
  label->setProperty("hint", true);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  return label;
}

QWidget* SettingsDialog::row(const QString& text, QWidget* control, QLabel** labelOut) {
  auto* line = new QWidget(body_);
  auto* layout = new QHBoxLayout(line);
  layout->setContentsMargins(0, 6, 0, 6);
  layout->setSpacing(16);
  auto* label = new QLabel(text, line);
  label->setProperty("rowLabel", true);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  label->setBuddy(control);
  layout->addWidget(label, 1);
  control->setParent(line);
  layout->addWidget(control, 0, Qt::AlignRight | Qt::AlignVCenter);
  if (labelOut) *labelOut = label;
  return line;
}

void SettingsDialog::setPreferences(const app_settings::Preferences& preferences) {
  const bool previous = std::exchange(updating_, true);
  preferences_ = preferences;
  theme_->setCurrent(static_cast<int>(preferences.theme), false);
  autoHide_->setChecked(preferences.autoHideToolbar);
  language_->setCurrent(static_cast<int>(preferences.language), false);
  startupCheck_->setChecked(preferences.checkUpdatesAtStartup);
  updating_ = previous;
  refreshLanguageHint();
}

void SettingsDialog::publish() { emit preferencesChanged(preferences_); }

void SettingsDialog::refreshLanguageHint() {
  // The interface is built in one language at startup; a different choice
  // takes effect the next time Vellora starts.
  const bool restart =
      ui_language::startupChoice(languageTag(preferences_.language)) != ui_language::applied();
  if (languageHint_->isHidden() != !restart) {
    languageHint_->setVisible(restart);
    fitToParent();
  }
}

void SettingsDialog::setUpdateState(UpdateState state, const QString& detail, const QUrl& page) {
  releasePage_ = page;
  checkButton_->setEnabled(state != UpdateState::Checking);
  releaseButton_->setVisible(state == UpdateState::NewVersion);
  QString text;
  switch (state) {
    case UpdateState::Idle: break;
    case UpdateState::Checking: text = ui::tr("正在检查…"); break;
    case UpdateState::UpToDate: text = ui::tr("已是最新版本。"); break;
    case UpdateState::NewVersion: text = ui::tr("有新版本：%1").arg(detail); break;
    case UpdateState::Failed: text = detail.isEmpty() ? ui::tr("检查更新失败。") : detail; break;
  }
  updateStatus_->setText(text);
  updateStatus_->setAccessibleName(text);
  updateStatus_->setProperty("error", state == UpdateState::Failed);
  updateStatus_->style()->unpolish(updateStatus_);
  updateStatus_->style()->polish(updateStatus_);
  fitToParent();
  if (state == UpdateState::NewVersion) releaseButton_->setFocus(Qt::OtherFocusReason);
}

void SettingsDialog::applyTheme() {
  const QString border = theme::rgbaCss(theme::border());
  setStyleSheet(
      QStringLiteral(
          "#settingsDialog { background: %1; border: 1px solid %2; border-radius: 16px; }"
          "#settingsBody, #settingsFooter { background: transparent; }"
          "QLabel { color: %3; font-size: 14px; background: transparent; }"
          "QLabel#title { color: %3; font-size: 16px; font-weight: 600; }"
          "QLabel[section=\"true\"] { color: %4; font-size: 12px; font-weight: 600; }"
          "QLabel[hint=\"true\"], QLabel#storageLocation { color: %4; font-size: 12px; }"
          "QLabel#updateStatus { color: %4; font-size: 13px; }"
          "QLabel#updateStatus[error=\"true\"] { color: %8; }"
          "QPushButton { border: 1px solid %2; border-radius: 8px; height: 32px; padding: 0 12px;"
          "  background: %1; color: %3; font-size: 13px; }"
          "QPushButton:hover { background: %5; }"
          "QPushButton:pressed { background: %9; }"
          "QPushButton:disabled { color: %10; }"
          "QPushButton:focus { outline: 0; border: 2px solid %7; padding: 0 11px; }"
          "QPushButton[primary=\"true\"] { background: %3; color: %1; border-color: %3; }"
          "QPushButton[primary=\"true\"]:hover { background: %6; }"
          "QPushButton[primary=\"true\"]:focus { border: 2px solid %7; }"
          "QPushButton[link=\"true\"] { border: 0; background: transparent; color: %11;"
          "  padding: 0 6px; font-size: 13px; }"
          "QPushButton[link=\"true\"]:hover { background: %5; }"
          "QPushButton[link=\"true\"]:focus { border: 2px solid %7; padding: 0 4px; }"
          "QPushButton#closeButton { border: 0; background: transparent; color: %4; padding: 0;"
          "  font-size: 14px; }"
          "QPushButton#closeButton:hover { background: %5; color: %3; }"
          "QPushButton#closeButton:focus { border: 2px solid %7; }")
          .arg(theme::raised().name(), border, theme::text().name(), theme::muted().name(),
               theme::rgbaCss(theme::hover()), theme::primaryHover().name(),
               theme::focusRing().name(), theme::dangerText().name(),
               theme::rgbaCss(theme::pressed()))
          .arg(theme::disabled().name(), theme::accent().name()));
  scroll_->setStyleSheet(QStringLiteral(
      "QScrollArea { background: transparent; border: 0; }"
      "QScrollArea > QWidget > QWidget { background: transparent; }"
      "QScrollBar:vertical { width: 10px; background: transparent; margin: 0; border: 0; }"
      "QScrollBar::handle:vertical { background: %1; margin: 0 1px 0 5px; border-radius: 2px; min-height: 32px; }"
      "QScrollBar::handle:vertical:hover { background: %2; }"
      "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: 0; background: transparent; }"
      "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; border: 0; }")
                             .arg(theme::rgbaCss(theme::scrollbarThumb()),
                                  theme::rgbaCss(theme::scrollbarThumbHover())));
  if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(graphicsEffect())) {
    shadow->setColor(theme::modalShadowColor());
  }
  update();
}

void SettingsDialog::fitToParent() {
  QWidget* host = parentWidget();
  if (!host) return;
  const int width = qMin(480, qMax(1, host->width() - 32));
  setFixedWidth(width);
  ensurePolished();
  body_->ensurePolished();
  // Natural height of everything, then cap at the window with the body scrolling.
  auto* outer = layout();
  outer->invalidate();
  const int bodyWidth = width - 2;
  body_->setFixedWidth(bodyWidth);
  body_->layout()->activate();
  const int bodyHeight = body_->layout()->heightForWidth(bodyWidth) > 0
                             ? body_->layout()->heightForWidth(bodyWidth)
                             : body_->sizeHint().height();
  int chrome = 0;
  for (int i = 0; i < outer->count(); ++i) {
    QWidget* part = outer->itemAt(i)->widget();
    if (part && part != scroll_) chrome += part->sizeHint().height();
  }
  const int available = qMax(1, host->height() - 32);
  const int bodyArea = qMax(1, qMin(bodyHeight, available - chrome));
  const bool scrolls = bodyHeight > bodyArea;
  scroll_->setVerticalScrollBarPolicy(scrolls ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
  body_->setFixedWidth(scrolls ? bodyWidth - scroll_->verticalScrollBar()->sizeHint().width()
                               : bodyWidth);
  body_->setMinimumHeight(scrolls ? body_->layout()->heightForWidth(body_->width()) : bodyHeight);
  scroll_->setFixedHeight(bodyArea);
  setFixedHeight(chrome + bodyArea + 2);
  outer->activate();
  move(qMax(0, (host->width() - this->width()) / 2), qMax(0, (host->height() - height()) / 2));
}

void SettingsDialog::focusFirst() {
  const QList<QWidget*> chain = focusChain();
  // The theme choice, not the close button in the header.
  for (QWidget* widget : chain) {
    if (theme_->isAncestorOf(widget)) { widget->setFocus(Qt::TabFocusReason); return; }
  }
  if (!chain.isEmpty()) chain.first()->setFocus(Qt::TabFocusReason);
}

bool SettingsDialog::eventFilter(QObject* watched, QEvent* event) {
  if (watched == parentWidget() && event->type() == QEvent::Resize) fitToParent();
  return QFrame::eventFilter(watched, event);
}

void SettingsDialog::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape) {
    emit closeRequested();
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    if (auto* button = qobject_cast<QPushButton*>(QApplication::focusWidget())) {
      if (isAncestorOf(button)) { button->click(); return; }
    }
  }
  // Keep window shortcuts behind the dialog inert.
  event->accept();
}

QList<QWidget*> SettingsDialog::focusChain() const {
  // Tab stops in focus-chain order. A choice is one stop: its checked segment.
  QList<QWidget*> chain;
  for (QWidget* widget = nextInFocusChain(); widget && widget != this;
       widget = widget->nextInFocusChain()) {
    if (!isAncestorOf(widget) || !widget->isVisibleTo(const_cast<SettingsDialog*>(this)) ||
        !widget->isEnabled() || !(widget->focusPolicy() & Qt::TabFocus))
      continue;
    if (qobject_cast<SegmentedControl*>(widget->parentWidget())) {
      auto* segment = qobject_cast<QAbstractButton*>(widget);
      if (segment && !segment->isChecked()) continue;
    }
    if (!chain.contains(widget)) chain.append(widget);
  }
  return chain;
}

bool SettingsDialog::focusNextPrevChild(bool next) {
  const QList<QWidget*> chain = focusChain();
  if (chain.isEmpty()) return false;
  QWidget* focused = QApplication::focusWidget();
  int index = chain.indexOf(focused);
  if (index < 0) {
    // Focus on an unchecked segment: continue from its control's stop.
    for (int i = 0; i < chain.size(); ++i) {
      if (focused && chain[i]->parentWidget() == focused->parentWidget() &&
          qobject_cast<SegmentedControl*>(focused->parentWidget())) {
        index = i;
        break;
      }
    }
  }
  const int count = chain.size();
  const int target = index < 0 ? (next ? 0 : count - 1) : (index + (next ? 1 : -1) + count) % count;
  QWidget* widget = chain.at(target);
  widget->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
  // Keep the focused control on screen when the body scrolls.
  if (body_->isAncestorOf(widget)) scroll_->ensureWidgetVisible(widget, 0, 12);
  return true;
}

// ---------------------------------------------------------------- UpdateNotice

UpdateNotice::UpdateNotice(QWidget* parent, const QString& version, const QUrl& page)
    : QFrame(parent) {
  setObjectName(QStringLiteral("updateNotice"));
  setAttribute(Qt::WA_StyledBackground, true);
  setAccessibleName(ui::tr("Vellora %1 已发布").arg(version));
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(14, 6, 6, 6);
  layout->setSpacing(6);
  text_ = new QLabel(ui::tr("Vellora %1 已发布").arg(version), this);
  text_->setTextFormat(Qt::PlainText);
  layout->addWidget(text_);
  open_ = new QPushButton(ui::tr("查看"), this);
  open_->setObjectName(QStringLiteral("updateNoticeOpen"));
  open_->setFixedHeight(28);
  open_->setCursor(Qt::PointingHandCursor);
  connect(open_, &QPushButton::clicked, this, [this, page] {
    QDesktopServices::openUrl(page);
    emit dismissed();
  });
  layout->addWidget(open_);
  close_ = new QPushButton(QStringLiteral("\u2715"), this);
  close_->setObjectName(QStringLiteral("updateNoticeClose"));
  close_->setAccessibleName(ui::tr("关闭提示"));
  close_->setToolTip(ui::tr("关闭提示"));
  close_->setFixedSize(28, 28);
  close_->setCursor(Qt::PointingHandCursor);
  connect(close_, &QPushButton::clicked, this, &UpdateNotice::dismissed);
  layout->addWidget(close_);
  auto* shadow = new QGraphicsDropShadowEffect(this);
  shadow->setBlurRadius(24);
  shadow->setOffset(0, 8);
  setGraphicsEffect(shadow);
  applyTheme();
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, &UpdateNotice::applyTheme);
  }
}

void UpdateNotice::applyTheme() {
  setStyleSheet(
      QStringLiteral(
          "#updateNotice { background: %1; border: 1px solid %2; border-radius: 12px; }"
          "QLabel { color: %3; font-size: 13px; background: transparent; }"
          "QPushButton { border: 0; border-radius: 8px; background: transparent; color: %4;"
          "  padding: 0 10px; font-size: 13px; }"
          "QPushButton:hover { background: %5; color: %3; }"
          "QPushButton:focus { outline: 0; border: 2px solid %6; padding: 0 8px; }"
          "QPushButton#updateNoticeOpen { background: %3; color: %1; font-weight: 500; }"
          "QPushButton#updateNoticeOpen:hover { background: %7; }"
          "QPushButton#updateNoticeClose { padding: 0; }")
          .arg(theme::raised().name(), theme::rgbaCss(theme::border()), theme::text().name(),
               theme::muted().name(), theme::rgbaCss(theme::hover()), theme::focusRing().name(),
               theme::primaryHover().name()));
  if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(graphicsEffect())) {
    shadow->setColor(theme::shadowColor());
  }
  adjustSize();
  place();
}

void UpdateNotice::place() {
  if (!parentWidget()) return;
  adjustSize();
  move(qMax(8, parentWidget()->width() - width() - 16),
       qMax(8, parentWidget()->height() - height() - 16));
  raise();
}
