#include "main_window.h"

#include <QAbstractAnimation>
#include <QApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStringDecoder>
#include <QTimer>
#include <QUrl>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <optional>
#include <utility>

#include "app_settings.h"
#include "app_update.h"
#include "bridge.h"
#include "chrome.h"
#include "document_stats.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "motion.h"
#include "remote_images.h"
#include "revisions.h"
#include "settings_page.h"
#include "source_view.h"
#include "tab_strip.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "update_check.h"
#include "whats_new.h"
#include "wiki_index.h"
#include "wiki_ui.h"

// ---------------------------------------------------------------- Settings > Editing

void MainWindow::scheduleAutoSave() {
  if (!settingsEnabled_ || preferences_.autoSave != app_settings::AutoSave::AfterPause) return;
  autoSaveTimer_.start(preferences_.autoSaveDelaySeconds * 1000);
}

void MainWindow::autoSaveNow() {
  if (!settingsEnabled_ || preferences_.autoSave == app_settings::AutoSave::Off || closingWindow_) return;
  if (documentPath_.isEmpty() || !dirty_ || !failure_.isEmpty() || externalPromptOpen_ ||
      declinedDiskContent_ || restoredDraft_) return;
  // Busy, a prompt, an IME composition or an open formula editor: try again once it is over.
  if (isBusy() || QApplication::activeModalWidget() || (documentMode_ && documentView_->mathEditorOpen())) {
    if (preferences_.autoSave == app_settings::AutoSave::AfterPause) autoSaveTimer_.start(1000);
    return;
  }
  // Deleted or moved elsewhere: asking where to save on every pause would take
  // the keys meant for the text. Auto-save waits; Ctrl+S, closing or switching
  // files still offer recreating it or Save As.
  if (documentMissing()) {
    autoSavePausedPath_ = documentPath_;
    autoSavePausedSession_ = session_;
    refreshIdentity();
    return;
  }
  autoSavePausedPath_.clear();
  save({}, true);
}

bool MainWindow::autoSavePaused() const {
  return !autoSavePausedPath_.isEmpty() && autoSavePausedPath_ == documentPath_ &&
         autoSavePausedSession_ == session_;
}

bool MainWindow::autoSaveBeforeLeaving() {
  if (!settingsEnabled_ || preferences_.autoSave == app_settings::AutoSave::Off) return false;
  if (documentPath_.isEmpty() || !dirty_ || !failure_.isEmpty() || restoredDraft_ || declinedDiskContent_) return false;
  autoSaveTimer_.stop();
  return save({}, true);
}

bool MainWindow::openSourceByDefault() const {
  if (!settingsEnabled_) return false;
  switch (preferences_.defaultView) {
    case app_settings::DefaultView::Source: return true;
    case app_settings::DefaultView::Remember: return lastViewSource_;
    case app_settings::DefaultView::Document: break;
  }
  return false;
}

void MainWindow::rememberLastView(bool source) {
  if (lastViewSource_ == source) return;
  lastViewSource_ = source;
  if (!settingsEnabled_ || preferences_.defaultView != app_settings::DefaultView::Remember) return;
  const auto settings = app_settings::open();
  app_settings::saveLastViewSource(*settings, source);
}

void MainWindow::watchDocument() {
  if (!documentWatcher_) return;
  const QStringList watched = documentWatcher_->files();
  if (!settingsEnabled_ || documentPath_.isEmpty()) {
    if (!watched.isEmpty()) documentWatcher_->removePaths(watched);
    return;
  }
  if (watched.size() == 1 && watched.first() == documentPath_) return;
  if (!watched.isEmpty()) documentWatcher_->removePaths(watched);
  if (QFileInfo::exists(documentPath_)) documentWatcher_->addPath(documentPath_);
}

namespace {
// One form for comparing what is on disk with what Vellora last read or wrote:
// no leading BOM, \n line ends. Both sides go through it, so a BOM or CR line
// ends the core keeps when saving never look like a change made elsewhere.
QString comparableText(QString text) {
  if (text.startsWith(QChar(0xFEFF))) text.remove(0, 1);
  return text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
}

}  // namespace

std::optional<QString> MainWindow::diskMarkdown() const {
  // Do not follow a link substituted for the open file, or allocate an
  // unbounded buffer if an external tool replaces it with a large binary.
  constexpr qint64 limit = 32 * 1024 * 1024;
  const QFileInfo info(documentPath_);
  if (!info.isFile() || !FileTreePanel::samePath(info.canonicalFilePath(), documentPath_) ||
      info.size() > limit) return std::nullopt;
  QFile file(documentPath_);
  if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
  const QByteArray bytes = file.read(info.size() + 1);
  if (bytes.size() != info.size() || file.error() != QFile::NoError || !file.atEnd()) return std::nullopt;
  const QFileInfo after(documentPath_);
  if (after.size() != info.size() || after.lastModified() != info.lastModified() ||
      after.canonicalFilePath() != info.canonicalFilePath()) return std::nullopt;
  // Decoded as the core reads it, a leading BOM kept as U+FEFF, so exactly one
  // is dropped from each side.
  QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom | QStringDecoder::Flag::Stateless);
  const QString text = utf8(bytes);
  if (utf8.hasError()) return std::nullopt;
  return text;
}

std::optional<QString> MainWindow::changedDiskText(bool* readFailed) const {
  if (readFailed) *readFailed = false;
  if (!settingsEnabled_ || documentPath_.isEmpty() || externalPromptOpen_) return std::nullopt;
  auto contents = diskMarkdown();
  if (!contents) {
    if (readFailed) *readFailed = true;
    return std::nullopt;
  }
  const QString disk = comparableText(std::move(*contents));
  // Gone, unreadable, unchanged, or already declined: nothing to act on.
  if (disk == comparableText(savedMarkdown_) || (declinedDiskContent_ && disk == *declinedDiskContent_))
    return std::nullopt;
  return disk;
}

MainWindow::LineEndingAdopt MainWindow::adoptLineEndingChange() {
  // Another program rewrote only the line ends or the byte order mark (a Git
  // checkout with autocrlf, an editor saving CRLF). changedDiskText() calls
  // that no change, so nothing is asked; but the core compares bytes, and the
  // next save would report a conflict whose comparison shows no difference.
  // The disk version becomes the baseline instead, its line ends kept for the
  // text the user has not changed.
  if (documentPath_.isEmpty() || isBusy() || modalOpen_) return LineEndingAdopt::None;
  const auto disk = diskMarkdown();
  if (!disk || *disk == savedMarkdown_ || comparableText(*disk) != comparableText(savedMarkdown_))
    return LineEndingAdopt::None;
  if (!collectDraft(false)) return LineEndingAdopt::None;
  const bool wasDirty = dirty_;
  const QJsonObject adopted = bridge::adoptLineEnding(documentPath_, savedMarkdown_);
  if (!adopted.value("ok").toBool()) {
    // Written again meanwhile with other text: the core kept the previous
    // baseline, and the watcher reports the change like any other.
    if (adopted.value("code").toString() == QStringLiteral("CONTENT_CHANGED")) externalChangeTimer_.start();
    return LineEndingAdopt::None;
  }
  const QString content = adopted.value("document").toObject().value("content").toString();
  savedMarkdown_ = documentBaselineMarkdown_ = sourceBaselineMarkdown_ = content;
  if (!wasDirty) draftMarkdown_ = documentViewMarkdown_ = content;
  savedByAutoSave_ = false;
  lineEnding_ = adopted.value("lineEnding").toString(QStringLiteral("\n"));
  collectDraft(false);
  // A byte order mark added under the source view's unchanged text: the view
  // itself is read again, with nothing of the user's to lose.
  if (!wasDirty && dirty_) {
    dirty_ = false;
    reloadFromDisk();
    return LineEndingAdopt::Reloading;
  }
  refreshIdentity();
  return LineEndingAdopt::Adopted;
}

bool MainWindow::externalChangePromptPending() const {
  // The same tests checkExternalChange makes before it asks.
  if (!changedDiskText()) return false;
  return dirty_ || preferences_.externalChange != app_settings::ExternalChange::Reload;
}

void MainWindow::checkExternalChange() {
  // Saving replaces the file, which can drop it from the watcher: watch again.
  watchDocument();
  if (!settingsEnabled_ || documentPath_.isEmpty() || externalPromptOpen_) return;
  // An open formula owns an uncommitted draft that collectDraft(false) cannot see.
  if (isBusy() || QApplication::activeModalWidget() || (documentMode_ && documentView_->mathEditorOpen())) {
    externalChangeTimer_.start();
    return;
  }
  bool readFailed = false;
  const auto disk = changedDiskText(&readFailed);
  const auto pending = std::exchange(pendingReloadHash_, std::nullopt);
  // A writer may have temporarily removed the watched file, or stopped
  // between UTF-8 bytes. No further watch event is guaranteed in either case.
  if (readFailed && externalReadRetries_ < 3) {
    ++externalReadRetries_;
    externalChangeTimer_.start();
    return;
  }
  externalReadRetries_ = 0;
  if (!disk) {
    if (!readFailed) adoptLineEndingChange();
    return;
  }
  if (!collectDraft(false)) return;
  if (!dirty_ && preferences_.externalChange == app_settings::ExternalChange::Reload) {
    // An in-place writer may pause after truncating the file. Require two
    // matching observations before an unattended reload; don't retain a copy.
    const size_t fingerprint = qHash(*disk, size_t(session_));
    if (pending != fingerprint) {
      pendingReloadHash_ = fingerprint;
      externalChangeTimer_.start();
      return;
    }
    reloadFromDisk();
    return;
  }
  const QString message = dirty_
      ? ui::tr("“%1”已被其他程序修改。\n\n你还有未保存的更改，重新加载会丢失这些更改。").arg(documentName_)
      : ui::tr("“%1”已被其他程序修改。要重新加载吗？").arg(documentName_);
  int answer = 0;
  const quint64 session = session_;
  {
    QScopedValueRollback<bool> prompt(externalPromptOpen_, true);
    QScopedValueRollback<bool> modal(modalOpen_, true);
    answer = ModalDialog::ask(this, ui::tr("文件已在别处修改"), message,
        dirty_ ? ui::tr("放弃更改并重新加载") : ui::tr("重新加载"), ui::tr("保留当前内容"), dirty_,
        ui::tr("另存为…"), [this, before = *disk] { revisions::showDiff(this, before, comparableText(draftMarkdown_)); });
  }
  if (session != session_) return;
  if (answer == 3 && saveAs(true)) return;
  if (answer == 2) {
    // An editor can have written again while the comparison was visible.
    if (dirty_ && changedDiskText() != disk) {
      externalChangeTimer_.start();
      return;
    }
    reloadFromDisk();
  } else if (session == session_) {
    declinedDiskContent_ = *disk;
    autoSaveTimer_.stop();
    refreshIdentity();
    // Writes during the modal may have replaced the watched inode.
    externalChangeTimer_.start();
  }
}

void MainWindow::reloadFromDisk() {
  if (documentPath_.isEmpty() || isAsyncBusy()) return;
  if (!preserveBeforeReload()) {
    declinedDiskContent_ = changedDiskText();
    autoSaveTimer_.stop();
    refreshIdentity();
    return;
  }
  declinedDiskContent_.reset();
  autoSaveTimer_.stop();
  const QString path = documentPath_;
  // The file changed elsewhere: its links and headings in the index too.
  wikiIndexFor(path)->updateFile(path);
  runWorker(opening_, [path] { return bridge::openDocument(path); }, [this](QJsonObject result) {
    opening_ = false;
    if (result.value("ok").toBool()) applyReload(std::move(result));
    else showOpenError(result.value("message").toString());
    finishAsync();
  });
}

// ---------------------------------------------------------------- Settings

SettingsPage* MainWindow::settingsPage() const { return settingsPage_; }
UpdateNotice* MainWindow::updateNotice() const { return updateNotice_; }

void MainWindow::openSettings() {
  if (settingsPage_) {
    // Already open (Ctrl+, again): just bring the keyboard back to it.
    if (!settingsPage_->isAncestorOf(QApplication::focusWidget())) settingsPage_->focusFirst();
    return;
  }
  if (modalOpen_ || compositionActive()) return;
  settingsFocus_ = QApplication::focusWidget();
  if (sideFloating_ && side_->isVisible()) setSidebarVisible(false, false);
  if (statsPopup_ && statsPopup_->isVisible()) statsPopup_->dismiss();
  // The page takes the document area's place below the top bar. The document
  // widgets are only hidden: their text, undo history, mode, scroll and
  // selection stay exactly as they are, and nothing marks the document changed.
  auto* page = new SettingsPage(preferences_, centralWidget());
  settingsPage_ = page;
  const auto clearHistory = [this] {
    if (ask(ui::tr("清除全部历史版本"), ui::tr("将删除所有文档在本机的历史版本，且无法撤销。"),
            ui::tr("清除全部"), ui::tr("取消"), true) == 2 && !revisions::clearAll())
      showError(ui::tr("部分历史版本无法清除，请检查文件权限。"));
  };
  connect(page, &SettingsPage::clearHistoryRequested, this, clearHistory);
  connect(page, &SettingsPage::preferencesChanged, this, [this, clearHistory](const auto& prefs) {
    const bool disabling = preferences_.keepHistory && !prefs.keepHistory;
    setPreferences(prefs);
    if (disabling && revisions::hasAny()) clearHistory();
  });
  connect(page, &SettingsPage::checkForUpdatesRequested, this, [this] { checkForUpdates(false); });
  connect(page, &SettingsPage::updateActionRequested, this, [this] {
    if (!downloadedUpdate_.isEmpty()) restartToUpdate();
    else startUpdateDownload();
  });
  connect(page, &SettingsPage::closeRequested, this, &MainWindow::closeSettings, Qt::QueuedConnection);
  connect(page, &SettingsPage::whatsNewRequested, this, &MainWindow::showWhatsNew, Qt::QueuedConnection);
  if (updateChecker_ && updateChecker_->isRunning() && !updateCheckSilent_)
    page->setUpdateState(SettingsPage::UpdateState::Checking);
  else syncUpdateState();
  page->resize(body_->size());
  page->setCurrentCategory(static_cast<SettingsPage::Category>(settingsCategory_), false);
  static_cast<QBoxLayout*>(centralWidget()->layout())->addWidget(page, 1);
  body_->hide();
  // The page comes down from the bar's settings button into the document's
  // place; the effect goes once it is there.
  if (surfaceMotionEnabled() && isVisible()) {
    QGraphicsEffect* entrance = createSurfaceEffect(page, theme::Elevation::None, QPointF(0, -8));
    page->setGraphicsEffect(entrance);
    if (auto* motion = entrance->findChild<QVariantAnimation*>(QStringLiteral("surfaceEnterAnimation"))) {
      connect(motion, &QVariantAnimation::finished, page, [page] { page->setGraphicsEffect(nullptr); },
              Qt::QueuedConnection);
    }
  }
  page->show();
  centralWidget()->layout()->activate();
  toolbar_->setSettingsChecked(true);
  // The bar stays visible for as long as the page is open (toolbarMayHide).
  revealToolbar();
  page->focusFirst();
}

bool MainWindow::showWhatsNew() {
  if (modalOpen_ || compositionActive()) return false;
  const QString version = QCoreApplication::applicationVersion();
  whats_new::Entry entry = whats_new::latestUpTo(version);
#ifdef VELLORA_ENABLE_TEST_HOOKS
  // An isolated test launch that asked for the card (VELLORA_WHATS_NEW) may
  // preview notes written for a coming release; real launches never do.
  if (!entry.isValid() && !qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty() &&
      qEnvironmentVariableIsSet("VELLORA_WHATS_NEW") && !whats_new::entries().isEmpty())
    entry = whats_new::entries().first();
#endif
  if (!entry.isValid()) return false;
  whats_new::Result result = whats_new::Closed;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    result = whats_new::show(this, entry);
  }
  if (result == whats_new::DontShowAgain && settingsEnabled_) {
    const auto settings = app_settings::open();
    whats_new::markSeen(*settings, version);
  }
  return true;
}

void MainWindow::closeSettings() {
  if (!settingsPage_) return;
  SettingsPage* page = settingsPage_;
  settingsCategory_ = page->currentCategory();
  settingsPage_.clear();
  // Back up toward the bar, uncovering the document.
  leaveSurface(page, QPointF(0, -8), theme::Elevation::None);
  body_->show();
  page->hide();
  page->deleteLater();
  toolbar_->setSettingsChecked(false);
  if (settingsFocus_ && settingsFocus_->isVisible()) settingsFocus_->setFocus(Qt::OtherFocusReason);
  else focusActiveView();
  updateToolbarAutoHide();
}

void MainWindow::setPreferences(const app_settings::Preferences& preferences) {
  const bool rememberNow = preferences_.defaultView != app_settings::DefaultView::Remember &&
                           preferences.defaultView == app_settings::DefaultView::Remember;
  applyPreferences(preferences);
  if (settingsPage_ && settingsPage_->preferences() != preferences)
    settingsPage_->setPreferences(preferences);
  if (!settingsEnabled_) return;
  const auto settings = app_settings::open();
  app_settings::savePreferences(*settings, preferences_);
  if (rememberNow && !documentPath_.isEmpty()) {
    lastViewSource_ = !documentMode_;
    app_settings::saveLastViewSource(*settings, lastViewSource_);
  }
}

void MainWindow::applyPreferences(const app_settings::Preferences& preferences) {
  const app_settings::Preferences previous = std::exchange(preferences_, preferences);
  shortcuts::setOverrides(preferences.shortcuts);
  toolbar_->refreshShortcutHints();
  search_->refreshShortcutHints();
  if (preferences.autoSave != app_settings::AutoSave::AfterPause) autoSaveTimer_.stop();
  theme::setMode(preferences.theme == app_settings::ThemeChoice::Light  ? theme::Mode::Light
                 : preferences.theme == app_settings::ThemeChoice::Dark ? theme::Mode::Dark
                                                                        : theme::Mode::System);
  const int width = app_settings::readingWidthPixels(preferences.readingWidth);
  if (width != theme::documentMaxWidth()) {
    theme::setDocumentMaxWidth(width);
    // Every tab's views, so a tab in the background is right when shown.
    for (const auto& tab : tabs_) {
      DocumentView* document = tab.get() == tabs_[activeTab_].get() ? documentView_ : tab->documentView;
      SourceView* source = tab.get() == tabs_[activeTab_].get() ? sourceView_ : tab->sourceView;
      if (document) document->applyReadingWidth();
      if (source) source->applyReadingWidth();
    }
  }
  // Line spacing and the Chinese first-line indent are part of the layout,
  // like the text size: set all three first so one layout pass covers them.
  const qreal spacing = app_settings::lineSpacingFactor(preferences.lineSpacing);
  if (!qFuzzyCompare(spacing, theme::lineSpacing()) || preferences.chineseIndent != theme::chineseIndent()) {
    theme::setLineSpacing(spacing);
    theme::setChineseIndent(preferences.chineseIndent);
    markTextSizeStale(false);
  }
  const qreal scale = app_settings::textScale(preferences.textSize);
  if (!qFuzzyCompare(scale, theme::textScale())) {
    theme::setTextScale(scale);
    // The source views take the size at once; each reading view is laid out
    // again when its tab is shown (afterTabSwitch -> applyTextSize).
    markTextSizeStale(true);
  }
  applyTextSize();
  for (const auto& tab : tabs_) {
    SourceView* source = tab.get() == tabs_[activeTab_].get() ? sourceView_ : tab->sourceView;
    if (!source) continue;
    source->setTabSpaces(app_settings::sourceTabSpaces(preferences.sourceTabWidth));
    source->setWrapLines(preferences.sourceWrap);
  }
  // Network images change how image runs are built: lay the document out
  // again (after a save when the reading view holds unsaved edits).
  if (preferences.showNetworkImages != remote_images::enabled()) {
    remote_images::setEnabled(preferences.showNetworkImages);
    markTextSizeStale(false);
    applyTextSize();
  }
  // Turned on with a document open: that is the one to reopen. (At startup
  // nothing is open yet and the stored file stays.)
  if (preferences.restoreLastFile && !previous.restoreLastFile && !documentPath_.isEmpty()) rememberLastFile();
  if (!preferences.rememberReadingPosition) {
    readingSaveTimer_.stop();
    readingPositions_.clear();
    readingPositionsDirty_ = false;
  }
  // The language is read once at startup (main.cpp); the settings page says so.
  if (!preferences.autoHideToolbar) {
    setToolbarHidden(false, false);
    setToolbarFloating(false);
  } else {
    lastDocumentScroll_ = documentView_->verticalScrollBar()->value();
    updateToolbarAutoHide();
  }
}

// ---------------------------------------------------------------- Update check

void MainWindow::checkForUpdates(bool silent) {
  if (!updateChecker_) {
    updateChecker_ = new update_check::Checker(this);
    connect(updateChecker_, &update_check::Checker::finished, this,
            [this](const update_check::Result& result) { showUpdateResult(result, updateCheckSilent_); });
  }
  // A manual check while the silent one runs takes over its result.
  if (updateChecker_->isRunning()) {
    if (!silent) updateCheckSilent_ = false;
  } else {
    updateCheckSilent_ = silent;
    updateChecker_->check(QCoreApplication::applicationVersion());
  }
  if (!silent && settingsPage_) settingsPage_->setUpdateState(SettingsPage::UpdateState::Checking);
}

void MainWindow::showUpdateResult(const update_check::Result& result, bool silent) {
  using Status = update_check::Result::Status;
  const bool newRelease = result.status == Status::NewVersion &&
                          (latestRelease_.status != Status::NewVersion || latestRelease_.version != result.version);
  const bool backToUpToDate = result.status == Status::UpToDate && latestRelease_.status == Status::NewVersion;
  if (newRelease || backToUpToDate) {
    // A different release than the one downloaded (or no longer newer): start over.
    if (updateDownloader_) updateDownloader_->cancel();
    downloadedUpdate_.clear();
    downloadedUpdateSha256_.clear();
    downloadingUpdateSha256_.clear();
    updateFailure_.clear();
  }
  if (result.status != Status::Error) {
    latestRelease_ = result;
    if (result.status == Status::UpToDate) {
      lastUpdateCheck_ = QDateTime::currentDateTimeUtc();
      if (settingsEnabled_) {
        const auto settings = app_settings::open();
        app_settings::saveLastUpdateCheck(*settings, lastUpdateCheck_, QCoreApplication::applicationVersion());
      }
    } else if (result.status == Status::NewVersion) {
      lastUpdateCheck_ = QDateTime();
      if (settingsEnabled_) {
        const auto settings = app_settings::open();
        app_settings::saveLastUpdateCheck(*settings, QDateTime(), QString());
      }
    }
  }
  if (silent) {
    if (result.status != Status::Error) syncUpdateState();
    // The startup check stays quiet unless there is something new.
    if (result.status != Status::NewVersion || updateNotice_) return;
    updateNotice_ = new UpdateNotice(content_, result.version, result.page, updateInstallable());
    connect(updateNotice_, &UpdateNotice::updateRequested, this, [this] {
      settingsCategory_ = SettingsPage::Updates;
      openSettings();
      if (settingsPage_) settingsPage_->setCurrentCategory(SettingsPage::Updates);
      startUpdateDownload();
    });
    connect(updateNotice_, &UpdateNotice::dismissed, this, [this] {
      // Back down into the corner it came up from.
      if (updateNotice_) leaveSurface(updateNotice_, QPointF(0, 8), theme::Elevation::Card);
      if (updateNotice_) updateNotice_->deleteLater();
      updateNotice_.clear();
      updateToolbarAutoHide();
    });
    updateNotice_->show();
    updateNotice_->place();
    revealToolbar();
    return;
  }
  if (!settingsPage_) return;
  if (result.status != Status::Error) { syncUpdateState(true); return; }
  settingsPage_->setUpdateState(SettingsPage::UpdateState::Failed, result.error, result.page);
}

// ---------------------------------------------------------------- In-app update

std::optional<update_check::Asset> MainWindow::installableUpdateAsset() const {
  if (latestRelease_.status != update_check::Result::Status::NewVersion) return std::nullopt;
  const app_update::Kind kind = app_update::currentKind();
  const auto asset = app_update::pickAsset(latestRelease_.assets, latestRelease_.version, kind,
                                           app_update::appImageArch());
  // An AppImage is replaced in its own folder, which must be writable.
  if (!asset || (kind == app_update::Kind::AppImage &&
                 !QFileInfo(QFileInfo(app_update::downloadPath(kind, *asset)).absolutePath()).isWritable()))
    return std::nullopt;
  return asset;
}

void MainWindow::syncUpdateState(bool focusAction) {
  if (!settingsPage_) return;
  using Status = update_check::Result::Status;
  using State = SettingsPage::UpdateState;
  if (latestRelease_.status == Status::UpToDate && lastUpdateCheck_.isValid()) {
    settingsPage_->setUpdateState(State::UpToDate, SettingsPage::formatLastChecked(lastUpdateCheck_),
                                  latestRelease_.page);
    return;
  }
  if (latestRelease_.status != Status::NewVersion) return;
  settingsPage_->setUpdateInstallable(updateInstallable());
  if (updateDownloader_ && updateDownloader_->isRunning())
    settingsPage_->setUpdateState(State::Downloading, QString::number(updateProgress_), latestRelease_.page);
  else if (!downloadedUpdate_.isEmpty())
    settingsPage_->setUpdateState(State::ReadyToInstall, QString(), latestRelease_.page);
  else if (!updateFailure_.isEmpty())
    settingsPage_->setUpdateState(State::DownloadFailed, updateFailure_, latestRelease_.page);
  else
    settingsPage_->setUpdateState(State::NewVersion, latestRelease_.version, latestRelease_.page, focusAction);
}

void MainWindow::startUpdateDownload() {
  const auto asset = installableUpdateAsset();
  // Portable copy, no file for this build, or an AppImage in a folder this
  // user cannot write: the release page instead.
  if (!asset) {
    if (latestRelease_.page.isValid()) openUrlOrExplain(this, latestRelease_.page);
    return;
  }
  if (!downloadedUpdate_.isEmpty() || (updateDownloader_ && updateDownloader_->isRunning())) {
    syncUpdateState();
    return;
  }
  if (!updateDownloader_) {
    updateDownloader_ = new app_update::Downloader(this);
    connect(updateDownloader_, &app_update::Downloader::progress, this, [this](int percent) {
      if (percent == updateProgress_) return;
      updateProgress_ = percent;
      syncUpdateState();
    });
    connect(updateDownloader_, &app_update::Downloader::finished, this,
            [this](bool ok, const QString& pathOrError) {
              if (ok) {
                downloadedUpdate_ = pathOrError;
                downloadedUpdateSha256_ = downloadingUpdateSha256_;
              } else {
                updateFailure_ = pathOrError;
              }
              downloadingUpdateSha256_.clear();
              syncUpdateState();
            });
  }
  updateFailure_.clear();
  updateProgress_ = 0;
  downloadingUpdateSha256_ = asset->sha256;
  updateDownloader_->start(*asset, app_update::downloadPath(app_update::currentKind(), *asset));
  syncUpdateState();
}

void MainWindow::restartToUpdate() {
  if (downloadedUpdate_.isEmpty()) return;
  if (exportJob_ || busy_ || isAsyncBusy()) {
    showError(exportJob_ ? ui::tr("正在导出，请等当前导出完成。") : ui::tr("当前文档正在处理中，请稍后再试。"));
    return;
  }
  // closeEvent asks about unsaved changes first, then installs.
  installOnClose_ = true;
  close();
  // Still open: the user kept editing (a close waiting for the input method
  // to finish composing still installs once it closes).
  if (isVisible() && !deferredClose_) installOnClose_ = false;
}

// ---------------------------------------------------------------- Top bar auto-hide

bool MainWindow::toolbarAutoHideAllowed() const {
  // Only while reading a document with nothing that needs the bar: never in
  // source mode, with search open, during IME composition, with unsaved
  // changes or an error in the bar, with a dialog, the settings page or a
  // notice up. Then the bar goes back into its place above the document.
  if (!preferences_.autoHideToolbar || documentPath_.isEmpty() || !documentMode_) return false;
  if (search_->isVisible() || isBusy() || dirty_ || !failure_.isEmpty()) return false;
  if (exportJob_ || !exportStatus_.isEmpty() || settingsPage_ || updateNotice_) return false;
  if (backlinksPopup_ && backlinksPopup_->isVisible()) return false;
  if (statsPopup_ && statsPopup_->isVisible()) return false;
  return true;
}

bool MainWindow::toolbarMayHide() const {
  // Nor while the pointer or keyboard focus is on the bar.
  if (!toolbarAutoHideAllowed()) return false;
  // Nor while the pointer is on the tab strip right below the shown bar: the
  // reader is reaching for a tab.
  if (toolbarFloating_ && !toolbarHidden_ && tabStrip_ && tabStrip_->isVisible() &&
      tabStrip_->rect().contains(tabStrip_->mapFromGlobal(QCursor::pos())))
    return false;
  // The first hide gives the bar's space to the document and scrolls it by the
  // bar's height to keep the text still. Near the top, or in a document too
  // short to scroll that far, the scroll would be cut short and the text would
  // jump, so the bar stays until the reader is further down. (Scrolling back
  // up near the top puts it back in its place; see the scroll handler.)
  QScrollBar* bar = documentView_->verticalScrollBar();
  const int height = toolbar_->height();
  if (bar->value() < height) return false;
  // A document only slightly taller than the window would drop below the
  // top-of-page threshold as soon as the bar yields its space, so leave the
  // bar in place instead of hiding and immediately bouncing it back.
  if (!toolbarFloating_ && bar->maximum() < 2 * height) return false;
  // Ask where the pointer really is: underMouse() can stay set after the
  // pointer has left (seen on X11 when the bar reappears under it).
  if (toolbar_->isVisible() && toolbar_->rect().contains(toolbar_->mapFromGlobal(QCursor::pos()))) return false;
  QWidget* focused = QApplication::focusWidget();
  return !(focused && (focused == toolbar_ || toolbar_->isAncestorOf(focused)));
}

bool MainWindow::pointerAtTop() const {
  QWidget* central = centralWidget();
  if (!central || !isActiveWindow()) return false;
  const QPoint at = central->mapFromGlobal(QCursor::pos());
  return at.x() >= 0 && at.x() < central->width() && at.y() < 6;
}

void MainWindow::autoHideToolbarNow() {
  if (toolbarMayHide()) setToolbarHidden(true);
}

void MainWindow::revealToolbar() {
  setToolbarHidden(false);
  if (!toolbarAutoHideAllowed()) setToolbarFloating(false);
}

void MainWindow::updateToolbarAutoHide() {
  if (!toolbar_ || !search_) return;
  if (!preferences_.autoHideToolbar) return;
  // Something now needs the bar: show it at once, in its own place.
  if (!toolbarAutoHideAllowed()) {
    setToolbarHidden(false);
    setToolbarFloating(false);
  } else if (toolbarHidden_ && !toolbarMayHide()) {
    setToolbarHidden(false);
  }
}

void MainWindow::keepDocumentStill(int documentTopShift, bool preserveScroll) {
  // The document area's top edge moved by this much (up is negative): scroll
  // by the same amount so the text stays exactly where it was on screen.
  // Hold `keepingDocumentStill_` across `activate()` and snapshot the scroll
  // position beforehand: enlarging the viewport shrinks the scrollbar's maximum,
  // which can clamp `value()` and emit `valueChanged` (bouncing the bar back
  // or double-shifting the scroll position).
  QScrollBar* bar = documentView_->verticalScrollBar();
  const bool keep = preserveScroll && documentMode_ && documentView_->isVisible() && documentTopShift != 0;
  const int before = keep ? bar->value() : 0;
  // Already at the very top while docking the bar back: shifting down by the
  // bar height would hide the first line (e.g., after a single Ctrl+Home).
  const bool shiftScroll = keep && !(documentTopShift > 0 && before == 0);
  const QScopedValueRollback<bool> still(keepingDocumentStill_, true);
  auto apply = [&] {
    QWidget* central = centralWidget();
    if (central && central->layout()) central->layout()->activate();
    // The document column too: the tab strip may just have traded places with
    // its slot there (setToolbarFloating), and a later layout pass would move
    // the text outside this guard.
    if (body_ && body_->layout()) body_->layout()->activate();
    if (tabStrip_ && tabStrip_->parentWidget()->layout()) tabStrip_->parentWidget()->layout()->activate();
    if (documentView_) documentView_->setHeadingTopInset(headingTopOcclusion());
    if (shiftScroll) bar->setValue(before + documentTopShift);
    lastDocumentScroll_ = bar->value();
  };
  if (keep) documentView_->preserveHeadingScroll(apply);
  else apply();
}

void MainWindow::setToolbarFloating(bool floating, bool keepScroll) {
  if (floating == toolbarFloating_ || !toolbar_) return;
  QWidget* central = centralWidget();
  auto* layout = central ? static_cast<QBoxLayout*>(central->layout()) : nullptr;
  if (!layout) return;
  const int height = toolbar_->height();
  toolbarFloating_ = floating;
  // The tab strip stays right below the bar whatever the bar does: while the
  // bar floats, the strip floats too, over the document column, and a slot of
  // its height holds its place in the column, so the text never moves.
  QWidget* column = tabStrip_ ? tabStrip_->parentWidget() : nullptr;
  auto* columnLayout = column ? static_cast<QBoxLayout*>(column->layout()) : nullptr;
  if (floating) {
    // The strip trades places with its slot first, while the bar still holds
    // its space: showing the slot lays the window out at once, and that must
    // not move the text before keepDocumentStill below can follow it.
    if (columnLayout) {
      if (!tabStripSlot_) {
        tabStripSlot_ = new QWidget(column);
        tabStripSlot_->setObjectName(QStringLiteral("tabStripSlot"));
        tabStripSlot_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
      }
      tabStripSlot_->setFixedHeight(tabStrip_->isVisibleTo(column) ? tabStrip_->height()
                                                                   : tabStrip_->sizeHint().height());
      tabStripSlot_->setVisible(tabStrip_->isVisibleTo(column));
      const int index = columnLayout->indexOf(tabStrip_);
      columnLayout->removeWidget(tabStrip_);
      columnLayout->insertWidget(qMax(0, index), tabStripSlot_);
    }
    // The document takes the bar's space.
    layout->removeWidget(toolbar_);
    if (!toolbarHotZone_) {
      toolbarHotZone_ = new QWidget(central);
      toolbarHotZone_->setObjectName(QStringLiteral("toolbarHotZone"));
      toolbarHotZone_->setAttribute(Qt::WA_NoSystemBackground, true);
      toolbarHotZone_->setAttribute(Qt::WA_TranslucentBackground, true);
      toolbarHotZone_->hide();
    }
    placeFloatingToolbar();
    keepDocumentStill(-height, keepScroll);
  } else {
    if (toolbarHotZone_) toolbarHotZone_->hide();
    toolbar_->show();
    layout->insertWidget(0, toolbar_);
    if (columnLayout && tabStripSlot_) {
      const int index = columnLayout->indexOf(tabStripSlot_);
      columnLayout->removeWidget(tabStripSlot_);
      tabStripSlot_->hide();
      columnLayout->insertWidget(qMax(0, index), tabStrip_);
    }
    keepDocumentStill(height, keepScroll);
  }
  updateSidebarInset();
  syncHeadingTopInset();
}

void MainWindow::syncTabStripVisibility() {
  if (!tabStrip_) return;
  // One empty tab needs no strip.
  const bool wanted = tabs_.size() > 1 || !documentPath_.isEmpty();
  if (toolbarFloating_ && tabStripSlot_) tabStripSlot_->setVisible(wanted);
  if (wanted == tabStrip_->isVisibleTo(tabStrip_->parentWidget())) return;
  tabStrip_->setVisible(wanted);
  if (toolbarFloating_) placeFloatingToolbar();
  syncHeadingTopInset();
}

void MainWindow::placeFloatingTabStrip() {
  QWidget* central = centralWidget();
  if (!central || !tabStrip_ || !toolbarFloating_) return;
  // Right below the bar while it shows (following it as it slides), at the
  // top of the window once it has gone; across the document column.
  const int below = toolbar_->isVisible() ? toolbar_->y() + toolbar_->height() : 0;
  QWidget* column = tabStrip_->parentWidget();
  const int y = column->mapFrom(central, QPoint(0, qMax(0, below))).y();
  tabStrip_->setGeometry(0, y, column->width(),
                         tabStripSlot_ ? tabStripSlot_->height() : tabStrip_->sizeHint().height());
  tabStrip_->raise();
}

int MainWindow::headingTopOcclusion() const {
  if (!toolbarFloating_ || toolbarHidden_ || !toolbar_ || !documentView_) return 0;
  QWidget* central = centralWidget();
  if (!central) return 0;
  const int barHeight = toolbar_->height() > 0 ? toolbar_->height() : toolbar_->sizeHint().height();
  const bool stripVisible = tabStrip_ && tabStrip_->isVisibleTo(central);
  const int stripHeight =
      stripVisible ? (tabStrip_->height() > 0 ? tabStrip_->height() : tabStrip_->sizeHint().height()) : 0;
  // Measure the docked extent of the floating toolbar and tab strip against
  // the viewport top, so a reveal animation still in flight aims below them.
  const int viewTop = documentView_->viewport()->mapTo(central, QPoint(0, 0)).y();
  return qMax(0, barHeight + stripHeight - viewTop);
}

void MainWindow::syncHeadingTopInset() {
  if (documentView_) documentView_->setHeadingTopInset(headingTopOcclusion());
}

void MainWindow::updateSidebarInset() {
  // While the bar floats in view, the sidebar starts below it, docked or
  // floating, so the bar never covers it. The document stays where it is.
  if (!side_ || !toolbar_ || !body_) return;
  const int inset = floatingToolbarInset();
  if (sideFloating_) {
    side_->setTopInset(0);
    // On its way to or from the edge, the motion places it.
    if (!sideMotion_) side_->setGeometry(floatingSidebarRect());
  } else {
    side_->setTopInset(inset);
  }
}

void MainWindow::placeFloatingToolbar() {
  QWidget* central = centralWidget();
  if (!central || !toolbarFloating_) return;
  toolbar_->setGeometry(0, 0, central->width(), toolbar_->sizeHint().height());
  toolbar_->raise();
  placeFloatingTabStrip();
  if (toolbarHotZone_) {
    toolbarHotZone_->setGeometry(0, 0, central->width(), 6);
    // Over the tab strip at the top the edge only listens (the strip's own
    // mouse moves reveal the bar): clicks reach the tabs.
    toolbarHotZone_->setAttribute(Qt::WA_TransparentForMouseEvents, tabStrip_ && tabStrip_->isVisibleTo(central));
    toolbarHotZone_->raise();
  }
}

void MainWindow::setToolbarHidden(bool hidden, bool animate) {
  if (hidden == toolbarHidden_ && (!toolbarFade_ || toolbarFade_->state() != QAbstractAnimation::Running)) return;
  toolbarHidden_ = hidden;
  // Hiding hands the bar's space to the document. Showing it again floats
  // the bar over the document (the text stays put) until something needs it
  // in its own place again (updateToolbarAutoHide).
  if (hidden) setToolbarFloating(true);
  if (toolbarHotZone_) toolbarHotZone_->hide();
  if (!hidden) updateSidebarInset();
  const bool wasHidden = toolbar_->isHidden();
  const bool moving = toolbarFade_ && toolbarFade_->state() == QAbstractAnimation::Running;
  toolbar_->show();
  if (toolbarFloating_) placeFloatingToolbar();
  syncHeadingTopInset();
  if (!toolbarOpacity_) {
    if (!hidden && !wasHidden) return;
    toolbarOpacity_ = new QGraphicsOpacityEffect(toolbar_);
    toolbarOpacity_->setOpacity(wasHidden ? 0.0 : 1.0);
    toolbar_->setGraphicsEffect(toolbarOpacity_);
  }
  if (!toolbarFade_) {
    // One spring for the bar's whole life: told the other way part way, it
    // turns round from where it is, at the speed it has.
    auto* fade = new motion::SpringAnimation(this, motion::kGlide);
    fade->setObjectName(QStringLiteral("toolbarMotion"));
    toolbarFade_ = fade;
    // Over the document the bar comes down from the window's top edge and
    // goes back up into it as it fades.
    connect(fade, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      const qreal shown = value.toReal();
      if (toolbarOpacity_) toolbarOpacity_->setOpacity(qBound<qreal>(0, shown, 1));
      if (!toolbarFloating_) return;
      toolbar_->move(0, -qRound((1 - shown) * toolbar_->height()));
      // The tab strip keeps to the bar's lower edge as it slides.
      placeFloatingTabStrip();
    });
    connect(fade, &QVariantAnimation::finished, this, [this] {
      if (toolbarHidden_) {
        // Gone: nothing of it stays on screen, and the top edge listens.
        toolbar_->hide();
        updateSidebarInset();
        if (toolbarHotZone_ && toolbarFloating_) {
          placeFloatingToolbar();
          toolbarHotZone_->show();
        }
      } else if (toolbarOpacity_) {
        toolbar_->setGraphicsEffect(nullptr);
        if (toolbarFloating_) placeFloatingToolbar();
      }
      syncHeadingTopInset();
    });
  }
  if (!moving) toolbarFade_->setValueNow(toolbarOpacity_->opacity());
  const qreal target = hidden ? 0.0 : 1.0;
  if (!animate || !isVisible()) toolbarFade_->jumpTo(target);
  else toolbarFade_->animateTo(target, hidden ? motion::kGlideExit : motion::kGlide);
}
