// Toolbar, segmented mode switch, search popover, outline panel and modal
// dialogs, styled from the same design tokens as the legacy stylesheet.
#pragma once

#include <QFrame>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QStyle>
#include <QUrl>
#include <functional>
#include <QVector>
#include <QWidget>

#include "motion.h"
#include "theme.h"
#include "ui_text.h"

class QGraphicsEffect;
class QLabel;
class QPropertyAnimation;
class QVariantAnimation;
class QLineEdit;
class QPushButton;
class QToolButton;
class QHBoxLayout;
class QVBoxLayout;
class QScrollArea;

// A surface's elevation (a card gets the card shadow, nothing else has one)
// plus its way in: each time it is shown
// it fades in while travelling from `from` (pixels away from its place, the
// side it comes from) and growing from `fromScale`.
QGraphicsEffect* createSurfaceEffect(QWidget* owner, theme::Elevation level,
                                     QPointF from = QPointF(0, -4), qreal fromScale = 1.0);
// Its way out, the reverse: a picture of `widget` stays where it was and
// fades while travelling to `to` (and shrinking to `toScale`). Call it just
// before hiding or deleting the widget, whose own state changes at once.
void leaveSurface(QWidget* widget, QPointF to, theme::Elevation level, qreal toScale = 1.0);
// Brings content that has just taken another's place (a settings category, a
// sidebar tab) in from `from`, fading up as it settles; the effect goes once
// it is there. Nothing happens under reduced motion, while hidden, or inside
// a widget that already has an effect (nested effects can leave rows blank).
void enterSurface(QWidget* widget, QPointF from);

inline void repolish(QWidget* widget) {
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
}

template <typename Layout>
inline Layout* zeroLayout(QWidget* parent = nullptr, int spacing = 0) {
  auto* layout = parent ? new Layout(parent) : new Layout;
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(spacing);
  return layout;
}

QScrollArea* makeVerticalScrollArea(QWidget* parent, const char* objectName = nullptr, bool noFocus = false);
QToolButton* makeIconButton(QWidget* parent, const QString& name = QString(), int size = 32,
                            int iconSize = 16, bool setTooltip = true);
QString applySidebarPanelChrome(QWidget* panel, const char* objectName, bool floating, bool embedded = false);

// The toolbar's 1.5 px stroke icons (unified 20x20 grid, round cap/join)
// and flat icon-button styles, shared across all chrome, sidebar, and dialogs.
namespace chrome_icons {
inline constexpr char kClose[] = "<path d='M5.5 5.5l9 9M14.5 5.5l-9 9'/>";
inline constexpr char kSearch[] = "<circle cx='8.5' cy='8.5' r='5.25'/><path d='m12.5 12.5 4 4'/>";
inline constexpr char kReplace[] = "<path d='M4 6h12m-3-3 3 3-3 3M16 14H4m3-3-3 3 3 3'/>";
inline constexpr char kChevronDown[] = "<path d='M5.5 8l4.5 4.5L14.5 8'/>";
inline constexpr char kChevronRight[] = "<path d='M8 5.5l4.5 4.5L8 14.5'/>";
inline constexpr char kArrowUp[] = "<path d='M6.5 8.5L10 5l3.5 3.5M10 5v10'/>";
inline constexpr char kArrowDown[] = "<path d='M6.5 11.5L10 15l3.5-3.5M10 15V5'/>";
inline constexpr char kFolderOpen[] =
    "<path d='M2.5 6V4.5a1 1 0 0 1 1-1h4l2 2h6a1 1 0 0 1 1 1V8M3.5 16.5h12l2-8h-12l-2 8-1-10'/>";
inline constexpr char kSave[] =
    "<path d='M5 3.5h8.5l3 3v8.5a1.5 1.5 0 0 1-1.5 1.5H5A1.5 1.5 0 0 1 3.5 15V5A1.5 1.5 0 0 1 5 3.5Z'/>"
    "<path d='M7 3.5v4h5.5v-4M7 16.5v-5h6v5'/>";
inline constexpr char kSidebar[] =
    "<rect x='2.5' y='3.5' width='15' height='13' rx='2'/><path d='M7.5 3.5v13M10.5 7h4M10.5 10h4M10.5 13h2'/>";
inline constexpr char kSettings[] =
    "<circle cx='10' cy='10' r='2.5'/>"
    "<path d='M8.31 2.69h3.38l-.05 1.95 2.18 1.26 1.67-1.01 1.68 2.92-1.71.93v2.52l1.71.93-1.68 2.92"
    "-1.67-1.01-2.18 1.26.05 1.95H8.31l.05-1.95-2.18-1.26-1.67 1.01-1.68-2.92 1.71-.93V8.74l-1.71-.93"
    " 1.68-2.92 1.67 1.01 2.18-1.26Z'/>";
}  // namespace chrome_icons

QIcon chromeStrokeIcon(const QString& body, const QColor& colour = QColor(), int extent = 20);
QString chromeToolButtonStyle(bool iconOnly = false);
QString chromeGhostButtonStyle(const QString& selector = QStringLiteral("QToolButton"), int radius = 6,
                               const QColor& hoverBg = QColor(), const QString& extraDecls = QString());

// Opens a web page in the system browser. When the system reports that it
// could not, says so in a dialog over `parent` and offers to copy the link.
bool openUrlOrExplain(QWidget* parent, const QUrl& url);
// Tests only: replaces the system launcher used by openUrlOrExplain. An
// empty function restores it.
void setUrlOpenerForTesting(std::function<bool(const QUrl&)> opener);

class SegmentedControl : public QWidget {
  Q_OBJECT
  Q_PROPERTY(qreal slider READ slider WRITE setSlider)
 public:
  // The toolbar's Doc / Source switch: two fixed 56 px segments.
  explicit SegmentedControl(QWidget* parent = nullptr);
  void setCurrent(int index, bool animate = true);
  int current() const { return current_; }
  qreal slider() const { return slider_; }
  void setSlider(qreal value) { slider_ = value; update(); }

 signals:
  void currentChanged(int index);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  QSize sizeHint() const override;
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  QRect segmentRect(int index) const;
  QStringList labels_{ui::tr("文档"), ui::tr("源码")};
  QVector<QPushButton*> segments_;
  QSize preferredSize_{114, 32};
  int current_ = 0;
  qreal slider_ = 0.0;
  int hovered_ = -1;
  motion::SpringAnimation* animation_ = nullptr;
};

class SearchPanel : public QFrame {
  Q_OBJECT
 public:
  explicit SearchPanel(QWidget* parent = nullptr);
  void openWith(bool replaceMode, const QString& selection = QString());
  void closePanel();
  bool isReplaceMode() const { return replaceMode_; }
  bool isComposing() const { return composing_; }
  QString query() const;
  QString replacement() const;
  void setCounter(int current, int total);
  void setFeedback(const QString& text);
  void setReplaceVisible(bool visible);
  void refreshShortcutHints();
  void applyTheme();

 signals:
  void queryChanged(const QString& query);
  void navigateRequested(int delta);
  void replaceRequested();
  void replaceAllRequested();
  void replaceToggled(bool open);
  void closed();

 protected:
  void keyPressEvent(QKeyEvent* event) override;

 private:
  bool hasNavigation() const;
  void syncActionButtons();
  void updateReplaceToggleIcon();
  void animateRow(QWidget* row, motion::SpringAnimation* animation, bool visible, int openHeight);
  void setNavigationVisible(bool visible);
  bool eventFilter(QObject* watched, QEvent* event) override;
  QToolButton* previous_ = nullptr;
  QToolButton* next_ = nullptr;
  QToolButton* closeButton_ = nullptr;
  QLabel* searchIcon_ = nullptr;
  QLabel* replaceIcon_ = nullptr;
  bool composing_ = false;
  int current_ = 0;
  int count_ = 0;

  QLineEdit* query_ = nullptr;
  QLineEdit* replacement_ = nullptr;
  QLabel* counter_ = nullptr;
  QLabel* feedback_ = nullptr;
  QWidget* replaceRow_ = nullptr;
  QWidget* navRow_ = nullptr;
  QWidget* replaceRule_ = nullptr;
  QToolButton* replaceToggle_ = nullptr;
  QToolButton* replaceOne_ = nullptr;
  QToolButton* replaceAll_ = nullptr;
  bool replaceMode_ = false;
  motion::SpringAnimation* navigationAnimation_ = nullptr;
  motion::SpringAnimation* replacementAnimation_ = nullptr;
};

class OutlinePanel : public QFrame {
  Q_OBJECT
 public:
  explicit OutlinePanel(QWidget* parent = nullptr);
  void setHeadings(const QJsonArray& headings);
  void setCurrentHeading(int index);
  void setFloating(bool floating);
  // Inside the sidebar: no own header, frame or fixed width.
  void setEmbedded(bool embedded);
  void applyTheme();

 signals:
  void headingSelected(int index);
  void closeRequested();

 private:
  void applyCurrentHeadingStyle();
  QLabel* titleLabel_ = nullptr;
  QToolButton* closeButton_ = nullptr;
  QScrollArea* scroll_ = nullptr;
  QVBoxLayout* list_ = nullptr;
  QVector<int> levels_;
  bool floating_ = false;
  bool embedded_ = false;
  QVector<QPushButton*> items_;
  int current_ = -1;
};

class Toolbar : public QWidget {
  Q_OBJECT
 public:
  explicit Toolbar(QWidget* parent = nullptr);
  // `statusTip`: the status line's tooltip; without one, an elided status
  // shows its whole text there. `statusClickable` enables hovering and
  // clicking the status label (used while an export confirmation is shown).
  void setDocumentName(const QString& name, const QString& status, bool unsaved, const QString& statusTip = {},
                       bool statusClickable = false);
  // "· N links" after the status line; 0 hides it.
  void setBacklinkCount(int count);
  int backlinkCount() const { return backlinkCount_; }
  QLabel* nameLabel() const { return nameLabel_; }
  QToolButton* backlinksButton() const { return backlinksButton_; }
  // Drawn pressed while the backlinks card is open.
  void setBacklinksOpen(bool open);
  void setDocumentStatsOpen(bool open);
  bool filterStatusEvent(QEvent* event);
  void setMode(int mode);
  void setBusy(bool busy);
  void setDocumentAvailable(bool available);
  void setSaveEnabled(bool enabled);
  void setSidebarChecked(bool checked);
  void setSearchChecked(bool checked);
  // The gear shows as pressed (property "active") while the settings page is open.
  void setSettingsChecked(bool checked);
  void applyTheme();
  // Tooltips name the current shortcuts (Settings > Shortcuts).
  void refreshShortcutHints();
  SegmentedControl* modeSwitch() const { return mode_; }

 protected:
  void resizeEvent(QResizeEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 signals:
  void openRequested();
  void saveRequested();
  void searchRequested();
  void sidebarRequested();
  void settingsRequested();
  void backlinksRequested();
  void documentStatsRequested();
  void statusClicked();
  void modeChanged(int mode);

 private:
  void layoutControls();
  void styleName();
  void styleStatus();
  void updateAvailability();
  void syncSaveIcon();
  bool busy_ = false;
  bool documentAvailable_ = false;
  bool statusMuted_ = false;
  bool namePressed_ = false;
  bool nameHovered_ = false;
  QPoint namePressPos_;
  bool statsOpen_ = false;
  bool statusClickable_ = false;
  bool statusHovered_ = false;
  QWidget* identity_ = nullptr;
  QString documentName_;
  QString documentStatus_;
  QString documentStatusTip_;
  QToolButton* openButton_ = nullptr;
  QLabel* nameLabel_ = nullptr;
  QLabel* statusLabel_ = nullptr;
  QToolButton* backlinksButton_ = nullptr;
  int backlinkCount_ = 0;
  QToolButton* saveButton_ = nullptr;
  QIcon saveIconMuted_;
  QIcon saveIconLight_;
  QIcon saveIconFaint_;
  QToolButton* searchButton_ = nullptr;
  QToolButton* outlineButton_ = nullptr;
  QToolButton* settingsButton_ = nullptr;
  SegmentedControl* mode_ = nullptr;
};

// A card the window shows as a modal, on the app's dimming: it comes up with
// the dimming (fading in as it rises into place), leaves the same way, and a
// click on the dimming or Esc there dismisses it. ModalDialog is one; a card
// with its own layout (the "what's new" card) subclasses it the same way, so
// every modal looks and moves alike on every platform.
class ModalCard : public QFrame {
  Q_OBJECT
 public:
  using QFrame::QFrame;
  // What closed it; 0 while it is open.
  int result() const { return result_; }
  // Sizes the card for its parent (the dimming) and centres it there. The
  // dimming calls it again whenever the window is resized.
  virtual void fitToParent() = 0;
  // Builds the card with `make` on the dimming over `parent`'s window, shows
  // it and waits until it closes. A click on the dimming, or Esc while the
  // dimming has the keyboard, closes it with `dismissResult`. The card's
  // default button (else its first button) gets the keyboard. Returns the
  // card's result.
  static int run(QWidget* parent, const std::function<ModalCard*(QWidget* backdrop)>& make, int dismissResult);

 signals:
  void finished();

 protected:
  // Closes the card with `result`.
  void finish(int result) { result_ = result; close(); }
  void closeEvent(QCloseEvent* event) override;
  static QLabel* makeWrappedLabel(const QString& text, QWidget* parent, const char* objectName = nullptr,
                                  int minHeight = 0,
                                  QSizePolicy::Policy verticalPolicy = QSizePolicy::Preferred);
  static int fitLabelHeight(QLabel* label, int width, int minHeight = -1);
  static bool scrollBodyForKey(QScrollArea* scroll, QKeyEvent* event);
  static void fitScrollBody(QScrollArea* scroll, QWidget* content, int textWidth, int maximumBody,
                            const std::function<int(int)>& measureBody);
  static void paintButtonFill(QPushButton* button);
  int result_ = 0;
};

class ModalDialog : public ModalCard {
  Q_OBJECT
 public:
  explicit ModalDialog(QWidget* parent, const QString& title, const QString& message,
                       const QString& primary, const QString& secondary, bool destructive = false);
  static int ask(QWidget* parent, const QString& title, const QString& message,
                 const QString& primary, const QString& secondary, bool destructive = false,
                  const QString& tertiary = QString(), const std::function<void()>& compare = {});

  void fitToParent() override;
  void applyTheme();

  // One modal owns every conflict step, including recoverable failures.
  static int resolveConflict(QWidget* parent, QJsonObject conflict,
      const std::function<QJsonObject(bool, const QString&)>& resolve,
      const std::function<bool()>& current, const std::function<void()>& compare = {});

  // The dialog that just closed on `parent`'s window is about to be followed
  // by another a little later (keep editing a conflict, then the file
  // watcher's "changed elsewhere"): its dimming holds where it is for up to
  // kFollowUpGraceMs instead of fading, and the next dialog comes up on it.
  // With none by then it fades as usual. Call it right after the session
  // returns; a dialog that closes on its own is not held.
  static constexpr int kFollowUpGraceMs = 1000;
  static void holdDimmingForNext(QWidget* parent, int graceMs = kFollowUpGraceMs);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void closeEvent(QCloseEvent* event) override;
  bool focusNextPrevChild(bool next) override;

 private:
  QPushButton* addCompareButton(const std::function<void()>& compare);
  QLabel* titleLabel_ = nullptr;
  QLabel* messageLabel_ = nullptr;
  QHBoxLayout* buttonRow_ = nullptr;
  QScrollArea* bodyScroll_ = nullptr;
  QWidget* bodyText_ = nullptr;
  QVBoxLayout* bodyTextLayout_ = nullptr;
};
