#include "settings_page.h"

#include <QApplication>
#include <QCoreApplication>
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
#include <QStyle>
#include <QVBoxLayout>
#include <QAction>
#include <QIcon>
#include <QLineEdit>
#include <QPainterPath>
#include <QCloseEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QTime>
#include <QTimer>
#include <QVariantAnimation>
#include <QResizeEvent>
#include <QTextLayout>
#include <QtMath>

#include <utility>

#include "chrome.h"
#include "hairline.h"
#include "shortcuts.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "whats_new.h"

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

QLabel* plainLabel(const QString& text, QWidget* parent, bool wrap = false) {
  auto* label = new QLabel(text, parent);
  label->setTextFormat(Qt::PlainText);
  if (wrap) {
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  }
  return label;
}

QPushButton* actionButton(const QString& text, QWidget* parent, int height = 32,
                          const char* objectName = nullptr) {
  auto* button = new QPushButton(text, parent);
  if (objectName) button->setObjectName(QString::fromLatin1(objectName));
  button->setFixedHeight(height);
  button->setCursor(Qt::PointingHandCursor);
  return button;
}

QString appVersionText() {
  const QString version = QCoreApplication::applicationVersion();
  return QStringLiteral("Vellora %1").arg(version.isEmpty() ? QStringLiteral("-") : version);
}

QString firstShortcutText(shortcuts::Action action, const QMap<QString, QString>& overrides) {
  const QList<QKeyCombination> list = shortcuts::bindings(action, overrides);
  return list.isEmpty() ? QString() : shortcuts::toText(list.first());
}

int keyCapWidth(const QString& part, const QFontMetrics& metrics) {
  return part == QStringLiteral("/") ? metrics.horizontalAdvance(part) + 4
                                     : qMax(22, metrics.horizontalAdvance(part) + 14);
}

int keyCapsTotalWidth(const QStringList& parts, const QFontMetrics& metrics, int gap = 4) {
  int total = 0;
  for (const QString& part : parts) total += keyCapWidth(part, metrics) + gap;
  return total > 0 ? total - gap : 0;
}

template <typename Layout>
Layout* makeCardRow(QWidget* card, QWidget*& rowOut, int top, int bottom, int spacing = 0) {
  rowOut = new QWidget(card);
  rowOut->setAttribute(Qt::WA_StyledBackground, true);
  rowOut->setProperty("cardRow", true);
  auto* layout = new Layout(rowOut);
  layout->setContentsMargins(16, top, 16, bottom);
  if (spacing > 0) layout->setSpacing(spacing);
  card->layout()->addWidget(rowOut);
  return layout;
}

}  // namespace

// ---------------------------------------------------------------- SettingsButton & ToggleSwitch

SettingsButton::SettingsButton(QWidget* parent) : QAbstractButton(parent) {
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setAttribute(Qt::WA_Hover, true);
  theme::onColorSchemeChanged(this, [this] { update(); });
}

bool SettingsButton::event(QEvent* event) {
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

void SettingsButton::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    click();
    event->accept();
    return;
  }
  QAbstractButton::keyPressEvent(event);
}

ToggleSwitch::ToggleSwitch(QWidget* parent) : SettingsButton(parent) {
  setCheckable(true);
  setFixedSize(sizeHint());
  theme::onWindowActivityChanged(this, [this] { update(); });
  // The knob crosses on a spring with a little life in it; flicked back
  // before it lands, it turns round where it is.
  knobMotion_ = new motion::SpringAnimation(this, motion::kPop);
  knobMotion_->setObjectName(QStringLiteral("toggleKnobMotion"));
  connect(knobMotion_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    knob_ = value.toReal();
    update();
  });
  connect(this, &QAbstractButton::toggled, this, [this](bool on) {
    // Set while hidden (the preferences loading): already in place.
    if (isVisible()) {
      if (knobMotion_->state() != QAbstractAnimation::Running) knobMotion_->setValueNow(knob_);
      knobMotion_->animateTo(on ? 1.0 : 0.0, on ? motion::kPop : motion::kPopExit);
    } else {
      knobMotion_->setValueNow(on ? 1.0 : 0.0);
      knob_ = on ? 1.0 : 0.0;
    }
  });
}

QSize ToggleSwitch::sizeHint() const { return QSize(40, 24); }

void ToggleSwitch::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  if (!isEnabled()) painter.setOpacity(0.4);
  // 36 x 20 track centred in the 40 x 24 box, with a 2px margin.
  const QRectF track(2, 2, 36, 20);
  const bool on = isChecked();
  // Where the knob is: on the way across while it moves, else its side.
  const qreal at = knobMotion_ && knobMotion_->state() == QAbstractAnimation::Running ? knob_ : (on ? 1.0 : 0.0);
  const qreal mix = qBound<qreal>(0, at, 1);
  auto blend = [mix](const QColor& from, const QColor& to) {
    return QColor::fromRgbF(from.redF() + (to.redF() - from.redF()) * mix,
                            from.greenF() + (to.greenF() - from.greenF()) * mix,
                            from.blueF() + (to.blueF() - from.blueF()) * mix,
                            from.alphaF() + (to.alphaF() - from.alphaF()) * mix);
  };
  painter.setPen(Qt::NoPen);
  // Off: a solid mid-grey track (theme::faint(), over 3:1 against the
  // card in both themes, where a faint fill and hairline were about 1.1:1)
  // with the same knob as on, so the switch reads at a glance either way.
  QColor offTrack = theme::faint();
  if (underMouse()) offTrack = theme::isDark() ? offTrack.lighter(115) : offTrack.darker(115);
  painter.setBrush(blend(offTrack, underMouse() ? theme::primaryFillHover() : theme::primaryFill()));
  painter.drawRoundedRect(track, 10, 10);
  const qreal left = track.left() + 2, right = track.right() - 18;
  const QRectF knob(left + (right - left) * at, track.top() + 2, 16, 16);
  painter.setPen(Qt::NoPen);
  painter.setBrush(blend(theme::isDark() ? theme::text() : theme::raised(), theme::surface()));
  painter.drawEllipse(knob);
}

// ---------------------------------------------------------------- SelectBox

// The open menu: a popover layer over the window with a hairline and no
// shadow, one 32 px row per option, the current one checked.
class SelectPopup final : public QWidget {
 public:
  static constexpr int kPad = 4;
  static constexpr int kRow = 32;

  // A child of the window rather than a top-level popup, so its rounded
  // corners need no window compositor and look the same everywhere.
  explicit SelectPopup(SelectBox* owner, bool selectCurrent = false) : QWidget(owner->window()), owner_(owner) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setAttribute(Qt::WA_Hover, true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    qApp->installEventFilter(this);
    setAccessibleName(owner->accessibleName());
    setProperty("velloraMenuRadius", theme::menuRadius());
    hovered_ = selectCurrent ? owner->current() : -1;
    // At least as wide as the button; wider only for an option in medium
    // weight (the checked one) that would not fit.
    const QFontMetrics metrics(theme::uiFont(13, QFont::Medium));
    int width = owner->width();
    for (const QString& label : owner->labels_) width = qMax(width, metrics.horizontalAdvance(label) + 10 + 32 + 2 * kPad);
    menuSize_ = QSize(width, 2 * kPad + kRow * owner->count() + (owner->count() - 1));
    resize(menuSize_);
    // In from the button: down from under it, or up when it opens above.
    connect(&enter_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      shown_ = value.toReal(); update();
    });
  }

  void place() {
    // Right-aligned under the button, 4 px apart; above it when the window
    // has no room below.
    QWidget* host = parentWidget();
    const QPoint topRight = owner_->mapTo(host, QPoint(owner_->width(), 0));
    int x = topRight.x() - menuSize_.width();
    int y = topRight.y() + owner_->height() + 4;
    opensUp_ = y + menuSize_.height() > host->height() - 8 && topRight.y() - 4 - menuSize_.height() >= 8;
    if (opensUp_) y = topRight.y() - 4 - menuSize_.height();
    x = qBound(8, x, qMax(8, host->width() - menuSize_.width() - 8));
    move(x, y);
    raise();
  }

 protected:
  QRect rowRect(int index) const {
    return QRect(kPad, kPad + index * (kRow + 1), menuSize_.width() - 2 * kPad, kRow);
  }
  int rowAt(const QPoint& pos) const {
    if (!owner_) return -1;
    for (int i = 0; i < owner_->count(); ++i)
      if (rowRect(i).contains(pos)) return i;
    return -1;
  }
  void showEvent(QShowEvent* event) override {
    QWidget::showEvent(event);
    shown_ = 1;
    if (surfaceMotionEnabled()) { shown_ = 0; enter_.animate(0.0, 1.0); }
  }
  void paintEvent(QPaintEvent*) override {
    if (!owner_) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setOpacity(qBound<qreal>(0, shown_, 1));
    painter.translate(0, (opensUp_ ? 6 : -6) * (1 - shown_));
    // The popover surface with its hairline, no shadow. Its edges and each
    // row's highlight sit on whole device pixels: a 33px row step is half a
    // device pixel at 150 %, which left every other row's top and bottom
    // edge as a soft half-tone line.
    motion_detail::paintMenuCard(painter, QRectF(0, 0, menuSize_.width(), menuSize_.height()));
    for (int i = 0; i < owner_->count(); ++i) {
      const QRect row = rowRect(i);
      if (i == hovered_) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(theme::hover());
        painter.drawRoundedRect(theme::snapToDevice(painter, QRectF(row)), theme::radiusRow(), theme::radiusRow());
      }
      const bool current = i == owner_->current();
      painter.setPen(theme::text());
      painter.setFont(theme::uiFont(13, current ? QFont::Medium : QFont::Normal));
      painter.drawText(row.adjusted(10, 0, -32, 0), Qt::AlignVCenter | Qt::AlignLeft, owner_->label(i));
      if (current) {
        QPainterPath check;
        const QPointF c(row.right() - 15.5, row.center().y() + 0.5);
        check.moveTo(c + QPointF(-4.5, 0));
        check.lineTo(c + QPointF(-1.5, 3));
        check.lineTo(c + QPointF(4.5, -3.5));
        painter.setPen(QPen(theme::text(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(check);
      }
    }
  }
  void mouseMoveEvent(QMouseEvent* event) override {
    const int row = rowAt(event->position().toPoint());
    if (row >= 0) {
      hoveredByMouse_ = true;
      if (row != hovered_) { hovered_ = row; update(); }
    } else if (hoveredByMouse_ && hovered_ >= 0) {
      hovered_ = -1;
      hoveredByMouse_ = false;
      update();
    }
  }
  void leaveEvent(QEvent* event) override {
    if (hoveredByMouse_ && hovered_ >= 0) {
      hovered_ = -1;
      hoveredByMouse_ = false;
      update();
    }
    QWidget::leaveEvent(event);
  }
  // Keep the press: an ignored press goes on to the window, where the
  // outside-click filter below would close the menu before the release
  // picks the option.
  void mousePressEvent(QMouseEvent* event) override {
    pressedRow_ = event->button() == Qt::LeftButton ? rowAt(event->position().toPoint()) : -1;
    event->accept();
  }
  void mouseReleaseEvent(QMouseEvent* event) override {
    const int pressed = std::exchange(pressedRow_, -1);
    if (event->button() != Qt::LeftButton || pressed < 0) return;
    const int row = rowAt(event->position().toPoint());
    if (row == pressed) choose(row);
  }
  void keyPressEvent(QKeyEvent* event) override {
    if (!owner_) { close(); return; }
    const int last = owner_->count() - 1;
    switch (event->key()) {
      case Qt::Key_Down:
        hoveredByMouse_ = false;
        hovered_ = (hovered_ < 0 || hovered_ >= last) ? 0 : hovered_ + 1;
        update();
        break;
      case Qt::Key_Up:
        hoveredByMouse_ = false;
        hovered_ = hovered_ <= 0 ? last : hovered_ - 1;
        update();
        break;
      case Qt::Key_Home: hoveredByMouse_ = false; hovered_ = 0; update(); break;
      case Qt::Key_End: hoveredByMouse_ = false; hovered_ = last; update(); break;
      case Qt::Key_Return: case Qt::Key_Enter: case Qt::Key_Space:
        if (hovered_ >= 0) choose(hovered_);
        break;
      case Qt::Key_Escape: case Qt::Key_Tab: case Qt::Key_Backtab: close(); break;
      default: QWidget::keyPressEvent(event); return;
    }
    event->accept();
  }
  void closeEvent(QCloseEvent* event) override {
    qApp->removeEventFilter(this);
    // Back the way it came: up into the button, or down when it opened above.
    if (isVisible() && shown_ >= 1) leaveSurface(this, QPointF(0, opensUp_ ? 6 : -6), theme::Elevation::None);
    if (owner_) {
      owner_->popupClosed();
      if (hasFocus() || !QApplication::focusWidget()) owner_->setFocus(Qt::PopupFocusReason);
    }
    QWidget::closeEvent(event);
  }
  void focusOutEvent(QFocusEvent* event) override {
    QWidget::focusOutEvent(event);
    if (event->reason() != Qt::PopupFocusReason && isVisible()) close();
  }
  bool eventFilter(QObject* watched, QEvent* event) override {
    // A press or wheel anywhere outside closes the menu, like a popup; a
    // press on the button itself only closes it (no reopen).
    switch (event->type()) {
      case QEvent::MouseButtonPress:
      case QEvent::MouseButtonDblClick:
      case QEvent::Wheel: {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (!widget || widget == this || isAncestorOf(widget)) break;
        const bool onOwner = owner_ && (widget == owner_ || owner_->isAncestorOf(widget));
        close();
        if (onOwner && event->type() != QEvent::Wheel) return true;
        break;
      }
      case QEvent::Resize:
      case QEvent::WindowDeactivate:
        if (watched == parentWidget()) close();
        break;
      default: break;
    }
    return QWidget::eventFilter(watched, event);
  }

 public:
  // The button is going away: close without calling back into it.
  void detach() {
    owner_ = nullptr;
    close();
  }

 private:
  void choose(int index) {
    QPointer<SelectBox> owner = owner_;
    close();
    if (owner) owner->setCurrent(index);
  }
  QPointer<SelectBox> owner_;
  QSize menuSize_;
  int hovered_ = -1;
  bool hoveredByMouse_ = false;
  int pressedRow_ = -1;
  bool opensUp_ = false;
  motion::SpringAnimation enter_{this, motion::kMorph};
  qreal shown_ = 1;
};

SelectBox::SelectBox(const QStringList& labels, QWidget* parent)
    : SettingsButton(parent), labels_(labels.isEmpty() ? QStringList{QString()} : labels) {
  setFixedSize(sizeHint());
  setText(labels_.value(current_));
  setAccessibleDescription(text());
  connect(this, &QAbstractButton::clicked, this, [this] {
    if (isOpen()) popup_->close();
    else openPopup();
  });
}

QSize SelectBox::sizeHint() const {
  // Wide enough for the longest option, but every select at least kWidth.
  const QFontMetrics metrics(theme::uiFont(13));
  int width = kWidth;
  for (const QString& label : labels_) width = qMax(width, metrics.horizontalAdvance(label) + 12 + 32);
  return QSize(width, 32);
}

void SelectBox::setCurrent(int index, bool) {
  index = qBound(0, index, int(labels_.size()) - 1);
  if (index == current_) return;
  current_ = index;
  setText(labels_.value(index));
  setAccessibleDescription(text());
  update();
  if (popup_) popup_->update();
  emit currentChanged(index);
}

SelectBox::~SelectBox() {
  // The menu lives on the window, not on this button: take it down with it.
  if (popup_) popup_->detach();
}

void SelectBox::hideEvent(QHideEvent* event) {
  // Hidden with the page (closing settings, switching category): no menu
  // left floating over the document.
  if (popup_) popup_->close();
  QAbstractButton::hideEvent(event);
}

bool SelectBox::isOpen() const { return popup_ && popup_->isVisible(); }

QWidget* SelectBox::popup() const { return isOpen() ? popup_ : nullptr; }

void SelectBox::openPopup(bool selectCurrent) {
  if (isOpen() || !isEnabled()) return;
  popup_ = new SelectPopup(this, selectCurrent);
  popup_->place();
  popup_->show();
  popup_->setFocus(Qt::PopupFocusReason);
  update();
}

void SelectBox::popupClosed() {
  popup_ = nullptr;
  update();
}

void SelectBox::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  if (!isEnabled()) painter.setOpacity(0.4);
  // Same surface as the page's secondary buttons: a borderless fill. Keyboard
  // focus shows as the hover fill, never as a ring or border.
  const QRectF box = QRectF(rect());
  painter.setPen(Qt::NoPen);
  painter.setBrush(underMouse() || hasFocus() || isOpen() || isDown() ? theme::secondaryFillHover()
                                                                     : theme::secondaryFill());
  painter.drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
  painter.setPen(theme::text());
  painter.setFont(theme::uiFont(13));
  const QRect textRect = rect().adjusted(12, 0, -32, 0);
  painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                   painter.fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width()));
  // Chevron, 1.5 px stroke, pointing up while the menu is open.
  const QPointF c(width() - 16, height() / 2.0);
  const qreal dy = isOpen() ? -1.5 : 1.5;
  QPainterPath chevron;
  chevron.moveTo(c + QPointF(-4, -dy));
  chevron.lineTo(c + QPointF(0, dy));
  chevron.lineTo(c + QPointF(4, -dy));
  painter.setPen(QPen(theme::faint(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);
  painter.drawPath(chevron);
}

void SelectBox::keyPressEvent(QKeyEvent* event) {
  switch (event->key()) {
    case Qt::Key_Return: case Qt::Key_Enter: case Qt::Key_Space:
    case Qt::Key_Down: case Qt::Key_Up:
      openPopup(true);
      event->accept();
      return;
    default: break;
  }
  SettingsButton::keyPressEvent(event);
}

// ---------------------------------------------------------------- page parts

namespace {

const QString kBackIcon = QStringLiteral("<path d='M16 10H4m5-5-5 5 5 5'/>");
const QString kResetIcon = QStringLiteral("<path d='M4 10a6 6 0 1 0 1.8-4.3M4 3.5V7h3.5'/>");
const QString kSearchIcon = QString::fromLatin1(chrome_icons::kSearch);
const QString kChevronIcon = QStringLiteral("<path d='M8 6l4 4-4 4'/>");

struct CategoryMeta {
  QString name;
  QString lede;
  QString icon;
};

// Category name, lede, and 20-unit / 1.5 px stroke icon body (%1 is the fill colour).
CategoryMeta categoryMeta(SettingsPage::Category category) {
  switch (category) {
    case SettingsPage::Appearance:
      return {ui::tr("外观"), QString(),
              QStringLiteral("<circle cx='10' cy='10' r='6.5'/><path d='M10 3.5a6.5 6.5 0 0 0 0 13Z' fill='%1'/>")};
    case SettingsPage::Editing:
      return {ui::tr("编辑"), QString(),
              QStringLiteral("<path d='M12.5 4.5 15.5 7.5 7.5 15.5H4.5v-3Z'/><path d='m11 6 3 3'/>")};
    case SettingsPage::Interface:
      return {ui::tr("界面"), QString(),
              QStringLiteral("<rect x='3' y='4' width='14' height='12' rx='2'/><path d='M3 8h14M7.5 8v8'/>")};
    case SettingsPage::Shortcuts:
      return {ui::tr("快捷键"), ui::tr("点击修改，Esc 取消，Backspace 清除"),
              QStringLiteral("<rect x='2.5' y='5.5' width='15' height='9' rx='1.5'/>"
                             "<path d='M5.5 8.5h1M9.5 8.5h1M13.5 8.5h1M7 11.5h6'/>")};
    case SettingsPage::Updates:
      return {ui::tr("更新"), QString(),
              QStringLiteral("<path d='M16 10a6 6 0 1 1-1.8-4.3M16 3.5V7h-3.5'/>")};
    case SettingsPage::About:
      return {ui::tr("关于"), QString(),
              QStringLiteral("<circle cx='10' cy='10' r='6.5'/><path d='M10 9v4.5M10 6.6v.1'/>")};
    case SettingsPage::CategoryCount: break;
  }
  return {};
}

// A row on a card: title and an optional description on the left, the
// control on the right. When the card is too narrow for both, the control
// moves below the text instead of squeezing it into a sliver.
class SettingRow final : public QWidget {
 public:
  SettingRow(const QString& text, const QString& description, QWidget* control, QWidget* parent,
             bool indented)
      : QWidget(parent), control_(control) {
    setAttribute(Qt::WA_StyledBackground, true);
    setProperty("cardRow", true);
    layout_ = new QBoxLayout(QBoxLayout::LeftToRight, this);
    layout_->setContentsMargins(indented ? 32 : 16, theme::kSpaceMd, 16, theme::kSpaceMd);
    layout_->setSpacing(kHorizontalSpacing);
    auto* textBox = new QWidget(this);
    auto* textLayout = zeroLayout<QVBoxLayout>(textBox, 2);
    label_ = plainLabel(text, textBox, true);
    label_->setProperty(indented ? "rowLabelMuted" : "rowLabel", true);
    if (control) label_->setBuddy(control);
    textLayout->addWidget(label_);
    description_ = plainLabel(description, textBox, true);
    description_->setProperty("hint", true);
    description_->setVisible(!description.isEmpty());
    textLayout->addWidget(description_);
    textBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    textBox_ = textBox;
    layout_->addWidget(textBox, 1);
    if (control) {
      control->setParent(this);
      layout_->addWidget(control, 0, Qt::AlignRight | Qt::AlignVCenter);
    }
    refit();
  }
  QLabel* description() const { return description_; }
  // Stacked, the wrapped text needs its full height above the control.
  void refit() {
    const bool stacked = layout_->direction() == QBoxLayout::TopToBottom;
    // isHidden() also works while the whole page is hidden. Count the
    // divider's 1px border inside the compact row's top inset.
    const bool compact = !stacked && description_->isHidden();
    const int inset = compact ? theme::kSpaceSm : theme::kSpaceMd;
    const int top = inset - (compact && property("divided").toBool() ? 1 : 0);
    const QMargins margins = layout_->contentsMargins();
    layout_->setContentsMargins(margins.left(), top, margins.right(), inset);
    setMinimumHeight(compact ? theme::controlHeight() + 2 * inset : 0);
    const int contentWidth = width() - margins.left() - margins.right();
    const int height = stacked && contentWidth > 0 ? textBox_->layout()->totalHeightForWidth(contentWidth) : 0;
    if (textBox_->minimumHeight() != height) {
      textBox_->setMinimumHeight(height);
      layout_->invalidate();
      updateGeometry();
    }
  }

 protected:
  void showEvent(QShowEvent* event) override {
    QWidget::showEvent(event);
    refit();
  }
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    if (!control_) {
      refit();
      return;
    }
    const QMargins margins = layout_->contentsMargins();
    const int controlWidth = qMax(control_->sizeHint().width(), control_->minimumWidth());
    // The text keeps at least 160 px (about eight Chinese characters). Measure
    // against the horizontal spacing so toggling stacked mode never oscillates.
    const bool stacked = width() < controlWidth + kHorizontalSpacing + 160 + margins.left() + margins.right();
    const auto direction = stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (layout_->direction() != direction) {
      layout_->setDirection(direction);
      layout_->setSpacing(stacked ? kStackedSpacing : kHorizontalSpacing);
      layout_->setAlignment(control_, stacked ? (Qt::AlignLeft | Qt::AlignVCenter)
                                              : (Qt::AlignRight | Qt::AlignVCenter));
      // The row is now taller (or shorter): the card lays out again.
      layout_->invalidate();
      updateGeometry();
    }
    refit();
  }

 private:
  static constexpr int kHorizontalSpacing = 16;
  static constexpr int kStackedSpacing = 8;
  QBoxLayout* layout_ = nullptr;
  QLabel* label_ = nullptr;
  QLabel* description_ = nullptr;
  QWidget* textBox_ = nullptr;
  QWidget* control_ = nullptr;
};

void refitSettingRow(QLabel* description) {
  if (!description) return;
  for (QWidget* widget = description->parentWidget(); widget; widget = widget->parentWidget()) {
    if (auto* row = dynamic_cast<SettingRow*>(widget)) {
      row->refit();
      return;
    }
  }
}

// Rows on a card are separated by hairlines: every row but the first visible
// one draws its top border. The first and last rows also learn their edge, so
// a hover fill follows the card's rounded corners instead of poking past them.
void updateRowDividers(QWidget* card) {
  QList<QWidget*> rows;
  for (QObject* child : card->children()) {
    auto* widget = qobject_cast<QWidget*>(child);
    if (!widget || !widget->property("cardRow").toBool()) continue;
    if (widget->isHidden()) continue;
    rows << widget;
  }
  for (int i = 0; i < rows.size(); ++i) {
    QWidget* widget = rows.at(i);
    const bool divided = i > 0;
    const QString edge = rows.size() == 1 ? QStringLiteral("only")
                         : i == 0         ? QStringLiteral("first")
                         : i == rows.size() - 1 ? QStringLiteral("last")
                                                : QString();
    if (widget->property("divided").toBool() != divided || widget->property("edge").toString() != edge) {
      widget->setProperty("divided", divided);
      widget->setProperty("edge", edge);
      repolish(widget);
    }
    hairline::set(widget, divided ? theme::HairlineTop : 0);
    if (auto* row = dynamic_cast<SettingRow*>(widget)) row->refit();
  }
}

// Category rows, painted with the design tokens: the chosen category is
// highlighted beside its content (wide); a chevron says "opens" (narrow).
class CategoryDelegate final : public QStyledItemDelegate {
 public:
  CategoryDelegate(SettingsPage* page, QListWidget* list)
      : QStyledItemDelegate(list), page_(page), list_(list) {}

  QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
    return QSize(120, page_->isWide() ? 34 : 44);
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    // Edges on whole device pixels, crisp at 150 % too.
    const QRectF box = theme::snapToDevice(*painter, QRectF(option.rect));
    const bool wide = page_->isWide();
    const bool chosen = wide && index.row() == list_->currentRow();
    const bool hovered = option.state & QStyle::State_MouseOver;
    if (chosen || hovered) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(chosen ? theme::pressed() : theme::hover());
      painter->drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
    }
    const QColor iconColour = chosen ? theme::text() : theme::muted();
    const QString body =
        categoryMeta(static_cast<SettingsPage::Category>(index.row())).icon.replace(QStringLiteral("%1"), iconColour.name());
    chromeStrokeIcon(body, iconColour).paint(
        painter, QRect(option.rect.left() + 12, option.rect.center().y() - 7, 16, 16));
    const QRect text = option.rect.adjusted(36, 0, wide ? -12 : -36, 0);
    painter->setFont(theme::uiFont(14, chosen ? QFont::Medium : QFont::Normal));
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

// Key caps for a combination: "Ctrl+Shift+E" as three small keys.
void paintKeyCaps(QPainter* painter, const QRect& area, const QStringList& parts, bool alignRight,
                  const QColor& text, const QColor& border, const QColor& fill) {
  const QFont font = theme::uiFont(12, QFont::Medium);
  painter->setFont(font);
  const QFontMetrics metrics(font);
  constexpr int kGap = 4;
  constexpr int kHeight = 22;
  const int total = keyCapsTotalWidth(parts, metrics, kGap);
  int x = alignRight ? area.right() - total + 1 : area.left();
  const int y = area.center().y() - kHeight / 2 + 1;
  for (const QString& part : parts) {
    const int w = keyCapWidth(part, metrics);
    if (part == QStringLiteral("/")) {
      painter->setPen(theme::faintText());
      painter->drawText(QRect(x, y, w, kHeight), Qt::AlignCenter, part);
    } else {
      painter->setPen(Qt::NoPen);
      painter->setBrush(fill);
      // Fill and hairline share one rectangle on whole device pixels, so
      // each side is one crisp device pixel at 150 % too.
      const QRectF cap = theme::snapToDevice(*painter, QRectF(x, y, w, kHeight));
      painter->drawRoundedRect(cap, 5, 5);
      theme::paintHairline(*painter, cap, theme::HairlineAll, 5, border);
      painter->setPen(text);
      painter->drawText(QRect(x, y, w, kHeight), Qt::AlignCenter, part);
    }
    x += w + kGap;
  }
}

QStringList keyParts(const QString& combination) {
  if (combination.isEmpty()) return {};
  // "Ctrl++" names the plus key itself.
  QStringList parts = combination.split(QLatin1Char('+'));
  QStringList out;
  for (int i = 0; i < parts.size(); ++i) {
    if (parts[i].isEmpty() && i + 1 < parts.size() && parts[i + 1].isEmpty()) {
      out.append(QStringLiteral("+"));
      ++i;
    } else if (!parts[i].isEmpty()) {
      out.append(parts[i]);
    }
  }
  return out;
}

// The fixed keys' caps: "Ctrl+C / X / V" as Ctrl, C, /, X, /, V.
QStringList fixedParts(const QString& keys) {
  QStringList out;
  const QStringList alternatives = keys.split(QStringLiteral(" / "));
  for (int i = 0; i < alternatives.size(); ++i) {
    if (i > 0) out.append(QStringLiteral("/"));
    out.append(keyParts(alternatives[i]));
  }
  return out;
}

class FixedKeyCaps final : public QWidget {
 public:
  FixedKeyCaps(const QString& keys, QWidget* parent) : QWidget(parent), parts_(fixedParts(keys)) {
    setFixedHeight(30);
  }
  QSize sizeHint() const override {
    const QFontMetrics metrics(theme::uiFont(12, QFont::Medium));
    return QSize(keyCapsTotalWidth(parts_, metrics) + (parts_.isEmpty() ? 0 : 4), 30);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintKeyCaps(&painter, rect(), parts_, true, theme::faintText(), theme::border(), theme::surface());
  }

 private:
  QStringList parts_;
};

}  // namespace

// ---------------------------------------------------------------- ThemeTile

// One of the three theme choices, drawn as a small window in that theme.
class ThemeTile final : public SettingsButton {
 public:
  ThemeTile(const QString& text, int kind, QWidget* parent) : SettingsButton(parent), kind_(kind) {
    setText(text);
    setAccessibleName(text);
    setCheckable(true);
    setAutoExclusive(true);
    setMinimumSize(96, 104);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }
  QSize sizeHint() const override { return QSize(176, 104); }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // The thumbnail keeps its 3 px inset; no focus outline is drawn round it.
    const QRectF thumb(3, 3, width() - 6, 74);
    // Miniatures of the light and dark canvas with secondary text and lines.
    const QColor lightBg("#fcfcfb"), lightLine("#d9d9d5"), lightStrong("#52514e");
    const QColor darkBg("#151515"), darkLine("#383835"), darkStrong("#c3c2b7");
    QPainterPath clip;
    clip.addRoundedRect(thumb, 8, 8);
    painter.save();
    painter.setClipPath(clip);
    auto drawMini = [&](const QRectF& area, bool dark) {
      painter.fillRect(area, dark ? darkBg : lightBg);
      const QColor line = dark ? darkLine : lightLine;
      const qreal left = area.left() + 12;
      const qreal span = area.width() - 24;
      painter.setPen(Qt::NoPen);
      painter.setBrush(dark ? darkStrong : lightStrong);
      painter.drawRoundedRect(QRectF(left, area.top() + 12, span * 0.45, 4), 2, 2);
      painter.setBrush(line);
      painter.drawRoundedRect(QRectF(left, area.top() + 22, span, 4), 2, 2);
      painter.drawRoundedRect(QRectF(left, area.top() + 32, span * 0.8, 4), 2, 2);
      painter.drawRoundedRect(QRectF(left, area.top() + 42, span * 0.6, 4), 2, 2);
    };
    if (kind_ == 0) {
      drawMini(QRectF(thumb.left(), thumb.top(), thumb.width() / 2, thumb.height()), false);
      drawMini(QRectF(thumb.center().x(), thumb.top(), thumb.width() / 2, thumb.height()), true);
    } else {
      drawMini(thumb, kind_ == 2);
    }
    painter.restore();
    // The chosen theme: a 2 px near-black edge (a selection mark, not focus);
    // the others a hairline. Keyboard focus draws nothing extra.
    if (isChecked()) {
      painter.setPen(QPen(theme::text(), 2));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(thumb.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
    } else {
      theme::paintHairline(painter, thumb, theme::HairlineAll, 8, underMouse() ? theme::borderStrong() : theme::border());
    }
    painter.setPen(isChecked() ? theme::text() : theme::muted());
    painter.setFont(theme::uiFont(13, isChecked() ? QFont::Medium : QFont::Normal));
    painter.drawText(QRect(0, 82, width(), 20), Qt::AlignCenter, text());
  }
  void keyPressEvent(QKeyEvent* event) override {
    // Left/Right pick the neighbouring theme, like a segmented choice.
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
      QList<QAbstractButton*> tiles;
      for (QAbstractButton* button : parentWidget()->findChildren<QAbstractButton*>(Qt::FindDirectChildrenOnly))
        if (dynamic_cast<ThemeTile*>(button)) tiles.append(button);
      const int next = tiles.indexOf(this) + (event->key() == Qt::Key_Right ? 1 : -1);
      if (next >= 0 && next < tiles.size()) {
        tiles[next]->setFocus(Qt::TabFocusReason);
        tiles[next]->click();
      }
      return;
    }
    SettingsButton::keyPressEvent(event);
  }

 private:
  int kind_;
};

// ---------------------------------------------------------------- ShortcutRow

// The key caps of one action. Clicking starts recording: the next key press
// becomes the new shortcut, Esc cancels and Backspace clears.
class KeyCapsButton final : public SettingsButton {
 public:
  explicit KeyCapsButton(QWidget* parent) : SettingsButton(parent) {
    setFixedHeight(30);
  }
  ~KeyCapsButton() override {
    if (recording_) {
      recording_ = false;
      shortcuts::recording() = false;
      releaseKeyboard();
    }
  }
  void setCombination(const QString& combination, bool changed) {
    combination_ = combination;
    changed_ = changed;
    setAccessibleDescription(combination.isEmpty() ? ui::tr("未设置") : combination);
    updateGeometry();
    update();
  }
  void setRecording(bool recording) {
    recording_ = recording;
    shortcuts::recording() = recording;
    if (recording) {
      setFocus(Qt::OtherFocusReason);
      grabKeyboard();
    } else {
      releaseKeyboard();
    }
    updateGeometry();
    update();
  }
  bool recording() const { return recording_; }
  std::function<void(QKeyEvent*)> onKey;

  QSize sizeHint() const override {
    const QFontMetrics metrics(theme::uiFont(12, QFont::Medium));
    if (recording_ || combination_.isEmpty()) {
      return QSize(metrics.horizontalAdvance(recording_ ? ui::tr("按下新快捷键…") : ui::tr("未设置")) + 24, 30);
    }
    return QSize(keyCapsTotalWidth(keyParts(combination_), metrics) + 12, 30);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    if (recording_) {
      painter.setPen(QPen(theme::text(), 1));
      painter.setBrush(theme::raised());
      painter.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
      painter.setPen(theme::muted());
      painter.setFont(theme::uiFont(12));
      painter.drawText(rect(), Qt::AlignCenter, ui::tr("按下新快捷键…"));
      return;
    }
    if (underMouse() || hasFocus()) {
      painter.setPen(Qt::NoPen);
      painter.setBrush(theme::hover());
      painter.drawRoundedRect(box, 8, 8);
    }
    if (combination_.isEmpty()) {
      painter.setPen(theme::faintText());
      painter.setFont(theme::uiFont(12));
      painter.drawText(rect(), Qt::AlignCenter, ui::tr("未设置"));
      return;
    }
    paintKeyCaps(&painter, rect().adjusted(6, 0, -6, 0), keyParts(combination_), true,
                 changed_ ? theme::text() : theme::muted(), theme::borderStrong(), theme::raised());
  }
  void keyPressEvent(QKeyEvent* event) override {
    if (recording_ && onKey) {
      onKey(event);
      event->accept();
      return;
    }
    SettingsButton::keyPressEvent(event);
  }
  void focusOutEvent(QFocusEvent* event) override {
    SettingsButton::focusOutEvent(event);
    if (recording_ && onKey && event->reason() != Qt::PopupFocusReason) {
      QKeyEvent cancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
      onKey(&cancel);
    }
  }
  void hideEvent(QHideEvent* event) override {
    if (recording_) setRecording(false);
    SettingsButton::hideEvent(event);
  }

 private:
  QString combination_;
  bool changed_ = false;
  bool recording_ = false;
};

class ShortcutRow final : public QWidget {
 public:
  ShortcutRow(shortcuts::Action action, QWidget* parent) : QWidget(parent), action_(action) {
    setAttribute(Qt::WA_StyledBackground, true);
    setCursor(Qt::PointingHandCursor);
    setProperty("cardRow", true);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 8, 10, 8);
    outer->setSpacing(6);
    auto* line = new QHBoxLayout;
    line->setSpacing(8);
    name_ = plainLabel(shortcuts::name(action), this);
    name_->setProperty("rowLabel", true);
    name_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    line->addWidget(name_);
    tag_ = plainLabel(QString(), this);
    tag_->setObjectName(QStringLiteral("shortcutTag"));
    tag_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    tag_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    tag_->hide();
    line->addWidget(tag_, 0, Qt::AlignVCenter);
    line->addStretch(1);
    keys_ = new KeyCapsButton(this);
    keys_->setAccessibleName(ui::tr("%1 的快捷键").arg(shortcuts::name(action)));
    line->addWidget(keys_);
    // Focus from a click anywhere on the row goes to the keys.
    setFocusPolicy(Qt::ClickFocus);
    setFocusProxy(keys_);
    reset_ = makeIconButton(this, ui::tr("恢复默认"), 28);
    reset_->setFocusPolicy(Qt::StrongFocus);
    line->addWidget(reset_);
    outer->addLayout(line);
    conflict_ = new QWidget(this);
    auto* conflictLayout = new QHBoxLayout(conflict_);
    conflictLayout->setContentsMargins(0, 0, 0, 2);
    conflictLayout->setSpacing(8);
    message_ = plainLabel(QString(), conflict_, true);
    message_->setObjectName(QStringLiteral("shortcutConflict"));
    message_->setCursor(Qt::ArrowCursor);
    conflictLayout->addWidget(message_, 1);
    replace_ = actionButton(ui::tr("改到这里"), conflict_, 26);
    conflictLayout->addWidget(replace_);
    dismiss_ = actionButton(ui::tr("取消"), conflict_, 26);
    dismiss_->setProperty("link", true);
    conflictLayout->addWidget(dismiss_);
    conflict_->hide();
    outer->addWidget(conflict_);
  }
  shortcuts::Action action() const { return action_; }
  QString id() const { return shortcuts::id(action_); }
  KeyCapsButton* keys() const { return keys_; }
  QToolButton* resetButton() const { return reset_; }
  QPushButton* replaceButton() const { return replace_; }
  QPushButton* dismissButton() const { return dismiss_; }

  void display(const QMap<QString, QString>& overrides) {
    QStringList texts;
    for (const QKeyCombination& combination : shortcuts::bindings(action_, overrides))
      texts.append(shortcuts::toText(combination));
    combination_ = texts.value(0);
    const bool changed = overrides.contains(id());
    const QList<QKeyCombination> defaults = shortcuts::defaults(action_);
    keys_->setCombination(combination_, changed);
    keys_->setToolTip(texts.size() > 1 ? texts.join(QStringLiteral("  ")) : QString());
    tag_->setText(ui::tr("默认 %1").arg(defaults.isEmpty() ? ui::tr("无") : shortcuts::toText(defaults.first())));
    tag_->setVisible(changed);
    reset_->setVisible(changed);
  }
  void showConflict(const QString& message, bool replaceable) {
    message_->setText(message);
    replace_->setVisible(replaceable);
    conflict_->show();
  }
  void hideConflict() { conflict_->hide(); }
  bool matchesFilter(const QString& filter) const {
    if (filter.isEmpty()) return true;
    return name_->text().contains(filter, Qt::CaseInsensitive) ||
           combination_.contains(filter, Qt::CaseInsensitive);
  }

 protected:
  // The whole row starts recording, not only the key caps: a click on the
  // name or the empty space between acts like a click on the keys.
  void mousePressEvent(QMouseEvent* event) override {
    // (A hidden conflict line keeps a stale default geometry: test visibility.)
    const bool onConflict = conflict_->isVisible() && conflict_->geometry().contains(event->position().toPoint());
    if (event->button() == Qt::LeftButton && !onConflict) {
      event->accept();
      keys_->setFocus(Qt::MouseFocusReason);
      keys_->click();
      return;
    }
    QWidget::mousePressEvent(event);
  }

 private:
  shortcuts::Action action_;
  QString combination_;
  QLabel* name_ = nullptr;
  QLabel* tag_ = nullptr;
  KeyCapsButton* keys_ = nullptr;
  QToolButton* reset_ = nullptr;
  QWidget* conflict_ = nullptr;
  QLabel* message_ = nullptr;
  QPushButton* replace_ = nullptr;
  QPushButton* dismiss_ = nullptr;
};

// The reading preview. The paragraphs are drawn at the real text size, while
// the reading widths use the canvas as a 1000 px page: 680 / 800 / 1000 become
// 68 / 80 / 100 % of the canvas, so the column visibly widens or narrows.
// Chinese paragraphs start with the document's first-line indent, matching the
// document view. The settings column is too narrow for a 1:1 page, and this
// keeps the text readable while both the text size and the reading width shape
// one view.
class ReadingPreview final : public QWidget {
 public:
  explicit ReadingPreview(const QStringList& paragraphs, QWidget* parent)
      : QWidget(parent), paragraphs_(paragraphs) {
    setObjectName(QStringLiteral("readingPreview"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(ui::tr("预览"));
    setAccessibleDescription(paragraphs_.join(QStringLiteral("\n\n")));
  }
  void setLayoutParameters(int columnWidth, qreal textScale, qreal lineSpacing = 1.0, bool chineseIndent = true) {
    columnWidth_ = columnWidth;
    textScale_ = textScale;
    lineSpacing_ = lineSpacing;
    chineseIndent_ = chineseIndent;
    relayout();
  }
  // The canvas stands for a 1000 px wide page; before first layout, estimate
  // with the standard settings card canvas width to avoid an initial jump.
  qreal pageScale() const { return (width() > 0 ? width() : kEstimatedWidth) / qreal(kWidest); }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    // The text is not scaled with the canvas, so a width change re-wraps it.
    if (event->size().width() != event->oldSize().width())
      relayout();
    else
      updateHeight();
  }
  void paintEvent(QPaintEvent*) override {
    if (width() <= 0) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const qreal scale = pageScale();
    const qreal column = qMax<qreal>(1, columnWidth_ * scale);
    const qreal left = (width() - column) / 2;
    // The window edges, then the text column the document uses. At Wide the
    // column fills the whole preview, so clip it to the rounded corners.
    const qreal radius = theme::radiusControl();
    QPainterPath frame;
    frame.addRoundedRect(QRectF(0, 0, width(), height()), radius, radius);
    painter.setClipPath(frame);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::hover());
    painter.drawRect(rect());
    painter.setBrush(theme::bg());
    painter.drawRect(QRectF(left, 0, column, height()));
    // Keep painted text inside the reading column even at very narrow widths.
    painter.setClipRect(QRectF(left, 0, column, height()), Qt::IntersectClip);
    painter.setPen(theme::text());
    painter.translate(left + textInset() * scale, 0);
    painter.setFont(font());
    for (const Line& line : lines_) painter.drawText(QPointF(line.x, line.baseline), line.text);
  }

 private:
  struct Line {
    QString text;
    qreal x = 0;
    qreal baseline = 0;
  };
  static constexpr int kWidest = 1000;
  static constexpr int kEstimatedWidth = 560;
  static constexpr int kPadding = 8;
  // The setting being previewed, not the scale the document uses right now.
  QFont font() const {
    QFont body = theme::bodyFont(16);
    body.setPixelSize(qRound(16 * textScale_));
    return body;
  }
  qreal lineHeight() const { return 28 * textScale_ * lineSpacing_; }
  // Matches the document's chineseFirstLineIndent: two full-width spaces for
  // Chinese paragraphs, none for English or paragraphs with leading spaces.
  qreal firstLineIndent(const QString& text) const {
    if (!chineseIndent_ || text.isEmpty() || text.front().isSpace()) return 0;
    for (const QChar ch : text)
      if (ch.script() == QChar::Script_Han)
        return QFontMetricsF(font()).horizontalAdvance(QString(2, QChar(0x3000)));
    return 0;
  }
  qreal paragraphGap() const { return 16 * textScale_; }
  // The document keeps this much space on each side of the text column.
  static int textInset() { return theme::documentPaddingInline(); }
  void relayout() {
    lines_.clear();
    const QFont textFont = font();
    const QFontMetricsF metrics(textFont);
    const qreal scale = pageScale();
    const qreal column = qMax<qreal>(1, columnWidth_ * scale);
    const qreal available = qMax<qreal>(1, column - 2 * textInset() * scale);
    qreal y = kPadding;
    for (int i = 0; i < paragraphs_.size(); ++i) {
      if (i > 0) y += paragraphGap();
      const QString& paragraph = paragraphs_.at(i);
      const qreal paragraphIndent = qMin(firstLineIndent(paragraph), available * 0.5);
      QTextLayout layout(paragraph, textFont);
      QTextOption option;
      option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
      layout.setTextOption(option);
      layout.beginLayout();
      bool firstLine = true;
      for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
        const qreal indent = firstLine ? paragraphIndent : 0;
        line.setLineWidth(qMax<qreal>(1, available - indent));
        Line previewLine;
        previewLine.text = paragraph.mid(line.textStart(), line.textLength()).trimmed();
        previewLine.x = indent;
        previewLine.baseline = y + (lineHeight() - metrics.height()) / 2 + metrics.ascent();
        lines_.append(previewLine);
        y += lineHeight();
        firstLine = false;
      }
      layout.endLayout();
    }
    contentHeight_ = qCeil(y) + kPadding;
    updateHeight();
    update();
  }
  void updateHeight() {
    if (height() != contentHeight_) setFixedHeight(contentHeight_);
  }

  QStringList paragraphs_;
  int columnWidth_ = 800;
  qreal textScale_ = 1;
  qreal lineSpacing_ = 1;
  bool chineseIndent_ = true;
  QList<Line> lines_;
  int contentHeight_ = 2 * kPadding;
};

// ---------------------------------------------------------------- SettingsPage

SettingsPage::SettingsPage(const app_settings::Preferences& preferences, QWidget* parent)
    : QWidget(parent), preferences_(preferences) {
  setObjectName(QStringLiteral("settingsPage"));
  setAccessibleName(ui::tr("设置"));
  setAttribute(Qt::WA_StyledBackground, true);

  auto* outer = zeroLayout<QHBoxLayout>(this);

  // ---- Category column: back to the document, title, list; reset and the
  // version at the foot.
  nav_ = new QWidget(this);
  nav_->setObjectName(QStringLiteral("settingsNav"));
  nav_->setAttribute(Qt::WA_StyledBackground, true);
  auto* navLayout = zeroLayout<QVBoxLayout>(nav_);
  auto* navHeader = new QWidget(nav_);
  auto* navHeaderLayout = new QHBoxLayout(navHeader);
  navHeaderLayout->setContentsMargins(theme::kSpaceMd, theme::kSpaceMd, theme::kSpaceMd, theme::kSpaceSm);
  navHeaderLayout->setSpacing(theme::kSpaceSm);
  backButton_ = makeIconButton(navHeader, ui::tr("返回文档"));
  backButton_->setFocusPolicy(Qt::StrongFocus);
  backButton_->setObjectName(QStringLiteral("settingsBackButton"));
  connect(backButton_, &QToolButton::clicked, this, &SettingsPage::closeRequested);
  navHeaderLayout->addWidget(backButton_);
  auto* title = plainLabel(ui::tr("设置"), navHeader);
  title->setObjectName(QStringLiteral("title"));
  navHeaderLayout->addWidget(title, 1);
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
    const QString name = categoryMeta(static_cast<Category>(i)).name;
    auto* item = new QListWidgetItem(name, list_);
    item->setData(Qt::AccessibleTextRole, name);
  }
  list_->setCurrentRow(0);
  list_->installEventFilter(this);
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
  auto* listBoxLayout = zeroLayout<QVBoxLayout>(listBox);
  listBoxLayout->setContentsMargins(8, 0, 8, 0);
  listBoxLayout->addWidget(list_);
  navLayout->addWidget(listBox);
  // Wide: the footer sits at the bottom of the column. Narrow: right below
  // the list.
  navSpacer_ = new QWidget(nav_);
  navSpacer_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
  navLayout->addWidget(navSpacer_, 1);

  auto* footer = new QWidget(nav_);
  footer->setObjectName(QStringLiteral("settingsNavFooter"));
  footer->setAttribute(Qt::WA_StyledBackground, true);
  hairline::set(footer, theme::HairlineTop);
  auto* footerLayout = new QVBoxLayout(footer);
  footerLayout->setContentsMargins(theme::kSpaceSm, theme::kSpaceSm, theme::kSpaceSm, theme::kSpaceMd);
  footerLayout->setSpacing(theme::kSpaceXs);
  auto* resetButton = actionButton(ui::tr("恢复默认设置"), footer, 32, "resetButton");
  resetButton->setProperty("ghost", true);
  connect(resetButton, &QPushButton::clicked, this, [this] {
    const app_settings::Preferences defaults;
    if (preferences_ == defaults) return;
    // Every setting, custom shortcuts included, and there is no undo: ask first.
    if (ModalDialog::ask(this, ui::tr("恢复默认设置"),
                         ui::tr("将重置所有设置、快捷键与语言，无法撤销。"),
                         ui::tr("恢复默认"), ui::tr("取消"), true) != 2)
      return;
    setPreferences(defaults);
    publish();
  });
  footerLayout->addWidget(resetButton);
  auto* versionFooter = plainLabel(appVersionText(), footer);
  versionFooter->setObjectName(QStringLiteral("versionFooter"));
  versionFooter->setContentsMargins(12, 4, 12, 0);
  footerLayout->addWidget(versionFooter);
  navLayout->addWidget(footer);
  navLayout->addStretch(0);
  outer->addWidget(nav_);

  // ---- Content: a back arrow when narrow, then the category's own title,
  // lede and cards, scrolling on their own.
  contentPane_ = new QWidget(this);
  contentPane_->setObjectName(QStringLiteral("settingsContent"));
  auto* contentLayout = zeroLayout<QVBoxLayout>(contentPane_);
  contentHeader_ = new QWidget(contentPane_);
  auto* contentHeaderLayout = new QHBoxLayout(contentHeader_);
  contentHeaderLayout->setContentsMargins(12, 12, 12, 0);
  contentHeaderLayout->setSpacing(8);
  listBackButton_ = makeIconButton(contentHeader_, ui::tr("返回设置列表"));
  listBackButton_->setFocusPolicy(Qt::StrongFocus);
  listBackButton_->setObjectName(QStringLiteral("settingsListBackButton"));
  connect(listBackButton_, &QToolButton::clicked, this, &SettingsPage::showCategoryList);
  contentHeaderLayout->addWidget(listBackButton_);
  // The category's name is the page's own heading; this label only names
  // it for assistive technology.
  categoryTitle_ = plainLabel(QString(), contentHeader_);
  categoryTitle_->setObjectName(QStringLiteral("categoryTitle"));
  categoryTitle_->hide();
  contentHeaderLayout->addStretch(1);
  contentLayout->addWidget(contentHeader_);
  pages_ = new QStackedWidget(contentPane_);
  pages_->setObjectName(QStringLiteral("settingsPages"));
  contentLayout->addWidget(pages_, 1);
  outer->addWidget(contentPane_, 1);

  buildAppearance();
  buildEditing();
  buildInterface();
  buildShortcuts();
  buildUpdates();
  buildAbout();
  // Every select on the page as wide as the widest one needs, so they line
  // up down the cards in either language.
  {
    const QList<SelectBox*> selects = findChildren<SelectBox*>();
    int width = SelectBox::kWidth;
    for (SelectBox* select : selects) width = qMax(width, select->sizeHint().width());
    for (SelectBox* select : selects) select->setFixedWidth(width);
  }

  setPreferences(preferences_);
  applyTheme();
  theme::onColorSchemeChanged(this, &SettingsPage::applyTheme);
  theme::onWindowActivityChanged(this, &SettingsPage::applyTheme);
  wide_ = width() >= kWideWidth;
  updateLayoutMode(true);
  showCategory(Appearance);
}

QWidget* SettingsPage::buildPage(Category category, QVBoxLayout** layoutOut, QWidget* headerAction) {
  const CategoryMeta meta = categoryMeta(category);
  auto* scroll = makeVerticalScrollArea(pages_, "settingsScroll", true);
  scroll->setAccessibleName(meta.name);
  auto* holder = new QWidget;
  holder->setObjectName(QStringLiteral("settingsBody"));
  auto* holderLayout = zeroLayout<QVBoxLayout>(holder);
  holderLayout->setContentsMargins(32, 0, 32, 32);
  holder->installEventFilter(this);
  auto* body = new QWidget(holder);
  body->setObjectName(QStringLiteral("settingsColumn"));
  auto* columnLayout = zeroLayout<QVBoxLayout>(body);
  auto* header = new QWidget(body);
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(0, theme::kSpaceXl, 0, 0);
  headerLayout->setSpacing(theme::kSpaceLg);
  auto* titles = new QWidget(header);
  auto* titlesLayout = zeroLayout<QVBoxLayout>(titles, theme::kSpaceXs);
  auto* pageTitle = plainLabel(meta.name, titles);
  pageTitle->setObjectName(QStringLiteral("pageTitle"));
  titlesLayout->addWidget(pageTitle);
  if (!meta.lede.isEmpty()) {
    auto* lede = plainLabel(meta.lede, titles, true);
    lede->setObjectName(QStringLiteral("pageLede"));
    titlesLayout->addWidget(lede);
  }
  titles->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  headerLayout->addWidget(titles, 1);
  if (headerAction) {
    headerAction->setParent(header);
    headerLayout->addWidget(headerAction, 0, Qt::AlignTop);
  }
  columnLayout->addWidget(header);
  columnLayout->addSpacing(theme::kSpaceXl);
  auto* layout = zeroLayout<QVBoxLayout>();
  columnLayout->addLayout(layout);
  columnLayout->addStretch(1);
  holderLayout->addWidget(body);
  scroll->setWidget(holder);
  pages_->addWidget(scroll);
  scrolls_.append(scroll);
  bodies_.append(holder);
  *layoutOut = layout;
  return body;
}

QWidget* SettingsPage::section(QWidget* parent, QVBoxLayout* layout, const QString& title) {
  auto* box = new QWidget(parent);
  box->setObjectName(QStringLiteral("sectionBox"));
  auto* boxLayout = zeroLayout<QVBoxLayout>(box);
  box->setProperty("spaced", layout->count() > 0);
  if (layout->count() > 0) boxLayout->setContentsMargins(0, 24, 0, 0);
  if (!title.isEmpty()) {
    auto* label = plainLabel(title, box);
    label->setProperty("sectionTitle", true);
    label->setContentsMargins(4, 0, 0, 8);
    boxLayout->addWidget(label);
  }
  auto* card = new QFrame(box);
  card->setObjectName(QStringLiteral("card"));
  card->setAttribute(Qt::WA_StyledBackground, true);
  // A raised card: hairline edge and the card shadow, painted by the page body
  // round the column, which has room for it.
  hairline::set(card, theme::HairlineAll, theme::radiusCard());
  hairline::setCardShadow(card, theme::radiusCard(), parent ? parent->parentWidget() : nullptr);
  zeroLayout<QVBoxLayout>(card);
  boxLayout->addWidget(card);
  layout->addWidget(box);
  return card;
}

QWidget* SettingsPage::addRow(QWidget* card, const QString& label, const QString& description,
                              QWidget* control, QLabel** descriptionOut, bool indented) {
  auto* row = new SettingRow(label, description, control, card, indented);
  card->layout()->addWidget(row);
  if (descriptionOut) *descriptionOut = row->description();
  updateRowDividers(card);
  return row;
}

SelectBox* SettingsPage::addSelectRow(QWidget* card, const QString& label, const QString& description,
                                      const QStringList& options, const char* objectName,
                                      std::function<void(int)> onChange, QLabel** descriptionOut,
                                      bool indented) {
  auto* box = new SelectBox(options, card);
  box->setObjectName(QString::fromLatin1(objectName));
  box->setAccessibleName(label);
  connect(box, &SelectBox::currentChanged, this, [this, fn = std::move(onChange)](int index) {
    if (updating_) return;
    fn(index);
    publish();
  });
  addRow(card, label, description, box, descriptionOut, indented);
  return box;
}

ToggleSwitch* SettingsPage::addToggleRow(QWidget* card, const QString& label, const QString& description,
                                         const char* objectName, bool app_settings::Preferences::*field,
                                         std::function<void()> afterChange, QLabel** descriptionOut) {
  auto* toggle = new ToggleSwitch(card);
  toggle->setObjectName(QString::fromLatin1(objectName));
  toggle->setAccessibleName(label);
  connect(toggle, &ToggleSwitch::toggled, this,
          [this, field, fn = std::move(afterChange)](bool on) {
            if (updating_) return;
            preferences_.*field = on;
            if (fn) fn();
            publish();
          });
  addRow(card, label, description, toggle, descriptionOut);
  syncers_.append([toggle, field](const app_settings::Preferences& p) { toggle->setChecked(p.*field); });
  return toggle;
}

// ---- Appearance: theme tiles, then reading size and width with a preview.
void SettingsPage::buildAppearance() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Appearance, &layout);
  QWidget* card = section(body, layout, ui::tr("主题"));
  auto* tiles = new QWidget(card);
  tiles->setObjectName(QStringLiteral("themeChoice"));
  tiles->setAccessibleName(ui::tr("主题"));
  auto* tilesLayout = new QHBoxLayout(tiles);
  tilesLayout->setContentsMargins(theme::kSpaceMd, theme::kSpaceMd, theme::kSpaceMd, theme::kSpaceMd);
  tilesLayout->setSpacing(theme::kSpaceMd);
  const QStringList names{ui::tr("跟随系统"), ui::tr("浅色"), ui::tr("深色")};
  QList<ThemeTile*> themeTiles;
  for (int i = 0; i < names.size(); ++i) {
    auto* tile = new ThemeTile(names[i], i, tiles);
    tile->setObjectName(QStringLiteral("themeTile%1").arg(i));
    connect(tile, &ThemeTile::clicked, this, [this, tile, i] {
      if (updating_) return;
      preferences_.theme = static_cast<app_settings::ThemeChoice>(i);
      tile->setChecked(true);
      publish();
    });
    themeTiles.append(tile);
    tilesLayout->addWidget(tile);
  }
  syncers_.append([themeTiles](const app_settings::Preferences& p) {
    for (int i = 0; i < themeTiles.size(); ++i)
      themeTiles[i]->setChecked(i == static_cast<int>(p.theme));
  });
  card->layout()->addWidget(tiles);

  card = section(body, layout, ui::tr("阅读"));
  addEnumRow(card, ui::tr("字号"), QString(),
             {ui::tr("小"), ui::tr("标准"), ui::tr("大"), ui::tr("特大")},
             "textSizeChoice", &app_settings::Preferences::textSize,
             [this] { refreshPreview(); });
  addEnumRow(card, ui::tr("阅读宽度"), QString(),
             {ui::tr("窄"), ui::tr("标准"), ui::tr("宽")},
             "readingWidthChoice", &app_settings::Preferences::readingWidth,
             [this] { refreshPreview(); });
  addEnumRow(card, ui::tr("行距"), QString(),
             {ui::tr("紧凑"), ui::tr("标准"), ui::tr("宽松")},
             "lineSpacingChoice", &app_settings::Preferences::lineSpacing,
             [this] { refreshPreview(); });
  addToggleRow(card, ui::tr("中文段首缩进"), ui::tr("仅影响显示，不改动文件"),
               "chineseIndentToggle", &app_settings::Preferences::chineseIndent,
               [this] { refreshPreview(); });
  previewMeta_ = plainLabel(QString(), card);
  previewMeta_->setObjectName(QStringLiteral("previewMeta"));
  previewMeta_->setProperty("hint", true);
  addRow(card, ui::tr("预览"), QString(), previewMeta_);
  readingPreview_ = new ReadingPreview(
      {ui::tr("Vellora 是一个原生的 Markdown 编辑器：用简单的符号就能写出标题、列表、表格和链接，打开就是排版好的文档，"
              "直接在上面编辑。")},
      card);
  hairline::set(readingPreview_, theme::HairlineAll, theme::radiusControl());
  // The canvas sits in its own holder, not a card row, so the hairline above
  // separates the preview from the settings but not the label from its body.
  auto* previewCanvas = new QWidget(card);
  auto* previewCanvasLayout = new QVBoxLayout(previewCanvas);
  previewCanvasLayout->setContentsMargins(16, 0, 16, 16);
  previewCanvasLayout->setSpacing(0);
  previewCanvasLayout->addWidget(readingPreview_);
  card->layout()->addWidget(previewCanvas);
  updateRowDividers(card);
}

// ---- Editing: saving, files changed elsewhere, the opening view, deleting.
void SettingsPage::buildEditing() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Editing, &layout);
  QWidget* card = section(body, layout, ui::tr("保存"));
  addEnumRow(card, ui::tr("自动保存"), QStringLiteral(" "),
             {ui::tr("关闭"), ui::tr("输入停顿后"), ui::tr("离开时")},
             "autoSaveChoice", &app_settings::Preferences::autoSave,
             [this] { refreshEditingDescriptions(); }, &autoSaveHint_);
  static constexpr int kDelays[] = {1, 3, 10};
  auto* delay = addSelectRow(card, ui::tr("停顿时长"), QString(),
                             {ui::tr("%1 秒").arg(kDelays[0]), ui::tr("%1 秒").arg(kDelays[1]),
                              ui::tr("%1 秒").arg(kDelays[2])},
                             "autoSaveDelayChoice",
                             [this](int i) {
                               preferences_.autoSaveDelaySeconds = kDelays[i >= 0 && i < 3 ? i : 1];
                             },
                             nullptr, true);
  syncers_.append([delay](const app_settings::Preferences& p) {
    int index = 1;
    for (int i = 0; i < 3; ++i)
      if (kDelays[i] == p.autoSaveDelaySeconds) { index = i; break; }
    delay->setCurrent(index, false);
  });
  delayRow_ = delay->parentWidget();
  addEnumRow(card, ui::tr("文件被外部修改时"),
             ui::tr("有未保存更改时总会先询问"),
             {ui::tr("询问"), ui::tr("自动重新加载")}, "externalChangeChoice",
             &app_settings::Preferences::externalChange);
  addToggleRow(card, ui::tr("保留本地历史版本"),
               ui::tr("将旧版本保存在本机。关闭时可选择清除已有版本。"),
               "keepHistoryToggle", &app_settings::Preferences::keepHistory);
  auto* clearHistory = actionButton(ui::tr("清除全部"), card, theme::controlHeight(), "clearHistoryButton");
  connect(clearHistory, &QPushButton::clicked, this, &SettingsPage::clearHistoryRequested);
  addRow(card, ui::tr("清除全部历史版本"), QString(), clearHistory);

  card = section(body, layout, ui::tr("打开与文件操作"));
  addEnumRow(card, ui::tr("默认查看方式"), QStringLiteral(" "),
             {ui::tr("文档"), ui::tr("源码"), ui::tr("记住上次")},
             "defaultViewChoice", &app_settings::Preferences::defaultView,
             {}, &defaultViewHint_);
  addEnumRow(card, ui::tr("打开文档位置"), ui::tr("当前标签未保存或已固定时自动新建标签"),
             {ui::tr("在当前标签页"), ui::tr("在新标签页")}, "openTargetChoice",
             &app_settings::Preferences::openTarget);
  addToggleRow(card, ui::trTrash("删除时移到回收站"), QStringLiteral(" "),
               "moveToTrashToggle", &app_settings::Preferences::moveToTrash,
               [this] { refreshEditingDescriptions(); }, &trashHint_);
  addToggleRow(card, ui::tr("移动文件前确认"), ui::tr("侧边栏拖动时二次确认"),
               "confirmMoveToggle", &app_settings::Preferences::confirmMove);

  card = section(body, layout, ui::tr("源码视图"));
  addEnumRow(card, ui::tr("Tab 宽度"), QString(),
             {ui::tr("%1 个空格").arg(2), ui::tr("%1 个空格").arg(4)},
             "sourceTabWidthChoice", &app_settings::Preferences::sourceTabWidth);
  addToggleRow(card, ui::tr("自动换行"), ui::tr("关闭时横向滚动"),
               "sourceWrapToggle", &app_settings::Preferences::sourceWrap);

  card = section(body, layout, ui::tr("导出"));
  addEnumRow(card, ui::tr("PDF 纸张"), QString(), {QStringLiteral("A4"), QStringLiteral("Letter")},
                            "exportPaperChoice", &app_settings::Preferences::exportPaper);
  addEnumRow(card, ui::tr("PDF 页边距"), QString(),
                             {ui::tr("窄（%1 毫米）").arg(QStringLiteral("12.7")), ui::tr("标准（%1 毫米）").arg(20),
                              ui::tr("宽（%1 毫米）").arg(QStringLiteral("25.4"))},
                             "exportMarginChoice", &app_settings::Preferences::exportMargin);
  addEnumRow(card, ui::tr("PNG 清晰度"), QString(),
             {QStringLiteral("1×"), QStringLiteral("2×"), QStringLiteral("3×")},
             "pngScaleChoice", &app_settings::Preferences::pngScale);
  addToggleRow(card, ui::tr("HTML 内嵌本地图片"),
                                    ui::tr("关闭时仅保留图片相对路径"),
                                    "exportEmbedImagesToggle", &app_settings::Preferences::exportEmbedImages);
  addToggleRow(card, ui::tr("深色 HTML 打印为浅色"),
                                   ui::tr("打印或存为 PDF 时切换浅色排版"),
                                   "exportPrintLightToggle", &app_settings::Preferences::exportPrintLight);
}

void SettingsPage::refreshEditingDescriptions() {
  const QString save = firstShortcutText(shortcuts::Action::Save, preferences_.shortcuts);
  switch (preferences_.autoSave) {
    case app_settings::AutoSave::Off:
      autoSaveHint_->setText(save.isEmpty() ? ui::tr("仅手动保存")
                                            : ui::tr("按 %1 手动保存").arg(save));
      break;
    case app_settings::AutoSave::AfterPause: autoSaveHint_->setText(ui::tr("输入停顿后自动写入")); break;
    case app_settings::AutoSave::OnLeave:
      autoSaveHint_->setText(ui::tr("切页、失焦或关闭时写入"));
      break;
  }
  delayRow_->setVisible(preferences_.autoSave == app_settings::AutoSave::AfterPause);
  updateRowDividers(delayRow_->parentWidget());
  const QString mode = firstShortcutText(shortcuts::Action::ToggleMode, preferences_.shortcuts);
  defaultViewHint_->setText(mode.isEmpty() ? QString()
                                           : ui::tr("按 %1 随时切换").arg(mode));
  defaultViewHint_->setVisible(!defaultViewHint_->text().isEmpty());
  trashHint_->setText(preferences_.moveToTrash ? ui::trTrash("删除后可从回收站找回")
                                               : ui::tr("永久删除（删除前确认）"));
  refitSettingRow(autoSaveHint_);
  refitSettingRow(defaultViewHint_);
  refitSettingRow(trashHint_);
}

// ---- Interface: reading behaviour, startup and language.
void SettingsPage::buildInterface() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Interface, &layout);
  QWidget* card = section(body, layout, ui::tr("阅读"));
  addToggleRow(card, ui::tr("显示网络图片"),
               ui::tr("关闭时不发出网络请求"),
               "networkImagesToggle", &app_settings::Preferences::showNetworkImages);
  addToggleRow(card, ui::tr("自动隐藏顶部栏"),
               ui::tr("下滚隐藏，上滚、移至顶部或按 Alt 显示"),
               "autoHideToggle", &app_settings::Preferences::autoHideToolbar);
  addToggleRow(card, ui::tr("记住阅读位置"),
               ui::tr("关闭后清除已记录位置"),
               "rememberReadingPositionToggle", &app_settings::Preferences::rememberReadingPosition);

  card = section(body, layout, ui::tr("启动与语言"));
  addToggleRow(card, ui::tr("启动时恢复上次文件"), QString(),
               "restoreLastFileToggle", &app_settings::Preferences::restoreLastFile);
  addEnumRow(card, ui::tr("界面语言"), ui::tr("重启后生效"),
             {ui::tr("跟随系统"), kChineseName, kEnglishName}, "languageChoice",
             &app_settings::Preferences::language,
             [this] { refreshLanguageHint(); }, &languageHint_);
  languageHint_->setObjectName(QStringLiteral("languageHint"));
}

// ---- Shortcuts: every action Vellora handles, by group, then the fixed keys.
void SettingsPage::buildShortcuts() {
  resetShortcuts_ = actionButton(ui::tr("全部恢复默认"), nullptr, 32, "resetShortcutsButton");
  connect(resetShortcuts_, &QPushButton::clicked, this, [this] {
    if (preferences_.shortcuts.isEmpty()) return;
    clearShortcutConflicts();
    preferences_.shortcuts.clear();
    refreshShortcuts();
    publish();
  });
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Shortcuts, &layout, resetShortcuts_);

  shortcutFilter_ = new QLineEdit(body);
  shortcutFilter_->setObjectName(QStringLiteral("shortcutFilter"));
  hairline::set(shortcutFilter_, theme::HairlineAll, theme::radiusInput());
  shortcutFilter_->setPlaceholderText(ui::tr("搜索操作或按键"));
  shortcutFilter_->setAccessibleName(ui::tr("搜索快捷键"));
  shortcutFilter_->setClearButtonEnabled(true);
  shortcutFilter_->setFixedHeight(36);
  searchAction_ = shortcutFilter_->addAction(chromeStrokeIcon(kSearchIcon), QLineEdit::LeadingPosition);
  connect(shortcutFilter_, &QLineEdit::textChanged, this, &SettingsPage::filterShortcuts);
  layout->addWidget(shortcutFilter_);
  layout->addSpacing(4);

  shortcuts::Group currentGroup = shortcuts::group(shortcuts::actionAt(0));
  QWidget* card = nullptr;
  QList<ShortcutRow*> rows;
  auto closeGroup = [&] {
    if (card) shortcutSections_.append({card, rows});
    rows.clear();
  };
  for (int i = 0; i < shortcuts::kActionCount; ++i) {
    const shortcuts::Action action = shortcuts::actionAt(i);
    if (!card || shortcuts::group(action) != currentGroup) {
      closeGroup();
      currentGroup = shortcuts::group(action);
      card = section(body, layout, shortcuts::groupName(currentGroup));
    }
    auto* row = new ShortcutRow(action, card);
    card->layout()->addWidget(row);
    rows.append(row);
    shortcutRows_.append(row);
    connect(row->keys(), &QAbstractButton::clicked, this, [this, row] {
      for (ShortcutRow* other : shortcutRows_) {
        other->hideConflict();
        if (other != row && other->keys()->recording()) other->keys()->setRecording(false);
      }
      row->keys()->setRecording(true);
    });
    row->keys()->onKey = [this, row](QKeyEvent* event) {
      if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        row->keys()->setRecording(false);
        return;
      }
      if (event->key() == Qt::Key_Backspace && event->modifiers() == Qt::NoModifier) {
        row->keys()->setRecording(false);
        setShortcut(row->action(), QString());
        return;
      }
      const QKeyCombination combination = shortcuts::normalized(event);
      if (shortcuts::isEmpty(combination)) return;  // a lone modifier: keep waiting
      row->keys()->setRecording(false);
      assignShortcut(row, shortcuts::toText(combination));
    };
    connect(row->resetButton(), &QToolButton::clicked, this, [this, row] {
      clearShortcutConflicts();
      preferences_.shortcuts.remove(row->id());
      refreshShortcuts();
      publish();
    });
    connect(row->dismissButton(), &QPushButton::clicked, this, [row] { row->hideConflict(); });
  }
  closeGroup();
  for (const auto& sectionRows : shortcutSections_) updateRowDividers(sectionRows.first);

  shortcutsEmpty_ = plainLabel(ui::tr("没有匹配的快捷键"), body, true);
  shortcutsEmpty_->setProperty("hint", true);
  shortcutsEmpty_->setAlignment(Qt::AlignCenter);
  shortcutsEmpty_->setContentsMargins(0, 24, 0, 0);
  shortcutsEmpty_->hide();
  layout->addWidget(shortcutsEmpty_);

  card = section(body, layout, ui::tr("系统快捷键（不可修改）"));
  for (const shortcuts::FixedKey& key : shortcuts::fixedKeys()) {
    auto* caps = new FixedKeyCaps(key.keys, card);
    caps->setAccessibleName(key.keys);
    addRow(card, key.name, QString(), caps);
  }
}

void SettingsPage::refreshShortcuts() {
  for (ShortcutRow* row : shortcutRows_) row->display(preferences_.shortcuts);
  resetShortcuts_->setEnabled(!preferences_.shortcuts.isEmpty());
  if (autoSaveHint_) refreshEditingDescriptions();
}

void SettingsPage::filterShortcuts() {
  const QString filter = shortcutFilter_->text().trimmed();
  bool any = false;
  for (const auto& sectionRows : shortcutSections_) {
    bool visible = false;
    for (ShortcutRow* row : sectionRows.second) {
      const bool match = row->matchesFilter(filter);
      row->setVisible(match);
      visible = visible || match;
    }
    sectionRows.first->parentWidget()->setVisible(visible);
    updateRowDividers(sectionRows.first);
    any = any || visible;
  }
  shortcutsEmpty_->setVisible(!any);
}

void SettingsPage::clearShortcutConflicts() {
  for (ShortcutRow* row : shortcutRows_) row->hideConflict();
}

void SettingsPage::storeShortcut(shortcuts::Action action, const QString& combination) {
  // Only differences from the defaults are stored.
  const QString id = shortcuts::id(action);
  const QList<QKeyCombination> defaults = shortcuts::defaults(action);
  bool isDefault = combination.isEmpty() ? defaults.isEmpty()
                                         : (!defaults.isEmpty() && shortcuts::toText(defaults.first()) == combination);
  // Recording the first default again brings back the action's other default
  // keys too, unless another action uses one of them by now.
  for (qsizetype k = 1; isDefault && !combination.isEmpty() && k < defaults.size(); ++k) {
    for (ShortcutRow* other : shortcutRows_) {
      if (other->action() != action &&
          shortcuts::bindings(other->action(), preferences_.shortcuts).contains(defaults.at(k))) {
        isDefault = false;
        break;
      }
    }
  }
  if (isDefault) preferences_.shortcuts.remove(id);
  else preferences_.shortcuts.insert(id, combination);
}

void SettingsPage::setShortcut(shortcuts::Action action, const QString& combination) {
  storeShortcut(action, combination);
  refreshShortcuts();
  publish();
}

void SettingsPage::assignShortcut(ShortcutRow* row, const QString& combination) {
  const QKeyCombination pressed = shortcuts::fromText(combination);
  if (!shortcuts::assignable(pressed)) {
    row->showConflict(ui::tr("%1 不能单独用作快捷键，请加上 Ctrl 或 Alt，或使用功能键。").arg(combination), false);
    return;
  }
  for (const shortcuts::FixedKey& fixed : shortcuts::fixedKeys()) {
    if (fixed.combinations.contains(pressed)) {
      row->showConflict(ui::tr("%1 是系统快捷键「%2」，不能占用。").arg(combination, fixed.name), false);
      return;
    }
  }
  for (ShortcutRow* other : shortcutRows_) {
    if (other == row) continue;
    if (!shortcuts::bindings(other->action(), preferences_.shortcuts).contains(pressed)) continue;
    row->showConflict(ui::tr("%1 已用于「%2」。").arg(combination, shortcuts::name(other->action())), true);
    disconnect(row->replaceButton(), nullptr, this, nullptr);
    connect(row->replaceButton(), &QPushButton::clicked, this, [this, row, other, combination] {
      clearShortcutConflicts();
      // The other action keeps any second default it has; otherwise it is left without one.
      // This row takes the key first, so the other action never gets it back as a default.
      QList<QKeyCombination> remaining = shortcuts::bindings(other->action(), preferences_.shortcuts);
      remaining.removeAll(shortcuts::fromText(combination));
      storeShortcut(row->action(), combination);
      storeShortcut(other->action(), remaining.isEmpty() ? QString() : shortcuts::toText(remaining.first()));
      refreshShortcuts();
      publish();
    });
    return;
  }
  row->hideConflict();
  setShortcut(row->action(), combination);
}

// ---- Updates: version and status, the check, the startup check.
void SettingsPage::buildUpdates() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Updates, &layout);
  QWidget* card = section(body, layout, QString());
  QWidget* statusRow = nullptr;
  auto* statusLayout = makeCardRow<QHBoxLayout>(card, statusRow, 12, 12, 12);
  auto* textBox = new QWidget(statusRow);
  auto* textLayout = zeroLayout<QVBoxLayout>(textBox, 2);
  auto* versionLabel = plainLabel(appVersionText(), textBox);
  versionLabel->setProperty("rowLabel", true);
  textLayout->addWidget(versionLabel);
  auto* statusLine = new QWidget(textBox);
  auto* statusLineLayout = zeroLayout<QHBoxLayout>(statusLine, theme::kSpaceSm);
  updateDot_ = new QWidget(statusLine);
  updateDot_->setObjectName(QStringLiteral("updateDot"));
  updateDot_->setFixedSize(8, 8);
  updateDot_->setAttribute(Qt::WA_StyledBackground, true);
  statusLineLayout->addWidget(updateDot_, 0, Qt::AlignVCenter);
  updateStatus_ = plainLabel(QString(), statusLine, true);
  updateStatus_->setObjectName(QStringLiteral("updateStatus"));
  statusLineLayout->addWidget(updateStatus_, 1);
  textLayout->addWidget(statusLine);
  textBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  statusLayout->addWidget(textBox, 1);
  releaseButton_ = actionButton(ui::tr("查看新版本"), statusRow, 32, "openReleaseButton");
  releaseButton_->setProperty("primary", true);
  releaseButton_->hide();
  connect(releaseButton_, &QPushButton::clicked, this, [this] {
    if (installable_ || updateState_ == UpdateState::ReadyToInstall) emit updateActionRequested();
    else if (releasePage_.isValid()) openUrlOrExplain(this, releasePage_);
  });
  statusLayout->addWidget(releaseButton_, 0, Qt::AlignVCenter);
  checkButton_ = actionButton(ui::tr("检查更新"), statusRow, 32, "checkUpdatesButton");
  connect(checkButton_, &QPushButton::clicked, this, &SettingsPage::checkForUpdatesRequested);
  statusLayout->addWidget(checkButton_, 0, Qt::AlignVCenter);
  addToggleRow(card, ui::tr("启动时检查更新"),
               ui::tr("仅提示新版本，不自动下载"),
               "startupCheckToggle", &app_settings::Preferences::checkUpdatesAtStartup);
  setUpdateState(UpdateState::Idle);
}

// ---- About: the app, where settings live, project links.
void SettingsPage::buildAbout() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(About, &layout);
  QWidget* card = section(body, layout, QString());
  QWidget* identity = nullptr;
  auto* identityLayout = makeCardRow<QHBoxLayout>(card, identity, theme::kSpaceLg, theme::kSpaceLg, theme::kSpaceMd);
  auto* icon = new QLabel(identity);
  icon->setFixedSize(44, 44);
  icon->setPixmap(QIcon(QStringLiteral(":/vellora/icon.ico")).pixmap(44, 44));
  identityLayout->addWidget(icon);
  auto* names = new QWidget(identity);
  auto* namesLayout = zeroLayout<QVBoxLayout>(names, theme::kSpaceXs);
  auto* versionLabel = plainLabel(appVersionText(), names);
  versionLabel->setObjectName(QStringLiteral("versionLabel"));
  versionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  namesLayout->addWidget(versionLabel);
  auto* edition = plainLabel(QStringLiteral("%1 \u00b7 Qt %2")
                                 .arg(app_settings::isPortable() ? ui::tr("便携版") : ui::tr("安装版"),
                                      QString::fromLatin1(qVersion())),
                             names);
  edition->setProperty("hint", true);
  namesLayout->addWidget(edition);
  identityLayout->addWidget(names, 1);

  auto addCardLink = [](QWidget* targetCard, const QString& label, const QString& iconBody,
                        const char* objectName = nullptr, const QString& tooltip = QString()) {
    auto* link = actionButton(label, targetCard, 48, objectName);
    link->setProperty("cardLink", true);
    link->setProperty("cardRow", true);
    link->setAccessibleName(label);
    if (!tooltip.isEmpty()) link->setToolTip(tooltip);
    link->setIcon(chromeStrokeIcon(iconBody));
    link->setIconSize(QSize(14, 14));
    link->setLayoutDirection(Qt::RightToLeft);
    targetCard->layout()->addWidget(link);
    return link;
  };

  // This version's notes, the card that comes up once after an update; only
  // when there are notes for this version or an earlier one.
  if (whats_new::latestUpTo(QCoreApplication::applicationVersion()).isValid()) {
    whatsNewRow_ = addCardLink(card, ui::tr("更新内容"), kChevronIcon, "whatsNewRow");
    connect(whatsNewRow_, &QPushButton::clicked, this, &SettingsPage::whatsNewRequested);
  }

  QWidget* storageRow = nullptr;
  auto* storageLayout = makeCardRow<QVBoxLayout>(card, storageRow, theme::kSpaceMd, theme::kSpaceLg, theme::kSpaceSm);
  auto* storageTitle = plainLabel(ui::tr("设置保存位置"), storageRow);
  storageTitle->setProperty("rowLabel", true);
  storageLayout->addWidget(storageTitle);
  auto* storage = plainLabel(app_settings::storageLocation(), storageRow, true);
  storage->setObjectName(QStringLiteral("storageLocation"));
  hairline::set(storage, theme::HairlineAll, theme::radiusRow());
  storage->setTextInteractionFlags(Qt::TextSelectableByMouse);
  storage->setAccessibleName(ui::tr("设置保存位置"));
  storageLayout->addWidget(storage);
  updateRowDividers(card);

  card = section(body, layout, ui::tr("链接"));
  const QList<QPair<QString, QString>> targets{{ui::tr("项目主页"), kHomepage},
                                               {ui::tr("问题反馈"), kIssues},
                                               {ui::tr("许可证 (MIT)"), kLicense}};
  for (const auto& target : targets) {
    auto* link = addCardLink(card, target.first, QStringLiteral("<path d='M7 13l6-6M8 7h5v5'/>"), nullptr, target.second);
    const QUrl url(target.second);
    connect(link, &QPushButton::clicked, this, [this, url] { openUrlOrExplain(this, url); });
  }
  updateRowDividers(card);
}

void SettingsPage::refreshPreview() {
  const qreal scale = app_settings::textScale(preferences_.textSize);
  const int width = app_settings::readingWidthPixels(preferences_.readingWidth);
  const qreal spacing = app_settings::lineSpacingFactor(preferences_.lineSpacing);
  if (readingPreview_) readingPreview_->setLayoutParameters(width, scale, spacing, preferences_.chineseIndent);
  if (previewMeta_)
    previewMeta_->setText(QStringLiteral("%1 px · %2 px").arg(qRound(16 * scale)).arg(width));
}

void SettingsPage::setPreferences(const app_settings::Preferences& preferences) {
  const bool previous = std::exchange(updating_, true);
  preferences_ = preferences;
  for (const auto& sync : syncers_) sync(preferences);
  updating_ = previous;
  clearShortcutConflicts();
  refreshShortcuts();
  refreshEditingDescriptions();
  refreshLanguageHint();
  refreshPreview();
}

void SettingsPage::publish() { emit preferencesChanged(preferences_); }

void SettingsPage::refreshLanguageHint() {
  // The interface is built in one language at startup; a different choice
  // takes effect the next time Vellora starts.
  const bool restart =
      ui_language::startupChoice(languageTag(preferences_.language)) != ui_language::applied();
  languageHint_->setVisible(restart);
  refitSettingRow(languageHint_);
}

void SettingsPage::syncReleaseButton() {
  releaseButton_->setText(updateState_ == UpdateState::Downloading        ? ui::tr("正在下载…")
                          : updateState_ == UpdateState::ReadyToInstall   ? ui::tr("重新启动并更新")
                          : installable_                                  ? ui::tr("下载并安装")
                                                                          : ui::tr("查看新版本"));
  // Never narrower than its words, whatever the row has room for.
  releaseButton_->setMinimumWidth(releaseButton_->fontMetrics().horizontalAdvance(releaseButton_->text()) + 26);
}

void SettingsPage::setUpdateInstallable(bool installable) {
  installable_ = installable;
  if (updateState_ == UpdateState::NewVersion || updateState_ == UpdateState::DownloadFailed) syncReleaseButton();
}

QString SettingsPage::formatLastChecked(const QDateTime& when, const QDateTime& now) {
  if (!when.isValid()) return QString();
  const QDateTime local = when.toLocalTime();
  const QDateTime ref = now.isValid() ? now.toLocalTime() : QDateTime::currentDateTime();
  if (local.date() == ref.date()) return local.toString(QStringLiteral("HH:mm"));
  if (local.date().year() == ref.date().year()) return local.toString(QStringLiteral("MM-dd HH:mm"));
  return local.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

void SettingsPage::setUpdateState(UpdateState state, const QString& detail, const QUrl& page,
                                  bool focusAction) {
  updateState_ = state;
  if (page.isValid()) releasePage_ = page;
  const bool downloading = state == UpdateState::Downloading;
  checkButton_->setEnabled(state != UpdateState::Checking && !downloading);
  releaseButton_->setVisible(state == UpdateState::NewVersion || downloading ||
                             state == UpdateState::ReadyToInstall || state == UpdateState::DownloadFailed);
  releaseButton_->setEnabled(!downloading);
  syncReleaseButton();
  QString text;
  QString dot = QStringLiteral("idle");
  switch (state) {
    case UpdateState::Idle: text = ui::tr("尚未检查"); break;
    case UpdateState::Checking: text = ui::tr("正在检查…"); break;
    case UpdateState::UpToDate: {
      const QString checked = detail.isEmpty() ? QTime::currentTime().toString(QStringLiteral("HH:mm")) : detail;
      text = ui::tr("已是最新版本 · 上次检查 %1").arg(checked);
      dot = QStringLiteral("ok");
      break;
    }
    case UpdateState::NewVersion: text = ui::tr("有新版本：%1").arg(detail); dot = QStringLiteral("new"); break;
    case UpdateState::Failed:
      text = detail.isEmpty() ? ui::tr("检查更新失败。") : detail;
      dot = QStringLiteral("error");
      break;
    case UpdateState::Downloading: text = ui::tr("正在下载… %1%").arg(detail); dot = QStringLiteral("new"); break;
    case UpdateState::ReadyToInstall:
      text = ui::tr("更新已就绪，重启后生效");
      dot = QStringLiteral("ok");
      break;
    case UpdateState::DownloadFailed: text = detail; dot = QStringLiteral("error"); break;
  }
  updateStatus_->setText(text);
  updateStatus_->setAccessibleName(text);
  updateStatus_->setProperty("error", state == UpdateState::Failed || state == UpdateState::DownloadFailed);
  repolish(updateStatus_);
  updateDot_->setProperty("state", dot);
  repolish(updateDot_);
  if (focusAction && state == UpdateState::NewVersion && releaseButton_->isVisible())
    releaseButton_->setFocus(Qt::OtherFocusReason);
}

void SettingsPage::applyTheme() {
  QString css =
      QStringLiteral(
          "#settingsPage, #settingsContent { background: %1; }"
          "#settingsNav { background: %1; border: 0; }"
          "#settingsNav[wide=\"true\"] { background: %9; border-right: 1px solid transparent; }"
          "#settingsNavFooter { background: transparent; border-top: 1px solid transparent; margin: 0 8px; }"
          "#settingsBody, #settingsColumn, #settingsPages { background: transparent; }"
          "QListWidget { background: transparent; border: 0; outline: 0; }"
          "QLabel { color: %2; font-size: 14px; background: transparent; }"
          "QLabel#title { color: %2; font-size: 16px; font-weight: 600; }"
          "QLabel#pageTitle { color: %2; font-size: 20px; font-weight: 600; }"
          "QLabel#pageLede { color: %3; font-size: 13px; }"
          "QLabel[sectionTitle=\"true\"] { color: %3; font-size: 12px; font-weight: 600; }"
          "QLabel[rowLabelMuted=\"true\"] { color: %3; font-size: 13px; }"
          "QLabel#versionFooter { color: %7; font-size: 12px; }"
          "QLabel[hint=\"true\"] { color: %3; font-size: 12px; }"
          "QLabel#versionLabel { font-size: 16px; font-weight: 600; }"
          "QLabel#storageLocation { color: %3; font-size: 12px; background: %1; border: 1px solid transparent;"
          "  border-radius: 8px; padding: 8px 12px; }"
          "QLabel#updateStatus { color: %3; font-size: 12px; }"
          "QLabel#updateStatus[error=\"true\"] { color: %5; }"
          "QLabel#shortcutTag { color: %3; font-size: 12px; background: %4; border-radius: 4px; padding: 2px 8px; }"
          "QLabel#shortcutConflict { color: %5; font-size: 12px; }"
          // Edges and dividers are hairlines painted on top (hairline.h); the
          // transparent 1px borders keep their room.
          "QFrame#card { background: %10; border: 1px solid transparent; border-radius: 12px; }"
          "QWidget[cardRow=\"true\"] { background: transparent; border: 0; }"
          "QWidget[cardRow=\"true\"][divided=\"true\"] { border-top: 1px solid transparent; }"
          // Secondary buttons: the borderless CDS fill.
          "QPushButton { border: 1px solid transparent; border-radius: 8px; height: 32px; padding: 0 12px;"
          "  background: %11; color: %2; font-size: 13px; font-weight: 500; }"
          "QPushButton:hover { background: %12; }"
          "QPushButton:pressed { background: %6; }"
          "QPushButton:disabled { color: %8; }"
          "QPushButton:focus { outline: 0; }"
          "QPushButton[primary=\"true\"] { color: %1; }"
          "QPushButton[ghost=\"true\"] { border: 0; background: transparent; text-align: left; padding: 0 12px; color: %3; font-weight: 400; }"
          "QPushButton[ghost=\"true\"]:hover { background: %4; color: %2; }"
          "QPushButton[link=\"true\"] { border: 0; background: transparent; color: %3; padding: 0 8px; font-size: 12px; }"
          "QPushButton[link=\"true\"]:hover { background: %4; }"
          "QPushButton[cardLink=\"true\"] { border: 0; border-radius: 0; background: transparent; text-align: left;"
          "  padding: 0 16px; font-size: 14px; font-weight: 400; height: 48px; }"
          "QPushButton[cardLink=\"true\"][divided=\"true\"] { border-top: 1px solid transparent; }"
          "QPushButton[cardLink=\"true\"]:hover { background: %4; }"
          // The card is 12px round with a 1px border, so its inside corner is 11px.
          "QPushButton[cardLink=\"true\"][edge=\"first\"], QPushButton[cardLink=\"true\"][edge=\"only\"]"
          "  { border-top-left-radius: 11px; border-top-right-radius: 11px; }"
          "QPushButton[cardLink=\"true\"][edge=\"last\"], QPushButton[cardLink=\"true\"][edge=\"only\"]"
          "  { border-bottom-left-radius: 11px; border-bottom-right-radius: 11px; }"
          "QLineEdit#shortcutFilter { background: %10; border: 1px solid transparent; border-radius: 12px; padding: 0 12px 0 4px;"
          "  color: %2; font-size: 13px; }")
          .arg(theme::surface().name(), theme::text().name(), theme::muted().name(),
               theme::rgbaCss(theme::hover()), theme::dangerText().name(), theme::rgbaCss(theme::pressed()))
          .arg(theme::faintText().name(), theme::disabled().name(), theme::bg().name(), theme::raised().name(),
               theme::rgbaCss(theme::secondaryFill()), theme::rgbaCss(theme::secondaryFillHover()));
  css += theme::primaryFillCss(QStringLiteral("QPushButton[primary=\"true\"]"));
  css += QStringLiteral(
             "#updateDot { border-radius: 4px; background: %1; }"
             "#updateDot[state=\"ok\"] { background: %2; }"
             "#updateDot[state=\"new\"] { background: %3; }"
             "#updateDot[state=\"error\"] { background: %4; }")
             .arg(theme::faint().name(), theme::success().name(),
                  theme::accent().name(), theme::danger().name());
  css += QStringLiteral(
             "QScrollArea#settingsScroll { background: transparent; border: 0; }"
             "QScrollArea#settingsScroll > QWidget > QWidget { background: transparent; }") +
         theme::verticalScrollBarCss(true);
  setStyleSheet(css);
  // The back arrows and icon buttons look and behave like the top bar's.
  const QString backCss = chromeToolButtonStyle(true);
  for (QToolButton* button : {backButton_, listBackButton_}) {
    button->setIcon(chromeStrokeIcon(kBackIcon));
    button->setStyleSheet(backCss);
  }
  for (ShortcutRow* row : shortcutRows_) {
    row->resetButton()->setIcon(chromeStrokeIcon(kResetIcon));
    row->resetButton()->setStyleSheet(backCss);
  }
  if (searchAction_) searchAction_->setIcon(chromeStrokeIcon(kSearchIcon, theme::faint()));
  if (whatsNewRow_) whatsNewRow_->setIcon(chromeStrokeIcon(kChevronIcon));
  if (readingPreview_) readingPreview_->update();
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
  repolish(nav_);
  hairline::set(nav_, wide ? theme::HairlineRight : 0);
  // Same column, different measures: a sidebar when wide, the whole page when
  // narrow, where rows are taller for easier tapping.
  nav_->setMaximumWidth(wide ? 220 : QWIDGETSIZE_MAX);
  nav_->setMinimumWidth(wide ? 220 : 0);
  list_->setSpacing(wide ? 1 : 2);
  list_->doItemsLayout();
  navSpacer_->setVisible(wide);
  static_cast<QBoxLayout*>(nav_->layout())->setStretch(nav_->layout()->count() - 1, wide ? 0 : 1);
  const int rowHeight = wide ? 34 : 44;
  list_->setFixedHeight(CategoryCount * (rowHeight + 2 * list_->spacing()) + 2);
  for (QWidget* holder : bodies_) {
    const QPair<int, int> margins = columnMargins(holder, wide ? 32 : 20);
    holder->layout()->setContentsMargins(margins.first, 0, margins.second, 32);
  }
  contentHeader_->layout()->setContentsMargins(wide ? 32 : 12, 12, 12, 8);
  // Narrowing keeps the category on screen; widening shows the list beside it.
  if (narrowing) narrowShowsCategory_ = true;
  showCategory(current_);
  if (!wide && focused && list_ == focused) listBackButton_->setFocus(Qt::OtherFocusReason);
  else if (focusInContent && focused->isVisible()) focused->setFocus(Qt::OtherFocusReason);
}

void SettingsPage::showCategory(Category category) {
  const bool changed = current_ != category;
  current_ = category;
  if (list_->currentRow() != category) {
    const QSignalBlocker blocker(list_);
    list_->setCurrentRow(category);
  }
  pages_->setCurrentIndex(category);
  // Another category's settings rise a little into place.
  if (changed) enterSurface(pages_->currentWidget(), QPointF(0, 6));
  categoryTitle_->setText(categoryMeta(category).name);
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

// A page's left and right margins round its centred column. The column is
// centred in the whole scroll area, scroll bar included, so a page that
// scrolls (Shortcuts) puts it where a page that does not puts it; the right
// margin gives up the scroll bar's width.
QPair<int, int> SettingsPage::columnMargins(QWidget* holder, int side) {
  QWidget* viewport = holder->parentWidget();
  auto* area = viewport ? qobject_cast<QScrollArea*>(viewport->parentWidget()) : nullptr;
  const int full = area ? qMax(holder->width(), area->width()) : holder->width();
  const int bar = full - holder->width();
  const int left = qMax(side, (full - kColumnWidth) / 2);
  const int right = qMax(side - bar, left - bar);
  return {left, qMax(0, right)};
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
  if (event->type() == QEvent::Resize && bodies_.contains(static_cast<QWidget*>(watched))) {
    auto* holder = static_cast<QWidget*>(watched);
    const QPair<int, int> margins = columnMargins(holder, wide_ ? 32 : 20);
    // Queued: changing margins inside a resize would resize again at once.
    const QMargins current = holder->layout()->contentsMargins();
    if (current.left() != margins.first || current.right() != margins.second) {
      QTimer::singleShot(0, holder, [holder, margins] {
        const QMargins now = holder->layout()->contentsMargins();
        if (now.left() != margins.first || now.right() != margins.second)
          holder->layout()->setContentsMargins(margins.first, 0, margins.second, 32);
      });
    }
  }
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
  return QWidget::eventFilter(watched, event);
}

QList<QWidget*> SettingsPage::focusChain() const {
  QList<QWidget*> chain;
  for (QWidget* widget = nextInFocusChain(); widget && widget != this;
       widget = widget->nextInFocusChain()) {
    if (!isAncestorOf(widget) || !widget->isVisibleTo(const_cast<SettingsPage*>(this)) ||
        !widget->isEnabled() || !(widget->focusPolicy() & Qt::TabFocus))
      continue;
    if (!chain.contains(widget)) chain.append(widget);
  }
  return chain;
}

bool SettingsPage::focusNextPrevChild(bool next) {
  // Tab cycles through the page's own controls, like a dialog, so it never
  // lands in the hidden document behind it.
  const QList<QWidget*> chain = focusChain();
  if (chain.isEmpty()) return false;
  const int index = chain.indexOf(QApplication::focusWidget());
  const int count = chain.size();
  const int target = index < 0 ? (next ? 0 : count - 1) : (index + (next ? 1 : -1) + count) % count;
  QWidget* widget = chain.at(target);
  widget->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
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
  const QString title = ui::tr("Vellora %1 已发布").arg(version);
  setAccessibleName(title);
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(theme::kSpaceMd, theme::kSpaceSm, theme::kSpaceSm, theme::kSpaceSm);
  layout->setSpacing(theme::kSpaceSm);
  layout->addWidget(plainLabel(title, this));
  auto* open = actionButton(installable ? ui::tr("立即更新") : ui::tr("查看"), this, theme::controlHeight(), "updateNoticeOpen");
  connect(open, &QPushButton::clicked, this, [this, page, installable] {
    if (installable) emit updateRequested();
    else openUrlOrExplain(this, page);
    emit dismissed();
  });
  layout->addWidget(open);
  auto* close = actionButton(QString(), this, theme::compactControlHeight(), "updateNoticeClose");
  close->setAccessibleName(ui::tr("关闭提示"));
  close->setToolTip(ui::tr("关闭提示"));
  close->setIconSize(QSize(theme::iconSize(), theme::iconSize()));
  close->setFixedSize(theme::compactControlHeight(), theme::compactControlHeight());
  connect(close, &QPushButton::clicked, this, &UpdateNotice::dismissed);
  layout->addWidget(close);
  // Floating, and in from below: it sits in the window's bottom corner.
  setGraphicsEffect(createSurfaceEffect(this, theme::Elevation::Card, QPointF(0, 8)));
  hairline::set(this, theme::HairlineAll, theme::radiusCard());
  applyTheme();
  theme::onColorSchemeChanged(this, &UpdateNotice::applyTheme);
  theme::onWindowActivityChanged(this, &UpdateNotice::applyTheme);
}

void UpdateNotice::applyTheme() {
  setStyleSheet(
      QStringLiteral(
          "#updateNotice { background: %1; border: 1px solid transparent; border-radius: %5px; }"
          "QLabel { color: %2; font-size: 13px; background: transparent; }"
          "QPushButton { border: 0; border-radius: %6px; background: transparent; color: %3;"
          "  padding: 0 12px; font-size: 13px; }"
          "QPushButton:hover { background: %4; color: %2; }"
          "QPushButton:focus { outline: 0; }"
          "QPushButton#updateNoticeOpen { color: %1; font-weight: 500; }"
          "QPushButton#updateNoticeClose { padding: 0; border-radius: %7px; }")
          .arg(theme::raised().name(), theme::text().name(), theme::muted().name(),
               theme::rgbaCss(theme::hover()))
          .arg(theme::radiusCard())
          .arg(theme::radiusControl())
          .arg(theme::radiusRow()) +
      theme::primaryFillCss(QStringLiteral("QPushButton#updateNoticeOpen")));
  if (auto* close = findChild<QPushButton*>(QStringLiteral("updateNoticeClose"))) {
    close->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kClose), theme::muted()));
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
