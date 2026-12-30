// Settings: appearance (theme, text size, reading width), editing (auto-save,
// files changed elsewhere, default view, deleting to the recycle bin, export
// defaults),
// interface (network images, top bar auto-hide, last file, UI language),
// customisable shortcuts, the update check and About.
// An in-window page that takes the place of the document area below the top
// bar. Every change is reported at once (preferencesChanged); MainWindow
// applies and stores it, so there is no OK/Cancel step.
//
// Layout follows the page's width: from kWideWidth up, the category list sits
// on the left and the chosen category on the right; narrower, the list fills
// the page and choosing a category shows it alone, with a back arrow.
#pragma once

#include <QAbstractButton>
#include <QDateTime>
#include <QFrame>
#include <QPair>
#include <QUrl>

#include <functional>

#include "app_settings.h"
#include "shortcuts.h"

namespace motion {
class SpringAnimation;
}

class QAction;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
class ReadingPreview;
class SelectPopup;
class ShortcutRow;

// Base for custom-painted settings buttons: pointer cursor, StrongFocus,
// hover tracking, Enter/Return activation, and hover/focus/theme repaints.
class SettingsButton : public QAbstractButton {
  Q_OBJECT
 public:
  explicit SettingsButton(QWidget* parent = nullptr);

 protected:
  bool event(QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
};

// An on/off switch drawn with the design tokens. Space or Enter toggles it.
class ToggleSwitch : public SettingsButton {
  Q_OBJECT
 public:
  explicit ToggleSwitch(QWidget* parent = nullptr);
  QSize sizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  // 0 off, 1 on: where the knob is, on its way across after a click.
  qreal knob_ = 0;
  motion::SpringAnimation* knobMotion_ = nullptr;
};

// A choice shown as a fixed-width button with the current option and a
// chevron; clicking (or Space, Enter, Up, Down) opens a menu of the options
// with a check on the current one. Every select is the same width, so the
// controls line up down a card whatever the number of options.
class SelectBox : public SettingsButton {
  Q_OBJECT
 public:
  explicit SelectBox(const QStringList& labels, QWidget* parent = nullptr);
  ~SelectBox() override;
  int count() const { return labels_.size(); }
  QString label(int index) const { return labels_.value(index); }
  int current() const { return current_; }
  // `animate` is accepted for parity with SegmentedControl; nothing animates.
  void setCurrent(int index, bool animate = true);
  bool isOpen() const;
  void openPopup(bool selectCurrent = false);
  // The open menu, for tests; null while closed.
  QWidget* popup() const;
  QSize sizeHint() const override;
  static constexpr int kWidth = 168;

 signals:
  void currentChanged(int index);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  friend class SelectPopup;
  void popupClosed();
  QStringList labels_;
  int current_ = 0;
  SelectPopup* popup_ = nullptr;
};

class SettingsPage : public QWidget {
  Q_OBJECT
 public:
  // Downloading: `detail` is the percent. ReadyToInstall: the download is
  // verified and waits for a restart. DownloadFailed: `detail` is the reason;
  // the download button stays so it can be tried again.
  enum class UpdateState { Idle, Checking, UpToDate, NewVersion, Failed, Downloading, ReadyToInstall,
                           DownloadFailed };
  enum Category { Appearance = 0, Editing, Interface, Shortcuts, Updates, About, CategoryCount };
  // Page width from which the list and the category sit side by side.
  static constexpr int kWideWidth = 720;
  // Widest the settings column grows.
  static constexpr int kColumnWidth = 584;

  explicit SettingsPage(const app_settings::Preferences& preferences, QWidget* parent = nullptr);

  // Shows `preferences` without emitting preferencesChanged.
  void setPreferences(const app_settings::Preferences& preferences);
  app_settings::Preferences preferences() const { return preferences_; }
  // `detail` is the formatted check time for UpToDate, the new version for
  // NewVersion, the percent for Downloading, and the reason for Failed /
  // DownloadFailed.
  void setUpdateState(UpdateState state, const QString& detail = QString(),
                      const QUrl& page = QUrl(), bool focusAction = true);
  // Formats a completed check timestamp for the UpToDate status line:
  // HH:mm today, MM-dd HH:mm earlier this year, yyyy-MM-dd HH:mm in other years.
  static QString formatLastChecked(const QDateTime& when,
                                   const QDateTime& now = QDateTime::currentDateTime());
  // This copy can download and install the new version itself (installed
  // Windows copy, AppImage): the new-version button downloads instead of
  // opening the release page.
  void setUpdateInstallable(bool installable);
  void applyTheme();

  bool isWide() const { return wide_; }
  Category currentCategory() const { return current_; }
  // Wide: selects the category. Narrow: shows it (`open`) or only selects it
  // in the list.
  void setCurrentCategory(Category category, bool open = true);
  // Narrow only: whether the list (rather than one category) is showing.
  bool showingCategoryList() const;
  // Narrow: back from a category to the list. Wide: nothing.
  void showCategoryList();
  // Esc: one level back. Returns false when it should leave the page.
  bool goBack();
  // Keyboard focus on the category list.
  void focusFirst();
  QListWidget* categoryList() const { return list_; }

 signals:
  void preferencesChanged(const app_settings::Preferences& preferences);
  void clearHistoryRequested();
  void checkForUpdatesRequested();
  // Download the new version, or (once downloaded) restart to install it.
  void updateActionRequested();
  void closeRequested();
  // About > 更新内容: show this version's notes.
  void whatsNewRequested();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  bool focusNextPrevChild(bool next) override;

 private:
  void publish();
  void refreshLanguageHint();
  void updateLayoutMode(bool force = false);
  void showCategory(Category category);
  void openCategory(Category category, bool focusContent);
  void focusContent();
  static QPair<int, int> columnMargins(QWidget* holder, int side);
  QWidget* buildPage(Category category, QVBoxLayout** layoutOut, QWidget* headerAction = nullptr);
  // A titled group of rows on one card; rows are added with addRow().
  QWidget* section(QWidget* parent, QVBoxLayout* layout, const QString& title);
  QWidget* addRow(QWidget* card, const QString& label, const QString& description, QWidget* control,
                  QLabel** descriptionOut = nullptr, bool indented = false);
  SelectBox* addSelectRow(QWidget* card, const QString& label, const QString& description,
                          const QStringList& options, const char* objectName,
                          std::function<void(int)> onChange, QLabel** descriptionOut = nullptr,
                          bool indented = false);
  template <typename Enum>
  SelectBox* addEnumRow(QWidget* card, const QString& label, const QString& description,
                        const QStringList& options, const char* objectName,
                        Enum app_settings::Preferences::*field,
                        std::function<void()> afterChange = {}, QLabel** descriptionOut = nullptr) {
    auto* box = addSelectRow(
        card, label, description, options, objectName,
        [this, field, fn = std::move(afterChange)](int index) {
          preferences_.*field = static_cast<Enum>(index);
          if (fn) fn();
        },
        descriptionOut);
    syncers_.append([box, field](const app_settings::Preferences& p) {
      box->setCurrent(static_cast<int>(p.*field), false);
    });
    return box;
  }
  ToggleSwitch* addToggleRow(QWidget* card, const QString& label, const QString& description,
                             const char* objectName, bool app_settings::Preferences::*field,
                             std::function<void()> afterChange = {}, QLabel** descriptionOut = nullptr);
  void buildAppearance();
  void buildEditing();
  void buildInterface();
  void buildShortcuts();
  void buildUpdates();
  void buildAbout();
  void syncReleaseButton();
  void refreshEditingDescriptions();
  void refreshShortcuts();
  void filterShortcuts();
  // A new combination for `row`'s action, after the conflict checks.
  void assignShortcut(ShortcutRow* row, const QString& combination);
  void storeShortcut(shortcuts::Action action, const QString& combination);
  void setShortcut(shortcuts::Action action, const QString& combination);
  void clearShortcutConflicts();
  void refreshPreview();
  QList<QWidget*> focusChain() const;

  app_settings::Preferences preferences_;
  bool updating_ = false;
  bool wide_ = true;
  // Narrow mode: a category is shown instead of the list.
  bool narrowShowsCategory_ = false;
  Category current_ = Appearance;

  QWidget* nav_ = nullptr;
  QToolButton* backButton_ = nullptr;
  QListWidget* list_ = nullptr;
  QWidget* contentPane_ = nullptr;
  QWidget* contentHeader_ = nullptr;
  QToolButton* listBackButton_ = nullptr;
  QLabel* categoryTitle_ = nullptr;
  QStackedWidget* pages_ = nullptr;
  QList<QScrollArea*> scrolls_;
  QList<QWidget*> bodies_;

  QList<std::function<void(const app_settings::Preferences&)>> syncers_;
  QLabel* languageHint_ = nullptr;
  QLabel* autoSaveHint_ = nullptr;
  QWidget* delayRow_ = nullptr;
  QLabel* trashHint_ = nullptr;
  QLabel* defaultViewHint_ = nullptr;
  QAction* searchAction_ = nullptr;
  QWidget* navSpacer_ = nullptr;
  QLabel* previewMeta_ = nullptr;
  ReadingPreview* readingPreview_ = nullptr;
  QLineEdit* shortcutFilter_ = nullptr;
  QPushButton* resetShortcuts_ = nullptr;
  QList<ShortcutRow*> shortcutRows_;
  QList<QPair<QWidget*, QList<ShortcutRow*>>> shortcutSections_;
  QLabel* shortcutsEmpty_ = nullptr;
  QWidget* updateDot_ = nullptr;
  QPushButton* checkButton_ = nullptr;
  QLabel* updateStatus_ = nullptr;
  QPushButton* releaseButton_ = nullptr;
  QPushButton* whatsNewRow_ = nullptr;
  QUrl releasePage_;
  bool installable_ = false;
  UpdateState updateState_ = UpdateState::Idle;
};

// The quiet note a startup check shows when a newer release exists: bottom
// right of the document area, until the user opens the release or closes it.
class UpdateNotice : public QFrame {
  Q_OBJECT
 public:
  // `installable`: the button reads "Update" and asks for the in-app update
  // instead of opening the release page.
  UpdateNotice(QWidget* parent, const QString& version, const QUrl& page, bool installable = false);
  void applyTheme();
  void place();

 signals:
  void dismissed();
  void updateRequested();
};
