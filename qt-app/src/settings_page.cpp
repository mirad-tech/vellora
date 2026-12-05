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
#include <QAction>
#include <QIcon>
#include <QLineEdit>
#include <QPainterPath>
#include <QCloseEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QTime>
#include <QTimer>
#include <QResizeEvent>
#include <QTextLayout>
#include <QtMath>

#include <utility>

#include "chrome.h"
#include "shortcuts.h"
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

// ---------------------------------------------------------------- SelectBox

// The open menu: a layer over the window with a soft shadow in its
// transparent margin, one 32 px row per option, the current one checked.
class SelectPopup final : public QWidget {
 public:
  static constexpr int kShadow = 12;  // transparent margin for the shadow
  static constexpr int kPad = 4;
  static constexpr int kRow = 32;

  // A child of the window rather than a top-level popup, so the rounded
  // corners and shadow need no window compositor (plain X11 draws a
  // translucent popup's margin black).
  explicit SelectPopup(SelectBox* owner) : QWidget(owner->window()), owner_(owner) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setAttribute(Qt::WA_Hover, true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    qApp->installEventFilter(this);
    setAccessibleName(owner->accessibleName());
    hovered_ = owner->current();
    // At least as wide as the button; wider only for an option in medium
    // weight (the checked one) that would not fit.
    const QFontMetrics metrics(theme::uiFont(13, QFont::Medium));
    int width = owner->width();
    for (const QString& label : owner->labels_) width = qMax(width, metrics.horizontalAdvance(label) + 10 + 32 + 2 * kPad);
    menuSize_ = QSize(width, 2 * kPad + kRow * owner->count() + (owner->count() - 1));
    resize(menuSize_ + QSize(2 * kShadow, 2 * kShadow));
  }

  void place() {
    // Right-aligned under the button, 4 px apart; above it when the window
    // has no room below.
    QWidget* host = parentWidget();
    const QPoint topRight = owner_->mapTo(host, QPoint(owner_->width(), 0));
    int x = topRight.x() - menuSize_.width();
    int y = topRight.y() + owner_->height() + 4;
    if (y + menuSize_.height() > host->height() - 8 && topRight.y() - 4 - menuSize_.height() >= 8)
      y = topRight.y() - 4 - menuSize_.height();
    x = qBound(8, x, qMax(8, host->width() - menuSize_.width() - 8));
    move(x - kShadow, y - kShadow);
    raise();
  }

 protected:
  QRect rowRect(int index) const {
    return QRect(kShadow + kPad, kShadow + kPad + index * (kRow + 1), menuSize_.width() - 2 * kPad, kRow);
  }
  int rowAt(const QPoint& pos) const {
    if (!owner_) return -1;
    for (int i = 0; i < owner_->count(); ++i)
      if (rowRect(i).contains(pos)) return i;
    return -1;
  }
  void paintEvent(QPaintEvent*) override {
    if (!owner_) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF menu(kShadow, kShadow, menuSize_.width(), menuSize_.height());
    // A soft shadow from stacked faint layers, offset downwards, then the
    // menu with its 1 px line.
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, theme::isDark() ? 16 : 6));
    for (int i = 1; i <= 8; ++i) {
      const qreal spread = i * 1.25;
      painter.drawRoundedRect(menu.adjusted(-spread * 0.6, -spread * 0.2, spread * 0.6, spread), 10 + spread, 10 + spread);
    }
    painter.setBrush(theme::raised());
    painter.setPen(QPen(theme::borderStrong(), 1));
    painter.drawRoundedRect(menu.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    for (int i = 0; i < owner_->count(); ++i) {
      const QRect row = rowRect(i);
      if (i == hovered_) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(theme::hover());
        painter.drawRoundedRect(row, 6, 6);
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
    if (row >= 0 && row != hovered_) { hovered_ = row; update(); }
  }
  // Keep the press: an ignored press goes on to the window, where the
  // outside-click filter below would close the menu before the release
  // picks the option.
  void mousePressEvent(QMouseEvent* event) override { event->accept(); }
  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) return;
    const int row = rowAt(event->position().toPoint());
    if (row >= 0) choose(row);
  }
  void keyPressEvent(QKeyEvent* event) override {
    if (!owner_) { close(); return; }
    const int last = owner_->count() - 1;
    switch (event->key()) {
      case Qt::Key_Down: hovered_ = hovered_ >= last ? 0 : hovered_ + 1; update(); break;
      case Qt::Key_Up: hovered_ = hovered_ <= 0 ? last : hovered_ - 1; update(); break;
      case Qt::Key_Home: hovered_ = 0; update(); break;
      case Qt::Key_End: hovered_ = last; update(); break;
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
};

SelectBox::SelectBox(const QStringList& labels, QWidget* parent)
    : QAbstractButton(parent), labels_(labels.isEmpty() ? QStringList{QString()} : labels) {
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setAttribute(Qt::WA_Hover, true);
  setFixedSize(sizeHint());
  setText(labels_.value(current_));
  setAccessibleDescription(text());
  connect(this, &QAbstractButton::clicked, this, [this] {
    if (isOpen()) popup_->close();
    else openPopup();
  });
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, [this] { update(); });
  }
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

void SelectBox::openPopup() {
  if (isOpen() || !isEnabled()) return;
  popup_ = new SelectPopup(this);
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
  // Same surface as the page's secondary buttons. Keyboard focus shows as the
  // hover fill, never as a coloured ring.
  const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  painter.setPen(QPen(theme::borderStrong(), 1));
  painter.setBrush(theme::raised());
  painter.drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
  if (underMouse() || hasFocus() || isOpen() || isDown()) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(isDown() ? theme::pressed() : theme::hover());
    painter.drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
  }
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
      openPopup();
      event->accept();
      return;
    default: break;
  }
  QAbstractButton::keyPressEvent(event);
}

void SelectBox::enterEvent(QEnterEvent* event) {
  QAbstractButton::enterEvent(event);
  update();
}

void SelectBox::leaveEvent(QEvent* event) {
  QAbstractButton::leaveEvent(event);
  update();
}

void SelectBox::focusInEvent(QFocusEvent* event) {
  QAbstractButton::focusInEvent(event);
  update();
}

void SelectBox::focusOutEvent(QFocusEvent* event) {
  QAbstractButton::focusOutEvent(event);
  update();
}

// ---------------------------------------------------------------- page parts

namespace {

const QString kBackIcon = QStringLiteral("<path d='M16 10H4m5-5-5 5 5 5'/>");
const QString kResetIcon = QStringLiteral("<path d='M4 10a6 6 0 1 0 1.8-4.3M4 3.5V7h3.5'/>");
const QString kSearchIcon = QStringLiteral("<circle cx='9' cy='9' r='5.5'/><path d='m13 13 3.5 3.5'/>");

// Category icons in the toolbar's 20-unit, 1.5 px stroke. %1 is the colour,
// for the one shape that is filled.
QString categoryIconBody(SettingsPage::Category category) {
  switch (category) {
    case SettingsPage::Appearance:
      return QStringLiteral("<circle cx='10' cy='10' r='6.5'/><path d='M10 3.5a6.5 6.5 0 0 0 0 13Z' fill='%1'/>");
    case SettingsPage::Editing:
      return QStringLiteral("<path d='M12.5 4.5 15.5 7.5 7.5 15.5H4.5v-3Z'/><path d='m11 6 3 3'/>");
    case SettingsPage::Interface:
      return QStringLiteral("<rect x='3' y='4' width='14' height='12' rx='2'/><path d='M3 8h14M7.5 8v8'/>");
    case SettingsPage::Shortcuts:
      return QStringLiteral("<rect x='2.5' y='5.5' width='15' height='9' rx='1.5'/>"
                            "<path d='M5.5 8.5h1M9.5 8.5h1M13.5 8.5h1M7 11.5h6'/>");
    case SettingsPage::Updates:
      return QStringLiteral("<path d='M16 10a6 6 0 1 1-1.8-4.3M16 3.5V7h-3.5'/>");
    case SettingsPage::About:
      return QStringLiteral("<circle cx='10' cy='10' r='6.5'/><path d='M10 9v4.5M10 6.6v.1'/>");
    case SettingsPage::CategoryCount: break;
  }
  return QString();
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
    layout_->setContentsMargins(indented ? 32 : 16, 12, 16, 12);
    layout_->setSpacing(16);
    auto* textBox = new QWidget(this);
    auto* textLayout = new QVBoxLayout(textBox);
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    label_ = new QLabel(text, textBox);
    label_->setProperty(indented ? "rowLabelMuted" : "rowLabel", true);
    label_->setTextFormat(Qt::PlainText);
    label_->setWordWrap(true);
    label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (control) label_->setBuddy(control);
    textLayout->addWidget(label_);
    description_ = new QLabel(description, textBox);
    description_->setProperty("hint", true);
    description_->setTextFormat(Qt::PlainText);
    description_->setWordWrap(true);
    description_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    description_->setVisible(!description.isEmpty());
    textLayout->addWidget(description_);
    textBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    textBox_ = textBox;
    layout_->addWidget(textBox, 1);
    if (control) {
      control->setParent(this);
      layout_->addWidget(control, 0, Qt::AlignRight | Qt::AlignVCenter);
    }
  }
  QLabel* description() const { return description_; }

 protected:
  void showEvent(QShowEvent* event) override {
    QWidget::showEvent(event);
    refit();
  }
  // Stacked, the wrapped text needs its full height above the control.
  void refit() {
    const bool stacked = layout_->direction() == QBoxLayout::TopToBottom;
    const QMargins margins = layout_->contentsMargins();
    const int height = stacked ? textBox_->layout()->totalHeightForWidth(width() - margins.left() - margins.right()) : 0;
    if (textBox_->minimumHeight() != height) textBox_->setMinimumHeight(height);
  }
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    if (!control_) return;
    refit();
    // The text keeps at least 160 px (about eight Chinese characters).
    const bool stacked = width() < control_->sizeHint().width() + layout_->spacing() + 160 + 32;
    const auto direction = stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (layout_->direction() == direction) return;
    layout_->setDirection(direction);
    layout_->setSpacing(stacked ? 8 : 16);
    layout_->setAlignment(control_, stacked ? (Qt::AlignLeft | Qt::AlignVCenter)
                                            : (Qt::AlignRight | Qt::AlignVCenter));
    // The row is now taller (or shorter): the card lays out again.
    layout_->invalidate();
    updateGeometry();
    refit();
  }

 private:
  QBoxLayout* layout_ = nullptr;
  QLabel* label_ = nullptr;
  QLabel* description_ = nullptr;
  QWidget* textBox_ = nullptr;
  QWidget* control_ = nullptr;
};

// Rows on a card are separated by hairlines: every row but the first visible
// one draws its top border.
void updateRowDividers(QWidget* card) {
  bool first = true;
  for (QObject* child : card->children()) {
    auto* widget = qobject_cast<QWidget*>(child);
    if (!widget || !widget->property("cardRow").toBool()) continue;
    if (widget->isHidden()) continue;
    const bool divided = !first;
    if (widget->property("divided").toBool() != divided) {
      widget->setProperty("divided", divided);
      widget->style()->unpolish(widget);
      widget->style()->polish(widget);
    }
    first = false;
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
    const QRectF box = QRectF(option.rect).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool wide = page_->isWide();
    const bool chosen = wide && index.row() == list_->currentRow();
    const bool hovered = option.state & QStyle::State_MouseOver;
    if (chosen || hovered) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(chosen ? theme::pressed() : theme::hover());
      painter->drawRoundedRect(box, theme::radiusControl(), theme::radiusControl());
    }
    const QColor iconColour = chosen ? theme::text() : theme::muted();
    const QString body = categoryIconBody(static_cast<SettingsPage::Category>(index.row())).replace(QStringLiteral("%1"), iconColour.name());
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

QToolButton* iconButton(QWidget* parent, const QString& name) {
  auto* button = new QToolButton(parent);
  button->setAccessibleName(name);
  button->setToolTip(name);
  button->setIconSize(QSize(16, 16));
  button->setFixedSize(32, 32);
  button->setCursor(Qt::PointingHandCursor);
  button->setFocusPolicy(Qt::StrongFocus);
  return button;
}

// Key caps for a combination: "Ctrl+Shift+E" as three small keys.
void paintKeyCaps(QPainter* painter, const QRect& area, const QStringList& parts, bool alignRight,
                  const QColor& text, const QColor& border, const QColor& fill) {
  const QFont font = theme::uiFont(12, QFont::Medium);
  painter->setFont(font);
  const QFontMetrics metrics(font);
  constexpr int kGap = 4;
  constexpr int kHeight = 22;
  int total = 0;
  auto widthOf = [&](const QString& part) {
    return part == QStringLiteral("/") ? metrics.horizontalAdvance(part) + 4
                                       : qMax(22, metrics.horizontalAdvance(part) + 14);
  };
  for (const QString& part : parts) total += widthOf(part) + kGap;
  total -= kGap;
  int x = alignRight ? area.right() - total + 1 : area.left();
  const int y = area.center().y() - kHeight / 2 + 1;
  for (const QString& part : parts) {
    const int w = widthOf(part);
    if (part == QStringLiteral("/")) {
      painter->setPen(theme::faint());
      painter->drawText(QRect(x, y, w, kHeight), Qt::AlignCenter, part);
      x += w + kGap;
      continue;
    }
    const QRectF cap(x + 0.5, y + 0.5, w - 1, kHeight - 1);
    painter->setPen(QPen(border, 1));
    painter->setBrush(fill);
    painter->drawRoundedRect(cap, 5, 5);
    painter->setPen(text);
    painter->drawText(QRect(x, y, w, kHeight), Qt::AlignCenter, part);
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
    int total = 0;
    for (const QString& part : parts_)
      total += (part == QStringLiteral("/") ? metrics.horizontalAdvance(part) + 4
                                           : qMax(22, metrics.horizontalAdvance(part) + 14)) + 4;
    return QSize(total, 30);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintKeyCaps(&painter, rect(), parts_, true, theme::faint(), theme::border(), theme::surface());
  }

 private:
  QStringList parts_;
};

}  // namespace

// ---------------------------------------------------------------- ThemeTile

// One of the three theme choices, drawn as a small window in that theme.
class ThemeTile final : public QAbstractButton {
 public:
  ThemeTile(const QString& text, int kind, QWidget* parent) : QAbstractButton(parent), kind_(kind) {
    setText(text);
    setAccessibleName(text);
    setCheckable(true);
    setAutoExclusive(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover, true);
    setMinimumSize(96, 104);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }
  QSize sizeHint() const override { return QSize(176, 104); }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // 3 px all round for the focus outline drawn outside the thumbnail.
    const QRectF thumb(3, 3, width() - 6, 74);
    const QColor lightBg("#fcfcfb"), lightLine("#d9d9d5"), lightStrong("#52514e");
    const QColor darkBg("#1e1e1c"), darkLine("#3a3a37"), darkStrong("#a3a29e");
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
    const bool focusVisible = hasFocus() && keyboardFocus_;
    QPen pen = isChecked() ? QPen(theme::text(), 2) : QPen(underMouse() ? theme::borderStrong() : theme::border(), 1);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const qreal inset = pen.widthF() / 2;
    painter.drawRoundedRect(thumb.adjusted(inset - 0.5, inset - 0.5, 0.5 - inset, 0.5 - inset), 8, 8);
    // Keyboard focus, checked or not: a neutral outline 2 px outside the
    // thumbnail, never a coloured ring.
    if (focusVisible) {
      painter.setPen(QPen(theme::faint(), 1.5));
      painter.drawRoundedRect(thumb.adjusted(-2.25, -2.25, 2.25, 2.25), 10, 10);
    }
    painter.setPen(isChecked() ? theme::text() : theme::muted());
    painter.setFont(theme::uiFont(13, isChecked() ? QFont::Medium : QFont::Normal));
    painter.drawText(QRect(0, 82, width(), 20), Qt::AlignCenter, text());
  }
  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      click();
      return;
    }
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
    QAbstractButton::keyPressEvent(event);
  }

  void focusInEvent(QFocusEvent* event) override {
    // Only keyboard focus is outlined; a click already shows the choice.
    keyboardFocus_ = event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason ||
                     event->reason() == Qt::ShortcutFocusReason;
    QAbstractButton::focusInEvent(event);
  }
  void mousePressEvent(QMouseEvent* event) override {
    keyboardFocus_ = false;
    QAbstractButton::mousePressEvent(event);
  }

 private:
  int kind_;
  bool keyboardFocus_ = false;
};

// ---------------------------------------------------------------- ShortcutRow

// The key caps of one action. Clicking starts recording: the next key press
// becomes the new shortcut, Esc cancels and Backspace clears.
class KeyCapsButton final : public QAbstractButton {
 public:
  explicit KeyCapsButton(QWidget* parent) : QAbstractButton(parent) {
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover, true);
    setFixedHeight(30);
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
      const QString text = recording_ ? ui::tr("按下新快捷键…") : ui::tr("未设置");
      return QSize(metrics.horizontalAdvance(text) + 24, 30);
    }
    int total = 0;
    for (const QString& part : keyParts(combination_)) total += qMax(22, metrics.horizontalAdvance(part) + 14) + 4;
    return QSize(total - 4 + 12, 30);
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
      painter.setPen(theme::faint());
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
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      click();
      return;
    }
    QAbstractButton::keyPressEvent(event);
  }
  void focusOutEvent(QFocusEvent* event) override {
    QAbstractButton::focusOutEvent(event);
    if (recording_ && onKey && event->reason() != Qt::PopupFocusReason) {
      QKeyEvent cancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
      onKey(&cancel);
    }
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
    name_ = new QLabel(shortcuts::name(action), this);
    name_->setProperty("rowLabel", true);
    name_->setTextFormat(Qt::PlainText);
    // Clicks on the name reach the row, which starts recording.
    name_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    line->addWidget(name_);
    tag_ = new QLabel(this);
    tag_->setObjectName(QStringLiteral("shortcutTag"));
    tag_->setTextFormat(Qt::PlainText);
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
    reset_ = iconButton(this, ui::tr("恢复默认"));
    reset_->setFixedSize(28, 28);
    line->addWidget(reset_);
    outer->addLayout(line);
    conflict_ = new QWidget(this);
    auto* conflictLayout = new QHBoxLayout(conflict_);
    conflictLayout->setContentsMargins(0, 0, 0, 2);
    conflictLayout->setSpacing(8);
    message_ = new QLabel(conflict_);
    message_->setObjectName(QStringLiteral("shortcutConflict"));
    message_->setTextFormat(Qt::PlainText);
    message_->setWordWrap(true);
    message_->setCursor(Qt::ArrowCursor);
    conflictLayout->addWidget(message_, 1);
    replace_ = new QPushButton(ui::tr("改到这里"), conflict_);
    replace_->setFixedHeight(26);
    replace_->setCursor(Qt::PointingHandCursor);
    conflictLayout->addWidget(replace_);
    dismiss_ = new QPushButton(ui::tr("取消"), conflict_);
    dismiss_->setProperty("link", true);
    dismiss_->setFixedHeight(26);
    dismiss_->setCursor(Qt::PointingHandCursor);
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
  QString combinationText() const { return combination_; }

  void display(const QMap<QString, QString>& overrides) {
    const QList<QKeyCombination> list = shortcuts::bindings(action_, overrides);
    QStringList texts;
    for (const QKeyCombination& combination : list) texts.append(shortcuts::toText(combination));
    combination_ = texts.value(0);
    const bool changed = overrides.contains(id());
    QStringList defaultTexts;
    for (const QKeyCombination& combination : shortcuts::defaults(action_))
      defaultTexts.append(shortcuts::toText(combination));
    keys_->setCombination(texts.join(QStringLiteral(" / ")).isEmpty() ? QString() : texts.value(0), changed);
    if (texts.size() > 1) keys_->setToolTip(texts.join(QStringLiteral("  ")));
    tag_->setText(ui::tr("默认 %1").arg(defaultTexts.isEmpty() ? ui::tr("无") : defaultTexts.first()));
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

// A scaled-down page for the reading width preview. The paragraph is laid out
// at the real text size and the real column width, then drawn smaller so the
// widest setting fills the box: its line breaks and words per line match the
// document, and switching widths visibly widens or narrows the column.
class WidthPreview final : public QWidget {
 public:
  explicit WidthPreview(const QString& text, QWidget* parent) : QWidget(parent), text_(text) {
    setObjectName(QStringLiteral("widthPreview"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(ui::tr("阅读宽度预览"));
  }
  void setLayoutParameters(int columnWidth, qreal textScale) {
    columnWidth_ = columnWidth;
    textScale_ = textScale;
    relayout();
  }
  qreal drawScale() const { return width() > 0 ? width() / qreal(kWidest) : 0; }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    updateHeight();
  }
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const qreal scale = drawScale();
    if (scale <= 0) return;
    const qreal column = columnWidth_ * scale;
    const qreal left = (width() - column) / 2;
    // The window edges, then the text column the document uses.
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::hover());
    painter.drawRoundedRect(QRectF(0, 0, width(), height()), 4, 4);
    painter.setBrush(theme::bg());
    painter.drawRect(QRectF(left, 0, column, height()));
    painter.setPen(theme::text());
    painter.translate(left + textInset() * scale, kPadding);
    painter.scale(scale, scale);
    for (int i = 0; i < lines_.size(); ++i) {
      const QPointF origin(0, i * lineHeight() + (lineHeight() - metrics().height()) / 2 + metrics().ascent());
      painter.setFont(font());
      painter.drawText(origin, lines_.at(i));
    }
  }

 private:
  static constexpr int kWidest = 1000;
  static constexpr int kPadding = 8;
  // The setting being previewed, not the scale the document uses right now.
  QFont font() const {
    QFont body = theme::bodyFont(16);
    body.setPixelSize(qRound(16 * textScale_));
    return body;
  }
  QFontMetricsF metrics() const { return QFontMetricsF(font()); }
  qreal lineHeight() const { return 28 * textScale_; }
  // The document keeps this much space on each side of the text column.
  static int textInset() { return theme::documentPaddingInline(); }
  void relayout() {
    lines_.clear();
    QTextLayout layout(text_, font());
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(option);
    layout.beginLayout();
    for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
      line.setLineWidth(qMax(160, columnWidth_ - 2 * textInset()));
      lines_.append(text_.mid(line.textStart(), line.textLength()).trimmed());
    }
    layout.endLayout();
    updateHeight();
    update();
  }
  void updateHeight() {
    const int wanted = qCeil(lines_.size() * lineHeight() * drawScale()) + 2 * kPadding;
    if (height() != wanted) setFixedHeight(wanted);
  }

  QString text_;
  int columnWidth_ = 800;
  qreal textScale_ = 1;
  QStringList lines_;
};

// ---------------------------------------------------------------- SettingsPage

QString SettingsPage::categoryName(Category category) {
  switch (category) {
    case Appearance: return ui::tr("外观");
    case Editing: return ui::tr("编辑");
    case Interface: return ui::tr("界面");
    case Shortcuts: return ui::tr("快捷键");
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

  // ---- Category column: back to the document, title, list; reset and the
  // version at the foot.
  nav_ = new QWidget(this);
  nav_->setObjectName(QStringLiteral("settingsNav"));
  nav_->setAttribute(Qt::WA_StyledBackground, true);
  auto* navLayout = new QVBoxLayout(nav_);
  navLayout->setContentsMargins(0, 0, 0, 0);
  navLayout->setSpacing(0);
  auto* navHeader = new QWidget(nav_);
  auto* navHeaderLayout = new QHBoxLayout(navHeader);
  navHeaderLayout->setContentsMargins(12, 14, 12, 10);
  navHeaderLayout->setSpacing(6);
  backButton_ = iconButton(navHeader, ui::tr("返回文档"));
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
  listBoxLayout->setContentsMargins(8, 0, 8, 0);
  listBoxLayout->setSpacing(0);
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
  auto* footerLayout = new QVBoxLayout(footer);
  footerLayout->setContentsMargins(8, 8, 8, 12);
  footerLayout->setSpacing(2);
  resetButton_ = new QPushButton(ui::tr("恢复默认设置"), footer);
  resetButton_->setObjectName(QStringLiteral("resetButton"));
  resetButton_->setProperty("ghost", true);
  resetButton_->setFixedHeight(32);
  resetButton_->setCursor(Qt::PointingHandCursor);
  connect(resetButton_, &QPushButton::clicked, this, [this] {
    const app_settings::Preferences defaults;
    if (preferences_ == defaults) return;
    // Every setting, custom shortcuts included, and there is no undo: ask first.
    if (ModalDialog::ask(this, ui::tr("恢复默认设置"),
                         ui::tr("所有设置都会恢复为默认值，包括自定义的快捷键和界面语言。此操作无法撤销。"),
                         ui::tr("恢复默认"), ui::tr("取消"), true) != 2)
      return;
    setPreferences(defaults);
    publish();
  });
  footerLayout->addWidget(resetButton_);
  const QString version = QCoreApplication::applicationVersion();
  versionFooter_ = new QLabel(QStringLiteral("Vellora %1").arg(version.isEmpty() ? QStringLiteral("-") : version), footer);
  versionFooter_->setObjectName(QStringLiteral("versionFooter"));
  versionFooter_->setTextFormat(Qt::PlainText);
  versionFooter_->setContentsMargins(12, 4, 12, 0);
  footerLayout->addWidget(versionFooter_);
  navLayout->addWidget(footer);
  navLayout->addStretch(0);
  outer->addWidget(nav_);

  // ---- Content: a back arrow when narrow, then the category's own title,
  // lede and cards, scrolling on their own.
  contentPane_ = new QWidget(this);
  contentPane_->setObjectName(QStringLiteral("settingsContent"));
  auto* contentLayout = new QVBoxLayout(contentPane_);
  contentLayout->setContentsMargins(0, 0, 0, 0);
  contentLayout->setSpacing(0);
  contentHeader_ = new QWidget(contentPane_);
  auto* contentHeaderLayout = new QHBoxLayout(contentHeader_);
  contentHeaderLayout->setContentsMargins(12, 12, 12, 0);
  contentHeaderLayout->setSpacing(8);
  listBackButton_ = iconButton(contentHeader_, ui::tr("返回设置列表"));
  listBackButton_->setObjectName(QStringLiteral("settingsListBackButton"));
  connect(listBackButton_, &QToolButton::clicked, this, &SettingsPage::showCategoryList);
  contentHeaderLayout->addWidget(listBackButton_);
  // The category's name is the page's own heading; this label only names
  // it for assistive technology.
  categoryTitle_ = new QLabel(contentHeader_);
  categoryTitle_->setObjectName(QStringLiteral("categoryTitle"));
  categoryTitle_->setTextFormat(Qt::PlainText);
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
  if (auto* hints = QGuiApplication::styleHints()) {
    connect(hints, &QStyleHints::colorSchemeChanged, this, &SettingsPage::applyTheme);
  }
  wide_ = width() >= kWideWidth;
  updateLayoutMode(true);
  showCategory(Appearance);
}

QString pageLede(SettingsPage::Category category) {
  switch (category) {
    case SettingsPage::Appearance: return ui::tr("主题、字号和阅读宽度。改动立即生效。");
    case SettingsPage::Editing: return ui::tr("保存、打开方式和文件操作。");
    case SettingsPage::Interface: return ui::tr("阅读时的行为、启动方式和界面语言。");
    case SettingsPage::Shortcuts: return ui::tr("点击快捷键即可修改。按 Esc 取消，按 Backspace 清除。");
    case SettingsPage::Updates: return ui::tr("从 GitHub Releases 获取新版本。");
    case SettingsPage::About: return ui::tr("版本、设置保存位置和项目链接。");
    case SettingsPage::CategoryCount: break;
  }
  return QString();
}

QWidget* SettingsPage::buildPage(Category category, QVBoxLayout** layoutOut, QWidget* headerAction) {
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
  holderLayout->setContentsMargins(32, 0, 32, 32);
  holderLayout->setSpacing(0);
  // One readable column, centred (side margins follow the width, see
  // eventFilter), never wider than 584 px however wide the window.
  holder->installEventFilter(this);
  auto* body = new QWidget(holder);
  body->setObjectName(QStringLiteral("settingsColumn"));
  auto* columnLayout = new QVBoxLayout(body);
  columnLayout->setContentsMargins(0, 0, 0, 0);
  columnLayout->setSpacing(0);
  auto* header = new QWidget(body);
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(0, 28, 0, 0);
  headerLayout->setSpacing(16);
  auto* titles = new QWidget(header);
  auto* titlesLayout = new QVBoxLayout(titles);
  titlesLayout->setContentsMargins(0, 0, 0, 0);
  titlesLayout->setSpacing(6);
  auto* pageTitle = new QLabel(categoryName(category), titles);
  pageTitle->setObjectName(QStringLiteral("pageTitle"));
  pageTitle->setTextFormat(Qt::PlainText);
  titlesLayout->addWidget(pageTitle);
  auto* lede = new QLabel(pageLede(category), titles);
  lede->setObjectName(QStringLiteral("pageLede"));
  lede->setTextFormat(Qt::PlainText);
  lede->setWordWrap(true);
  lede->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  titlesLayout->addWidget(lede);
  titles->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  headerLayout->addWidget(titles, 1);
  if (headerAction) {
    headerAction->setParent(header);
    headerLayout->addWidget(headerAction, 0, Qt::AlignTop);
  }
  columnLayout->addWidget(header);
  columnLayout->addSpacing(20);
  auto* layout = new QVBoxLayout;
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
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
  // Title and card share one box, so hiding a section (a shortcut search)
  // also removes the space above it.
  auto* box = new QWidget(parent);
  box->setObjectName(QStringLiteral("sectionBox"));
  auto* boxLayout = new QVBoxLayout(box);
  boxLayout->setContentsMargins(0, 0, 0, 0);
  boxLayout->setSpacing(0);
  box->setProperty("spaced", layout->count() > 0);
  if (layout->count() > 0) boxLayout->setContentsMargins(0, 24, 0, 0);
  if (!title.isEmpty()) {
    auto* label = new QLabel(title, box);
    label->setProperty("sectionTitle", true);
    label->setTextFormat(Qt::PlainText);
    label->setContentsMargins(4, 0, 0, 8);
    boxLayout->addWidget(label);
  }
  auto* card = new QFrame(box);
  card->setObjectName(QStringLiteral("card"));
  card->setAttribute(Qt::WA_StyledBackground, true);
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(0, 0, 0, 0);
  cardLayout->setSpacing(0);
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

// ---- Appearance: theme tiles, then reading size and width with a preview.
void SettingsPage::buildAppearance() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Appearance, &layout);
  QWidget* card = section(body, layout, ui::tr("主题"));
  auto* tiles = new QWidget(card);
  tiles->setObjectName(QStringLiteral("themeChoice"));
  tiles->setAccessibleName(ui::tr("主题"));
  auto* tilesLayout = new QHBoxLayout(tiles);
  tilesLayout->setContentsMargins(12, 12, 12, 10);
  tilesLayout->setSpacing(10);
  const QStringList names{ui::tr("跟随系统"), ui::tr("浅色"), ui::tr("深色")};
  for (int i = 0; i < names.size(); ++i) {
    auto* tile = new ThemeTile(names[i], i, tiles);
    tile->setObjectName(QStringLiteral("themeTile%1").arg(i));
    connect(tile, &ThemeTile::clicked, this, [this, i] {
      if (updating_) return;
      preferences_.theme = static_cast<app_settings::ThemeChoice>(i);
      for (int j = 0; j < themeTiles_.size(); ++j) themeTiles_[j]->setChecked(j == i);
      publish();
    });
    themeTiles_.append(tile);
    tilesLayout->addWidget(tile);
  }
  card->layout()->addWidget(tiles);

  card = section(body, layout, ui::tr("阅读"));
  textSize_ = new SelectBox({ui::tr("小"), ui::tr("标准"), ui::tr("大"), ui::tr("特大")}, card);
  textSize_->setObjectName(QStringLiteral("textSizeChoice"));
  textSize_->setAccessibleName(ui::tr("字号"));
  connect(textSize_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.textSize = static_cast<app_settings::TextSize>(index);
    refreshPreview();
    publish();
  });
  addRow(card, ui::tr("字号"), ui::tr("文档正文的文字大小"), textSize_);
  readingWidth_ = new SelectBox({ui::tr("窄"), ui::tr("标准"), ui::tr("宽")}, card);
  readingWidth_->setObjectName(QStringLiteral("readingWidthChoice"));
  readingWidth_->setAccessibleName(ui::tr("阅读宽度"));
  connect(readingWidth_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.readingWidth = static_cast<app_settings::ReadingWidth>(index);
    refreshPreview();
    publish();
  });
  addRow(card, ui::tr("阅读宽度"), ui::tr("正文每行的最大宽度"), readingWidth_);
  auto* previewRow = new QWidget(card);
  previewRow->setAttribute(Qt::WA_StyledBackground, true);
  previewRow->setProperty("cardRow", true);
  auto* previewRowLayout = new QVBoxLayout(previewRow);
  previewRowLayout->setContentsMargins(16, 12, 16, 12);
  auto* previewBox = new QFrame(previewRow);
  previewBox->setObjectName(QStringLiteral("previewBox"));
  auto* previewLayout = new QVBoxLayout(previewBox);
  previewLayout->setContentsMargins(16, 12, 16, 14);
  previewLayout->setSpacing(4);
  auto* previewTitle = new QLabel(ui::tr("预览"), previewBox);
  previewTitle->setObjectName(QStringLiteral("previewTitle"));
  previewLayout->addWidget(previewTitle);
  preview_ = new QLabel(ui::tr("Vellora 是一个原生的 Markdown 编辑器。"), previewBox);
  preview_->setObjectName(QStringLiteral("previewText"));
  preview_->setTextFormat(Qt::PlainText);
  previewLayout->addWidget(preview_);
  previewLayout->addSpacing(6);
  widthPreview_ = new WidthPreview(
      ui::tr("Markdown 是一种轻量的标记语言，用简单的符号写出标题、列表和链接。在这里调整字号和阅读宽度时，"
             "这段文字会按正文的实际排版换行：宽度越大，每行容纳的字越多，行数越少。"),
      previewBox);
  previewLayout->addWidget(widthPreview_);
  previewRowLayout->addWidget(previewBox);
  card->layout()->addWidget(previewRow);
  updateRowDividers(card);
}

// ---- Editing: saving, files changed elsewhere, the opening view, deleting.
void SettingsPage::buildEditing() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Editing, &layout);
  QWidget* card = section(body, layout, ui::tr("保存"));
  autoSave_ = new SelectBox({ui::tr("关闭"), ui::tr("输入停顿后"), ui::tr("离开时")}, card);
  autoSave_->setObjectName(QStringLiteral("autoSaveChoice"));
  autoSave_->setAccessibleName(ui::tr("自动保存"));
  connect(autoSave_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.autoSave = static_cast<app_settings::AutoSave>(index);
    refreshEditingDescriptions();
    publish();
  });
  addRow(card, ui::tr("自动保存"), QStringLiteral(" "), autoSave_, &autoSaveHint_);
  autoSaveDelay_ = new SelectBox({ui::tr("%1 秒").arg(1), ui::tr("%1 秒").arg(3), ui::tr("%1 秒").arg(10)}, card);
  autoSaveDelay_->setObjectName(QStringLiteral("autoSaveDelayChoice"));
  autoSaveDelay_->setAccessibleName(ui::tr("停顿时长"));
  connect(autoSaveDelay_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.autoSaveDelaySeconds = index == 0 ? 1 : index == 2 ? 10 : 3;
    publish();
  });
  delayRow_ = addRow(card, ui::tr("停顿时长"), QString(), autoSaveDelay_, nullptr, true);
  externalChange_ = new SelectBox({ui::tr("询问"), ui::tr("自动重新加载")}, card);
  externalChange_->setObjectName(QStringLiteral("externalChangeChoice"));
  externalChange_->setAccessibleName(ui::tr("文件被其他程序修改时"));
  connect(externalChange_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.externalChange = static_cast<app_settings::ExternalChange>(index);
    publish();
  });
  addRow(card, ui::tr("文件被其他程序修改时"), ui::tr("有未保存的更改时总会先询问，不会覆盖你的草稿。"),
         externalChange_);

  card = section(body, layout, ui::tr("打开与删除"));
  defaultView_ = new SelectBox({ui::tr("文档"), ui::tr("源码"), ui::tr("记住上次")}, card);
  defaultView_->setObjectName(QStringLiteral("defaultViewChoice"));
  defaultView_->setAccessibleName(ui::tr("默认查看方式"));
  connect(defaultView_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.defaultView = static_cast<app_settings::DefaultView>(index);
    publish();
  });
  addRow(card, ui::tr("默认查看方式"), QStringLiteral(" "), defaultView_, &defaultViewHint_);
  moveToTrash_ = new ToggleSwitch(card);
  moveToTrash_->setObjectName(QStringLiteral("moveToTrashToggle"));
  moveToTrash_->setAccessibleName(ui::trTrash("删除文件时移到回收站"));
  connect(moveToTrash_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.moveToTrash = on;
    refreshEditingDescriptions();
    publish();
  });
  addRow(card, ui::trTrash("删除文件时移到回收站"), QStringLiteral(" "), moveToTrash_, &trashHint_);
}

void SettingsPage::refreshEditingDescriptions() {
  const QString save = shortcuts::toText(shortcuts::sequence(shortcuts::Action::Save).isEmpty()
                                             ? QKeyCombination()
                                             : shortcuts::sequence(shortcuts::Action::Save)[0]);
  switch (preferences_.autoSave) {
    case app_settings::AutoSave::Off:
      autoSaveHint_->setText(save.isEmpty() ? ui::tr("只在手动保存时保存。")
                                            : ui::tr("只能按 %1 手动保存。").arg(save));
      break;
    case app_settings::AutoSave::AfterPause: autoSaveHint_->setText(ui::tr("停止输入一段时间后自动保存。")); break;
    case app_settings::AutoSave::OnLeave:
      autoSaveHint_->setText(ui::tr("切换文件、切到别的窗口或关闭时保存。"));
      break;
  }
  delayRow_->setVisible(preferences_.autoSave == app_settings::AutoSave::AfterPause);
  updateRowDividers(delayRow_->parentWidget());
  const QString mode = shortcuts::toText(shortcuts::sequence(shortcuts::Action::ToggleMode).isEmpty()
                                             ? QKeyCombination()
                                             : shortcuts::sequence(shortcuts::Action::ToggleMode)[0]);
  defaultViewHint_->setText(mode.isEmpty() ? ui::tr("打开文档时使用的视图。")
                                           : ui::tr("打开文档时使用的视图，可随时按 %1 切换。").arg(mode));
  trashHint_->setText(preferences_.moveToTrash ? ui::trTrash("在侧边栏删除的文件和文件夹可以从回收站找回。")
                                               : ui::tr("删除会立即永久生效，删除前会再确认一次。"));
}

// ---- Interface: reading behaviour, startup and language.
void SettingsPage::buildInterface() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Interface, &layout);
  QWidget* card = section(body, layout, ui::tr("阅读"));
  networkImages_ = new ToggleSwitch(card);
  networkImages_->setObjectName(QStringLiteral("networkImagesToggle"));
  networkImages_->setAccessibleName(ui::tr("显示网络图片"));
  connect(networkImages_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.showNetworkImages = on;
    publish();
  });
  addRow(card, ui::tr("显示网络图片"), ui::tr("从网络下载文档里的在线图片（如徽章）。关闭时不发出任何请求。"),
         networkImages_);
  autoHide_ = new ToggleSwitch(card);
  autoHide_->setObjectName(QStringLiteral("autoHideToggle"));
  autoHide_->setAccessibleName(ui::tr("阅读时自动隐藏顶部栏"));
  connect(autoHide_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.autoHideToolbar = on;
    publish();
  });
  addRow(card, ui::tr("阅读时自动隐藏顶部栏"), ui::tr("向下滚动时隐藏；向上滚动、指针移到顶部或按 Alt 时显示。"),
         autoHide_);

  card = section(body, layout, ui::tr("启动与语言"));
  restoreLastFile_ = new ToggleSwitch(card);
  restoreLastFile_->setObjectName(QStringLiteral("restoreLastFileToggle"));
  restoreLastFile_->setAccessibleName(ui::tr("启动时打开上次的文件"));
  connect(restoreLastFile_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.restoreLastFile = on;
    publish();
  });
  addRow(card, ui::tr("启动时打开上次的文件"), QString(), restoreLastFile_);
  language_ = new SelectBox({ui::tr("跟随系统"), kChineseName, kEnglishName}, card);
  language_->setObjectName(QStringLiteral("languageChoice"));
  language_->setAccessibleName(ui::tr("界面语言"));
  connect(language_, &SelectBox::currentChanged, this, [this](int index) {
    if (updating_) return;
    preferences_.language = static_cast<app_settings::LanguageChoice>(index);
    refreshLanguageHint();
    publish();
  });
  addRow(card, ui::tr("界面语言"), ui::tr("重新启动 Vellora 后生效。"), language_, &languageHint_);
  languageHint_->setObjectName(QStringLiteral("languageHint"));
}

// ---- Shortcuts: every action Vellora handles, by group, then the fixed keys.
void SettingsPage::buildShortcuts() {
  resetShortcuts_ = new QPushButton(ui::tr("全部恢复默认"));
  resetShortcuts_->setObjectName(QStringLiteral("resetShortcutsButton"));
  resetShortcuts_->setFixedHeight(32);
  resetShortcuts_->setCursor(Qt::PointingHandCursor);
  connect(resetShortcuts_, &QPushButton::clicked, this, [this] {
    if (preferences_.shortcuts.isEmpty()) return;
    preferences_.shortcuts.clear();
    refreshShortcuts();
    publish();
  });
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Shortcuts, &layout, resetShortcuts_);

  shortcutFilter_ = new QLineEdit(body);
  shortcutFilter_->setObjectName(QStringLiteral("shortcutFilter"));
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
  QWidget* title = nullptr;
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
      Q_UNUSED(title);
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
      if ((event->key() == Qt::Key_Backspace) && event->modifiers() == Qt::NoModifier) {
        row->keys()->setRecording(false);
        setShortcut(row->id(), QString());
        return;
      }
      const QKeyCombination combination = shortcuts::normalized(event);
      if (shortcuts::isEmpty(combination)) return;  // a lone modifier: keep waiting
      row->keys()->setRecording(false);
      assignShortcut(row, shortcuts::toText(combination));
    };
    connect(row->resetButton(), &QToolButton::clicked, this, [this, row] {
      row->hideConflict();
      preferences_.shortcuts.remove(row->id());
      refreshShortcuts();
      publish();
    });
    connect(row->dismissButton(), &QPushButton::clicked, this, [row] { row->hideConflict(); });
  }
  closeGroup();
  for (const auto& sectionRows : shortcutSections_) updateRowDividers(sectionRows.first);

  shortcutsEmpty_ = hint(body, ui::tr("没有匹配的快捷键"));
  shortcutsEmpty_->setAlignment(Qt::AlignCenter);
  shortcutsEmpty_->setContentsMargins(0, 24, 0, 0);
  shortcutsEmpty_->hide();
  layout->addWidget(shortcutsEmpty_);

  card = section(body, layout, ui::tr("系统快捷键（不可修改）"));
  fixedSection_ = card;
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

void SettingsPage::setShortcut(const QString& id, const QString& combination) {
  // Only differences from the defaults are stored.
  shortcuts::Action action = shortcuts::Action::Count;
  for (int i = 0; i < shortcuts::kActionCount; ++i)
    if (shortcuts::id(shortcuts::actionAt(i)) == id) action = shortcuts::actionAt(i);
  const QList<QKeyCombination> defaults = shortcuts::defaults(action);
  const bool isDefault = combination.isEmpty() ? defaults.isEmpty()
                                               : (defaults.size() == 1 && shortcuts::toText(defaults.first()) == combination);
  if (isDefault) preferences_.shortcuts.remove(id);
  else preferences_.shortcuts.insert(id, combination);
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
      row->hideConflict();
      // The other action keeps any second default it has; otherwise it is left without one.
      QList<QKeyCombination> remaining = shortcuts::bindings(other->action(), preferences_.shortcuts);
      remaining.removeAll(shortcuts::fromText(combination));
      preferences_.shortcuts.insert(other->id(), remaining.isEmpty() ? QString() : shortcuts::toText(remaining.first()));
      setShortcut(row->id(), combination);
    });
    return;
  }
  row->hideConflict();
  setShortcut(row->id(), combination);
}

// ---- Updates: version and status, the check, the startup check.
void SettingsPage::buildUpdates() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(Updates, &layout);
  QWidget* card = section(body, layout, QString());
  auto* statusRow = new QWidget(card);
  statusRow->setAttribute(Qt::WA_StyledBackground, true);
  statusRow->setProperty("cardRow", true);
  auto* statusLayout = new QHBoxLayout(statusRow);
  statusLayout->setContentsMargins(16, 12, 16, 12);
  statusLayout->setSpacing(12);
  auto* textBox = new QWidget(statusRow);
  auto* textLayout = new QVBoxLayout(textBox);
  textLayout->setContentsMargins(0, 0, 0, 0);
  textLayout->setSpacing(2);
  const QString version = QCoreApplication::applicationVersion();
  auto* versionLabel = new QLabel(QStringLiteral("Vellora %1").arg(version.isEmpty() ? QStringLiteral("-") : version), textBox);
  versionLabel->setProperty("rowLabel", true);
  versionLabel->setTextFormat(Qt::PlainText);
  textLayout->addWidget(versionLabel);
  auto* statusLine = new QWidget(textBox);
  auto* statusLineLayout = new QHBoxLayout(statusLine);
  statusLineLayout->setContentsMargins(0, 0, 0, 0);
  statusLineLayout->setSpacing(7);
  updateDot_ = new QWidget(statusLine);
  updateDot_->setObjectName(QStringLiteral("updateDot"));
  updateDot_->setFixedSize(6, 6);
  updateDot_->setAttribute(Qt::WA_StyledBackground, true);
  statusLineLayout->addWidget(updateDot_, 0, Qt::AlignVCenter);
  updateStatus_ = new QLabel(statusLine);
  updateStatus_->setObjectName(QStringLiteral("updateStatus"));
  updateStatus_->setTextFormat(Qt::PlainText);
  updateStatus_->setWordWrap(true);
  updateStatus_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  statusLineLayout->addWidget(updateStatus_, 1);
  textLayout->addWidget(statusLine);
  textBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  statusLayout->addWidget(textBox, 1);
  releaseButton_ = new QPushButton(ui::tr("查看新版本"), statusRow);
  releaseButton_->setObjectName(QStringLiteral("openReleaseButton"));
  releaseButton_->setProperty("primary", true);
  releaseButton_->setFixedHeight(32);
  releaseButton_->setCursor(Qt::PointingHandCursor);
  releaseButton_->hide();
  connect(releaseButton_, &QPushButton::clicked, this, [this] {
    if (installable_ || updateState_ == UpdateState::ReadyToInstall) emit updateActionRequested();
    else if (releasePage_.isValid()) openUrlOrExplain(this, releasePage_);
  });
  statusLayout->addWidget(releaseButton_, 0, Qt::AlignVCenter);
  checkButton_ = new QPushButton(ui::tr("检查更新"), statusRow);
  checkButton_->setObjectName(QStringLiteral("checkUpdatesButton"));
  checkButton_->setFixedHeight(32);
  checkButton_->setCursor(Qt::PointingHandCursor);
  connect(checkButton_, &QPushButton::clicked, this, &SettingsPage::checkForUpdatesRequested);
  statusLayout->addWidget(checkButton_, 0, Qt::AlignVCenter);
  card->layout()->addWidget(statusRow);
  startupCheck_ = new ToggleSwitch(card);
  startupCheck_->setObjectName(QStringLiteral("startupCheckToggle"));
  startupCheck_->setAccessibleName(ui::tr("启动时自动检查更新"));
  connect(startupCheck_, &ToggleSwitch::toggled, this, [this](bool on) {
    if (updating_) return;
    preferences_.checkUpdatesAtStartup = on;
    publish();
  });
  addRow(card, ui::tr("启动时自动检查更新"), ui::tr("只在有新版本时提示，不会自动下载或安装。"), startupCheck_);
  setUpdateState(UpdateState::Idle);
}

// ---- About: the app, where settings live, project links.
void SettingsPage::buildAbout() {
  QVBoxLayout* layout = nullptr;
  QWidget* body = buildPage(About, &layout);
  QWidget* card = section(body, layout, QString());
  auto* identity = new QWidget(card);
  identity->setAttribute(Qt::WA_StyledBackground, true);
  identity->setProperty("cardRow", true);
  auto* identityLayout = new QHBoxLayout(identity);
  identityLayout->setContentsMargins(16, 18, 16, 18);
  identityLayout->setSpacing(14);
  auto* icon = new QLabel(identity);
  icon->setFixedSize(44, 44);
  icon->setPixmap(QIcon(QStringLiteral(":/vellora/icon.ico")).pixmap(44, 44));
  identityLayout->addWidget(icon);
  auto* names = new QWidget(identity);
  auto* namesLayout = new QVBoxLayout(names);
  namesLayout->setContentsMargins(0, 0, 0, 0);
  namesLayout->setSpacing(3);
  const QString version = QCoreApplication::applicationVersion();
  auto* versionLabel = new QLabel(QStringLiteral("Vellora %1").arg(version.isEmpty() ? QStringLiteral("-") : version), names);
  versionLabel->setObjectName(QStringLiteral("versionLabel"));
  versionLabel->setTextFormat(Qt::PlainText);
  versionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  namesLayout->addWidget(versionLabel);
  auto* edition = new QLabel(QStringLiteral("%1 \u00b7 Qt %2")
                                 .arg(app_settings::isPortable() ? ui::tr("便携版") : ui::tr("安装版"),
                                      QString::fromLatin1(qVersion())),
                             names);
  edition->setProperty("hint", true);
  edition->setTextFormat(Qt::PlainText);
  namesLayout->addWidget(edition);
  identityLayout->addWidget(names, 1);
  card->layout()->addWidget(identity);

  auto* storageRow = new QWidget(card);
  storageRow->setAttribute(Qt::WA_StyledBackground, true);
  storageRow->setProperty("cardRow", true);
  auto* storageLayout = new QVBoxLayout(storageRow);
  storageLayout->setContentsMargins(16, 12, 16, 14);
  storageLayout->setSpacing(8);
  auto* storageTitle = new QLabel(ui::tr("设置保存位置"), storageRow);
  storageTitle->setProperty("rowLabel", true);
  storageTitle->setTextFormat(Qt::PlainText);
  storageLayout->addWidget(storageTitle);
  auto* storage = new QLabel(app_settings::storageLocation(), storageRow);
  storage->setObjectName(QStringLiteral("storageLocation"));
  storage->setTextFormat(Qt::PlainText);
  storage->setWordWrap(true);
  storage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  storage->setTextInteractionFlags(Qt::TextSelectableByMouse);
  storage->setAccessibleName(ui::tr("设置保存位置"));
  storageLayout->addWidget(storage);
  card->layout()->addWidget(storageRow);
  updateRowDividers(card);

  card = section(body, layout, ui::tr("链接"));
  const QList<QPair<QString, QString>> targets{{ui::tr("项目主页"), kHomepage},
                                               {ui::tr("问题反馈"), kIssues},
                                               {ui::tr("许可证 (MIT)"), kLicense}};
  for (const auto& target : targets) {
    auto* link = new QPushButton(card);
    link->setProperty("cardLink", true);
    link->setProperty("cardRow", true);
    link->setText(target.first);
    link->setAccessibleName(target.first);
    link->setFixedHeight(48);
    link->setCursor(Qt::PointingHandCursor);
    link->setToolTip(target.second);
    link->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M7 13l6-6M8 7h5v5'/>")));
    link->setIconSize(QSize(14, 14));
    link->setLayoutDirection(Qt::RightToLeft);
    const QUrl url(target.second);
    connect(link, &QPushButton::clicked, this, [this, url] { openUrlOrExplain(this, url); });
    card->layout()->addWidget(link);
  }
  updateRowDividers(card);
}

QLabel* SettingsPage::hint(QWidget* parent, const QString& text) {
  auto* label = new QLabel(text, parent);
  label->setProperty("hint", true);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  return label;
}

void SettingsPage::refreshPreview() {
  if (!preview_) return;
  const qreal scale = app_settings::textScale(preferences_.textSize);
  QFont font = theme::bodyFont(16);
  font.setPixelSize(qRound(16 * scale));
  preview_->setFont(font);
  // The page style sheet sets every label's size; this one follows the setting.
  preview_->setStyleSheet(QStringLiteral("font-size: %1px;").arg(qRound(16 * scale)));
  if (widthPreview_)
    widthPreview_->setLayoutParameters(app_settings::readingWidthPixels(preferences_.readingWidth), scale);
}

void SettingsPage::setPreferences(const app_settings::Preferences& preferences) {
  const bool previous = std::exchange(updating_, true);
  preferences_ = preferences;
  for (int i = 0; i < themeTiles_.size(); ++i) themeTiles_[i]->setChecked(i == static_cast<int>(preferences.theme));
  textSize_->setCurrent(static_cast<int>(preferences.textSize), false);
  readingWidth_->setCurrent(static_cast<int>(preferences.readingWidth), false);
  restoreLastFile_->setChecked(preferences.restoreLastFile);
  networkImages_->setChecked(preferences.showNetworkImages);
  autoHide_->setChecked(preferences.autoHideToolbar);
  language_->setCurrent(static_cast<int>(preferences.language), false);
  startupCheck_->setChecked(preferences.checkUpdatesAtStartup);
  autoSave_->setCurrent(static_cast<int>(preferences.autoSave), false);
  autoSaveDelay_->setCurrent(preferences.autoSaveDelaySeconds == 1 ? 0 : preferences.autoSaveDelaySeconds == 10 ? 2 : 1,
                             false);
  externalChange_->setCurrent(static_cast<int>(preferences.externalChange), false);
  defaultView_->setCurrent(static_cast<int>(preferences.defaultView), false);
  moveToTrash_->setChecked(preferences.moveToTrash);
  updating_ = previous;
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
}

void SettingsPage::setUpdateInstallable(bool installable) {
  installable_ = installable;
  if (updateState_ == UpdateState::NewVersion || updateState_ == UpdateState::DownloadFailed) {
    releaseButton_->setText(installable ? ui::tr("下载并安装") : ui::tr("查看新版本"));
    releaseButton_->setMinimumWidth(releaseButton_->fontMetrics().horizontalAdvance(releaseButton_->text()) + 26);
  }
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
  // Never narrower than its words, whatever the row has room for.
  releaseButton_->setMinimumWidth(releaseButton_->fontMetrics().horizontalAdvance(releaseButton_->text()) + 26);
  QString text;
  QString dot = QStringLiteral("idle");
  switch (state) {
    case UpdateState::Idle: text = ui::tr("尚未检查"); break;
    case UpdateState::Checking: text = ui::tr("正在检查…"); break;
    case UpdateState::UpToDate:
      text = ui::tr("已是最新版本 · 上次检查 %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm")));
      dot = QStringLiteral("ok");
      break;
    case UpdateState::NewVersion: text = ui::tr("有新版本：%1").arg(detail); dot = QStringLiteral("new"); break;
    case UpdateState::Failed:
      text = detail.isEmpty() ? ui::tr("检查更新失败。") : detail;
      dot = QStringLiteral("error");
      break;
    case UpdateState::Downloading: text = ui::tr("正在下载新版本… %1%").arg(detail); dot = QStringLiteral("new"); break;
    case UpdateState::ReadyToInstall:
      text = ui::tr("新版本已下载并通过校验，重新启动 Vellora 即可完成更新。");
      dot = QStringLiteral("ok");
      break;
    case UpdateState::DownloadFailed: text = detail; dot = QStringLiteral("error"); break;
  }
  updateStatus_->setText(text);
  updateStatus_->setAccessibleName(text);
  updateStatus_->setProperty("error", state == UpdateState::Failed || state == UpdateState::DownloadFailed);
  updateStatus_->style()->unpolish(updateStatus_);
  updateStatus_->style()->polish(updateStatus_);
  updateDot_->setProperty("state", dot);
  updateDot_->style()->unpolish(updateDot_);
  updateDot_->style()->polish(updateDot_);
  if (state == UpdateState::NewVersion && releaseButton_->isVisible())
    releaseButton_->setFocus(Qt::OtherFocusReason);
}

void SettingsPage::applyTheme() {
  const QString border = theme::rgbaCss(theme::border());
  QString css =
      QStringLiteral(
          "#settingsPage, #settingsContent { background: %1; }"
          "#settingsNav { background: %1; border: 0; }"
          "#settingsNav[wide=\"true\"] { background: %11; border-right: 1px solid %2; }"
          "#settingsNavFooter { background: transparent; border-top: 1px solid %2; margin: 0 8px; }"
          "#settingsBody, #settingsColumn, #settingsPages { background: transparent; }"
          "QListWidget { background: transparent; border: 0; outline: 0; }"
          "QLabel { color: %3; font-size: 14px; background: transparent; }"
          "QLabel#title { color: %3; font-size: 15px; font-weight: 600; }"
          "QLabel#pageTitle { color: %3; font-size: 22px; font-weight: 600; }"
          "QLabel#pageLede { color: %4; font-size: 13px; }"
          "QLabel[sectionTitle=\"true\"] { color: %4; font-size: 12px; font-weight: 600; }"
          "QLabel[rowLabelMuted=\"true\"] { color: %4; font-size: 13px; }"
          "QLabel#versionFooter { color: %9; font-size: 12px; }"
          "QLabel[hint=\"true\"] { color: %4; font-size: 12px; }"
          "QLabel#versionLabel { font-size: 17px; font-weight: 600; }"
          "QLabel#storageLocation { color: %4; font-size: 12px; background: %1; border: 1px solid %2;"
          "  border-radius: 6px; padding: 7px 9px; }"
          "QLabel#updateStatus { color: %4; font-size: 12px; }"
          "QLabel#updateStatus[error=\"true\"] { color: %7; }"
          "QLabel#shortcutTag { color: %4; font-size: 11px; background: %5; border-radius: 4px; padding: 1px 6px; }"
          "QLabel#shortcutConflict { color: %7; font-size: 12px; }"
          "QLabel[fixedKeys=\"true\"] { color: %4; font-size: 12px; }"
          "QLabel#previewTitle { font-size: 13px; font-weight: 600; }"
          "QFrame#card { background: %12; border: 1px solid %2; border-radius: 12px; }"
          "QFrame#previewBox { background: %1; border: 1px solid %2; border-radius: 8px; }"
          "QWidget[cardRow=\"true\"] { background: transparent; border: 0; }"
          "QWidget[cardRow=\"true\"][divided=\"true\"] { border-top: 1px solid %2; }"
          "QPushButton { border: 1px solid %2; border-radius: 8px; height: 32px; padding: 0 12px;"
          "  background: %12; color: %3; font-size: 13px; }"
          "QPushButton:hover { background: %5; }"
          "QPushButton:pressed { background: %8; }"
          "QPushButton:disabled { color: %10; }"
          "QPushButton:focus { outline: 0; }"
          "QPushButton[primary=\"true\"] { background: %3; color: %1; border-color: %3; }"
          "QPushButton[primary=\"true\"]:hover { background: %6; }"
          "QPushButton[ghost=\"true\"] { border: 0; background: transparent; text-align: left; padding: 0 12px; color: %4; }"
          "QPushButton[ghost=\"true\"]:hover { background: %5; color: %3; }"
          "QPushButton[link=\"true\"] { border: 0; background: transparent; color: %4; padding: 0 6px; font-size: 12px; }"
          "QPushButton[link=\"true\"]:hover { background: %5; }"
          "QPushButton[cardLink=\"true\"] { border: 0; border-radius: 0; background: transparent; text-align: left;"
          "  padding: 0 16px; font-size: 14px; height: 48px; }"
          "QPushButton[cardLink=\"true\"][divided=\"true\"] { border-top: 1px solid %2; }"
          "QPushButton[cardLink=\"true\"]:hover { background: %5; }"
          "QLineEdit#shortcutFilter { background: %12; border: 1px solid %2; border-radius: 14px; padding: 0 10px 0 4px;"
          "  color: %3; font-size: 13px; }"
          "QLineEdit#shortcutFilter:focus { border-color: %13; }")
          .arg(theme::surface().name(), border, theme::text().name(), theme::muted().name(),
               theme::rgbaCss(theme::hover()), theme::primaryHover().name(),
               theme::dangerText().name())
          .arg(theme::rgbaCss(theme::pressed()), theme::faint().name(), theme::disabled().name(),
               theme::bg().name(), theme::raised().name(), theme::rgbaCss(theme::borderStrong()));
  css += QStringLiteral(
             "#updateDot { border-radius: 3px; background: %1; }"
             "#updateDot[state=\"ok\"] { background: %2; }"
             "#updateDot[state=\"new\"] { background: %3; }"
             "#updateDot[state=\"error\"] { background: %4; }")
             .arg(theme::faint().name(), theme::isDark() ? QStringLiteral("#6fbf73") : QStringLiteral("#3f8f4a"),
                  theme::accent().name(), theme::danger().name());
  setStyleSheet(css);
  // The back arrows and icon buttons look and behave like the top bar's.
  const QString backCss = chromeToolButtonStyle() + QStringLiteral("QToolButton { padding: 0; }");
  for (QToolButton* button : {backButton_, listBackButton_}) {
    button->setIcon(chromeStrokeIcon(kBackIcon));
    button->setStyleSheet(backCss);
  }
  for (ShortcutRow* row : shortcutRows_) {
    row->resetButton()->setIcon(chromeStrokeIcon(kResetIcon));
    row->resetButton()->setStyleSheet(backCss);
  }
  if (searchAction_) searchAction_->setIcon(chromeStrokeIcon(kSearchIcon, theme::faint()));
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
  navSpacer_->setVisible(wide);
  static_cast<QBoxLayout*>(nav_->layout())->setStretch(nav_->layout()->count() - 1, wide ? 0 : 1);
  const int rowHeight = wide ? 34 : 44;
  list_->setFixedHeight(CategoryCount * (rowHeight + 2 * list_->spacing()) + 2);
  for (QWidget* holder : bodies_) {
    const int margin = qMax(wide ? 32 : 20, (holder->width() - kColumnWidth) / 2);
    holder->layout()->setContentsMargins(margin, 0, margin, 32);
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
  if (event->type() == QEvent::Resize && bodies_.contains(static_cast<QWidget*>(watched))) {
    auto* holder = static_cast<QWidget*>(watched);
    const int side = wide_ ? 32 : 20;
    const int margin = qMax(side, (holder->width() - kColumnWidth) / 2);
    // Queued: changing margins inside a resize would resize again at once.
    if (holder->layout()->contentsMargins().left() != margin) {
      QTimer::singleShot(0, holder, [holder, margin] {
        if (holder->layout()->contentsMargins().left() != margin)
          holder->layout()->setContentsMargins(margin, 0, margin, 32);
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
    else openUrlOrExplain(this, page);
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
