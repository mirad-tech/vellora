// Settings: theme, top bar auto-hide, UI language, update check and About.
// An in-window card over the same dimmed backdrop as the other dialogs. Every
// change is reported at once (preferencesChanged); MainWindow applies and
// stores it, so there is no OK/Cancel step.
#pragma once

#include <QAbstractButton>
#include <QFrame>
#include <QUrl>

#include "app_settings.h"

class QLabel;
class QPushButton;
class QScrollArea;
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

class SettingsDialog : public QFrame {
  Q_OBJECT
 public:
  enum class UpdateState { Idle, Checking, UpToDate, NewVersion, Failed };

  // `host` is the backdrop the card sits on; it is sized to the window.
  SettingsDialog(QWidget* host, const app_settings::Preferences& preferences);

  // Shows `preferences` without emitting preferencesChanged.
  void setPreferences(const app_settings::Preferences& preferences);
  app_settings::Preferences preferences() const { return preferences_; }
  // `detail` is the new version for NewVersion and the reason for Failed.
  void setUpdateState(UpdateState state, const QString& detail = QString(),
                      const QUrl& page = QUrl());
  void fitToParent();
  void applyTheme();
  // Keyboard focus on the first control.
  void focusFirst();

 signals:
  void preferencesChanged(const app_settings::Preferences& preferences);
  void checkForUpdatesRequested();
  void closeRequested();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  bool focusNextPrevChild(bool next) override;

 private:
  void publish();
  void refreshLanguageHint();
  QWidget* row(const QString& label, QWidget* control, QLabel** labelOut = nullptr);
  QLabel* hint(const QString& text);
  QLabel* section(const QString& text);
  QList<QWidget*> focusChain() const;

  app_settings::Preferences preferences_;
  bool updating_ = false;
  QScrollArea* scroll_ = nullptr;
  QWidget* body_ = nullptr;
  SegmentedControl* theme_ = nullptr;
  ToggleSwitch* autoHide_ = nullptr;
  SegmentedControl* language_ = nullptr;
  QLabel* languageHint_ = nullptr;
  ToggleSwitch* startupCheck_ = nullptr;
  QPushButton* checkButton_ = nullptr;
  QLabel* updateStatus_ = nullptr;
  QPushButton* releaseButton_ = nullptr;
  QUrl releasePage_;
};

// The quiet note a startup check shows when a newer release exists: bottom
// right of the document area, until the user opens the release or closes it.
class UpdateNotice : public QFrame {
  Q_OBJECT
 public:
  UpdateNotice(QWidget* parent, const QString& version, const QUrl& page);
  void applyTheme();
  void place();

 signals:
  void dismissed();

 private:
  QLabel* text_ = nullptr;
  QPushButton* open_ = nullptr;
  QPushButton* close_ = nullptr;
};
