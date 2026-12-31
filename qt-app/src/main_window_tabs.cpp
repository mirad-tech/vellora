// Document tabs: each tab keeps its own views and document state; the shown
// tab's state lives in MainWindow's members (see DocumentTab in main_window.h).
// Opening a document replaces the shown tab unless it has unsaved changes or is
// pinned, or the user asked for a new tab (Ctrl+click in the file panel or backlinks card).
#include "main_window.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QMenu>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStackedLayout>
#include <QTimer>
#include <algorithm>

#include "bridge.h"
#include "chrome.h"
#include "document_stats.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "share_card.h"

#include "source_view.h"
#include "tab_strip.h"

#include "ui_text.h"
#include "wiki_index.h"
#include "wiki_ui.h"

namespace {
constexpr int kModeDocument = 0;
constexpr int kModeSource = 1;
constexpr int kClosedTabsKept = 20;
}  // namespace

void MainWindow::setupViews(DocumentView* document, SourceView* source) {
  connect(document, &DocumentView::documentToolsRequested, this, &MainWindow::appendDocumentTools);
  connect(source, &SourceView::documentToolsRequested, this, &MainWindow::appendDocumentTools);
  const auto share = [this, document](const QString& text) {
    if (document != documentView_ || isBusy() || exportJob_) return;
    {
      QScopedValueRollback<bool> modal(modalOpen_, true);
      share_card::show(this, text);
    }
    restoreFocusAfterDialog();
  };
  connect(document, &DocumentView::shareCardRequested, this, share, Qt::QueuedConnection);
  connect(source, &SourceView::shareCardRequested, this, share, Qt::QueuedConnection);
  connect(document, &DocumentView::replacementRequested, this, [this, document](const QString& markdown, bool undoing) {
    if (document == documentView_ && documentMode_ && !isBusy() && collectDraft())
      replaceDraft(markdown, false, undoing);
  });
  // Every signal is for the shown tab only: the others' views are hidden.
  connect(document, &DocumentView::openRequested, this, [this, document] {
    if (document == documentView_) chooseFile();
  });
  connect(document, &DocumentView::linkActivated, this, [this, document](const QString& href) {
    if (document == documentView_) openLink(href);
  });
  connect(document, &DocumentView::exportRequested, this, [this, document] {
    if (document == documentView_) openExportDialog();
  });
  connect(source, &SourceView::exportRequested, this, [this, source] {
    if (source == sourceView_) openExportDialog();
  });
  connect(document, &DocumentView::documentStatsRequested, this, [this, document] {
    if (document == documentView_) openDocumentStats();
  });
  connect(source, &SourceView::documentStatsRequested, this, [this, source] {
    if (source == sourceView_) openDocumentStats();
  });
  connect(source, &QPlainTextEdit::textChanged, this, [this, source] {
    if (source != sourceView_ || applying_ || documentMode_) return;
    draftMarkdown_ = sourceMarkdown();
    invalidateHiddenOutline();
    dirty_ = compositionActive() || draftMarkdown_ != savedMarkdown_;
    noteDocumentEdited();
  });
  connect(document, &DocumentView::contentEdited, this, [this, document] {
    if (document != documentView_ || applying_ || !documentMode_) return;
    // Optimistically protect the document immediately, including a close in
    // the same input turn. The debounced serializer then handles undo-to-clean.
    dirty_ = true;
    noteDocumentEdited();
  });
  connect(source, &SourceView::compositionStateChanged, this, [this, source](bool composing) {
    if (source != sourceView_) return;
    if (composing) { dirty_ = true; savedFeedback_ = false; refreshIdentity(); }
    else dirtyTimer_.start();
  });
  connect(document->verticalScrollBar(), &QScrollBar::valueChanged, this, [this, document](int value) {
    if (document != documentView_) return;
    updateActiveHeading();
    if (!applying_ && !keepingDocumentStill_) scheduleReadingPositionSave();
    // Auto-hide, as in browsers and readers: scrolling down hides the top
    // bar, scrolling back up shows it again.
    const int previous = std::exchange(lastDocumentScroll_, value);
    if (!preferences_.autoHideToolbar || applying_ || keepingDocumentStill_) return;
    if (value > previous) {
      autoHideToolbarNow();
    } else if (value < previous) {
      // Back near the top the bar returns to its own place above the text,
      // which stays still, so it never covers the first lines.
      if (toolbarFloating_ && value < toolbar_->height()) {
        setToolbarHidden(false);
        setToolbarFloating(false);
      } else if (toolbarHidden_) {
        revealToolbar();
      }
    }
  });
  connect(source->verticalScrollBar(), &QScrollBar::valueChanged, this, [this, source] {
    if (source != sourceView_) return;
    updateActiveHeading();
    if (!applying_) scheduleReadingPositionSave();
  });
  // Each tab's links are resolved from its own document.
  document->setWikiLinkResolver([this, document](const QString& label) {
    const QString note = WikiIndex::splitLabel(label).first;
    const QString from = document == documentView_ ? documentPath_ : QString();
    // Links resolve in the sidebar folder that holds the note.
    WikiIndex* index = from.isEmpty() ? nullptr : wikiIndexFor(from);
    if (note.isEmpty() || !index || !index->ready()) return true;
    return !index->resolve(note, from).isEmpty();
  });
  wikiCompleter_->attach(document);
  wikiCompleter_->attach(source);
}

MainWindow::DocumentTab* MainWindow::makeTab() {
  auto tab = std::make_unique<DocumentTab>();
  tab->documentView = new DocumentView(content_);
  tab->documentView->setObjectName(QStringLiteral("documentView"));
  tab->documentView->setEmptyState();
  tab->sourceView = new SourceView(content_);
  tab->sourceView->setObjectName(QStringLiteral("sourceView"));
  tab->sourceView->applyTextSize();
  tab->sourceView->setTabSpaces(app_settings::sourceTabSpaces(preferences_.sourceTabWidth));
  tab->sourceView->setWrapLines(preferences_.sourceWrap);
  stack_->addWidget(tab->documentView);
  stack_->addWidget(tab->sourceView);
  setupViews(tab->documentView, tab->sourceView);
  // The defaults a window starts with (see the members' initializers).
  tab->lineEnding = QStringLiteral("\n");
  tab->documentMode = true;
  tab->sourceTopInset = 32;
  tab->sourceSearchIndex = -1;
  tab->textSizeStale = false;
  tab->documentRestored = false;
  tab->skipReadingRestore = false;
  DocumentTab* raw = tab.get();
  int at = activeTab_ + 1;
  previousTabId_ = tabs_[activeTab_]->id;
  while (at < int(tabs_.size()) && tabs_[at]->pinned) ++at;
  tabs_.insert(tabs_.begin() + at, std::move(tab));
  return raw;
}

void MainWindow::markTextSizeStale(bool resizeSource) {
  for (int i = 0; i < int(tabs_.size()); ++i) {
    DocumentTab& tab = *tabs_[i];
    const bool shown = i == activeTab_;
    if (resizeSource) {
      SourceView* source = shown ? sourceView_ : tab.sourceView;
      if (source) source->applyTextSize();
    }
    // Background tabs keep their own copy of the flag until they are shown.
    if (shown) textSizeStale_ = true;
    else tab.textSizeStale = true;
  }
}

void MainWindow::stashTab(DocumentTab& tab) {
#define VELLORA_STASH(name) tab.name = name##_;
  VELLORA_TAB_FIELDS(VELLORA_STASH)
#undef VELLORA_STASH
}

void MainWindow::loadTab(DocumentTab& tab) {
#define VELLORA_LOAD(name) name##_ = tab.name;
  VELLORA_TAB_FIELDS(VELLORA_LOAD)
#undef VELLORA_LOAD
}

bool MainWindow::tabSwitchAllowed() const {
  return !isOperationBusy() && !compositionActive() && !exportJob_ && pendingRenames_.isEmpty() &&
         !externalPromptOpen_;
}

bool MainWindow::leaveTab(bool autoSave) {
  // Edits still waiting for the debounce become the draft the tab keeps.
  dirtyTimer_.stop();
  maximumDirtyTimer_.stop();
  if (!documentPath_.isEmpty()) {
    // An open formula editor holds an edit the draft has not seen; once this
    // view is hidden its edits are ignored, and closing the tab lost it.
    if (documentView_->mathEditorOpen()) documentView_->commitMathEditor(true);
    collectDraft(false);
    // Leaving a document saves it when auto-save says so: always for "when
    // leaving", for "after a pause" when that pause had not passed yet. Never
    // while the window is closing: the user already answered for this tab.
    const bool wanted = preferences_.autoSave == app_settings::AutoSave::OnLeave || autoSaveTimer_.isActive();
    if (settingsEnabled_ && preferences_.autoSave != app_settings::AutoSave::Off && wanted && autoSave && !closingWindow_) {
      // Whether autoSaveNow will try to save at all (see its early returns).
      const bool attempts = dirty_ && failure_.isEmpty() && !externalPromptOpen_ && !declinedDiskContent_ &&
                            !restoredDraft_ && !isBusy() && !documentMissing();
      autoSaveNow();
      // Tried and still unsaved (a conflict kept, a failed write): the user
      // stays with this tab rather than having it parked behind their back.
      if (attempts && dirty_) {
        if (preferences_.autoSave == app_settings::AutoSave::AfterPause) scheduleAutoSave();
        return false;
      }
    }
  }
  autoSaveTimer_.stop();
  externalChangeTimer_.stop();
  externalReadRetries_ = 0;
  pendingReloadHash_.reset();
  if (documentMode_) documentScroll_ = documentView_->verticalScrollBar()->value();
  else {
    sourceScroll_ = sourceView_->verticalScrollBar()->value();
    sourceSelectionStart_ = sourceView_->textCursor().anchor();
    sourceSelectionEnd_ = sourceView_->textCursor().position();
  }
  closeSearch();
  wikiCompleter_->dismiss();
  if (backlinksPopup_ && backlinksPopup_->isVisible()) backlinksPopup_->dismiss();
  if (statsPopup_ && statsPopup_->isVisible()) statsPopup_->dismiss();
  if (!documentPath_.isEmpty()) bridge::parkDocument(documentPath_, dirty_);
  // A pause of auto-save that no longer applies is not carried along.
  if (!autoSavePaused()) autoSavePausedPath_.clear();
  recordCurrentReadingPosition();
  if (readingPositionsDirty_ && !readingSaveTimer_.isActive()) readingSaveTimer_.start();
  stashTab(*tabs_[activeTab_]);
  return true;
}

void MainWindow::enterTab(int index, bool parked) {
  activeTab_ = index;
  DocumentTab& tab = *tabs_[index];
  loadTab(tab);
  ++session_;
  // Auto-save paused for this tab's missing file stays paused when it is back.
  if (!autoSavePausedPath_.isEmpty()) autoSavePausedSession_ = session_;
  if (!exportJob_ && !exportStatus_.isEmpty()) {
    ++exportNotice_;
    exportStatus_.clear();
    exportStatusTip_.clear();
    exportFolderPath_.clear();
  }
  wikiReveal_ = WikiReveal();
  const bool reload = std::exchange(tab.reloadPending, false);
  if (parked && !documentPath_.isEmpty()) {
    const QJsonObject result = bridge::activateDocument(documentPath_);
    // Not in the core any more (its file was deleted while the tab waited):
    // the draft stays, and saving asks where to put it.
    if (!result.value("ok").toBool())
      failure_ = documentMissing() ? missingDocumentMessage() : result.value("message").toString();
  }
  afterTabSwitch();
  // Rewritten by a link update while hidden (and saved, so nothing is lost):
  // shown as the file now is, with a fresh baseline in the core.
  if (reload && !dirty_ && failure_.isEmpty() && !documentPath_.isEmpty()) reloadFromDisk();
}

void MainWindow::afterTabSwitch() {
  QScopedValueRollback<bool> applying(applying_, true);
  if (!documentPath_.isEmpty() && !restoringTabs_) rememberLastView(!documentMode_);
  // [[ completes in the shown tab's views, whichever tab made them last.
  wikiCompleter_->setActive(documentView_, sourceView_);
  toolbar_->setMode(documentMode_ ? kModeDocument : kModeSource);
  stack_->setCurrentWidget(documentMode_ ? static_cast<QWidget*>(documentView_) : sourceView_);
  if (documentMode_) documentView_->verticalScrollBar()->setValue(documentScroll_);
  else sourceView_->verticalScrollBar()->setValue(sourceScroll_);
  lastDocumentScroll_ = documentView_->verticalScrollBar()->value();
  outline_->setHeadings(headings_);
  if (!outlineSynced_) refreshOutlineForDraft(true);
  // A text size or image setting changed while the tab was hidden, and links
  // the folder gained or lost meanwhile.
  applyTextSize();
  documentView_->refreshWikiLinks();
  updateActiveHeading();
  refreshIdentity();
  if (!documentPath_.isEmpty()) fileTree_->revealFile(documentPath_);
  refreshBacklinks();
  refreshTabStrip();
  if (preferences_.autoHideToolbar && toolbar_ && search_) {
    const int barHeight = toolbar_->height() > 0 ? toolbar_->height() : toolbar_->sizeHint().height();
    const bool atTop = documentMode_ && documentView_->verticalScrollBar()->value() < barHeight;
    if (!toolbarAutoHideAllowed() || atTop) {
      setToolbarHidden(false);
      // Returning to a tab keeps its own saved scroll position instead of
      // compensating for a toolbar state inherited from the previous tab.
      setToolbarFloating(false, false);
    } else if (toolbarHidden_ && !toolbarMayHide()) {
      setToolbarHidden(false);
    }
    lastDocumentScroll_ = documentView_->verticalScrollBar()->value();
  }
  syncHeadingTopInset();
  rememberLastFile();
  focusActiveView();
  // Changed on disk while the tab waited: asked about now it is shown.
  if (!documentPath_.isEmpty()) externalChangeTimer_.start();
}

int MainWindow::indexForTabId(quint64 id) const {
  for (int i = 0; i < tabCount(); ++i)
    if (tabs_[i]->id == id) return i;
  return -1;
}

int MainWindow::tabIndexOf(const QString& path) const {
  if (path.isEmpty()) return -1;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    const QString open = i == activeTab_ ? documentPath_ : tabs_[i]->documentPath;
    if (!open.isEmpty() && FileTreePanel::samePath(open, path)) return i;
  }
  // The core returns canonical paths. Resolve the incoming spelling too,
  // before opening it could replace a parked tab's save baseline.
  const QString real = FileTreePanel::canonicalExisting(FileTreePanel::normalizedPath(path));
  if (!real.isEmpty() && !FileTreePanel::samePath(real, path)) {
    for (int i = 0; i < tabCount(); ++i)
      if (FileTreePanel::samePath(tabPath(i), real)) return i;
  }
  return -1;
}

QString MainWindow::tabPath(int index) const {
  if (index < 0 || index >= int(tabs_.size())) return {};
  return index == activeTab_ ? documentPath_ : tabs_[index]->documentPath;
}

bool MainWindow::tabDirty(int index) const {
  if (index < 0 || index >= int(tabs_.size())) return false;
  return index == activeTab_ ? dirty_ : tabs_[index]->dirty;
}

bool MainWindow::tabPinned(int index) const {
  return index >= 0 && index < int(tabs_.size()) && tabs_[index]->pinned;
}

bool MainWindow::opensInNewTab(bool asked) const {
  // An empty tab takes the document; Back and Forward stay in their tab.
  if (documentPath_.isEmpty() || navigating_) return false;
  return dirty_ || asked || tabs_[activeTab_]->pinned ||
         preferences_.openTarget == app_settings::OpenTarget::NewTab;
}

void MainWindow::activateTab(int index) {
  if (index < 0 || index >= int(tabs_.size()) || index == activeTab_) return;
  if (!tabSwitchAllowed()) return;
  closeSettings();
  if (!leaveTab()) return;
  enterTab(index, true);
}

void MainWindow::openInNewTab(const QString& path, bool sourceMode) {
  if (path.isEmpty()) return;
  const int existing = tabIndexOf(path);
  if (existing >= 0) { activateTab(existing); return; }
  if (!tabSwitchAllowed()) return;
  closeSettings();
  if (!leaveTab()) return;
  DocumentTab* tab = makeTab();
  enterTab(int(std::find_if(tabs_.begin(), tabs_.end(), [tab](const auto& t) { return t.get() == tab; }) - tabs_.begin()),
           false);
  openingNewTab_ = true;
  startOpenFile(path, sourceMode || openSourceByDefault());
}

bool MainWindow::beginNewTabForOpen() {
  // Where to go once the document is shown survives the switch.
  const WikiReveal reveal = wikiReveal_;
  if (!tabSwitchAllowed() || !leaveTab()) {
    wikiReveal_ = WikiReveal();
    return false;
  }
  DocumentTab* tab = makeTab();
  enterTab(int(std::find_if(tabs_.begin(), tabs_.end(), [tab](const auto& t) { return t.get() == tab; }) - tabs_.begin()),
           false);
  wikiReveal_ = reveal;
  openingNewTab_ = true;
  return true;
}

void MainWindow::dropFailedNewTab() {
  if (!openingNewTab_) return;
  openingNewTab_ = false;
  if (!documentPath_.isEmpty() || tabs_.size() < 2) return;
  // The tab made for the failed open goes; the one before it comes back.
  const int failed = activeTab_;
  DocumentTab& gone = *tabs_[failed];
  stashTab(gone);
  DocumentView* document = gone.documentView;
  SourceView* source = gone.sourceView;
  tabs_.erase(tabs_.begin() + failed);
  enterTab(qMax(0, indexForTabId(previousTabId_)), true);
  document->deleteLater();
  source->deleteLater();
}

void MainWindow::closeTab(int index) {
  if (index < 0 || index >= int(tabs_.size())) return;
  if (!tabSwitchAllowed()) return;
  // Unsaved changes are asked about with the tab shown.
  if (index != activeTab_ && tabs_[index]->dirty) {
    activateTab(index);
    if (index != activeTab_) return;
  }
  if (index == activeTab_) {
    const quint64 id = tabs_[index]->id;
    if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。关闭前要保存吗？"), ui::tr("保存并关闭"),
                              ui::tr("不保存")))
      return;
    // Save As can remove a clean tab to our left.
    index = indexForTabId(id);
    if (index < 0 || index != activeTab_) return;
  }
  const QString path = tabPath(index);
  if (!path.isEmpty()) {
    closedTabs_.removeAll(path);
    closedTabs_.append(path);
    while (closedTabs_.size() > kClosedTabsKept) closedTabs_.removeFirst();
  }
  if (tabs_.size() == 1) {
    recordCurrentReadingPosition();
    flushReadingPositions();
    // The last tab stays, empty.
    tabs_[0]->pinned = false;
    tabs_[0]->back.clear();
    tabs_[0]->forward.clear();
    if (!documentPath_.isEmpty()) bridge::parkDocument(documentPath_), bridge::closeParked(documentPath_);
    closeDeletedDocument();
    discardFreshFiles(false);
    refreshTabStrip();
    return;
  }
  if (index == activeTab_) {
    // Parked by leaving, then forgotten. Already asked about: whatever the
    // answer, closing never auto-saves what the user chose not to keep.
    leaveTab(false);
    flushReadingPositions();
    DocumentTab& gone = *tabs_[index];
    DocumentView* document = gone.documentView;
    SourceView* source = gone.sourceView;
    tabs_.erase(tabs_.begin() + index);
    if (!path.isEmpty()) bridge::closeParked(path);
    enterTab(qMin(index, int(tabs_.size()) - 1), true);
    document->deleteLater();
    source->deleteLater();
  } else {
    flushReadingPositions();
    DocumentTab& gone = *tabs_[index];
    DocumentView* document = gone.documentView;
    SourceView* source = gone.sourceView;
    tabs_.erase(tabs_.begin() + index);
    if (index < activeTab_) --activeTab_;
    if (!path.isEmpty()) bridge::closeParked(path);
    document->deleteLater();
    source->deleteLater();
    refreshTabStrip();
  }
  discardFreshFiles(true);
  rememberLastFile();
}

void MainWindow::closeTabs(QVector<int> indexes) {
  // Save As can remove another tab. Resolve each ID again after each prompt.
  std::sort(indexes.begin(), indexes.end(), std::greater<int>());
  QVector<quint64> ids;
  for (int index : std::as_const(indexes)) ids << tabs_[index]->id;
  for (quint64 id : std::as_const(ids)) {
    const int index = indexForTabId(id);
    if (index < 0) continue;
    closeTab(index);
    const int remaining = indexForTabId(id);
    if (remaining >= 0 && !tabPath(remaining).isEmpty()) return;
  }
}

void MainWindow::moveTab(int from, int to) {
  const int count = int(tabs_.size());
  if (from < 0 || from >= count || to < 0 || to >= count) return;
  // Pinned tabs stay first: a move never crosses between them and the others.
  int pinned = 0;
  for (const auto& tab : tabs_)
    if (tab->pinned) ++pinned;
  to = tabs_[from]->pinned ? qMin(to, pinned - 1) : qMax(to, pinned);
  if (from == to) return;
  auto tab = std::move(tabs_[from]);
  tabs_.erase(tabs_.begin() + from);
  tabs_.insert(tabs_.begin() + to, std::move(tab));
  if (activeTab_ == from) activeTab_ = to;
  else if (from < activeTab_ && to >= activeTab_) --activeTab_;
  else if (from > activeTab_ && to <= activeTab_) ++activeTab_;
  refreshTabStrip();
  rememberLastFile();
}

void MainWindow::setTabPinned(int index, bool pinned) {
  if (index < 0 || index >= int(tabs_.size()) || tabs_[index]->pinned == pinned) return;
  tabs_[index]->pinned = pinned;
  // Pinned tabs come first, in the order they were pinned.
  int pinnedCount = 0;
  for (int i = 0; i < int(tabs_.size()); ++i)
    if (i != index && tabs_[i]->pinned) ++pinnedCount;
  moveTab(index, pinned ? pinnedCount : qMax(pinnedCount, 0));
  refreshTabStrip();
  rememberLastFile();
}

void MainWindow::reopenClosedTab() {
  while (!closedTabs_.isEmpty()) {
    const QString path = closedTabs_.takeLast();
    if (!QFileInfo::exists(path)) continue;
    if (documentPath_.isEmpty()) openPath(path);
    else openInNewTab(path, false);
    return;
  }
}

void MainWindow::navigateHistory(int delta) {
  if (!tabSwitchAllowed() || documentPath_.isEmpty()) return;
  DocumentTab& tab = *tabs_[activeTab_];
  QStringList& from = delta < 0 ? tab.back : tab.forward;
  while (!from.isEmpty() && !QFileInfo::exists(from.last())) from.removeLast();
  if (from.isEmpty()) return;
  const QString path = from.last();
  // Elsewhere in another tab: that tab is shown instead.
  const int existing = tabIndexOf(path);
  if (existing >= 0 && existing != activeTab_) { from.removeLast(); activateTab(existing); return; }
  // An inline formula may be the only edit and isn't in dirty_ yet.
  if (!confirmSwitch()) return;
  // The stacks change once the document is shown (commitHistoryStep): an open
  // that fails leaves them as they were.
  historyStep_ = HistoryStep{tabs_[activeTab_].get(), delta, path, documentPath_};
  QScopedValueRollback<bool> navigating(navigating_, true);
  startOpenFile(path, openSourceByDefault());
}

void MainWindow::commitHistoryStep() {
  if (!historyStep_) return;
  const HistoryStep step = *std::exchange(historyStep_, std::nullopt);
  const auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const auto& tab) { return tab.get() == step.tab; });
  if (it == tabs_.end()) return;
  DocumentTab& tab = **it;
  if (step.delta == 0) {
    tab.back.append(step.previous);
    while (tab.back.size() > 50) tab.back.removeFirst();
    tab.forward.clear();
    return;
  }
  QStringList& from = step.delta < 0 ? tab.back : tab.forward;
  QStringList& to = step.delta < 0 ? tab.forward : tab.back;
  if (!from.isEmpty() && FileTreePanel::samePath(from.last(), step.path)) from.removeLast();
  if (!step.previous.isEmpty()) to.append(step.previous);
}

void MainWindow::noteHistory(const QString& next) {
  if (navigating_ || newTabPending_ || opensInNewTab() || documentPath_.isEmpty() || FileTreePanel::samePath(next, documentPath_)) return;
  historyStep_ = HistoryStep{tabs_[activeTab_].get(), 0, next, documentPath_};
}

void MainWindow::refreshTabStrip() {
  if (!tabStrip_) return;
  // Names shared by tabs in different folders carry their folder's name.
  QHash<QString, int> names;
  QVector<QString> paths;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    const QString path = tabPath(i);
    paths << path;
    if (!path.isEmpty()) ++names[QFileInfo(path).fileName().toCaseFolded()];
  }
  QVector<TabStrip::Item> items;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    TabStrip::Item item;
    const QString& path = paths.at(i);
    const bool active = i == activeTab_;
    const QString name = active ? documentName_ : tabs_[i]->documentName;
    item.title = path.isEmpty() ? ui::tr("未打开文件") : (name.isEmpty() ? QFileInfo(path).fileName() : name);
    if (!path.isEmpty() && names.value(QFileInfo(path).fileName().toCaseFolded()) > 1)
      item.hint = QFileInfo(QFileInfo(path).absolutePath()).fileName();
    item.tooltip = path.isEmpty() ? QString() : QDir::toNativeSeparators(FileTreePanel::normalizedPath(path));
    item.dirty = active ? dirty_ : tabs_[i]->dirty;
    item.pinned = tabs_[i]->pinned;
    item.id = tabs_[i]->id;
    items << item;
  }
  tabStrip_->setItems(items, activeTab_);
  syncTabStripVisibility();
}

void MainWindow::showTabMenu(int index, const QPoint& global) {
  if (index < 0 || index >= int(tabs_.size())) return;
  const QString path = tabPath(index);
  QMenu menu(this);
  styleMenu(&menu);
  QAction* pin = menu.addAction(tabs_[index]->pinned ? ui::tr("取消固定") : ui::tr("固定标签"));
  menu.addSeparator();
  QAction* close = menu.addAction(ui::trWith("关闭", "tab-menu"));
  close->setEnabled(!tabs_[index]->pinned);
  QAction* others = menu.addAction(ui::tr("关闭其他标签"));
  QAction* right = menu.addAction(ui::tr("关闭右侧标签"));
  right->setEnabled(index < int(tabs_.size()) - 1);
  QAction* saved = menu.addAction(ui::tr("关闭已保存的标签"));
  menu.addSeparator();
  QAction* reopen = menu.addAction(ui::tr("重新打开关闭的标签"));
  reopen->setEnabled(!closedTabs_.isEmpty());
  menu.addSeparator();
  QAction* copy = menu.addAction(ui::tr("复制路径"));
  QAction* reveal = menu.addAction(ui::tr("在侧边栏显示"));
  copy->setEnabled(!path.isEmpty());
  reveal->setEnabled(!path.isEmpty());
  QAction* chosen = nullptr;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    chosen = menu.exec(global);
  }
  // Pinned tabs are never closed in bulk, and their own Close is disabled too:
  // a pinned tab is unpinned first.
  auto unpinned = [this](auto keep) {
    QVector<int> list;
    for (int i = 0; i < int(tabs_.size()); ++i)
      if (!tabs_[i]->pinned && keep(i)) list << i;
    return list;
  };
  if (!chosen) return;
  if (chosen == pin) setTabPinned(index, !tabs_[index]->pinned);
  else if (chosen == close) closeTab(index);
  else if (chosen == others) closeTabs(unpinned([index](int i) { return i != index; }));
  else if (chosen == right) closeTabs(unpinned([index](int i) { return i > index; }));
  else if (chosen == saved) closeTabs(unpinned([this](int i) { return !tabDirty(i); }));
  else if (chosen == reopen) reopenClosedTab();
  else if (chosen == copy) QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path));
  else if (chosen == reveal) {
    activateTab(index);
    showFiles(true);
  }
}

void MainWindow::showTabList(const QPoint& global) {
  QMenu menu(this);
  styleMenu(&menu);
  const auto& items = tabStrip_->items();
  for (int i = 0; i < items.size(); ++i) {
    QAction* action = menu.addAction((items.at(i).dirty ? QStringLiteral("● ") : QString()) + items.at(i).title);
    action->setCheckable(true);
    action->setChecked(i == activeTab_);
    action->setData(i);
  }
  QAction* chosen = nullptr;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    chosen = menu.exec(global - QPoint(menu.sizeHint().width(), 0));
  }
  if (chosen) activateTab(chosen->data().toInt());
}

bool MainWindow::confirmCloseAllTabs() {
  // The tab shown when closing began was asked about by the caller; the others
  // in turn, shown. Nothing saves on its own meanwhile: an answer of "don't
  // save" must not be undone by auto-save when the tab is left.
  QVector<quint64> pending;
  for (int i = 0; i < tabCount(); ++i)
    if (i != activeTab_ && tabDirty(i)) pending << tabs_[i]->id;
  QScopedValueRollback<bool> closing(closingWindow_, true);
  autoSaveTimer_.stop();
  for (quint64 id : std::as_const(pending)) {
    const int i = indexForTabId(id);
    if (i < 0 || !tabDirty(i)) continue;
    activateTab(i);
    if (activeTab_ != i) return false;
    autoSaveTimer_.stop();
    if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。"), ui::tr("保存并退出"), ui::tr("不保存并退出")))
      return false;
  }
  return true;
}

QString MainWindow::movedPath(const QString& path, const QString& from, const QString& to) {
  // Compared and cut in one spelling (no \\?\, forward slashes), so the
  // suffix kept is the part below `from` however either side was written.
  if (path.isEmpty() || from.isEmpty() || to.isEmpty()) return {};
  if (FileTreePanel::samePath(path, from)) return FileTreePanel::normalizedPath(to);
  if (!FileTreePanel::isInside(path, from)) return {};
  QString base = FileTreePanel::normalizedPath(from);
  if (!base.endsWith(QLatin1Char('/'))) base += QLatin1Char('/');
  QString target = FileTreePanel::normalizedPath(to);
  if (!target.endsWith(QLatin1Char('/'))) target += QLatin1Char('/');
  return target + FileTreePanel::normalizedPath(path).mid(base.size());
}

void MainWindow::retargetInactiveTabs(const QJsonArray& parked, const QString& from, const QString& to) {
  if (from.isEmpty() || to.isEmpty()) return;
  auto follow = [&](QStringList& list) {
    for (QString& entry : list) {
      const QString moved = movedPath(entry, from, to);
      if (!moved.isEmpty()) entry = moved;
    }
  };
  for (int i = 0; i < int(tabs_.size()); ++i) {
    DocumentTab& tab = *tabs_[i];
    follow(tab.back);
    follow(tab.forward);
    if (i == activeTab_ || tab.documentPath.isEmpty()) continue;
    // The core reports each parked document's new path exactly as it holds it:
    // that spelling is the one activating the tab again must name.
    QString moved;
    for (const QJsonValue& value : parked) {
      const QJsonObject entry = value.toObject();
      if (FileTreePanel::samePath(tab.documentPath, entry.value("from").toString())) {
        moved = entry.value("to").toString();
        break;
      }
    }
    // Not parked (its session is gone, e.g. its file went missing): the draft
    // follows the folder, and saving asks where to keep it.
    if (moved.isEmpty()) moved = movedPath(tab.documentPath, from, to);
    if (moved.isEmpty()) continue;
    tab.documentPath = moved;
    tab.documentName = QFileInfo(FileTreePanel::normalizedPath(moved)).fileName();
    tab.documentView->setDocumentPath(moved);
  }
  follow(closedTabs_);
  // A former occupant of the destination must not supply the moved note's history.
  if (!FileTreePanel::samePath(from, to)) {
    readingPositionsDirty_ |= readingPositions_.removeIf([&](const auto& entry) {
      return !movedPath(entry.path, to, from).isEmpty();
    }) > 0;
  }
  for (auto& entry : readingPositions_) {
    const QString moved = movedPath(entry.path, from, to);
    if (moved.isEmpty()) continue;
    entry.path = moved;
    readingPositionsDirty_ = true;
  }
  flushReadingPositions();
  refreshTabStrip();
}

void MainWindow::markTabsForReload(const QString& file) {
  const QString real = QFileInfo(FileTreePanel::normalizedPath(file)).canonicalFilePath();
  for (int i = 0; i < int(tabs_.size()); ++i) {
    DocumentTab& tab = *tabs_[i];
    if (i == activeTab_ || tab.documentPath.isEmpty() || tab.dirty) continue;
    const bool same = FileTreePanel::samePath(tab.documentPath, file) ||
                      (!real.isEmpty() && FileTreePanel::samePath(
                           QFileInfo(FileTreePanel::normalizedPath(tab.documentPath)).canonicalFilePath(), real));
    if (same) tab.reloadPending = true;
  }
}

void MainWindow::dropShownTab() {
  if (tabs_.size() < 2) return;
  // The core closed the session already: nothing is parked or asked about.
  closeDeletedDocument();
  const int index = activeTab_;
  leaveTab(false);
  DocumentTab& gone = *tabs_[index];
  DocumentView* document = gone.documentView;
  SourceView* source = gone.sourceView;
  tabs_.erase(tabs_.begin() + index);
  enterTab(qMin(index, int(tabs_.size()) - 1), true);
  document->deleteLater();
  source->deleteLater();
  rememberLastFile();
}

bool MainWindow::releaseOtherTab(const QString& path) {
  int other = tabIndexOf(path);
  // Another spelling of the same file (a link, a short name) counts too: the
  // core's open below would drop that tab's parked session.
  const QString real = QFileInfo(FileTreePanel::normalizedPath(path)).canonicalFilePath();
  for (int i = 0; other < 0 && !real.isEmpty() && i < int(tabs_.size()); ++i) {
    if (i == activeTab_ || tabs_[i]->documentPath.isEmpty()) continue;
    if (FileTreePanel::samePath(QFileInfo(FileTreePanel::normalizedPath(tabs_[i]->documentPath)).canonicalFilePath(), real)) other = i;
  }
  if (other < 0 || other == activeTab_) return true;
  DocumentTab& tab = *tabs_[other];
  if (tab.dirty) {
    failure_ = ui::tr("“%1”已在另一个标签中打开，并且有未保存的更改。请先保存或关闭那个标签。")
                   .arg(tab.documentName.isEmpty() ? QFileInfo(path).fileName() : tab.documentName);
    savedFeedback_ = false;
    refreshIdentity();
    showError(failure_);
    return false;
  }
  // Saved: this tab takes the file over, and the other tab goes.
  bridge::closeParked(tab.documentPath);
  DocumentView* document = tab.documentView;
  SourceView* source = tab.sourceView;
  tabs_.erase(tabs_.begin() + other);
  if (other < activeTab_) --activeTab_;
  document->deleteLater();
  source->deleteLater();
  refreshTabStrip();
  return true;
}

void MainWindow::closeDeletedTabs(const QString& path) {
  QVector<int> gone;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    if (i == activeTab_) continue;
    const QString open = tabs_[i]->documentPath;
    if (!open.isEmpty() && (FileTreePanel::samePath(open, path) || FileTreePanel::isInside(open, path))) gone << i;
  }
  std::sort(gone.begin(), gone.end(), std::greater<int>());
  for (const int index : std::as_const(gone)) {
    DocumentTab& tab = *tabs_[index];
    // Unsaved changes stay: the tab is shown as missing, and saving asks
    // where to keep them.
    if (tab.dirty) continue;
    tab.documentView->deleteLater();
    tab.sourceView->deleteLater();
    tabs_.erase(tabs_.begin() + index);
    if (index < activeTab_) --activeTab_;
  }
  refreshTabStrip();
}

void MainWindow::restoreNextTab() {
  if (!restoringTabs_ || isAsyncBusy()) return;
  // A dialog is open (what's new, an update, a prompt) or the window is busy:
  // nothing is dropped, the rest waits and tries again.
  if (modalOpen_ || !tabSwitchAllowed()) {
    QTimer::singleShot(200, this, &MainWindow::restoreNextTab);
    return;
  }
  if (restoreTabs_.isEmpty()) {
    restoringTabs_ = false;
    disconnect(this, &MainWindow::asyncIdle, this, &MainWindow::restoreNextTab);
    // Pinned only once open, in their saved order, so they stay first.
    for (const QString& path : std::as_const(restorePinned_)) {
      const int index = tabIndexOf(path);
      if (index >= 0) setTabPinned(index, true);
    }
    restorePinned_.clear();
    const int last = tabIndexOf(restoreTabsActive_);
    if (last >= 0) activateTab(last);
    rememberLastFile();
    return;
  }
  const app_settings::OpenTab next = restoreTabs_.first();
  if (tabIndexOf(next.path) >= 0) {
    restoreTabs_.removeFirst();
    QTimer::singleShot(0, this, &MainWindow::restoreNextTab);
    return;
  }
  const int before = tabCount();
  // Nothing open yet (the first tab's file failed): the empty tab takes it.
  if (documentPath_.isEmpty() && tabs_.size() == 1) openPath(next.path);
  else openInNewTab(next.path, false);
  if (tabCount() == before && !isAsyncBusy() && tabIndexOf(next.path) < 0 && dirty_ &&
      ++restoreRetries_ < 20) {
    // Not even started (the shown tab could not be left): try again shortly.
    QTimer::singleShot(200, this, &MainWindow::restoreNextTab);
    return;
  }
  restoreTabs_.removeFirst();
  // A failed open leaves nothing running: go on.
  if (!isAsyncBusy()) QTimer::singleShot(0, this, &MainWindow::restoreNextTab);
}
