// Main window coordinates the saved baseline, live draft and view histories.
#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QMainWindow>
#include <QPointer>
#include <QRect>
#include <QTextCursor>
#include <QTimer>
#include <QVector>
#include <functional>
#include <memory>
#include <vector>
#include <optional>

#include "app_settings.h"
#include "update_check.h"

namespace motion {
class SpringAnimation;
}

class DocumentView;
class QFileDialog;
class QFileSystemWatcher;
class QMenu;
class FileTreePanel;
class RootsPanel;
class SidePanel;
class OutlinePanel;
class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QVariantAnimation;
class SettingsPage;
class UpdateNotice;
namespace app_update {
class Downloader;
}
class QStackedLayout;
class QHBoxLayout;
class SearchPanel;
class SourceView;
class Toolbar;
class TabStrip;
namespace exporting {
class Job;
struct Options;
}
namespace revisions {
enum class RecordStatus;
}
class WikiIndex;
class WikiCompleter;
class BacklinksPopup;
class DocumentStatsPopup;
struct WikiBacklink;

// Where the main window goes on screen. Pure functions over rects in Qt's
// global (device-independent) coordinates, so they can be tested without a
// real multi-monitor setup. `client` is the window's client rect; kTitleBar
// px above it are kept on screen for the title bar.
namespace window_placement {
inline constexpr int kMargin = 16;
inline constexpr int kTitleBar = 32;
// `wanted`, shrunk to fit `available` less the margins and title bar, centred in it.
QRect centered(const QSize& wanted, const QRect& available);
// True when a usable part of the title bar above `client` is on some screen.
bool titleBarVisible(const QRect& client, const QList<QRect>& available);
// `client` unchanged when its title bar is visible; otherwise moved onto the
// screen under `cursor` (else the nearest one), shrunk to fit, and clamped
// into it (centred when it was not on that screen at all).
QRect keepVisible(const QRect& client, const QList<QRect>& available, const QPoint& cursor);
}  // namespace window_placement

class MainWindow : public QMainWindow {
  Q_OBJECT
 public:
  explicit MainWindow(QWidget* parent = nullptr);
  ~MainWindow() override;
  // offerSave: the switch came from the file panel, so an unsaved document
  // offers "保存并切换" next to discarding.
  // `newTab`: in a new tab whatever the shown one holds (Ctrl+click).
  void openPath(const QString& path, bool sourceMode = false, bool offerSave = false, bool newTab = false);
  // Renames a Markdown file or a folder in place. When it is, or contains, the
  // open document, the session follows without reopening: the draft, undo
  // history, dirty state, scroll and selection are kept. Returns the bridge
  // result ({ok, path, name, isDir, sessionPath} or {ok: false, code, message}).
  QJsonObject renameEntry(const QString& path, const QString& newName);
  // The file panel's rename and move: when wiki links in the open folder
  // point at the note (or at notes in the folder), asks first whether to
  // update them, then renames through renameEntry() and rewrites them. A
  // cancelled rename returns {ok: false, code: "CANCELLED"} with no message.
  QJsonObject renameWithLinks(const QString& path, const QString& newName);
  WikiIndex* wikiIndex() const { return wikiIndex_; }
  // The index of the sidebar folder holding `path` (the active one when no
  // folder holds it): renaming, moving or deleting there updates its links.
  WikiIndex* wikiIndexFor(const QString& path) const;
  // Tests: a place to go once a switched-to note opens is still waiting.
  bool hasPendingWikiReveal() const { return !wikiReveal_.path.isEmpty(); }
  BacklinksPopup* backlinksPopup() const { return backlinksPopup_; }
  DocumentStatsPopup* statsPopup() const { return statsPopup_; }
  // The card listing the notes that link here, opened from the top bar's
  // count (and its shortcut, Ctrl+Shift+L by default). Only a keyboard
  // activation (`selectFirst`) preselects the first row.
  void toggleBacklinks(bool selectFirst = false);
  void toggleDocumentStats();
  void openDocumentStats();
  QString documentPath() const { return documentPath_; }
  // Shows a folder in the file panel and remembers it for the next launch.
  void openFolder(const QString& path);
  void toggleSidebar();
  // Restores the window size, last folder and sidebar preference from the
  // per-user store, or from Vellora.ini in portable mode (app_settings). Only
  // the application's main() calls it; a test that does isolates QSettings
  // first, so test windows never read or write user settings.
  void restoreWorkspace();
  // Settings > Restore last file: opens the document open at the last close,
  // when the choice is on and the file still exists. main() calls it when no
  // file was named on the command line.
  bool openLastFile();
  void showSourceMode();
  bool splicePendingEdits(QString* content);
  void openSearchPanel(bool replaceMode);
  void applyTheme();
  // Settings (gear button, Ctrl+,): a page in place of the document area,
  // the top bar staying. Leaving it (Esc, the back arrow, the gear) shows the
  // document exactly as it was: mode, scroll, selection and unsaved edits.
  // Changes apply at once and, once
  // restoreWorkspace() enabled the store, are saved like the workspace.
  void openSettings();
  void closeSettings();
  SettingsPage* settingsPage() const;
  const app_settings::Preferences& preferences() const { return preferences_; }
  void setPreferences(const app_settings::Preferences& preferences);
  // The desktop session is ending (QGuiApplication::commitDataRequest): with
  // auto-save on, every edited document that can be saved is saved without a
  // prompt. What stays unsaved is asked about, as closing the window asks,
  // only when `mayInteract` (the session manager) allows it. False asks the
  // session manager to cancel the shutdown.
  bool commitSessionData(const std::function<bool()>& mayInteract);
  // Asks GitHub for the newest release. Silent checks (the startup check)
  // only ever show the small notice for a newer version.
  void checkForUpdates(bool silent);
  // Applies one update-check result; used by `updateChecker_` and tests.
  void showUpdateResult(const update_check::Result& result, bool silent);
  // "What's new" (更新内容): the notes for this version (whats_new.h) as a card
  // over the window, from Settings > About and once after an update (main()).
  // "不再显示" records the version once restoreWorkspace() enabled the store;
  // closing it any other way records nothing. False when none is shown
  // (another modal is open, or there are no notes).
  bool showWhatsNew();
  UpdateNotice* updateNotice() const;
  // Top bar auto-hide (off by default). Hidden, the bar gives its space to
  // the document; shown again (pointer at the top, Alt), it floats over the
  // document, so the text never moves.
  bool toolbarHidden() const { return toolbarHidden_; }
  // What the idle timer does: hides the bar now when nothing needs it.
  void autoHideToolbarNow();
  void revealToolbar();
  bool isAsyncBusy() const { return opening_ || planning_ || !pendingOpenPath_.isEmpty(); }
  // Opens the native export dialog (format + format options), then saves.
  void openExportDialog();
  // Exports the open document, unsaved edits included, to `target` without
  // asking. Progress shows in the top bar; a failure is reported. Null when
  // nothing is open or an export is already running.
  exporting::Job* exportTo(int format, const QString& target, const exporting::Options* overrideOptions = nullptr);
  exporting::Job* exportJob() const;
#ifdef VELLORA_CONFLICT_TEST_HOOKS
  std::function<QJsonObject(const QString&, const QString&, const QString&)> conflictSaveHook;
  std::function<QJsonObject(const QString&)> conflictReloadHook;
  // Stands in for the Save As file dialog: the chosen path, or empty to cancel.
  std::function<QString()> saveAsPathHook;
#endif

 signals:
  void asyncIdle();

 protected:
  void closeEvent(QCloseEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void syncWindowFrameTheme();
  void buildUi();
  void applyPreferences(const app_settings::Preferences& preferences);
  // Re-lays the document at the current text size, unless unsaved edits in
  // the reading view would be lost; then it waits for the next save or open.
  void applyTextSize();
  void rememberLastFile();
  bool toolbarMayHide() const;
  bool toolbarAutoHideAllowed() const;
  void setToolbarFloating(bool floating, bool keepScroll = true);
  void placeFloatingToolbar();
  void updateSidebarInset();
  int headingTopOcclusion() const;
  void syncHeadingTopInset();
  void keepDocumentStill(int documentTopShift, bool preserveScroll = true);
  bool pointerAtTop() const;
  void setToolbarHidden(bool hidden, bool animate = true);
  void updateToolbarAutoHide();
  void chooseFile();
  void startOpen(std::function<QJsonObject()> openDocument, bool sourceMode);
  void startOpenFile(const QString& path, bool sourceMode);
  void finishAsync();
  bool save(QString conflictToken = QString(), bool automatic = false);
  // The open file was deleted or moved elsewhere: asks to recreate it where it
  // was or to save the draft as another file. True once the draft is saved.
  bool recoverMissingDocument();
  bool documentMissing() const;
  QString missingDocumentMessage() const;
  bool saveAs(bool requireNewFile = false);
  // Writes the draft to `path`, created when absent, and makes it the open
  // document; the draft, undo history and scroll are kept.
  bool saveTo(const QString& path, bool requireNewFile = false);
  void resetSessionState();
  void setDocumentFields(const QString& path = {}, const QString& name = {}, const QString& content = {},
                         const QString& lineEnding = QStringLiteral("\n"));
  void applyDocumentPlan(QJsonObject& payload, const QString& markdown);
  void runWorker(bool& busyFlag, std::function<QJsonObject()> work, std::function<void(QJsonObject)> onDone);
  void runAsyncPlan(const QString& markdown, std::function<void(QJsonObject)> onReady);
  void noteDocumentEdited();
  QJsonObject runTreeMutation(bool folder, const QString& rebaseFrom, std::function<QJsonObject()> op);
  void pruneFreshFiles(const QString& path, const QString& extra = QString());
  void retargetSessionPath(const QString& sessionPath, const QString& newName = QString());
  bool isOperationBusy() const { return modalOpen_ || busy_ || opening_ || planning_; }
 public:
  // The shown tab's views (each tab has its own pair).
  DocumentView* currentDocumentView() const { return documentView_; }
  SourceView* currentSourceView() const { return sourceView_; }
 private:
  // Edit actions also wait for a queued open; the queue itself checks the rest.
  bool isBusy() const { return isOperationBusy() || !pendingOpenPath_.isEmpty() || compositionActive(); }
  void focusActiveView();
  void restoreFocusAfterDialog();
  static void widenFileDialog(QFileDialog& dialog);
  void afterConfirmedSwitch(std::function<void(quint64)> action, bool newTab = false);
  bool confirmSaveOrDiscard(const QString& message, const QString& saveLabel, const QString& discardLabel);
  // Takes the payload by value so its plan can be handed to the view as the
  // only reference and freed as soon as the view is built (see setPlan).
  void applyDocument(QJsonObject payload, bool restoreReadingPosition = true);
  void applyReload(QJsonObject payload);
  bool preserveBeforeReload();
  enum class DocumentTool { History, EmbedImages, ExtractImages };
  void appendDocumentTools(QMenu* menu);
  void runDocumentTool(DocumentTool tool);
  void replaceDraft(const QString& markdown, bool restored, bool undoing = false,
                    std::function<void()> rollback = {});
  void recordVersionAsync(const QString& path, const QString& markdown, bool automatic, bool fromReload);
  revisions::RecordStatus recordVersionsAndWait(QString path, const QStringList& versions);
  void applyHistoryRecordResult(quint64 session, const QString& path, quint64 token, bool fromReload,
                                revisions::RecordStatus status);
  void scheduleReadingPositionSave();
  void recordCurrentReadingPosition();
  void flushReadingPositions();
  const app_settings::ReadingPosition* savedReadingPosition(const QString& path) const;
  bool restoreDocumentReadingPosition();
  void cancelPendingReadingRestore();
  void setMode(int mode);
  void switchMode(int mode, bool justOpened);
  void refreshIdentity();
  void refreshOutline(const QJsonObject& plan);
  void refreshOutlineForDraft(bool force = false);
  void invalidateHiddenOutline();
  void updateActiveHeading();
  void refreshSearch(bool resetIndex = false);
  void navigateSearch(int delta);
  bool handleFindShortcut(const QKeyEvent* key, QWidget* target = nullptr);
  void showSourceMatch(int index);
  void replaceCurrent();
  void replaceAll();
  void closeSearch();
  void layoutSidebar();
  // The sidebar on its way between its places (docked, floating, away): a
  // slot in the row holds the room the document gives or takes back while
  // `frame` moves the sidebar (or its picture) for each step.
  // A docked open or close told the other way part way hands its slot and
  // speed to the next one (`carry`), which turns round from there.
  struct SidebarCarry {
    SidebarCarry(int s, double v) : slot(s), speed(v) {}
    int slot;
    double speed;  // slot pixels per second
  };
  void runSidebarMotion(int slotFrom, int slotTo, std::function<void(qreal, int)> frame,
                        std::function<void()> done, bool docked = false, SidebarCarry carry = SidebarCarry(-1, 0));
  SidebarCarry takeSidebarCarry() const;
  void finishSidebarMotion();
  void dockSidebar();
  int floatingToolbarInset() const;
  QRect floatingSidebarRect() const;
  void setSidebarVisible(bool visible, bool remember);
  void sidebarShown();
  void showFiles(bool focus);
  void chooseFolder();
  void openFromTree(const QString& path);
  void renameFromTree(const QString& path, const QString& newName);
  void createFileIn(const QString& directory);
  void createAndOpenMarkdown(const QString& directory, const QString& fileName, bool trackFresh, bool sourceMode);
  void deleteFromTree(const QString& path);
  void moveFromTree(const QString& path, const QString& directory);
  // Warns first when a file uses relative links or images, then moves through
  // the core. The open document keeps its draft, undo history and scroll.
  void moveEntry(const QString& path, const QString& directory);
  // Asks, then deletes through the core; a second prompt before anything is
  // destroyed where the recycle bin cannot take it.
  void deleteEntry(const QString& path);
  QJsonObject removeEntry(const QString& path, bool permanent, bool clearHistory);
  // The core closed the session because the open document was deleted.
  void closeDeletedDocument();
  // Settings > Editing. All of them act only once restoreWorkspace() enabled
  // the store (the real application), never in an isolated test window.
  void scheduleAutoSave();
  bool hasAutoSaveDraft() const;
  void autoSaveNow();
  // Auto-save is on and the edits were saved: the caller need not ask.
  bool autoSaveBeforeLeaving();
  // Auto-save found the open file deleted or moved and waits for Ctrl+S.
  bool autoSavePaused() const;
  bool openSourceByDefault() const;
  void rememberLastView(bool source);
  void watchDocument();
  std::optional<QString> diskMarkdown() const;
  std::optional<QString> changedDiskText(bool* readFailed = nullptr) const;
  void checkExternalChange();
  // The file on disk differs from the saved text only in its line ends or
  // byte order mark: takes it as the save baseline without asking.
  enum class LineEndingAdopt { None, Adopted, Reloading };
  LineEndingAdopt adoptLineEndingChange();
  // Whether checkExternalChange would ask about the file on disk now.
  bool externalChangePromptPending() const;
  void reloadFromDisk();
  void saveWorkspace();
  bool confirmSwitch();
  void runTreeWork(bool showErrors);
  void discardFreshFiles(bool keepCurrent);
  void positionSearchPanel();
  void avoidSearchPanel();
  void showError(const QString& message);
  exporting::Options currentExportOptions() const;
  void openExportedFolder();
  void showOpenError(const QString& message);
  void openLink(const QString& href);
  // Wiki links: what renaming or moving notes does to the links at them.
  struct WikiRename {
    QVector<QPair<QString, QString>> moves;
    // File (its path after the moves) -> [{id, note, target}].
    QHash<QString, QJsonArray> edits;
    QStringList files;
    int count = 0;
    // Links that would need the new name written in them but cannot, as it
    // holds # [ ] or |.
    int blocked = 0;
    // Links no spelling keeps on their note (a same-named note at the folder's
    // top and in the linking note's folder): left as written.
    int unreachable = 0;
    // The folder's links are not all known yet (the index is still being
    // built, or stopped at its note limit): links in notes it has not read
    // keep the old name, so the user is told before the rename.
    enum class Incomplete { None, Building, Truncated };
    Incomplete incomplete = Incomplete::None;
    // The open document's path before the moves, and its links' new notes.
    QString document;
    std::function<QString(const QString& note, const QString& fromPath)> retarget;
    // The index of the folder the entries are in, the plan was made from:
    // confirming and applying use it, whichever folder is active by then.
    QPointer<WikiIndex> index;
  };
  // `index`: the folder the entries are in (wikiIndexFor() their path).
  WikiRename planWikiRename(const QVector<QPair<QString, QString>>& moves, WikiIndex* index);
  // The move an inspectRename()/inspectMove() reply describes, in the core's
  // canonical form (the index's own).
  static QVector<QPair<QString, QString>> renameMoves(const QJsonObject& inspected);
  // Asks whether to update the links a plan found: true to update them,
  // false when the user cancels.
  bool confirmWikiRename(const WikiRename& plan, const QString& name, bool move);
  // Everything a plan needs asked before renaming or moving: a new name links
  // cannot spell, then the links to update. False when the user cancels;
  // `update` says whether to rewrite the links afterwards.
  bool confirmWikiPlan(const WikiRename& plan, const QString& name, const QString& newName, bool move, bool* update);
  QJsonObject renameWithPlan(const QString& path, const QString& newName, const WikiRename& plan);
  void applyWikiRename(const WikiRename& plan);
  int retargetOpenDocument(const WikiRename& plan);
  void openWikiLink(const QString& label);
  void openBacklink(const WikiBacklink& backlink, bool newTab = false);
  void revealPendingWikiTarget(int attempt = 0);
  void revealHeadingAt(int index, bool focus = false);
  bool revealHeadingNamed(const QString& heading);
  void refreshBacklinks();
  void refreshBacklinkCount();
  // `path` relative to `index`'s folder, else its file name.
  static QString folderRelative(const QString& path, const WikiIndex* index);
  QString currentMarkdown() const;
  QString sourceMarkdown() const;
  bool collectDraft(bool showFailure = true);
  bool confirmDiscard();
  bool compositionActive() const;
  void enqueueAfterComposition(std::function<void()> action);
  void afterComposition(std::function<void()> action);
  void notifyIfAsyncIdle();
  int ask(const QString& title, const QString& message, const QString& primary,
          const QString& secondary, bool destructive = false,
          const QString& tertiary = QString());

  Toolbar* toolbar_ = nullptr;
  QStackedLayout* stack_ = nullptr;
  DocumentView* documentView_ = nullptr;
  SourceView* sourceView_ = nullptr;
  SearchPanel* search_ = nullptr;
  SidePanel* side_ = nullptr;
  OutlinePanel* outline_ = nullptr;
  RootsPanel* fileTree_ = nullptr;
  QWidget* content_ = nullptr;
  QWidget* body_ = nullptr;
  QHBoxLayout* bodyLayout_ = nullptr;
  bool sideFloating_ = false;
  QPointer<QWidget> sideSlot_;
  QPointer<QVariantAnimation> sideMotion_;
  QPointer<DocumentView> sidebarLayoutView_;
  std::function<void()> sideMotionDone_;
  int sideSlotFrom_ = 0;
  int sideSlotTo_ = 0;
  bool sideMotionDocked_ = false;
  bool sidePreferred_ = false;
  bool settingsEnabled_ = false;
  // restoreWorkspace() is reading the saved workspace: saveWorkspace() waits.
  bool restoringWorkspace_ = false;
  QString pendingTreeRename_;
  QString pendingTreeRenameReal_;
  // New files made from the file panel, as the core reports them, until the
  // user names, saves or keeps working in them. Removed again while still empty.
  QStringList freshFiles_;
  bool restoreSidebarPending_ = false;
  struct PendingRename {
    QString path;
    QString name;
    // The plan made while it waited for its input event to end, and what it
    // was made from (index revision, open document).
    WikiRename plan;
    bool planned = false;
    quint64 revision = 0;
    QString document;
  };
  // Renames typed in the file panel wait for busy work instead of being dropped.
  QVector<PendingRename> pendingRenames_;
  QStringList pendingErrors_;
  // A deletion asked for from the file panel, waiting for busy work and prompts.
  QString pendingDelete_;
  // A move dropped in the file panel, waiting like a deletion.
  QString pendingMovePath_;
  QString pendingMoveDirectory_;
  QTimer treeWorkTimer_;
  QTimer autoSaveTimer_;
  QFileSystemWatcher* documentWatcher_ = nullptr;
  QTimer externalChangeTimer_;
  int externalReadRetries_ = 0;
  // Disk content the user chose to keep their version over; not asked again.
  std::optional<QString> declinedDiskContent_;
  std::optional<size_t> pendingReloadHash_;
  bool externalPromptOpen_ = false;
  QString autoSavePausedPath_;
  quint64 autoSavePausedSession_ = 0;
  bool lastViewSource_ = false;

  app_settings::Preferences preferences_;
  QPointer<SettingsPage> settingsPage_;
  QPointer<QWidget> settingsFocus_;
  // The category shown last, so reopening settings returns to it.
  int settingsCategory_ = 0;
  update_check::Checker* updateChecker_ = nullptr;
  bool updateCheckSilent_ = false;
  QPointer<UpdateNotice> updateNotice_;
  // In-app update: the newest release found, its download and, once
  // verified, the file installed when Vellora closes.
  update_check::Result latestRelease_;
  QDateTime lastUpdateCheck_;
  app_update::Downloader* updateDownloader_ = nullptr;
  int updateProgress_ = 0;
  QString downloadedUpdate_;
  QByteArray downloadedUpdateSha256_;
  QByteArray downloadingUpdateSha256_;
  QString updateFailure_;
  bool installOnClose_ = false;
  std::optional<update_check::Asset> installableUpdateAsset() const;
  bool updateInstallable() const { return installableUpdateAsset().has_value(); }
  void startUpdateDownload();
  void restartToUpdate();
  void syncUpdateState(bool focusAction = false);
  bool toolbarHidden_ = false;
  // Out of the layout, over the document (auto-hide only).
  bool toolbarFloating_ = false;
  bool keepingDocumentStill_ = false;
  // A thin strip along the top edge: the pointer entering it shows the bar.
  QWidget* toolbarHotZone_ = nullptr;
  int lastDocumentScroll_ = 0;
  QPointer<QGraphicsOpacityEffect> toolbarOpacity_;
  QPointer<motion::SpringAnimation> toolbarFade_;
  bool textSizeStale_ = false;
  QString lastFile_;

  QString documentPath_;
  QString documentName_;
  QString savedMarkdown_;
  // Whether savedMarkdown_ reached disk through an auto-save. Only a version
  // written by an auto-save may later be coalesced away by the history throttle.
  bool savedByAutoSave_ = false;
  QString draftMarkdown_;
  // The document's pending edits always address the same original segment tree.
  // Saving does not rebuild that tree or clear its undo stack.
  QString documentBaselineMarkdown_;
  QString documentViewMarkdown_;
  QString sourceBaselineMarkdown_;
  QString lineEnding_ = QStringLiteral("\n");
  QString failure_;
  QString historyNotice_;
  quint64 historyNoticeToken_ = 0;
  bool dirty_ = false;
  bool restoredDraft_ = false;
  bool documentMode_ = true;
  bool applying_ = false;
  bool modalOpen_ = false;
  bool busy_ = false;
  bool opening_ = false;
  bool planning_ = false;
  bool savedFeedback_ = false;
  bool sourceVisited_ = false;
  bool deferredClose_ = false;
  bool refreshingSearch_ = false;
  quint64 session_ = 0;
  quint64 openRequestId_ = 0;
  QString pendingOpenPath_;
  bool pendingOpenSource_ = false;
  bool pendingOpenOfferSave_ = false;
  bool pendingOpenNewTab_ = false;
  int documentScroll_ = 0;
  int sourceScroll_ = 0;
  int sourceTopInset_ = 32;
  int sourceSelectionStart_ = 0;
  int sourceSelectionEnd_ = 0;
  int sourceSearchIndex_ = -1;
  QVector<app_settings::ReadingPosition> readingPositions_;
  bool readingPositionsDirty_ = false;
  QTimer readingSaveTimer_;
  bool documentRestored_ = false;
  bool skipReadingRestore_ = false;
  quint64 readingRestoreToken_ = 0;
  QString searchQuery_;
  struct ResumeSearchState {
    QString query;
    quint64 session = 0;
    quint64 documentRevision = 0;
    bool documentMode = true;
    int index = -1;
    bool valid() const { return !query.isEmpty() && index >= 0; }
    void clear() { *this = ResumeSearchState(); }
  };
  ResumeSearchState resumeSearch_;
  quint64 searchDocumentRevision_ = 0;
  quint64 searchMatchesRevision_ = 0;
  QString outlineMarkdown_;
  bool outlineSynced_ = false;
  QVector<QTextCursor> sourceMatches_;
  QVector<int> sourceHeadingPositions_;
  QTimer dirtyTimer_;
  QTimer maximumDirtyTimer_;
  QTimer compositionTimer_;
  QTimer pendingOpenTimer_;
  QVector<std::function<void()>> compositionActions_;
  QPointer<exporting::Job> exportJob_;
  QString exportStatus_;
  QString exportStatusTip_;  // why images were left out, shown as the status tooltip
  QString exportFolderPath_;  // folder of the last successful export while its notice shows
  quint64 exportNotice_ = 0;
  int lastExportFormat_ = 0;
  QJsonArray headings_;

  WikiIndex* wikiIndex_ = nullptr;
  // One index per sidebar folder (and the open document's own folder when no
  // sidebar folder holds it), by folder; wikiIndex_ is the active folder's.
  QHash<QString, WikiIndex*> wikiIndexes_;
  void syncWikiIndexes();
  void refreshWikiIndexes();
  // A new index whose changes refresh links and backlinks while it is the active one.
  WikiIndex* makeWikiIndex();
  WikiCompleter* wikiCompleter_ = nullptr;
  BacklinksPopup* backlinksPopup_ = nullptr;
  DocumentStatsPopup* statsPopup_ = nullptr;
  // Links to the open document, as last counted, and which document that was.
  int backlinkCount_ = 0;
  QString backlinkCountPath_;
  QTimer wikiChangedTimer_;
  QTimer wikiRefreshTimer_;
  // Where to go once a document opened from a wiki link or a backlink is shown.
  struct WikiReveal {
    QString path;
    QString heading;
    qint64 linkId = -1;
    int line = -1;
    int column = 0;
    QString label;
  } wikiReveal_;

  // ---- Tabs (main_window_tabs.cpp)
  // What a document tab keeps while another tab is shown: its own views (so
  // its undo history and scroll stay) and everything the window holds about
  // the open document. The shown tab's own values live in the members above;
  // its entry here is out of date until the tab is left.
#define VELLORA_TAB_FIELDS(X)                                                                       \
  X(documentView) X(sourceView) X(documentPath) X(documentName) X(savedMarkdown) X(savedByAutoSave) X(draftMarkdown) \
  X(documentBaselineMarkdown) X(documentViewMarkdown) X(sourceBaselineMarkdown) X(lineEnding)       \
  X(failure) X(historyNotice) X(historyNoticeToken) X(dirty) X(restoredDraft) X(documentMode) X(savedFeedback) X(sourceVisited) X(documentScroll) \
  X(sourceScroll) X(sourceTopInset) X(sourceSelectionStart) X(sourceSelectionEnd)                    \
  X(sourceSearchIndex) X(outlineMarkdown) X(outlineSynced) X(sourceMatches)                          \
  X(sourceHeadingPositions) X(headings) X(declinedDiskContent) X(autoSavePausedPath)                \
  X(autoSavePausedSession) X(lastDocumentScroll) X(textSizeStale) X(backlinkCount) X(backlinkCountPath) \
  X(documentRestored) X(skipReadingRestore)
  static quint64 nextTabId() {
    static quint64 last = 0;
    return ++last;
  }
  struct DocumentTab {
#define VELLORA_TAB_FIELD(name) decltype(name##_) name{};
    VELLORA_TAB_FIELDS(VELLORA_TAB_FIELD)
#undef VELLORA_TAB_FIELD
    bool pinned = false;
    // Which tab this is for as long as it is open, whatever it shows: the tab
    // strip follows it by this through opens, renames and moves.
    quint64 id = nextTabId();
    // Its file was rewritten by a link update while it was hidden.
    bool reloadPending = false;
    // Documents this tab showed before (back) and after (forward) this one.
    QStringList back;
    QStringList forward;
  };
  std::vector<std::unique_ptr<DocumentTab>> tabs_;
  int activeTab_ = 0;
  TabStrip* tabStrip_ = nullptr;
  // Closed tabs, newest last (Ctrl+Shift+T).
  QStringList closedTabs_;
  // A new tab made for an open still running: closed again if the open fails.
  bool openingNewTab_ = false;
  quint64 previousTabId_ = 0;
  int indexForTabId(quint64 id) const;
  bool newTabPending_ = false;
  // Set while a tab replaces its document from history (no new history entry).
  bool navigating_ = false;
  void createViews(DocumentView*& document, SourceView*& source, bool applyPreferences);
  void setupViews(DocumentView* document, SourceView* source);
  DocumentTab* makeTab();
  void stashTab(DocumentTab& tab);
  void loadTab(DocumentTab& tab);
  // Leaves the shown tab: its document is parked in the core.
  // False when auto-save tried and failed: the tab stays shown. `autoSave`
  // false when the tab is closing and the user already answered for it.
  bool leaveTab(bool autoSave = true);
  void enterTab(int index, bool parked);
  void afterTabSwitch();
  bool tabSwitchAllowed() const;
  int tabIndexOf(const QString& path) const;
  // Opens `path` in a new tab after the shown one.
  void openInNewTab(const QString& path, bool sourceMode);
  void dropFailedNewTab();
  // The next open goes to a new tab: the shown one has unsaved changes, is
  // pinned, or the user asked for one.
  bool opensInNewTab(bool asked = false) const;
  // Makes the new tab an open about to start (startOpen) goes to.
  bool beginNewTabForOpen();
  // Remembers the shown document in the tab's history before it is replaced.
  void noteHistory(const QString& next);
  void closeTabs(QVector<int> indexes);
  // A pending open: -1/+1 for Back/Forward, 0 for a new destination.
  struct HistoryStep {
    const DocumentTab* tab = nullptr;
    int delta = 0;
    QString path;
    QString previous;
  };
  std::optional<HistoryStep> historyStep_;
  void commitHistoryStep();
  void moveTab(int from, int to);
  void setTabPinned(int index, bool pinned);
  void showTabMenu(int index, const QPoint& global);
  void showTabList(const QPoint& global);
  void reopenClosedTab();
  void navigateHistory(int delta);
  void refreshTabStrip();
  // Shown when there is something to show.
  void syncTabStripVisibility();
  // While the top bar floats, the tab strip floats right below it (at the top
  // once the bar has gone), and tabStripSlot_ holds its place in the column.
  void placeFloatingTabStrip();
  QWidget* tabStripSlot_ = nullptr;
  // Restoring the tabs of the last session (openLastFile).
  QVector<app_settings::OpenTab> restoreTabs_;
  QString restoreTabsActive_;
  bool restoringTabs_ = false;
  // Pinned again once every restored tab is open, in this order.
  QStringList restorePinned_;
  int restoreRetries_ = 0;
  void restoreNextTab();
  // Every tab with unsaved changes asks in turn (closing the window).
  bool confirmCloseAllTabs();
  // Set while closing the window asks about each tab: leaving a tab never
  // auto-saves then, and nothing else may save behind the prompts.
  bool closingWindow_ = false;
  // Saves that must not open a prompt (the session is ending): a conflict or
  // a failed write leaves the document unsaved instead.
  bool quietSave_ = false;
  void saveAllForSessionEnd();
  // The unsaved tabs and their drafts, as answered when the session ended:
  // closing the window then does not ask about the same drafts again.
  QByteArray unsavedFingerprint();
  std::optional<QByteArray> sessionAnswer_;
  // Inactive tabs whose document is at or inside `from` follow a rename/move;
  // `parked` is the core's report of each parked document's old and new path.
  // Tab histories and the closed tabs follow too.
  void retargetInactiveTabs(const QJsonArray& parked, const QString& from, const QString& to);
  // `path` after `from` moved to `to` (normalized), or empty when not at or inside it.
  static QString movedPath(const QString& path, const QString& from, const QString& to);
  // The shown tab's file was deleted with other tabs open: its tab goes and a
  // neighbour is shown, rather than an empty tab staying behind.
  void dropShownTab();
  // Saved background tabs showing `file` read it again when next shown.
  void markTabsForReload(const QString& file);
  // Before the shown tab saves to `path`: a saved tab holding it closes, and
  // one with unsaved changes refuses (false, with the reason shown).
  bool releaseOtherTab(const QString& path);
  // A text size or image setting changed: every tab lays its reading view out
  // again when next shown; `resizeSource` resizes every source view now.
  void markTextSizeStale(bool resizeSource);
  // Inactive tabs whose document was deleted are closed.
  void closeDeletedTabs(const QString& path);

 public:
  // Tabs, for tests.
  int tabCount() const { return int(tabs_.size()); }
  int currentTab() const { return activeTab_; }
  QString tabPath(int index) const;
  bool tabDirty(int index) const;
  bool tabPinned(int index) const;
  void activateTab(int index);
  void closeTab(int index);
  void pinTab(int index, bool pinned) { setTabPinned(index, pinned); }
  // Opens `path` in a new tab (Ctrl+click, middle-click).
  void openPathInNewTab(const QString& path) { openInNewTab(path, false); }
  void goBack() { navigateHistory(-1); }
  void goForward() { navigateHistory(1); }
  // Sidebar actions and saves, as the file panel and Save As run them.
  void deletePath(const QString& path) { deleteEntry(path); }
  void movePath(const QString& path, const QString& directory) { moveEntry(path, directory); }
  bool saveShownTo(const QString& path) { return saveTo(path); }
  // A dialog standing open (what's new, an update card), for restore tests.
  void holdModalForTest(bool open) { modalOpen_ = open; }
};
