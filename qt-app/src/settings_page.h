// Settings: theme, text size, reading width, top bar auto-hide, UI language,
// reopening the last file, update check and About.
// An in-window page that takes the place of the document area below the top
// bar. Every change is reported at once (preferencesChanged); MainWindow
// applies and stores it, so there is no OK/Cancel step.
//
// Layout follows the page's width: from kWideWidth up, the category list sits
// on the left and the chosen category on the right; narrower, the list fills
// the page and choosing a category shows it alone, with a back arrow.
#pragma once

#include <QAbstractButton>
#include <QFrame>
#include <QUrl>

#include "app_settings.h"

class QLabel;
class QListWidget;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
class SegmentedControl;

// An on/off switch drawn with the design tokens. Space or Enter toggles it.
class ToggleSwitch : public QAbstractButton {
  Q_OBJECT
 public:
  explicit ToggleSwitch(QWidget* parent = nullptr);
  QSize sizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;
};

class SettingsPage : public QWidget {
  Q_OBJECT
 public:
  // Downloading: `detail` is the percent. ReadyToInstall: the download is
  // verified and waits for a restart. DownloadFailed: `detail` is the reason;
  // the download button stays so it can be tried again.
  enum class UpdateState { Idle, Checking, UpToDate, NewVersion, Failed, Downloading, ReadyToInstall,
                           DownloadFailed };
  enum Category { Appearance = 0, Interface, Updates, About, CategoryCount };
  // Page width from which the list and the category sit side by side.
  static constexpr int kWideWidth = 720;

  explicit SettingsPage(const app_settings::Preferences& preferences, QWidget* parent = nullptr);

  // Shows `preferences` without emitting preferencesChanged.
  void setPreferences(const app_settings::Preferences& preferences);
  app_settings::Preferences preferences() const { return preferences_; }
  // `detail` is the new version for NewVersion and the reason for Failed.
  void setUpdateState(UpdateState state, const QString& detail = QString(),
                      const QUrl& page = QUrl());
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
  void checkForUpdatesRequested();
  // Download the new version, or (once downloaded) restart to install it.
  void updateActionRequested();
  void closeRequested();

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
  QWidget* buildPage(Category category, QVBoxLayout** layoutOut);
  QWidget* row(QWidget* parent, const QString& label, QWidget* control);
  QLabel* hint(QWidget* parent, const QString& text);
  QList<QWidget*> focusChain() const;
  static QString categoryName(Category category);

  app_settings::Preferences preferences_;
  bool updating_ = false;
  bool wide_ = true;
  // Narrow mode: a category is shown instead of the list.
  bool narrowShowsCategory_ = false;
  Category current_ = Appearance;

  QWidget* nav_ = nullptr;
  QToolButton* backButton_ = nullptr;
  QLabel* title_ = nullptr;
  QListWidget* list_ = nullptr;
  QPushButton* resetButton_ = nullptr;
  QWidget* contentPane_ = nullptr;
  QWidget* contentHeader_ = nullptr;
  QToolButton* listBackButton_ = nullptr;
  QLabel* categoryTitle_ = nullptr;
  QStackedWidget* pages_ = nullptr;
  QList<QScrollArea*> scrolls_;
  QList<QWidget*> bodies_;

  SegmentedControl* theme_ = nullptr;
  SegmentedControl* textSize_ = nullptr;
  SegmentedControl* readingWidth_ = nullptr;
  ToggleSwitch* restoreLastFile_ = nullptr;
  ToggleSwitch* networkImages_ = nullptr;
  ToggleSwitch* autoHide_ = nullptr;
  SegmentedControl* language_ = nullptr;
  QLabel* languageHint_ = nullptr;
  ToggleSwitch* startupCheck_ = nullptr;
  QPushButton* checkButton_ = nullptr;
  QLabel* updateStatus_ = nullptr;
  QPushButton* releaseButton_ = nullptr;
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

 private:
  QLabel* text_ = nullptr;
  QPushButton* open_ = nullptr;
  QPushButton* close_ = nullptr;
};
