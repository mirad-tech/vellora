// Document tabs: each tab keeps its own views and document state; the shown
// tab's state lives in MainWindow's members (see DocumentTab in main_window.h).
// Opening a document replaces the shown tab unless it has unsaved changes or is
// pinned, or the user asked for a new tab (Ctrl+click in the file panel).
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
#include "document_view.h"
#include "file_tree_panel.h"
#include "file_tree_panel.h"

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
  // Every signal is for the shown tab only: the others' views are hidden.
  connect(document, &DocumentView::openRequested, this, [this, document] {
    if (document == documentView_) chooseFile();
  });
  connect(document, &DocumentView::linkActivated, this, [this, document](const QString& href) {
    if (document == documentView_) openLink(href);
  });
  connect(document, &DocumentView::exportRequested, this, [this, document](int format) {
    if (document == documentView_) exportDocument(format);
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
    if (source == sourceView_) updateActiveHeading();
  });
  // Each tab's links are resolved from its own document.
  document->setWikiLinkResolver([this, document](const QString& label) {
    const QString note = WikiIndex::splitLabel(label).first;
    const QString from = document == documentView_ ? documentPath_ : QString();
    if (note.isEmpty() || from.isEmpty() || !wikiIndex_->ready()) return true;
    return !wikiIndex_->resolve(note, from).isEmpty();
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
  stack_->addWidget(tab->documentView);
  stack_->addWidget(tab->sourceView);
  setupViews(tab->documentView, tab->sourceView);
  // The defaults a window starts with (see the members' initializers).
  tab->lineEnding = QStringLiteral("\n");
  tab->documentMode = true;
  tab->sourceTopInset = 32;
  tab->sourceSearchIndex = -1;
  tab->textSizeStale = false;
  DocumentTab* raw = tab.get();
  tabs_.insert(tabs_.begin() + activeTab_ + 1, std::move(tab));
  return raw;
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

bool MainWindow::leaveTab() {
  // Edits still waiting for the debounce become the draft the tab keeps.
  dirtyTimer_.stop();
  maximumDirtyTimer_.stop();
  if (!documentPath_.isEmpty()) {
    collectDraft(false);
    if (preferences_.autoSave != app_settings::AutoSave::Off && autoSaveTimer_.isActive()) autoSaveNow();
  }
  autoSaveTimer_.stop();
  externalChangeTimer_.stop();
  if (documentMode_) documentScroll_ = documentView_->verticalScrollBar()->value();
  else {
    sourceScroll_ = sourceView_->verticalScrollBar()->value();
    sourceSelectionStart_ = sourceView_->textCursor().anchor();
    sourceSelectionEnd_ = sourceView_->textCursor().position();
  }
  closeSearch();
  if (backlinksPopup_ && backlinksPopup_->isVisible()) backlinksPopup_->dismiss();
  if (!documentPath_.isEmpty()) bridge::parkDocument(documentPath_);
  stashTab(*tabs_[activeTab_]);
  return true;
}

void MainWindow::enterTab(int index, bool parked) {
  activeTab_ = index;
  DocumentTab& tab = *tabs_[index];
  loadTab(tab);
  ++session_;
  wikiReveal_ = WikiReveal();
  if (parked && !documentPath_.isEmpty()) {
    const QJsonObject result = bridge::activateDocument(documentPath_);
    // Not in the core any more (its file was deleted while the tab waited):
    // the draft stays, and saving asks where to put it.
    if (!result.value("ok").toBool()) failure_ = result.value("message").toString();
  }
  afterTabSwitch();
}

void MainWindow::afterTabSwitch() {
  QScopedValueRollback<bool> applying(applying_, true);
  toolbar_->setMode(documentMode_ ? kModeDocument : kModeSource);
  stack_->setCurrentWidget(documentMode_ ? static_cast<QWidget*>(documentView_) : sourceView_);
  if (documentMode_) documentView_->verticalScrollBar()->setValue(documentScroll_);
  else sourceView_->verticalScrollBar()->setValue(sourceScroll_);
  lastDocumentScroll_ = documentView_->verticalScrollBar()->value();
  outline_->setHeadings(headings_);
  if (!outlineSynced_) refreshOutlineForDraft(true);
  updateActiveHeading();
  refreshIdentity();
  if (!documentPath_.isEmpty()) fileTree_->revealFile(documentPath_);
  refreshBacklinks();
  refreshTabStrip();
  rememberLastFile();
  focusActiveView();
  // Changed on disk while the tab waited: asked about now it is shown.
  if (!documentPath_.isEmpty()) externalChangeTimer_.start();
}

int MainWindow::tabIndexOf(const QString& path) const {
  if (path.isEmpty()) return -1;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    const QString open = i == activeTab_ ? documentPath_ : tabs_[i]->documentPath;
    if (!open.isEmpty() && FileTreePanel::samePath(open, path)) return i;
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

bool MainWindow::opensInNewTab() const {
  if (documentPath_.isEmpty() || navigating_) return false;
  return dirty_ || forceNewTab_ || tabs_[activeTab_]->pinned;
}

void MainWindow::activateTab(int index) {
  if (index < 0 || index >= int(tabs_.size()) || index == activeTab_) return;
  if (!tabSwitchAllowed()) return;
  closeSettings();
  leaveTab();
  enterTab(index, true);
}

void MainWindow::openInNewTab(const QString& path, bool sourceMode) {
  if (path.isEmpty()) return;
  const int existing = tabIndexOf(path);
  if (existing >= 0) { activateTab(existing); return; }
  if (!tabSwitchAllowed()) return;
  closeSettings();
  leaveTab();
  DocumentTab* tab = makeTab();
  enterTab(int(std::find_if(tabs_.begin(), tabs_.end(), [tab](const auto& t) { return t.get() == tab; }) - tabs_.begin()),
           false);
  openingNewTab_ = true;
  startOpenFile(path, sourceMode || openSourceByDefault());
}

void MainWindow::beginNewTabForOpen() {
  // Where to go once the document is shown survives the switch.
  const WikiReveal reveal = wikiReveal_;
  leaveTab();
  DocumentTab* tab = makeTab();
  enterTab(int(std::find_if(tabs_.begin(), tabs_.end(), [tab](const auto& t) { return t.get() == tab; }) - tabs_.begin()),
           false);
  wikiReveal_ = reveal;
  openingNewTab_ = true;
}

void MainWindow::dropFailedNewTab() {
  forceNewTab_ = false;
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
  enterTab(qMax(0, failed - 1), true);
  document->deleteLater();
  source->deleteLater();
}

void MainWindow::closeTab(int index) {
  if (index < 0 || index >= int(tabs_.size())) return;
  if (!tabSwitchAllowed()) return;
  // Unsaved changes are asked about with the tab shown.
  if (index != activeTab_ && tabs_[index]->dirty) activateTab(index);
  if (index == activeTab_) {
    if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。关闭前要保存吗？"), ui::tr("保存并关闭"),
                              ui::tr("不保存")))
      return;
  }
  const QString path = tabPath(index);
  if (!path.isEmpty()) {
    closedTabs_.removeAll(path);
    closedTabs_.append(path);
    while (closedTabs_.size() > kClosedTabsKept) closedTabs_.removeFirst();
  }
  if (tabs_.size() == 1) {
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
    // Parked by leaving, then forgotten.
    leaveTab();
    DocumentTab& gone = *tabs_[index];
    DocumentView* document = gone.documentView;
    SourceView* source = gone.sourceView;
    tabs_.erase(tabs_.begin() + index);
    if (!path.isEmpty()) bridge::closeParked(path);
    enterTab(qMin(index, int(tabs_.size()) - 1), true);
    document->deleteLater();
    source->deleteLater();
  } else {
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
  // From the right, so earlier indexes stay valid; a cancelled prompt stops.
  std::sort(indexes.begin(), indexes.end(), std::greater<int>());
  for (const int index : std::as_const(indexes)) {
    const int before = int(tabs_.size());
    const QString path = tabPath(index);
    closeTab(index);
    if (int(tabs_.size()) == before && tabPath(index) == path && !path.isEmpty()) return;
  }
}

void MainWindow::moveTab(int from, int to) {
  const int count = int(tabs_.size());
  if (from < 0 || from >= count || to < 0 || to >= count || from == to) return;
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
  QStringList& to = delta < 0 ? tab.forward : tab.back;
  while (!from.isEmpty() && !QFileInfo::exists(from.last())) from.removeLast();
  if (from.isEmpty()) return;
  const QString path = from.last();
  // Elsewhere in another tab: that tab is shown instead.
  const int existing = tabIndexOf(path);
  if (existing >= 0 && existing != activeTab_) { from.removeLast(); activateTab(existing); return; }
  if (dirty_) {
    // History moves within the tab, so its unsaved changes must go first.
    if (!confirmSwitch()) return;
  }
  from.removeLast();
  to.append(documentPath_);
  QScopedValueRollback<bool> navigating(navigating_, true);
  startOpenFile(path, openSourceByDefault());
}

void MainWindow::noteHistory(const QString& next) {
  if (navigating_ || newTabPending_ || opensInNewTab() || documentPath_.isEmpty() || FileTreePanel::samePath(next, documentPath_)) return;
  DocumentTab& tab = *tabs_[activeTab_];
  tab.back.append(documentPath_);
  while (tab.back.size() > 50) tab.back.removeFirst();
  tab.forward.clear();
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
    item.tooltip = path.isEmpty() ? QString() : QDir::toNativeSeparators(path);
    item.dirty = active ? dirty_ : tabs_[i]->dirty;
    item.pinned = tabs_[i]->pinned;
    items << item;
  }
  tabStrip_->setItems(items, activeTab_);
  // One empty tab needs no strip.
  tabStrip_->setVisible(tabs_.size() > 1 || !documentPath_.isEmpty());
}

void MainWindow::showTabMenu(int index, const QPoint& global) {
  if (index < 0 || index >= int(tabs_.size())) return;
  const QString path = tabPath(index);
  QMenu menu(this);
  styleMenu(&menu);
  QAction* pin = menu.addAction(tabs_[index]->pinned ? ui::tr("取消固定") : ui::tr("固定标签"));
  menu.addSeparator();
  QAction* close = menu.addAction(ui::tr("关闭"));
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
  // Pinned tabs are only closed one at a time, by their own Close.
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
  // The shown tab is asked about by the caller; the others in turn, shown.
  for (int i = 0; i < int(tabs_.size()); ++i) {
    if (i == activeTab_ || !tabs_[i]->dirty) continue;
    activateTab(i);
    if (activeTab_ != i) return false;
    if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。"), ui::tr("保存并退出"), ui::tr("不保存并退出")))
      return false;
  }
  return true;
}

void MainWindow::retargetInactiveTabs(const QString& from, const QString& to) {
  if (from.isEmpty() || to.isEmpty()) return;
  for (int i = 0; i < int(tabs_.size()); ++i) {
    if (i == activeTab_) continue;
    DocumentTab& tab = *tabs_[i];
    const QString path = tab.documentPath;
    if (path.isEmpty()) continue;
    QString moved;
    if (FileTreePanel::samePath(path, from)) moved = to;
    else if (FileTreePanel::isInside(path, from)) moved = to + path.mid(FileTreePanel::normalizedPath(from).size());
    if (moved.isEmpty()) continue;
    tab.documentPath = FileTreePanel::normalizedPath(moved);
    tab.documentName = QFileInfo(moved).fileName();
    tab.documentView->setDocumentPath(tab.documentPath);
  }
  refreshTabStrip();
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
  if (restoreTabs_.isEmpty()) {
    restoringTabs_ = false;
    disconnect(this, &MainWindow::asyncIdle, this, &MainWindow::restoreNextTab);
    const int last = tabIndexOf(restoreTabsActive_);
    if (last >= 0) activateTab(last);
    rememberLastFile();
    return;
  }
  const app_settings::OpenTab next = restoreTabs_.takeFirst();
  if (tabIndexOf(next.path) >= 0) {
    QTimer::singleShot(0, this, &MainWindow::restoreNextTab);
    return;
  }
  openInNewTab(next.path, false);
  if (next.pinned) tabs_[activeTab_]->pinned = true;
  // A failed open leaves nothing running: go on.
  if (!isAsyncBusy()) QTimer::singleShot(0, this, &MainWindow::restoreNextTab);
}
