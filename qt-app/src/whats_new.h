// "What's new" (更新内容): a card over the window, once after Vellora was
// updated, with what the new version brings. It can also be opened from
// Settings > About. The notes for each release are one JSON file in
// qt-app/whats-new/ (both languages; see the README there).
#pragma once

#include <QList>
#include <QString>
#include <QUrl>
#include <QVector>

#include "chrome.h"

class QLabel;
class QPushButton;
class QScrollArea;
class QSettings;
class QToolButton;

namespace whats_new {

// One row of the notes: a short title and a one-line description under it.
struct Feature {
  QString title;
  QString text;
};

// The notes written for one release.
struct Entry {
  // The version they were written for, as the app reports it ("0.4.3").
  QString version;
  QString title;
  QVector<Feature> features;
  // One quiet line of smaller changes under the list; empty for none.
  QString more;
  bool isValid() const { return !version.isEmpty(); }
};

// Every release's notes, newest first, in the interface language
// (ui_language::applied()).
QVector<Entry> entries();
// The notes written for exactly `version`; an invalid entry when there are none.
Entry entryFor(const QString& version);
// The newest notes not newer than `version` (the release notes a manual
// open shows); an invalid entry when every entry is for a later release.
Entry latestUpTo(const QString& version);
// The release page on GitHub: https://github.com/mirad-tech/vellora/releases/tag/v<version>.
QUrl releaseNotesUrl(const QString& version);

// The settings key holding the version whose notes were last dismissed with
// "不再显示", or the version a fresh install started with.
inline constexpr char kLastSeenKey[] = "whatsNew/lastSeenVersion";
QString lastSeen(const QSettings& settings);
void markSeen(QSettings& settings, const QString& version);

// Whether the notes for `version` should come up at this launch. Call it at
// startup, before anything writes to the store:
// - a store with nothing in it (fallback stores not counted) is a fresh
//   install: `version` is recorded as seen and nothing shows;
// - a store from before this feature (settings but no version recorded) is an
//   update, as is a recorded version older than `version`;
// - it shows only when there are notes for exactly `version`.
// Closing with × / Esc / a click outside records nothing, so it comes up again
// next time; only "不再显示" records the version (markSeen).
bool checkAtStartup(QSettings& settings, const QString& version);

enum Result { Closed = 1, DontShowAgain = 2 };
// Shows `entry` over `parent`'s window and waits until it closes. The card
// names entry.version and links to its release page, which is not the running
// version on a patch release without notes of its own.
Result show(QWidget* parent, const Entry& entry);

}  // namespace whats_new

class WhatsNewDialog final : public ModalCard {
  Q_OBJECT
 public:
  WhatsNewDialog(QWidget* parent, const whats_new::Entry& entry);
  void fitToParent() override;
  void applyTheme();

  QPushButton* dontShowAgainButton() const { return primary_; }
  QPushButton* releaseNotesButton() const { return link_; }
  QToolButton* closeButton() const { return close_; }
  QScrollArea* body() const { return body_; }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;
  bool focusNextPrevChild(bool next) override;

 private:
  void refreshTexts();
  bool scrollBodyForKey(QKeyEvent* event);

  whats_new::Entry entry_;
  QWidget* header_ = nullptr;
  QToolButton* close_ = nullptr;
  QLabel* eyebrow_ = nullptr;
  QLabel* title_ = nullptr;
  QScrollArea* body_ = nullptr;
  QWidget* bodyContent_ = nullptr;
  QList<QWidget*> dots_;
  QList<QLabel*> featureTitles_;
  QList<QLabel*> featureTexts_;
  QLabel* more_ = nullptr;
  QWidget* footer_ = nullptr;
  QPushButton* link_ = nullptr;
  QPushButton* primary_ = nullptr;
};
