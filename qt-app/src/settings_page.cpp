#include "settings_page.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QGraphicsDropShadowEffect>
#include <QListWidget>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QToolButton>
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
  // 36 x 20 track centred in the 40 x 24 box, with a 2px margin.
  const QRectF track(2, 2, 36, 20);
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

// ---------------------------------------------------------------- page parts

namespace {

const QString kBackIcon = QStringLiteral("<path d='M16 10H4m5-5-5 5 5 5'/>");

// A setting's label with its control on the right. When the column is too
// narrow for both on one line, the control moves below the label instead of
// squeezing the label into a sliver.
class SettingRow final : public QWidget {
 public:
  SettingRow(const QString& text, QWidget* control, QWidget* parent)
      : QWidget(parent), control_(control) {
    layout_ = new QBoxLayout(QBoxLayout::LeftToRight, this);
    layout_->setContentsMargins(0, 8, 0, 8);
    layout_->setSpacing(16);
    label_ = new QLabel(text, this);
    label_->setProperty("rowLabel", true);
    label_->setTextFormat(Qt::PlainText);
    label_->setWordWrap(true);
    label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label_->setBuddy(control);
    layout_->addWidget(label_, 1);
    control->setParent(this);
    layout_->addWidget(control, 0, Qt::AlignRight | Qt::AlignVCenter);
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    // The label keeps at least 160 px (about eight Chinese characters).
    const bool stacked = width() < control_->sizeHint().width() + layout_->spacing() + 160;
    const auto direction = stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (layout_->direction() == direction) return;
    layout_->setDirection(direction);
    layout_->setSpacing(stacked ? 8 : 16);
    layout_->setAlignment(control_, stacked ? (Qt::AlignLeft | Qt::AlignVCenter)
                                            : (Qt::AlignRight | Qt::AlignVCenter));
  }

 private:
  QBoxLayout* layout_ = nullptr;
  QLabel* label_ = nullptr;
  QWidget* control_ = nullptr;
};

// Category rows, painted with the design tokens: the chosen category is
// highlighted beside its content (wide); a chevron says "opens" (narrow).
class CategoryDelegate final : public QStyledItemDelegate {
 public:
  CategoryDelegate(SettingsPage* page, QListWidget* list)
      : QStyledItemDelegate(list), page_(page), list_(list) {}

  QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
    return QSize(120, page_->isWide() ? 36 : 44);
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = QRectF(option.rect).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool wide = page_->isWide();
    const bool chosen = wide && index.row() == list_->currentRow();
    const bool hovered = option.state & QStyle::State_MouseOver;
    if (chosen || hovered) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(chosen ? theme::pressed() : theme::hover());
      painter->drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
    }
    const QRect text = option.rect.adjusted(12, 0, wide ? -12 : -36, 0);
    painter->setFont(theme::uiFont(14, chosen ? QFont::DemiBold : QFont::Normal));
    painter->setPen(theme::text());
    const QString label = index.data(Qt::DisplayRole).toString();
    painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                      painter->fontMetrics().elidedText(label, Qt::ElideRight, text.width()));
    if (!wide) {
      // A 1.5 px chevron in the icon stroke, 12 px from the right edge.
      const QPointF tip(option.rect.right() - 16.0, option.rect.center().y() + 0.5);
      painter->setPen(QPen(theme::muted(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      painter->setBrush(Qt::NoBrush);
      const QPointF points[] = {tip + QPointF(-4, -5), tip, tip + QPointF(-4, 5)};
      painter->drawPolyline(points, 3);
    }
    painter->restore();
  }

 private:
  SettingsPage* page_;
  QListWidget* list_;
};

QToolButton* backButton(QWidget* parent, const QString& name) {
  auto* button = new QToolButton(parent);
  button->setAccessibleName(name);
  button->setToolTip(name);
  button->setIconSize(QSize(16, 16));
  button->setFixedSize(32, 32);
  button->setCursor(Qt::PointingHandCursor);
  button->setFocusPolicy(Qt::StrongFocus);
  return button;
}

}  // namespace

// ---------------------------------------------------------------- SettingsPage

QString SettingsPage::categoryName(Category category) {
  switch (category) {
    case Appearance: return ui::tr("外观");
    case Interface: return ui::tr("界面");
    case Updates: return ui::tr("更新");
    case About: return ui::tr("关于");
    case CategoryCount: break;
  }
  return QString();
}

SettingsPage::SettingsPage(const app_settings::Preferences& preferences, QWidget* parent)
    : QWidget(parent), preferences_(preferences) {
  setObjectName(QStringLiteral("settingsPage"));
  setAccessibleName(ui::tr("设置"));
  setAttribute(Qt::WA_StyledBackground, true);

  auto* outer = new QHBoxLayout(this);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);

  // ---- Category column: back to the document, title, list, reset.
  nav_ = new QWidget(this);
  nav_->setObjectName(QStringLiteral("settingsNav"));
  nav_->setAttribute(Qt::WA_StyledBackground, true);
  auto* navLayout = new QVBoxLayout(nav_);
  navLayout->setContentsMargins(0, 0, 0, 0);
  navLayout->setSpacing(0);
  auto* navHeader = new QWidget(nav_);
  auto* navHeaderLayout = new QHBoxLayout(navHeader);
  navHeaderLayout->setContentsMargins(12, 12, 12, 8);
  navHeaderLayout->setSpacing(8);
  backButton_ = backButton(navHeader, ui::tr("返回文档"));
  backButton_->setObjectName(QStringLiteral("settingsBackButton"));
  connect(backButton_, &QToolButton::clicked, this, &SettingsPage::closeRequested);
  navHeaderLayout->addWidget(backButton_);
  title_ = new QLabel(ui::tr("设置"), navHeader);
  title_->setObjectName(QStringLiteral("title"));
  title_->setTextFormat(Qt::PlainText);
  navHeaderLayout->addWidget(title_, 1);
  navLayout->addWidget(navHeader);

  list_ = new QListWidget(nav_);
  list_->setObjectName(QStringLiteral("settingsCategories"));
  list_->setAccessibleName(ui::tr("设置分类"));
  list_->setFrameShape(QFrame::NoFrame);
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setSelectionMode(QAbstractItemView::SingleSelection);
  list_->setMouseTracking(true);
  list_->viewport()->setAttribute(Qt::WA_Hover, true);
  list_->setSpacing(1);
  list_->setUniformItemSizes(true);
  list_->setFocusPolicy(Qt::StrongFocus);
  list_->setItemDelegate(new CategoryDelegate(this, list_));
  for (int i = 0; i < CategoryCount; ++i) {
    auto* item = new QListWidgetItem(categoryName(static_cast<Category>(i)), list_);
    item->setData(Qt::AccessibleTextRole, categoryName(static_cast<Category>(i)));
  }
  list_->setCurrentRow(0);
  list_->installEventFilter(this);
  list_->viewport()->installEventFilter(this);
  connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
    if (row < 0) return;
    current_ = static_cast<Category>(row);
    if (wide_) showCategory(current_);
    list_->viewport()->update();
  });
  connect(list_, &QListWidget::clicked, this, [this](const QModelIndex& index) {
    if (!wide_) openCategory(static_cast<Category>(index.row()), false);
  });
  auto* listBox = new QWidget(nav_);
  auto* listBoxLayout = new QVBoxLayout(listBox);
  listBoxLayout->setContentsMargins(12, 0, 12, 0);
  listBoxLayout->setSpacing(0);
  listBoxLayout->addWidget(list_);
  navLayout->addWidget(listBox);

  auto* resetBox = new QWidget(nav_);
  auto* resetLayout = new QHBoxLayout(resetBox);
  resetLayout->setContentsMargins(12, 12, 12, 16);
  resetButton_ = new QPushButton(ui::tr("恢复默认"), resetBox);
  resetButton_->setObjectName(QStringLiteral("resetButton"));
  resetButton_->setFixedHeight(32);
  resetButton_->setCursor(Qt::PointingHandCursor);
  connect(resetButton_, &QPushButton::clicked, this, [this] {
    const app_settings::Preferences defaults;
    if (preferences_ == defaults) return;
    setPreferences(defaults);
    publish();
  });
  resetLayout->addWidget(resetButton_);
  resetLayout->addStretch(1);
  navLayout->addWidget(resetBox);
  navLayout->addStretch(1);
  outer->addWidget(nav_);

  // ---- Content: the category's title (with a back arrow when narrow) and
  // its settings, scrolling on their own.
  contentPane_ = new QWidget(this);
  contentPane_->setObjectName(QStringLiteral("settingsContent"));
  auto* contentLayout = new QVBoxLayout(contentPane_);
  contentLayout->setContentsMargins(0, 0, 0, 0);
  contentLayout->setSpacing(0);
  contentHeader_ = new QWidget(contentPane_);
  auto* contentHeaderLayout = new QHBoxLayout(contentHeader_);
  contentHeaderLayout->setContentsMargins(12, 12, 12, 8);
  contentHeaderLayout->setSpacing(8);
  listBackButton_ = backButton(contentHeader_, ui::tr("返回设置列表"));
  listBackButton_->setObjectName(QStringLiteral("settingsListBackButton"));
  connect(listBackButton_, &QToolButton::clicked, this, &SettingsPage::showCategoryList);
  contentHeaderLayout->addWidget(listBackButton_);
  categoryTitle_ = new QLabel(contentHeader_);
  categoryTitle_->setObjectName(QStringLiteral("categoryTitle"));
  categoryTitle_->setTextFormat(Qt::PlainText);
  categoryTitle_->setMinimumHeight(32);
  contentHeaderLayout->addWidget(categoryTitle_, 1);
  contentLayout->addWidget(contentHeader_);
  pages_ = new QStackedWidget(contentPane_);
  pages_->setObjectName(QStringLiteral("settingsPages"));
  contentLayout->addWidget(pages_, 1);
  outer->addWidget(contentPane_, 1);

  // ---- Appearance.
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Appearance, &layout);
  theme_ = new SegmentedControl({ui::tr("跟随系统"), ui::tr("浅色"), ui::tr("深色")}, body);
  theme_->setObjectName(QStringLiteral("themeChoice"));
  theme_->setAccessibleName(ui::tr("主题"));
  connect(theme_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.theme = static_cast<app_settings::ThemeChoice>(index);
    publish();
  });
  layout->addWidget(row(body, ui::tr("主题"), theme_));
  textSize_ = new SegmentedControl({ui::tr("小"), ui::tr("标准"), ui::tr("大"), ui::tr("特大")}, body);
  textSize_->setObjectName(QStringLiteral("textSizeChoice"));
  textSize_->setAccessibleName(ui::tr("字号"));
  connect(textSize_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.textSize = static_cast<app_settings::TextSize>(index);
    publish();
  });
  layout->addWidget(row(body, ui::tr("字号"), textSize_));
  readingWidth_ = new SegmentedControl({ui::tr("窄"), ui::tr("标准"), ui::tr("宽")}, body);
  readingWidth_->setObjectName(QStringLiteral("readingWidthChoice"));
  readingWidth_->setAccessibleName(ui::tr("阅读宽度"));
  connect(readingWidth_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.readingWidth = static_cast<app_settings::ReadingWidth>(index);
    publish();
  });
  layout->addWidget(row(body, ui::tr("阅读宽度"), readingWidth_));
  layout->addSpacing(16);
  networkImages_ = new ToggleSwitch(body);
  networkImages_->setObjectName(QStringLiteral("networkImagesToggle"));
  networkImages_->setAccessibleName(ui::tr("显示网络图片"));
  connect(networkImages_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.showNetworkImages = on;
    publish();
  });
  layout->addWidget(row(body, ui::tr("显示网络图片"), networkImages_));
  layout->addWidget(hint(body, ui::tr("从网络下载文档里的在线图片（如徽章）。关闭时不发出任何请求。")));

  // ---- Interface: top bar and language.
  body = buildPage(Interface, &layout);
  autoHide_ = new ToggleSwitch(body);
  autoHide_->setObjectName(QStringLiteral("autoHideToggle"));
  autoHide_->setAccessibleName(ui::tr("阅读时自动隐藏顶部栏"));
  connect(autoHide_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.autoHideToolbar = on;
    publish();
  });
  layout->addWidget(row(body, ui::tr("阅读时自动隐藏顶部栏"), autoHide_));
  layout->addWidget(hint(body, ui::tr("向下滚动时隐藏；向上滚动、指针移到顶部或按 Alt 时显示。")));
  layout->addSpacing(16);
  language_ = new SegmentedControl({ui::tr("跟随系统"), kChineseName, kEnglishName}, body);
  language_->setObjectName(QStringLiteral("languageChoice"));
  language_->setAccessibleName(ui::tr("界面语言"));
  connect(language_, &SegmentedControl::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.language = static_cast<app_settings::LanguageChoice>(index);
    refreshLanguageHint();
    publish();
  });
  layout->addWidget(row(body, ui::tr("界面语言"), language_));
  languageHint_ = hint(body, ui::tr("重新启动 Vellora 后生效。"));
  languageHint_->setObjectName(QStringLiteral("languageHint"));
  layout->addWidget(languageHint_);
  layout->addSpacing(16);
  restoreLastFile_ = new ToggleSwitch(body);
  restoreLastFile_->setObjectName(QStringLiteral("restoreLastFileToggle"));
  restoreLastFile_->setAccessibleName(ui::tr("启动时打开上次的文件"));
  connect(restoreLastFile_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.restoreLastFile = on;
    publish();
  });
  layout->addWidget(row(body, ui::tr("启动时打开上次的文件"), restoreLastFile_));

  // ---- Updates.
  body = buildPage(Updates, &layout);
  auto* checkRow = new QWidget(body);
  auto* checkLayout = new QHBoxLayout(checkRow);
  checkLayout->setContentsMargins(0, 8, 0, 4);
  checkLayout->setSpacing(8);
  checkButton_ = new QPushButton(ui::tr("检查更新"), checkRow);
  checkButton_->setObjectName(QStringLiteral("checkUpdatesButton"));
  checkButton_->setFixedHeight(32);
  checkButton_->setCursor(Qt::PointingHandCursor);
  connect(checkButton_, &QPushButton::clicked, this, &SettingsPage::checkForUpdatesRequested);
  checkLayout->addWidget(checkButton_);
  releaseButton_ = new QPushButton(ui::tr("查看新版本"), checkRow);
  releaseButton_->setObjectName(QStringLiteral("openReleaseButton"));
  releaseButton_->setProperty("primary", true);
  releaseButton_->setFixedHeight(32);
  releaseButton_->setCursor(Qt::PointingHandCursor);
  releaseButton_->hide();
  connect(releaseButton_, &QPushButton::clicked, this, [this] {
    if (installable_ || updateState_ == UpdateState::ReadyToInstall) emit updateActionRequested();
    else if (releasePage_.isValid()) QDesktopServices::openUrl(releasePage_);
  });
  checkLayout->addWidget(releaseButton_);
  checkLayout->addStretch(1);
  layout->addWidget(checkRow);
  updateStatus_ = new QLabel(body);
  updateStatus_->setObjectName(QStringLiteral("updateStatus"));
  updateStatus_->setTextFormat(Qt::PlainText);
  updateStatus_->setWordWrap(true);
  updateStatus_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  updateStatus_->setContentsMargins(0, 4, 0, 0);
  updateStatus_->hide();
  layout->addWidget(updateStatus_);
  layout->addSpacing(16);
  startupCheck_ = new ToggleSwitch(body);
  startupCheck_->setObjectName(QStringLiteral("startupCheckToggle"));
  startupCheck_->setAccessibleName(ui::tr("启动时自动检查更新"));
  connect(startupCheck_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.checkUpdatesAtStartup = on;
    publish();
  });
  layout->addWidget(row(body, ui::tr("启动时自动检查更新"), startupCheck_));
  layout->addWidget(hint(body, ui::tr("只在有新版本时提示，不会自动下载或安装。")));

  // ---- About.
  body = buildPage(About, &layout);
  const QString version = QCoreApplication::applicationVersion();
  auto* versionLabel = new QLabel(
      QStringLiteral("Vellora %1 \u00b7 %2")
          .arg(version.isEmpty() ? QStringLiteral("-") : version,
               app_settings::isPortable() ? ui::tr("便携版") : ui::tr("安装版")),
      body);
  versionLabel->setObjectName(QStringLiteral("versionLabel"));
  versionLabel->setTextFormat(Qt::PlainText);
  versionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  versionLabel->setWordWrap(true);
  versionLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  versionLabel->setContentsMargins(0, 8, 0, 4);
  layout->addWidget(versionLabel);
  auto* storageTitle = hint(body, ui::tr("设置保存位置"));
  storageTitle->setContentsMargins(0, 12, 0, 2);
  layout->addWidget(storageTitle);
  auto* storage = new QLabel(app_settings::storageLocation(), body);
  storage->setObjectName(QStringLiteral("storageLocation"));
  storage->setTextFormat(Qt::PlainText);
  storage->setWordWrap(true);
  storage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  storage->setTextInteractionFlags(Qt::TextSelectableByMouse);
  storage->setAccessibleName(ui::tr("设置保存位置"));
  layout->addWidget(storage);
  auto* links = new QWidget(body);
  auto* linksLayout = new QHBoxLayout(links);
  linksLayout->setContentsMargins(0, 12, 0, 0);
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
    // As wide as the label, so the first one lines up with the text above.
    link->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    link->setFixedWidth(QFontMetrics(theme::uiFont(13)).horizontalAdvance(target.first) + 14);
    linksLayout->addWidget(link);
  }
  linksLayout->addStretch(1);
  layout->addWidget(links);

  setPreferences(preferences_);
  applyTheme();
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, &SettingsPage::applyTheme);
  }
  wide_ = width() >= kWideWidth;
  updateLayoutMode(true);
  showCategory(Appearance);
}

QWidget* SettingsPage::buildPage(Category category, QVBoxLayout** layoutOut) {
  auto* scroll = new QScrollArea(pages_);
  scroll->setObjectName(QStringLiteral("settingsScroll"));
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll->setFocusPolicy(Qt::NoFocus);
  scroll->setAccessibleName(categoryName(category));
  auto* holder = new QWidget;
  holder->setObjectName(QStringLiteral("settingsBody"));
  auto* holderLayout = new QVBoxLayout(holder);
  holderLayout->setContentsMargins(32, 0, 32, 24);
  holderLayout->setSpacing(0);
  // One readable column at the left, never wider than 560 px however wide
  // the window; the stretch below keeps short categories at the top.
  auto* body = new QWidget(holder);
  body->setObjectName(QStringLiteral("settingsColumn"));
  body->setMaximumWidth(560);
  auto* layout = new QVBoxLayout(body);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  holderLayout->addWidget(body);
  holderLayout->addStretch(1);
  scroll->setWidget(holder);
  pages_->addWidget(scroll);
  scrolls_.append(scroll);
  bodies_.append(holder);
  *layoutOut = layout;
  return body;
}

QLabel* SettingsPage::hint(QWidget* parent, const QString& text) {
  auto* label = new QLabel(text, parent);
  label->setProperty("hint", true);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  return label;
}

QWidget* SettingsPage::row(QWidget* parent, const QString& text, QWidget* control) {
  return new SettingRow(text, control, parent);
}

void SettingsPage::setPreferences(const app_settings::Preferences& preferences) {
  const bool previous = std::exchange(updating_, true);
  preferences_ = preferences;
  theme_->setCurrent(static_cast<int>(preferences.theme), false);
  textSize_->setCurrent(static_cast<int>(preferences.textSize), false);
  readingWidth_->setCurrent(static_cast<int>(preferences.readingWidth), false);
  restoreLastFile_->setChecked(preferences.restoreLastFile);
  networkImages_->setChecked(preferences.showNetworkImages);
  autoHide_->setChecked(preferences.autoHideToolbar);
  language_->setCurrent(static_cast<int>(preferences.language), false);
  startupCheck_->setChecked(preferences.checkUpdatesAtStartup);
  updating_ = previous;
  refreshLanguageHint();
}

void SettingsPage::publish() { emit preferencesChanged(preferences_); }

void SettingsPage::refreshLanguageHint() {
  // The interface is built in one language at startup; a different choice
  // takes effect the next time Vellora starts.
  const bool restart =
      ui_language::startupChoice(languageTag(preferences_.language)) != ui_language::applied();
  languageHint_->setVisible(restart);
}

void SettingsPage::setUpdateInstallable(bool installable) {
  installable_ = installable;
  if (updateState_ == UpdateState::NewVersion || updateState_ == UpdateState::DownloadFailed)
    releaseButton_->setText(installable ? ui::tr("下载并安装") : ui::tr("查看新版本"));
}

void SettingsPage::setUpdateState(UpdateState state, const QString& detail, const QUrl& page) {
  updateState_ = state;
  if (page.isValid()) releasePage_ = page;
  const bool downloading = state == UpdateState::Downloading;
  checkButton_->setEnabled(state != UpdateState::Checking && !downloading);
  releaseButton_->setVisible(state == UpdateState::NewVersion || downloading ||
                             state == UpdateState::ReadyToInstall || state == UpdateState::DownloadFailed);
  releaseButton_->setEnabled(!downloading);
  releaseButton_->setText(downloading                                 ? ui::tr("正在下载…")
                          : state == UpdateState::ReadyToInstall       ? ui::tr("重新启动并更新")
                          : installable_                               ? ui::tr("下载并安装")
                                                                       : ui::tr("查看新版本"));
  QString text;
  switch (state) {
    case UpdateState::Idle: break;
    case UpdateState::Checking: text = ui::tr("正在检查…"); break;
    case UpdateState::UpToDate: text = ui::tr("已是最新版本。"); break;
    case UpdateState::NewVersion: text = ui::tr("有新版本：%1").arg(detail); break;
    case UpdateState::Failed: text = detail.isEmpty() ? ui::tr("检查更新失败。") : detail; break;
    case UpdateState::Downloading: text = ui::tr("正在下载新版本… %1%").arg(detail); break;
    case UpdateState::ReadyToInstall:
      text = ui::tr("新版本已下载并通过校验，重新启动 Vellora 即可完成更新。");
      break;
    case UpdateState::DownloadFailed: text = detail; break;
  }
  updateStatus_->setText(text);
  updateStatus_->setAccessibleName(text);
  updateStatus_->setVisible(!text.isEmpty());
  updateStatus_->setProperty("error", state == UpdateState::Failed || state == UpdateState::DownloadFailed);
  updateStatus_->style()->unpolish(updateStatus_);
  updateStatus_->style()->polish(updateStatus_);
  if (state == UpdateState::NewVersion && releaseButton_->isVisible())
    releaseButton_->setFocus(Qt::OtherFocusReason);
}

void SettingsPage::applyTheme() {
  const QString border = theme::rgbaCss(theme::border());
  setStyleSheet(
      QStringLiteral(
          "#settingsPage, #settingsContent { background: %1; }"
          "#settingsNav { background: %1; border: 0; }"
          "#settingsNav[wide=\"true\"] { background: %12; border-right: 1px solid %2; }"
          "#settingsBody, #settingsColumn, #settingsPages { background: transparent; }"
          "QListWidget { background: transparent; border: 0; outline: 0; }"
          "QLabel { color: %3; font-size: 14px; background: transparent; }"
          "QLabel#title, QLabel#categoryTitle { color: %3; font-size: 16px; font-weight: 600; }"
          "QLabel[hint=\"true\"], QLabel#storageLocation { color: %4; font-size: 12px; }"
          "QLabel#updateStatus { color: %4; font-size: 13px; }"
          "QLabel#updateStatus[error=\"true\"] { color: %8; }"
          "QPushButton { border: 1px solid %2; border-radius: 8px; height: 32px; padding: 0 12px;"
          "  background: %13; color: %3; font-size: 13px; }"
          "QPushButton:hover { background: %5; }"
          "QPushButton:pressed { background: %9; }"
          "QPushButton:disabled { color: %10; }"
          "QPushButton:focus { outline: 0; }"
          "QPushButton[primary=\"true\"] { background: %3; color: %1; border-color: %3; }"
          "QPushButton[primary=\"true\"]:hover { background: %6; }"
          "QPushButton[link=\"true\"] { border: 0; background: transparent; color: %11;"
          "  padding: 0 6px; font-size: 13px; }"
          "QPushButton[link=\"true\"]:hover { background: %5; }"
          "QPushButton[link=\"true\"]:focus { outline: 0; }")
          .arg(theme::surface().name(), border, theme::text().name(), theme::muted().name(),
               theme::rgbaCss(theme::hover()), theme::primaryHover().name(),
               theme::dangerText().name(),
               theme::rgbaCss(theme::pressed()))
          .arg(theme::disabled().name(), theme::accent().name(), theme::bg().name(),
               theme::raised().name()));
  // The back arrows look and behave like the top bar's icon buttons.
  const QString backCss = chromeToolButtonStyle() + QStringLiteral("QToolButton { padding: 0; }");
  for (QToolButton* button : {backButton_, listBackButton_}) {
    button->setIcon(chromeStrokeIcon(kBackIcon));
    button->setStyleSheet(backCss);
  }
  const QString scrollCss =
      QStringLiteral(
          "QScrollArea { background: transparent; border: 0; }"
          "QScrollArea > QWidget > QWidget { background: transparent; }"
          "QScrollBar:vertical { width: 10px; background: transparent; margin: 0; border: 0; }"
          "QScrollBar::handle:vertical { background: %1; margin: 0 1px 0 5px; border-radius: 2px; min-height: 32px; }"
          "QScrollBar::handle:vertical:hover { background: %2; }"
          "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: 0; background: transparent; }"
          "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; border: 0; }")
          .arg(theme::rgbaCss(theme::scrollbarThumb()), theme::rgbaCss(theme::scrollbarThumbHover()));
  for (QScrollArea* scroll : scrolls_) scroll->setStyleSheet(scrollCss);
  list_->viewport()->update();
  update();
}

// ---------------------------------------------------------------- layout and navigation

void SettingsPage::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateLayoutMode();
}

void SettingsPage::updateLayoutMode(bool force) {
  const bool wide = width() >= kWideWidth;
  if (wide == wide_ && !force) return;
  const bool narrowing = wide_ && !wide;
  QWidget* focused = QApplication::focusWidget();
  const bool focusInContent = focused && contentPane_->isAncestorOf(focused);
  wide_ = wide;
  nav_->setProperty("wide", wide);
  nav_->style()->unpolish(nav_);
  nav_->style()->polish(nav_);
  // Same column, different measures: a sidebar when wide, the whole page when
  // narrow, where rows are taller for easier tapping.
  nav_->setMaximumWidth(wide ? 220 : QWIDGETSIZE_MAX);
  nav_->setMinimumWidth(wide ? 220 : 0);
  list_->setSpacing(wide ? 1 : 2);
  list_->doItemsLayout();
  const int rowHeight = wide ? 36 : 44;
  list_->setFixedHeight(CategoryCount * (rowHeight + 2 * list_->spacing()) + 2);
  for (QWidget* holder : bodies_) {
    holder->layout()->setContentsMargins(wide ? 32 : 20, 0, wide ? 32 : 20, 24);
  }
  contentHeader_->layout()->setContentsMargins(wide ? 32 : 12, 12, 12, 8);
  // Narrowing keeps the category on screen; widening shows the list beside it.
  if (narrowing) narrowShowsCategory_ = true;
  showCategory(current_);
  if (!wide && focused && list_ == focused) listBackButton_->setFocus(Qt::OtherFocusReason);
  else if (focusInContent && focused->isVisible()) focused->setFocus(Qt::OtherFocusReason);
}

void SettingsPage::showCategory(Category category) {
  current_ = category;
  if (list_->currentRow() != category) {
    const QSignalBlocker blocker(list_);
    list_->setCurrentRow(category);
  }
  pages_->setCurrentIndex(category);
  categoryTitle_->setText(categoryName(category));
  const bool showContent = wide_ || narrowShowsCategory_;
  nav_->setVisible(wide_ || !narrowShowsCategory_);
  contentPane_->setVisible(showContent);
  listBackButton_->setVisible(!wide_);
  list_->viewport()->update();
}

void SettingsPage::setCurrentCategory(Category category, bool open) {
  if (!wide_ && open) narrowShowsCategory_ = true;
  showCategory(category);
}

bool SettingsPage::showingCategoryList() const { return !wide_ && !narrowShowsCategory_; }

void SettingsPage::openCategory(Category category, bool focusContentNow) {
  if (!wide_) narrowShowsCategory_ = true;
  showCategory(category);
  if (focusContentNow) focusContent();
  else if (!wide_) listBackButton_->setFocus(Qt::MouseFocusReason);
}

void SettingsPage::showCategoryList() {
  if (wide_ || !narrowShowsCategory_) return;
  narrowShowsCategory_ = false;
  showCategory(current_);
  list_->setFocus(Qt::OtherFocusReason);
}

bool SettingsPage::goBack() {
  if (!wide_ && narrowShowsCategory_) {
    showCategoryList();
    return true;
  }
  return false;
}

void SettingsPage::focusFirst() {
  if (!wide_ && narrowShowsCategory_) {
    focusContent();
    return;
  }
  list_->setFocus(Qt::TabFocusReason);
}

void SettingsPage::focusContent() {
  QWidget* page = pages_->currentWidget();
  for (QWidget* widget : focusChain()) {
    if (page->isAncestorOf(widget)) {
      widget->setFocus(Qt::TabFocusReason);
      scrolls_.at(current_)->ensureWidgetVisible(widget, 0, 12);
      return;
    }
  }
}

bool SettingsPage::eventFilter(QObject* watched, QEvent* event) {
  if (watched == list_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    const bool enter = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter ||
                       key->key() == Qt::Key_Space;
    // Enter (or Right, beside the content) goes into the chosen category.
    if (key->modifiers() == Qt::NoModifier &&
        (enter || (wide_ && key->key() == Qt::Key_Right))) {
      openCategory(static_cast<Category>(qMax(0, list_->currentRow())), true);
      return true;
    }
  }
  if (watched == list_ && (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)) {
    list_->viewport()->update();
  }
  return QWidget::eventFilter(watched, event);
}

QList<QWidget*> SettingsPage::focusChain() const {
  // Tab stops in focus-chain order. A choice is one stop: its checked segment.
  QList<QWidget*> chain;
  for (QWidget* widget = nextInFocusChain(); widget && widget != this;
       widget = widget->nextInFocusChain()) {
    if (!isAncestorOf(widget) || !widget->isVisibleTo(const_cast<SettingsPage*>(this)) ||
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

bool SettingsPage::focusNextPrevChild(bool next) {
  // Tab cycles through the page's own controls, like a dialog, so it never
  // lands in the hidden document behind it.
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
  // Keep the focused control on screen when the category scrolls.
  for (QScrollArea* scroll : scrolls_) {
    if (scroll->widget()->isAncestorOf(widget)) scroll->ensureWidgetVisible(widget, 0, 12);
  }
  return true;
}

// ---------------------------------------------------------------- UpdateNotice

UpdateNotice::UpdateNotice(QWidget* parent, const QString& version, const QUrl& page, bool installable)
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
  open_ = new QPushButton(installable ? ui::tr("立即更新") : ui::tr("查看"), this);
  open_->setObjectName(QStringLiteral("updateNoticeOpen"));
  open_->setFixedHeight(28);
  open_->setCursor(Qt::PointingHandCursor);
  connect(open_, &QPushButton::clicked, this, [this, page, installable] {
    if (installable) emit updateRequested();
    else QDesktopServices::openUrl(page);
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
          "QPushButton:focus { outline: 0; }"
          "QPushButton#updateNoticeOpen { background: %3; color: %1; font-weight: 500; }"
          "QPushButton#updateNoticeOpen:hover { background: %7; }"
          "QPushButton#updateNoticeClose { padding: 0; }")
          .arg(theme::raised().name(), theme::rgbaCss(theme::border()), theme::text().name(),
               theme::muted().name(), theme::rgbaCss(theme::hover()), theme::primaryHover().name()));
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
