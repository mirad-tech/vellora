#include "main_window.h"

#include <QApplication>
#include <utility>
#include <limits>
#include <QCloseEvent>
#include <QCursor>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QHash>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QKeyEvent>
#include <QLabel>
#include <QVariantAnimation>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShowEvent>
#include <QStackedLayout>
#include <QFileSystemWatcher>
#include <QFile>
#include <QGuiApplication>
#include <QScreen>
#include <QStringDecoder>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtMath>
#include <QTextBlock>
#include <memory>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "shortcuts.h"
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "export.h"
#include "file_tree_panel.h"
#include "heap_trim.h"
#include "motion.h"
#include "settings_page.h"
#include "whats_new.h"
#include "source_view.h"
#include "tab_strip.h"
#include "theme.h"
#include "ui_text.h"
#include "wiki_index.h"
#include "wiki_ui.h"

#include "app_update.h"
#include "remote_images.h"

namespace {
constexpr int kModeDocument = 0;
constexpr int kModeSource = 1;
const QString kWikiLinkScheme = QStringLiteral("vellora-wikilink:");

QString normalizedLines(QString text) {
  return text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace('\r', '\n');
}

QString findDropTarget(const QMimeData* mime, bool* isDir) {
  for (const auto& url : mime->urls()) {
    if (!url.isLocalFile()) continue;
    const QString path = url.toLocalFile();
    if (QFileInfo(path).isDir()) { *isDir = true; return path; }
    if (WikiIndex::isMarkdownPath(path)) { *isDir = false; return path; }
  }
  return {};
}

shortcuts::Action matchWindowShortcut(const QKeyEvent* event) {
  using shortcuts::Action;
  return shortcuts::matchAny(event, {Action::Settings, Action::Save, Action::Open, Action::Find, Action::Replace,
                                     Action::RevealFile, Action::ToggleSidebar, Action::ToggleMode,
                                     Action::Export, Action::Backlinks, Action::NextTab, Action::PreviousTab,
                                     Action::CloseTab, Action::ReopenTab, Action::Back, Action::Forward});
}

// Moves the result out of a finished watcher. watcher->result() returns a copy
// and the future keeps its own until the watcher is deleted, which would keep a
// large plan alive through the whole apply step.
QJsonObject takeResult(QFutureWatcher<QJsonObject>* watcher) {
  QFuture<QJsonObject> future = watcher->future();
  return future.isValid() && future.resultCount() > 0 ? future.takeResult() : QJsonObject();
}

// What sourceOffsetForReadingAnchor() reads from a plan: each top-level block's
// segment and retained source. Kept instead of the whole plan when only the
// source-mode switch after an open still needs it.
QJsonObject anchorPlan(const QJsonObject& plan) {
  QJsonArray blocks;
  for (const auto& value : plan.value("blocks").toArray()) {
    const QJsonObject block = value.toObject();
    blocks.append(QJsonObject{{"segment", block.value("segment")}, {"source", block.value("source")}});
  }
  return QJsonObject{{"blocks", blocks}};
}

int sourceOffsetForReadingAnchor(const QJsonObject& anchor, const QJsonObject& plan) {
  const QString current = normalizedLines(anchor.value("source").toString()).trimmed();

  if (current.isEmpty()) return -1;
  const int ordinal = anchor.value("ordinal").toInt(-1);
  const qreal ratio = qBound<qreal>(0, anchor.value("fraction").toDouble(), 1);
  int sourceStart = 0;
  int bestDistance = std::numeric_limits<int>::max();
  int bestOffset = -1;
  const auto blocks = plan.value("blocks").toArray();
  for (int index = 0; index < blocks.size(); ++index) {
    const auto block = blocks.at(index).toObject();
    const QString source = normalizedLines(block.value("source").toString());
    const QString key = source.trimmed();
    if (key == current) {
      const int distance = qAbs(block.value("segment").toInt(index) - ordinal);
      if (distance < bestDistance) {
        bestDistance = distance;
        bestOffset = sourceStart + qRound(ratio * qMax(0, source.size() - 1));
      }
    }
    sourceStart += source.size();
  }
  return bestOffset;
}
}

namespace window_placement {

QRect centered(const QSize& wanted, const QRect& available) {
  const QRect usable = available.adjusted(kMargin, kMargin + kTitleBar, -kMargin, -kMargin);
  QRect rect(QPoint(0, 0), wanted.boundedTo(usable.size()).expandedTo(QSize(1, 1)));
  rect.moveCenter(usable.center());
  return rect;
}

bool titleBarVisible(const QRect& client, const QList<QRect>& available) {
  const QRect bar(client.left(), client.top() - kTitleBar, client.width(), kTitleBar);
  for (const QRect& screen : available) {
    const QRect seen = bar & screen;
    // Enough of it to grab and drag: half its height, 120 px of its width.
    if (seen.height() >= kTitleBar / 2 && seen.width() >= qMin(client.width(), 120)) return true;
  }
  return false;
}

QRect keepVisible(const QRect& client, const QList<QRect>& available, const QPoint& cursor) {
  if (available.isEmpty() || titleBarVisible(client, available)) return client;
  // The screen under the cursor, else the one nearest the window's centre.
  QRect target;
  for (const QRect& screen : available)
    if (screen.contains(cursor)) { target = screen; break; }
  if (target.isNull()) {
    qint64 best = std::numeric_limits<qint64>::max();
    const QPoint centre = client.center();
    for (const QRect& screen : available) {
      const qint64 dx = qMax(0, qMax(screen.left() - centre.x(), centre.x() - screen.right()));
      const qint64 dy = qMax(0, qMax(screen.top() - centre.y(), centre.y() - screen.bottom()));
      if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; target = screen; }
    }
  }
  const QRect usable = target.adjusted(kMargin, kMargin + kTitleBar, -kMargin, -kMargin);
  if (!client.intersects(target)) return centered(client.size(), target);
  QRect rect(client.topLeft(), client.size().boundedTo(usable.size()).expandedTo(QSize(1, 1)));
  rect.moveLeft(qBound(usable.left(), rect.left(), qMax(usable.left(), usable.right() - rect.width() + 1)));
  rect.moveTop(qBound(usable.top(), rect.top(), qMax(usable.top(), usable.bottom() - rect.height() + 1)));
  return rect;
}

}  // namespace window_placement

namespace {

// The offscreen and minimal platforms have one made-up 800x600 screen: there
// the window keeps its default size, which the suites lay out against.
bool hasRealScreens() {
  const QString platform = QGuiApplication::platformName();
  return platform != QLatin1String("offscreen") && platform != QLatin1String("minimal");
}

QList<QRect> availableGeometries() {
  QList<QRect> rects;
  for (const QScreen* screen : QGuiApplication::screens()) rects << screen->availableGeometry();
  return rects;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  setWindowTitle(QStringLiteral("Vellora"));
  resize(820, 900);
  // Placed explicitly: left to Qt, a first launch with the cursor on a
  // 150% monitor beside a 100% one opened the window off every screen.
  if (hasRealScreens()) {
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (screen) {
      setScreen(screen);
      setGeometry(window_placement::centered(QSize(820, 900), screen->availableGeometry()));
    }
  }
  setMinimumSize(640, 400);
  setAcceptDrops(true);
  buildUi();
  toolbar_->refreshShortcutHints();
  search_->refreshShortcutHints();
  applyTheme();
  theme::onColorSchemeChanged(this, &MainWindow::applyTheme);
  dirtyTimer_.setSingleShot(true);
  dirtyTimer_.setInterval(120);
  maximumDirtyTimer_.setSingleShot(true);
  maximumDirtyTimer_.setInterval(500);
  const auto publishDraft = [this] {
    if (applying_ || opening_ || planning_ || compositionActive()) return;
    dirtyTimer_.stop();
    maximumDirtyTimer_.stop();
    collectDraft(false);
    refreshOutlineForDraft();
    if (search_->isVisible()) refreshSearch(false);
  };
  connect(&dirtyTimer_, &QTimer::timeout, this, publishDraft);
  connect(&maximumDirtyTimer_, &QTimer::timeout, this, publishDraft);
  compositionTimer_.setInterval(16);
  connect(&compositionTimer_, &QTimer::timeout, this, [this] {
    if (compositionActive()) return;
    compositionTimer_.stop();
    const auto actions = std::exchange(compositionActions_, {});
    for (const auto& action : actions) action();
  });
  pendingOpenTimer_.setInterval(40);
  connect(&pendingOpenTimer_, &QTimer::timeout, this, [this] {
    if (pendingOpenPath_.isEmpty()) { pendingOpenTimer_.stop(); return; }
    if (isOperationBusy() || compositionActive()) return;
    const QString path = std::exchange(pendingOpenPath_, QString());
    const bool source = pendingOpenSource_;
    const bool offerSave = pendingOpenOfferSave_;
    const bool newTab = std::exchange(pendingOpenNewTab_, false);
    pendingOpenTimer_.stop();
    openPath(path, source, offerSave, newTab);
  });
  treeWorkTimer_.setInterval(40);
  connect(&treeWorkTimer_, &QTimer::timeout, this, [this] { runTreeWork(true); });
  autoSaveTimer_.setSingleShot(true);
  connect(&autoSaveTimer_, &QTimer::timeout, this, &MainWindow::autoSaveNow);
  externalChangeTimer_.setSingleShot(true);
  externalChangeTimer_.setInterval(300);
  connect(&externalChangeTimer_, &QTimer::timeout, this, &MainWindow::checkExternalChange);
  documentWatcher_ = new QFileSystemWatcher(this);
  connect(documentWatcher_, &QFileSystemWatcher::fileChanged, this, [this] { externalChangeTimer_.start(); });
  // Leaving Vellora for another window saves, when auto-save says so; returning
  // checks for external changes to the open file and folder links.
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
    if (state != Qt::ApplicationActive && preferences_.autoSave != app_settings::AutoSave::Off) {
      QTimer::singleShot(0, this, &MainWindow::autoSaveNow);
    }
    if (state == Qt::ApplicationActive) {
      externalChangeTimer_.start();
      if (settingsEnabled_) refreshWikiIndexes();
    }
  });
  qApp->installEventFilter(this);
}

void MainWindow::buildUi() {
  auto* central = new QWidget(this);
  auto* outer = zeroLayout<QVBoxLayout>(central);
  toolbar_ = new Toolbar(central);
  outer->addWidget(toolbar_);
  auto* body = new QWidget(central);
  body_ = body;
  auto* bodyLayout = bodyLayout_ = zeroLayout<QHBoxLayout>(body);
  // Files and outline share one sidebar column behind two tabs.
  side_ = new SidePanel(body);
  side_->hide();
  bodyLayout->addWidget(side_);
  fileTree_ = side_->roots();
  outline_ = side_->outline();
  // The tabs sit over the document, in the same column.
  auto* column = new QWidget(body);
  auto* columnLayout = zeroLayout<QVBoxLayout>(column);
  tabStrip_ = new TabStrip(column);
  columnLayout->addWidget(tabStrip_);
  content_ = new QWidget(column);
  columnLayout->addWidget(content_, 1);
  stack_ = new QStackedLayout(content_);
  stack_->setContentsMargins(0, 0, 0, 0);
  documentView_ = new DocumentView(content_);
  documentView_->setObjectName(QStringLiteral("documentView"));
  documentView_->setEmptyState();
  sourceView_ = new SourceView(content_);
  sourceView_->setObjectName(QStringLiteral("sourceView"));
  stack_->addWidget(documentView_);
  stack_->addWidget(sourceView_);
  bodyLayout->addWidget(column, 1);
  outer->addWidget(body, 1);
  setCentralWidget(central);
  search_ = new SearchPanel(content_);
  search_->hide();

  // Top bar actions that are about the document leave the settings page first.
  connect(toolbar_, &Toolbar::openRequested, this, [this] { closeSettings(); chooseFile(); });
  connect(toolbar_, &Toolbar::saveRequested, this, [this] { afterComposition([this] { save(); }); });
  connect(toolbar_, &Toolbar::searchRequested, this, [this] {
    closeSettings();
    if (search_->isVisible()) closeSearch(); else openSearchPanel(false);
  });
  connect(toolbar_, &Toolbar::sidebarRequested, this, [this] { closeSettings(); toggleSidebar(); });
  // The gear toggles the page.
  connect(toolbar_, &Toolbar::settingsRequested, this, [this] {
    if (settingsPage_) closeSettings(); else openSettings();
  });
  connect(side_, &SidePanel::closeRequested, this, [this] { setSidebarVisible(false, true); });
  connect(side_, &SidePanel::tabChosen, this, [this] { saveWorkspace(); });
  // Queued: the outline tab becomes available from inside refreshIdentity().
  connect(side_, &SidePanel::currentTabChanged, this, [this] { sidebarShown(); }, Qt::QueuedConnection);
  connect(fileTree_, &RootsPanel::addFolderRequested, this, &MainWindow::chooseFolder);
  connect(fileTree_, &RootsPanel::fileActivated, this, &MainWindow::openFromTree);
  connect(fileTree_, &RootsPanel::renameRequested, this, &MainWindow::renameFromTree);
  connect(fileTree_, &RootsPanel::deleteRequested, this, &MainWindow::deleteFromTree);
  connect(fileTree_, &RootsPanel::moveRequested, this, &MainWindow::moveFromTree);
  connect(fileTree_, &RootsPanel::newFileRequested, this, &MainWindow::createFileIn);
  connect(fileTree_, &RootsPanel::rememberedRootsChanged, this, &MainWindow::saveWorkspace);
  connect(toolbar_, &Toolbar::modeChanged, this, [this](int mode) { closeSettings(); setMode(mode); });
  connect(search_, &SearchPanel::queryChanged, this, [this](const QString&) { refreshSearch(true); });
  connect(search_, &SearchPanel::navigateRequested, this, [this](int delta) {
    if (documentMode_) {
      if (documentView_->searchMatchCount() > 0)
        documentView_->focusSearchResult(documentView_->searchActiveIndex() + delta);
      search_->setCounter(documentView_->searchActiveIndex() + 1, documentView_->searchMatchCount());
      avoidSearchPanel();
    } else {
      showSourceMatch(sourceSearchIndex_ + delta);
    }
  });
  connect(search_, &SearchPanel::replaceRequested, this, &MainWindow::replaceCurrent);
  connect(search_, &SearchPanel::replaceAllRequested, this, &MainWindow::replaceAll);
  connect(search_, &SearchPanel::replaceToggled, this, [this](bool open) {
    search_->setReplaceVisible(open);
    positionSearchPanel();
  });
  connect(search_, &SearchPanel::closed, this, &MainWindow::closeSearch);
  connect(outline_, &OutlinePanel::headingSelected, this, [this](int index) {
    if (index < 0 || index >= headings_.size()) return;
    revealHeadingAt(index);
    outline_->setCurrentHeading(index);
    if (sideFloating_) setSidebarVisible(false, false);
  });

  // Wiki links: the open folder's index, link state in the reading view,
  // `[[` completion in both views and the backlinks card under the top bar.
  wikiIndex_ = makeWikiIndex();
  connect(fileTree_, &RootsPanel::activeRootChanged, this, &MainWindow::syncWikiIndexes);
  connect(fileTree_, &RootsPanel::sectionsChanged, this, &MainWindow::syncWikiIndexes);
  wikiChangedTimer_.setSingleShot(true);
  wikiChangedTimer_.setInterval(120);
  connect(&wikiChangedTimer_, &QTimer::timeout, this, [this] {
    documentView_->refreshWikiLinks();
    refreshBacklinks();
  });
  wikiCompleter_ = new WikiCompleter(wikiIndex_, [this] { return documentPath_; }, this);
  // [[# in the open note offers the headings it has now, saved or not.
  wikiCompleter_->setCurrentHeadings([this] {
    if (!compositionActive()) collectDraft(false);
    QStringList headings;
    for (const auto& value : bridge::wikiScan(currentMarkdown()).value("headings").toArray())
      headings << value.toString();
    return headings;
  });
  backlinksPopup_ = new BacklinksPopup(this);
  connect(backlinksPopup_, &BacklinksPopup::backlinkActivated, this, &MainWindow::openBacklink);
  connect(backlinksPopup_, &BacklinksPopup::visibilityChanged, this, [this](bool open) {
    toolbar_->setBacklinksOpen(open);
    updateToolbarAutoHide();
  });
  connect(toolbar_, &Toolbar::backlinksRequested, this, [this] { closeSettings(); toggleBacklinks(false); });
  // Changes other programs make to the folder: looked for when Vellora comes
  // back to the front, and every 15 seconds while it is there.
  wikiRefreshTimer_.setInterval(15000);
  connect(&wikiRefreshTimer_, &QTimer::timeout, this, [this] {
    if (settingsEnabled_ && isActiveWindow()) refreshWikiIndexes();
  });
  wikiRefreshTimer_.start();
  // The first tab, with the views made above.
  tabs_.push_back(std::make_unique<DocumentTab>());
  activeTab_ = 0;
  setupViews(documentView_, sourceView_);
  connect(tabStrip_, &TabStrip::activated, this, &MainWindow::activateTab);
  connect(tabStrip_, &TabStrip::closeRequested, this, &MainWindow::closeTab);
  connect(tabStrip_, &TabStrip::menuRequested, this, &MainWindow::showTabMenu);
  connect(tabStrip_, &TabStrip::moved, this, &MainWindow::moveTab);
  connect(tabStrip_, &TabStrip::listRequested, this, &MainWindow::showTabList);
  refreshIdentity();
  refreshTabStrip();
}

bool MainWindow::compositionActive() const {
  return (search_ && search_->isComposing()) || (documentMode_ ? documentView_->isComposing() : sourceView_->isComposing());
}

void MainWindow::enqueueAfterComposition(std::function<void()> action) {
  compositionActions_.append(std::move(action));
  compositionTimer_.start();
  if (QGuiApplication::inputMethod()) QGuiApplication::inputMethod()->commit();
}

void MainWindow::afterComposition(std::function<void()> action) {
  if (isOperationBusy()) return;
  if (!compositionActive()) { action(); return; }
  const quint64 expectedSession = session_;
  enqueueAfterComposition([this, expectedSession, action = std::move(action)] {
    if (session_ == expectedSession && !isOperationBusy()) action();
  });
}

int MainWindow::ask(const QString& title, const QString& message, const QString& primary,
                    const QString& secondary, bool destructive, const QString& tertiary) {
  if (modalOpen_) return 1;
  QScopedValueRollback<bool> modal(modalOpen_, true);
  return ModalDialog::ask(this, title, message, primary, secondary, destructive, tertiary);
}

bool MainWindow::confirmDiscard() {
  if (!collectDraft()) return false;
  if (!dirty_) return true;
  if (documentMissing()) {
    // Deleted or moved elsewhere: the edits can still be kept in another file.
    const int answer = ask(ui::tr("未保存更改"), missingDocumentMessage(),
        ui::tr("放弃更改"), ui::tr("继续编辑"), true, ui::tr("另存为…"));
    if (answer == 3) return saveAs() && !dirty_;
    return answer == 2;
  }
  if (autoSaveBeforeLeaving()) return true;
  return ask(ui::tr("未保存更改"), ui::tr("当前文档有未保存更改。"),
             ui::tr("放弃更改"), ui::tr("继续编辑"), true) == 2;
}

bool MainWindow::confirmSaveOrDiscard(const QString& message, const QString& saveLabel,
                                      const QString& discardLabel) {
  if (!collectDraft()) return false;
  if (!dirty_) return true;
  const bool missing = documentMissing();
  if (!missing && autoSaveBeforeLeaving()) return true;
  const int answer = ask(ui::tr("未保存更改"), missing ? missingDocumentMessage() : message,
                         saveLabel, ui::tr("继续编辑"), false, discardLabel);
  return answer == 2 ? save() : answer == 3;
}

bool MainWindow::confirmSwitch() {
  return confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。切换前要保存吗？"),
                              ui::tr("保存并切换"), ui::tr("放弃更改"));
}

void MainWindow::notifyIfAsyncIdle() {
  if (!isAsyncBusy()) emit asyncIdle();
}

void MainWindow::finishAsync() {
  opening_ = false;
  planning_ = false;
  refreshIdentity();
  notifyIfAsyncIdle();
}

void MainWindow::focusActiveView() {
  if (documentMode_) documentView_->setFocus();
  else sourceView_->setFocus();
}

// After a file dialog or a menu closes with nothing else opened in its place,
// the window takes the keyboard back: otherwise the first shortcut after it
// can go nowhere until the window is clicked.
void MainWindow::restoreFocusAfterDialog() {
  if (modalOpen_ || QApplication::activeModalWidget() || QApplication::activePopupWidget()) return;
  activateWindow();
  if (settingsPage_) {
    if (!settingsPage_->isAncestorOf(QApplication::focusWidget())) settingsPage_->focusFirst();
  } else {
    focusActiveView();
  }
}

void MainWindow::afterConfirmedSwitch(std::function<void(quint64)> action, bool newTab) {
  if (isAsyncBusy() || isOperationBusy() || exportJob_ || !pendingRenames_.isEmpty() || externalPromptOpen_) return;
  const quint64 request = ++openRequestId_;
  afterComposition([this, request, action = std::move(action), newTab] {
    if (!tabSwitchAllowed()) return;
    pendingOpenPath_.clear();
    pendingOpenTimer_.stop();
    if (opensInNewTab(newTab)) {
      // The open the action starts goes to a new tab (startOpen).
      newTabPending_ = true;
      action(request);
      newTabPending_ = false;
      return;
    }
    if (!confirmSwitch() || request != openRequestId_) return;
    action(request);
  });
}

void MainWindow::chooseFile() {
  afterConfirmedSwitch([this](quint64 request) {
    QString path;
    {
      QScopedValueRollback<bool> modal(modalOpen_, true);
      path = QFileDialog::getOpenFileName(this, ui::tr("打开 Markdown 文件"),
          QString(), ui::tr("Markdown 文件 (*.md *.markdown)"));
    }
    restoreFocusAfterDialog();
    if (path.isEmpty() || request != openRequestId_) return;
    // Replacing the shown document, it goes into the tab's history.
    noteHistory(path);
    startOpenFile(path, openSourceByDefault());
  });
}

void MainWindow::openPath(const QString& path, bool sourceMode, bool offerSave, bool newTab) {
  if (path.isEmpty()) return;
  // A document opened from elsewhere (another instance, a drop, the file
  // panel) is shown, so the settings page gives way to it.
  closeSettings();
  const quint64 request = ++openRequestId_;
  if (isOperationBusy()) {
    // A started native open already owns the Rust session. Apply its result
    // before attempting the latest queued path, including when that path fails.
    pendingOpenPath_ = path;
    pendingOpenSource_ = sourceMode;
    pendingOpenOfferSave_ = offerSave;
    pendingOpenNewTab_ = newTab;
    pendingOpenTimer_.start();
    return;
  }
  pendingOpenPath_.clear();
  pendingOpenNewTab_ = false;
  pendingOpenTimer_.stop();
  if (compositionActive()) {
    // Earlier IME-deferred actions may start a plan. Re-enter the open queue
    // when this request runs instead of dropping it through the generic gate.
    enqueueAfterComposition([this, path, sourceMode, offerSave, newTab, request] {
      if (request == openRequestId_) openPath(path, sourceMode, offerSave, newTab);
    });
    return;
  }
  // Already open in a tab: that tab is shown.
  const int existing = tabIndexOf(path);
  if (existing >= 0 && existing != activeTab_) {
    activateTab(existing);
    notifyIfAsyncIdle();
    return;
  }
  if (existing < 0 && opensInNewTab(newTab)) {
    openInNewTab(path, sourceMode);
    return;
  }
  const bool discard = offerSave ? confirmSwitch() : confirmDiscard();
  if (request != openRequestId_) return;
  if (!discard) {
    wikiReveal_ = WikiReveal();
    refreshIdentity();
    notifyIfAsyncIdle();
    return;
  }
  noteHistory(path);
  startOpenFile(path, sourceMode || openSourceByDefault());
}

void MainWindow::noteDocumentEdited() {
  failure_.clear();
  savedFeedback_ = false;
  search_->setFeedback(QString());
  refreshIdentity();
  dirtyTimer_.start();
  if (!maximumDirtyTimer_.isActive()) maximumDirtyTimer_.start();
  scheduleAutoSave();
}

void MainWindow::pruneFreshFiles(const QString& path, const QString& extra) {
  freshFiles_.removeIf([&](const QString& fresh) {
    return FileTreePanel::samePath(fresh, path) || FileTreePanel::isInside(fresh, path) ||
           (!extra.isEmpty() && (FileTreePanel::samePath(fresh, extra) || FileTreePanel::isInside(fresh, extra)));
  });
}

void MainWindow::retargetSessionPath(const QString& sessionPath, const QString& newName) {
  if (sessionPath.isEmpty() || documentPath_.isEmpty()) return;
  documentPath_ = sessionPath;
  if (!newName.isEmpty()) documentName_ = newName;
  documentView_->setDocumentPath(sessionPath);
  refreshIdentity();
  rememberLastFile();
  fileTree_->revealFile(sessionPath);
  refreshBacklinks();
}

QJsonObject MainWindow::runTreeMutation(bool folder, const QString& rebaseFrom,
                                        std::function<QJsonObject()> op) {
  if (folder) fileTree_->suspendWatching();
  const QJsonObject result = op();
  if (folder) {
    const bool ok = result.value("ok").toBool() && !rebaseFrom.isEmpty();
    fileTree_->resumeWatching(ok ? rebaseFrom : QString(), ok ? result.value("path").toString() : QString());
  }
  return result;
}

QJsonObject MainWindow::renameEntry(const QString& path, const QString& newName) {
  // A save, open, plan, prompt or IME composition owns the session path while it
  // runs. Renaming underneath it would retarget work that has already started.
  if (isBusy()) {
    return QJsonObject{{"ok", false}, {"code", "BUSY"},
                       {"message", ui::tr("当前文档正在处理中，请稍后再重命名。")}};
  }
  const QJsonObject result = runTreeMutation(QFileInfo(path).isDir(), path,
                                             [&] { return bridge::renameEntry(path, newName); });
  if (!result.value("ok").toBool()) return result;
  const QString sessionPath = result.value("sessionPath").toString();
  pruneFreshFiles(path, sessionPath.isEmpty() ? QString() : documentPath_);
  retargetSessionPath(sessionPath, result.value("isDir").toBool() ? QString() : result.value("name").toString());
  retargetInactiveTabs(result.value("parked").toArray(), path, result.value("path").toString());
  return result;
}

void MainWindow::runWorker(bool& busyFlag, std::function<QJsonObject()> work,
                           std::function<void(QJsonObject)> onDone) {
  busyFlag = true;
  dirtyTimer_.stop();
  maximumDirtyTimer_.stop();
  refreshIdentity();
  auto* watcher = new QFutureWatcher<QJsonObject>(this);
  connect(watcher, &QFutureWatcher<QJsonObject>::finished, this,
          [this, watcher, onDone = std::move(onDone)]() mutable {
            QJsonObject result = takeResult(watcher);
            watcher->deleteLater();
            onDone(std::move(result));
          });
  watcher->setFuture(QtConcurrent::run([work = std::move(work)] {
    QJsonObject result = work();
    // Return worker-thread arena pages after parse temporaries are freed.
    heap_trim::releaseFreedMemory();
    return result;
  }));
}

void MainWindow::startOpenFile(const QString& path, bool sourceMode) {
  // Already open in another tab: that tab is shown instead.
  if (const int tab = tabIndexOf(path); tab >= 0 && tab != activeTab_) {
    newTabPending_ = false;
    activateTab(tab);
    return;
  }
  startOpen([path] { return bridge::openDocument(path); }, sourceMode);
}

void MainWindow::startOpen(std::function<QJsonObject()> openDocument, bool sourceMode) {
  // Only an open started by Back/Forward moves that tab's history.
  if (!navigating_) historyStep_.reset();
  if (std::exchange(newTabPending_, false) && !documentPath_.isEmpty() && !beginNewTabForOpen()) {
    // The shown tab could not be left (its auto-save failed): nothing opens.
    notifyIfAsyncIdle();
    return;
  }
  runWorker(opening_, std::move(openDocument), [this, sourceMode](QJsonObject payload) {
    if (payload.value("ok").toBool()) {
      const QJsonObject openedPlan =
          sourceMode ? anchorPlan(payload.value("plan").toObject()) : QJsonObject();
      openingNewTab_ = false;
      // Back/Forward moves the history only once its document is shown.
      commitHistoryStep();
      applyDocument(std::move(payload));
      opening_ = false;
      heap_trim::releaseSoon(this);
      if (sourceMode) {
        setModeWithPlan(kModeSource, &openedPlan);
        return;
      }
    } else {
      opening_ = false;
      historyStep_.reset();
      dropFailedNewTab();
      showOpenError(payload.value("message").toString());
    }
    finishAsync();
  });
  toolbar_->repaint();
}
void MainWindow::resetSessionState() {
  dirtyTimer_.stop();
  maximumDirtyTimer_.stop();
  ++session_;
  deferredClose_ = false;
  compositionActions_.clear();
  dirty_ = false;
  savedFeedback_ = false;
  failure_.clear();
  if (!exportJob_) {
    ++exportNotice_;
    exportStatus_.clear();
  }
  documentMode_ = true;
  sourceVisited_ = false;
  sourceScroll_ = documentScroll_ = sourceSelectionStart_ = sourceSelectionEnd_ = 0;
  sourceTopInset_ = 32;
  toolbar_->setMode(kModeDocument);
  stack_->setCurrentWidget(documentView_);
  closeSearch();
  for (auto* field : search_->findChildren<QLineEdit*>()) field->clear();
  searchQuery_.clear();
  sourceMatches_.clear();
  sourceSearchIndex_ = -1;
}

void MainWindow::setDocumentFields(const QString& path, const QString& name,
                                   const QString& content, const QString& lineEnding) {
  documentPath_ = path;
  documentName_ = name;
  savedMarkdown_ = draftMarkdown_ = documentBaselineMarkdown_ = documentViewMarkdown_ = sourceBaselineMarkdown_ = content;
  lineEnding_ = lineEnding;
}

void MainWindow::applyDocumentPlan(QJsonObject& payload, const QString& markdown) {
  QJsonObject plan = payload.take("plan").toObject();
  payload = QJsonObject();
  documentView_->setPlan(std::move(plan), documentPath_);
  textSizeStale_ = false;
  documentView_->setPreviewContext(markdown);
}

void MainWindow::runAsyncPlan(const QString& markdown, std::function<void(QJsonObject)> onReady) {
  runWorker(planning_, [markdown] { return bridge::planFor(markdown); },
            [this, onReady = std::move(onReady)](QJsonObject result) mutable {
              planning_ = false;
              if (!result.value("ok").toBool()) {
                refreshIdentity();
                showError(result.value("message").toString());
                finishAsync();
                return;
              }
              onReady(std::move(result));
            });
}

void MainWindow::applyDocument(QJsonObject payload) {
  QScopedValueRollback<bool> applying(applying_, true);
  resetSessionState();
  const QJsonObject document = payload.value("document").toObject();
  setDocumentFields(document.value("path").toString(), document.value("name").toString(),
                    document.value("content").toString(), payload.value("lineEnding").toString(QStringLiteral("\n")));
  // Only the outline is read from the plan after the view is built; keep that
  // and move the plan itself into the view so it is freed before layout.
  const QJsonObject outlinePlan{{"outline", payload.value("plan").toObject().value("outline")}};
  applyDocumentPlan(payload, draftMarkdown_);
  sourceView_->setMarkdown(savedMarkdown_);
  // The sidebar stays open: its file panel is how documents are switched.
  refreshOutline(outlinePlan);
  updateActiveHeading();
  refreshIdentity();
  documentView_->setFocus();
  const QStringList foldersBefore = fileTree_->rememberedRoots();
  fileTree_->revealFile(documentPath_);
  // The panel followed the document to another folder: remember it.
  if (fileTree_->rememberedRoots() != foldersBefore) saveWorkspace();
  rememberLastFile();
  // Switching away leaves a new file abandoned: remove it while still empty.
  discardFreshFiles(true);
  if (!pendingTreeRename_.isEmpty()) {
    const QString created = std::exchange(pendingTreeRename_, QString());
    const QString real = std::exchange(pendingTreeRenameReal_, QString());
    // The tree lists the folder as the user opened it, links included.
    if (FileTreePanel::samePath(real, documentPath_)) fileTree_->beginRename(created);
  }
  refreshBacklinks();
  refreshTabStrip();
  // Two turns later: a document opened in the source view first places its
  // caret at the reading position (queued by the switch), then the link.
  if (!wikiReveal_.path.isEmpty())
    QTimer::singleShot(0, this, [this] { QTimer::singleShot(0, this, [this] { revealPendingWikiTarget(); }); });
}

void MainWindow::showSourceMode() { setMode(kModeSource); }

QString MainWindow::sourceMarkdown() const {
  const QString text = sourceView_->markdown();
  if (text == normalizedLines(sourceBaselineMarkdown_)) return sourceBaselineMarkdown_;
  QString content = normalizedLines(text);
  if (lineEnding_ == QStringLiteral("\r\n")) content.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
  return content;
}

QString MainWindow::currentMarkdown() const {
  return documentMode_ ? draftMarkdown_ : sourceMarkdown();
}

bool MainWindow::splicePendingEdits(QString* content) {
  if (content == nullptr) return false;
  *content = documentBaselineMarkdown_;
  const auto pending = documentView_->pendingEdits();
  if (pending.isEmpty()) return true;
  QJsonArray edits;
  for (const auto& edit : pending) edits.append(QJsonObject{{"index", edit.first}, {"markdown", edit.second}});
  const QJsonObject spliced = bridge::spliceSegments(documentBaselineMarkdown_, edits);
  if (!spliced.value("ok").toBool() || spliced.value("applied").toInt(-1) != edits.size()) {
    failure_ = spliced.value("message").toString(ui::tr("文档无法完整序列化，草稿已保留。"));
    return false;
  }
  *content = spliced.value("content").toString();
  return true;
}

bool MainWindow::collectDraft(bool showFailure) {
  if (documentPath_.isEmpty()) { dirty_ = false; return true; }
  if (compositionActive()) { dirty_ = true; return false; }
  QString content;
  if (documentMode_) {
    // User-initiated actions (save, mode switch, close, export) flush an open
    // inline formula editor before splicing; background syncs leave it open.
    if (showFailure && documentView_->mathEditorOpen()) documentView_->commitMathEditor(true);
    if (!splicePendingEdits(&content)) {
      dirty_ = true;
      refreshIdentity();
      if (showFailure) showError(failure_);
      return false;
    }
    documentViewMarkdown_ = content;
  } else content = sourceMarkdown();
  draftMarkdown_ = content;
  invalidateHiddenOutline();
  documentView_->setPreviewContext(draftMarkdown_);
  failure_.clear();
  dirty_ = draftMarkdown_ != savedMarkdown_;
  refreshIdentity();
  return true;
}

void MainWindow::setMode(int mode) {
  if (isAsyncBusy()) return;
  setModeWithPlan(mode, nullptr);
}

void MainWindow::setModeWithPlan(int mode, const QJsonObject* precomputedPlan) {
  if (documentPath_.isEmpty() || isOperationBusy()) return;
  const bool toSource = mode == kModeSource;
  if (toSource == !documentMode_) { toolbar_->setMode(mode); return; }
  toolbar_->setMode(documentMode_ ? kModeDocument : kModeSource);
  const bool hasPrecomputed = precomputedPlan != nullptr;
  const QJsonObject immediatePlan = hasPrecomputed ? *precomputedPlan : QJsonObject();
  afterComposition([this, toSource, hasPrecomputed, immediatePlan] {
    if (toSource == !documentMode_ || !collectDraft()) return;
    auto finishSwitch = [this](bool nowSource) {
      toolbar_->setMode(nowSource ? kModeSource : kModeDocument);
      rememberLastView(nowSource);
      refreshOutlineForDraft();
      if (search_->isVisible()) refreshSearch(true);
      finishAsync();
    };
    if (toSource) {
      const QJsonObject anchor = sourceVisited_ ? QJsonObject() : documentView_->readingAnchor();
      documentScroll_ = documentView_->scrollValue();
      const qreal ratio = qreal(documentScroll_) / qMax(1, documentView_->verticalScrollBar()->maximum());
      auto applySourceSwitch = [this, ratio, finishSwitch](int initialOffset) {
        if (sourceMarkdown() != draftMarkdown_) {
          sourceBaselineMarkdown_ = draftMarkdown_;
          sourceView_->setMarkdown(draftMarkdown_);
        }
        documentMode_ = false;
        stack_->setCurrentWidget(sourceView_);
        QTextCursor selection(sourceView_->document());
        const int maximum = sourceView_->document()->characterCount() - 1;
        selection.setPosition(qBound(0, sourceSelectionStart_, maximum));
        selection.setPosition(qBound(0, sourceSelectionEnd_, maximum), QTextCursor::KeepAnchor);
        sourceView_->setTextCursor(selection);
        if (sourceVisited_) {
          sourceView_->restoreTopInset(sourceTopInset_);
          sourceView_->verticalScrollBar()->setValue(sourceScroll_);
        } else if (initialOffset >= 0) {
          const quint64 expectedSession = session_;
          // Source margins and wrapping finish after the stacked widget is shown.
          QTimer::singleShot(0, this, [this, initialOffset, expectedSession] {
            if (session_ == expectedSession && !documentMode_ && !compositionActive())
              sourceView_->revealOffset(initialOffset);
          });
        } else {
          sourceView_->verticalScrollBar()->setValue(qRound(ratio * sourceView_->verticalScrollBar()->maximum()));
        }
        sourceVisited_ = true;
        sourceView_->setFocus();
        finishSwitch(true);
      };
      if (sourceVisited_) {
        applySourceSwitch(-1);
        return;
      }
      if (hasPrecomputed) {
        applySourceSwitch(sourceOffsetForReadingAnchor(anchor, immediatePlan));
        return;
      }
      runAsyncPlan(draftMarkdown_, [this, anchor, applySourceSwitch](QJsonObject parsed) {
        applySourceSwitch(sourceOffsetForReadingAnchor(anchor, parsed.value("plan").toObject()));
        heap_trim::releaseSoon(this);
      });
    } else {
      sourceScroll_ = sourceView_->verticalScrollBar()->value();
      sourceTopInset_ = sourceView_->topInset();
      sourceSelectionStart_ = sourceView_->textCursor().anchor();
      sourceSelectionEnd_ = sourceView_->textCursor().position();
      auto applyDocumentSwitch = [this, finishSwitch] {
        documentMode_ = true;
        stack_->setCurrentWidget(documentView_);
        documentView_->setScrollValue(documentScroll_);
        documentView_->setFocus();
        finishSwitch(false);
      };
      if (draftMarkdown_ == documentViewMarkdown_) {
        applyDocumentSwitch();
        return;
      }
      const QString markdown = draftMarkdown_;
      const auto documentSelection = documentView_->selectionState();
      runAsyncPlan(markdown, [this, markdown, documentSelection, applyDocumentSwitch](QJsonObject result) {
        documentBaselineMarkdown_ = markdown;
        documentViewMarkdown_ = markdown;
        applyDocumentPlan(result, markdown);
        heap_trim::releaseSoon(this);
        documentView_->restoreSelectionState(documentSelection);
        applyDocumentSwitch();
      });
    }
  });
}

void MainWindow::refreshIdentity() {
  const QString status = opening_ ? ui::tr("正在打开文件")
      : busy_ ? ui::tr("正在保存")
      // A failed save outranks export progress: it needs the user.
      : !failure_.isEmpty() ? failure_
      : !exportStatus_.isEmpty() ? exportStatus_
      : dirty_ && autoSavePaused() ? ui::tr("文件已被删除或移动，自动保存已暂停")
      : savedFeedback_ ? ui::tr("已保存")
      : documentPath_.isEmpty() ? ui::tr("未打开文件")
      : dirty_ ? ui::tr("有未保存更改") : ui::tr("Markdown 文档");
  // The export's reasons go with its status, and only while it shows.
  const bool exportShown = !opening_ && !busy_ && failure_.isEmpty() && !exportStatus_.isEmpty();
  toolbar_->setDocumentName(documentName_, status, dirty_, exportShown ? exportStatusTip_ : QString());
  refreshBacklinkCount();
  toolbar_->setDocumentAvailable(!documentPath_.isEmpty());
  toolbar_->setBusy(busy_ || isAsyncBusy());
  toolbar_->setSaveEnabled(!documentPath_.isEmpty() && dirty_ && !busy_ && !isAsyncBusy());
  documentView_->setReadOnly(isAsyncBusy());
  sourceView_->setReadOnly(isAsyncBusy());
  setWindowTitle(QStringLiteral("Vellora"));
  if (fileTree_) fileTree_->setCurrentFile(documentPath_, dirty_);
  if (side_) side_->setOutlineAvailable(!documentPath_.isEmpty());
  // The shown tab's title and unsaved dot follow every change to the document.
  refreshTabStrip();
  updateToolbarAutoHide();
  watchDocument();
}

bool MainWindow::save(QString conflictToken) {
  if (documentPath_.isEmpty() || isBusy() || !collectDraft()) return false;
  const QString path = documentPath_;
  const quint64 expectedSession = session_;
  const auto current = [this, path, expectedSession] {
    return session_ == expectedSession && documentPath_ == path;
  };
  const auto attempt = [this, path, current](bool reload, const QString& token) -> QJsonObject {
    if (!current() || busy_ || compositionActive()) return {};
    if (!reload && !collectDraft(false))
      return QJsonObject{{"ok", false}, {"message", failure_}};
    const QString content = draftMarkdown_;
    QJsonObject result;
    {
      QScopedValueRollback<bool> busy(busy_, true);
      QScopedValueRollback<bool> opening(opening_, reload);
      refreshIdentity(); toolbar_->repaint();
#ifdef VELLORA_CONFLICT_TEST_HOOKS
      if (reload && conflictReloadHook) result = conflictReloadHook(path);
      else if (!reload && conflictSaveHook) result = conflictSaveHook(path, content, token);
      else
#endif
      result = reload ? bridge::openDocument(path) : bridge::saveDocument(path, content, token);
    }
    if (!current()) return {};
    if (result.value("ok").toBool()) {
      if (reload) {
        // The caller only reads ok/code/message: hand the plan to the view alone.
        QJsonObject payload = result;
        result.remove(QStringLiteral("plan"));
        applyDocument(std::move(payload));
        heap_trim::releaseSoon(this);
        // The draft's links are gone: the index reads the file as it is.
        wikiIndexFor(path)->updateFile(path);
      } else {
        savedMarkdown_ = content;
        savedFeedback_ = true;
        wikiIndexFor(path)->updateFile(path);
        pruneFreshFiles(documentPath_);
        // Preserve both view histories and their original segment baselines.
        collectDraft(false);
        failure_.clear();
        // A text size chosen while there were unsaved edits applies now.
        if (textSizeStale_) QTimer::singleShot(0, this, [this] { if (!dirty_) applyTextSize(); });
      }
    } else if (result.value("code").toString() == QStringLiteral("FILE_CHANGED")) {
      failure_.clear();
      savedFeedback_ = false;
    } else {
      failure_ = result.value("message").toString();
      savedFeedback_ = false;
    }
    refreshIdentity();
    return result;
  };
  const QJsonObject result = attempt(false, conflictToken);
  if (!current()) return false;
  if (result.value("ok").toBool()) return !dirty_;
  if (result.value("code").toString() == QStringLiteral("FILE_CHANGED") &&
      !result.value("conflictToken").toString().isEmpty()) {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    const int answer = ModalDialog::resolveConflict(this, result, attempt, current);
    // Kept editing: the file is still changed on disk, and the watcher's
    // "changed elsewhere" follows a few hundred milliseconds later. The
    // dimming holds for it instead of clearing and coming back.
    if (answer == 1 && current() && externalChangePromptPending()) {
      ModalDialog::holdDimmingForNext(this);
      if (!externalChangeTimer_.isActive()) externalChangeTimer_.start();
    }
    refreshIdentity();
    // Reload never authorizes an enclosing save-and-close operation.
    return answer == 2 && current() && !dirty_;
  }
  // Deleted or moved by another program: recreate it, or save it elsewhere.
  // A tab whose file was deleted while it waited in the background has no
  // session in the core any more (NO_DOCUMENT): its draft is recovered the same way.
  const QString code = result.value("code").toString();
  if (code == QStringLiteral("NOT_FOUND") || (code == QStringLiteral("NO_DOCUMENT") && documentMissing()))
    return recoverMissingDocument();
  showError(failure_);
  return false;
}

bool MainWindow::documentMissing() const {
  return !documentPath_.isEmpty() && !QFileInfo::exists(documentPath_);
}

QString MainWindow::missingDocumentMessage() const {
  return ui::tr("“%1”已被删除或移动，当前更改还没有保存。").arg(documentName_);
}

bool MainWindow::recoverMissingDocument() {
  if (documentPath_.isEmpty()) return false;
  const QString path = documentPath_;
  const quint64 expectedSession = session_;
  const int answer = ask(ui::tr("文件已不存在"),
      ui::tr("“%1”已被删除或移动，更改还没有保存。\n\n可以在原位置重新创建这个文件，或者另存为其他文件。")
          .arg(documentName_),
      ui::tr("在原位置重新创建"), ui::tr("继续编辑"), false, ui::tr("另存为…"));
  if (session_ != expectedSession || documentPath_ != path) return false;
  if (answer == 2) {
    // Back meanwhile (restored, a branch switched back): an ordinary save keeps
    // the baseline the core holds, so a different file is a conflict rather
    // than overwritten by the draft.
    if (QFileInfo::exists(path)) return save();
    return saveTo(path);
  }
  if (answer == 3) return saveAs();
  return false;
}

bool MainWindow::saveAs() {
  if (documentPath_.isEmpty() || isBusy()) return false;
  const QString path = documentPath_;
  const quint64 expectedSession = session_;
  QString target;
#ifdef VELLORA_CONFLICT_TEST_HOOKS
  if (saveAsPathHook) target = saveAsPathHook();
  else
#endif
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    QFileDialog dialog(this, ui::tr("另存为"), path, ui::tr("Markdown 文件 (*.md *.markdown)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    // "notes" becomes notes.md, and the overwrite question is about that file.
    dialog.setDefaultSuffix(QStringLiteral("md"));
    widenFileDialog(dialog);
    if (dialog.exec() == QDialog::Accepted) target = dialog.selectedFiles().value(0);
  }
  restoreFocusAfterDialog();
  if (target.isEmpty() || session_ != expectedSession || documentPath_ != path) return false;
  return saveTo(QFileInfo(target).absoluteFilePath());
}

bool MainWindow::saveTo(const QString& target) {
  if (documentPath_.isEmpty() || target.isEmpty() || isBusy() || !collectDraft())
    return false;
  const auto fail = [this](const QString& message) {
    failure_ = message;
    savedFeedback_ = false;
    refreshIdentity();
    showError(message);
    return false;
  };
  QString path = target;
  // Open in another tab: never two tabs on one file.
  if (!releaseOtherTab(path)) return false;
  if (!QFileInfo::exists(path)) {
    // Created empty and only if still absent, through the core as the file
    // panel does; the draft is written by the ordinary save below.
    const QFileInfo info(path);
    const QJsonObject created = bridge::createMarkdown(info.absolutePath(), info.fileName());
    if (!created.value("ok").toBool()) return fail(created.value("message").toString());
    path = created.value("path").toString();
  }
  // Moves the core's session to the target with its current content as the
  // save baseline, so a change made to it meanwhile is still a conflict.
  QJsonObject opened = bridge::openDocument(path);
  opened.remove(QStringLiteral("plan"));
  if (!opened.value("ok").toBool()) return fail(opened.value("message").toString());
  const QJsonObject document = opened.value("document").toObject();
  // Only the identity changes: the draft, undo history and scroll stay.
  documentPath_ = document.value("path").toString(path);
  documentName_ = document.value("name").toString(QFileInfo(path).fileName());
  savedMarkdown_ = document.value("content").toString();
  declinedDiskContent_.clear();
  failure_.clear();
  documentView_->setDocumentPath(documentPath_);
  collectDraft(false);
  refreshIdentity();
  rememberLastFile();
  const bool saved = save();
  // Saved outside the open folder, the index never hears of it: count again.
  refreshBacklinks();
  return saved;
}

void MainWindow::showOpenError(const QString& message) {
  wikiReveal_ = WikiReveal();
  pendingTreeRename_.clear();
  pendingTreeRenameReal_.clear();
  discardFreshFiles(true);
  failure_ = message;
  savedFeedback_ = false;
  refreshIdentity();
  if (documentPath_.isEmpty()) {
    documentView_->setErrorState(message);
    stack_->setCurrentWidget(documentView_);
  } else showError(message);
}

void MainWindow::showError(const QString& message) {
  if (message.isEmpty()) return;
  ask(QStringLiteral("Vellora"), message, ui::tr("知道了"), QString());
}

// Qt's own file dialog (Linux without a platform dialog) opens narrow enough
// to cut its Name / Size / Type / Date columns; a native dialog ignores this.
void MainWindow::widenFileDialog(QFileDialog& dialog) {
#ifdef Q_OS_LINUX
  dialog.resize(dialog.size().expandedTo(QSize(760, 480)));
#else
  Q_UNUSED(dialog);
#endif
}

// ---------------------------------------------------------------- Export

void MainWindow::showExportMenu() {
  if (documentPath_.isEmpty() || modalOpen_) return;
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("exportMenu"));
  styleMenu(&menu);
  QAction* html = menu.addAction(ui::tr("导出为 HTML…"));
  QAction* pdf = menu.addAction(ui::tr("导出为 PDF…"));
  QAction* png = menu.addAction(ui::tr("导出为 PNG…"));
  // Under the top bar's right-hand buttons, where Save is.
  const QPoint at = toolbar_->mapToGlobal(QPoint(qMax(0, toolbar_->width() - 192), toolbar_->height() - 4));
  QAction* chosen = nullptr;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    chosen = menu.exec(at);
  }
  if (chosen == html) exportDocument(0);
  else if (chosen == pdf) exportDocument(1);
  else if (chosen == png) exportDocument(2);
  else restoreFocusAfterDialog();
}

void MainWindow::exportDocument(int format) {
  if (documentPath_.isEmpty() || modalOpen_) return;
  if (exportJob_) {
    showError(ui::tr("正在导出，请等当前导出完成。"));
    return;
  }
  afterComposition([this, format] {
    if (documentPath_.isEmpty() || isBusy() || exportJob_ || !collectDraft()) return;
    const auto kind = format == 1 ? exporting::Format::Pdf
        : format == 2             ? exporting::Format::Png
                                  : exporting::Format::Html;
    const QString title = kind == exporting::Format::Pdf ? ui::tr("导出为 PDF")
        : kind == exporting::Format::Png                 ? ui::tr("导出为 PNG")
                                                         : ui::tr("导出为 HTML");
    const QString filter = kind == exporting::Format::Pdf ? ui::tr("PDF 文件 (*.pdf)")
        : kind == exporting::Format::Png                  ? ui::tr("PNG 图片 (*.png)")
                                                          : ui::tr("HTML 文件 (*.html *.htm)");
    const QString suffix = kind == exporting::Format::Pdf ? QStringLiteral("pdf")
        : kind == exporting::Format::Png                  ? QStringLiteral("png")
                                                          : QStringLiteral("html");
    const QString path = documentPath_;
    const quint64 expectedSession = session_;
    QString target;
    {
      QScopedValueRollback<bool> modal(modalOpen_, true);
      QFileDialog dialog(this, title, exporting::defaultTarget(path, kind), filter);
      dialog.setAcceptMode(QFileDialog::AcceptSave);
      dialog.setFileMode(QFileDialog::AnyFile);
      dialog.setDefaultSuffix(suffix);
      // Whether to replace an existing file is asked below, after the target
      // passed the export's own checks: a wrong extension or the open
      // document is refused without first asking to replace it.
      dialog.setOption(QFileDialog::DontConfirmOverwrite, true);
      widenFileDialog(dialog);
      if (dialog.exec() == QDialog::Accepted) target = dialog.selectedFiles().value(0);
    }
    restoreFocusAfterDialog();
    if (target.isEmpty() || session_ != expectedSession || documentPath_ != path) return;
    target = QFileInfo(target).absoluteFilePath();
    if (const QString refusal = exporting::targetRefusalFor(kind, path, target); !refusal.isEmpty()) {
      showError(refusal);
      return;
    }
    if (QFileInfo::exists(target) &&
        ask(title, ui::tr("“%1”已存在。要替换它吗？").arg(QFileInfo(target).fileName()), ui::tr("替换"),
            ui::tr("取消")) != 2)
      return;
    if (session_ != expectedSession || documentPath_ != path) return;
    exportTo(format, target);
  });
}

exporting::Job* MainWindow::exportJob() const { return exportJob_; }

exporting::Job* MainWindow::exportTo(int format, const QString& target) {
  if (documentPath_.isEmpty() || target.isEmpty() || exportJob_ || !collectDraft()) return nullptr;
  const auto kind = format == 1 ? exporting::Format::Pdf
      : format == 2             ? exporting::Format::Png
                                : exporting::Format::Html;
  exporting::Options options;
  options.paper = preferences_.exportPaper == app_settings::ExportPaper::Letter ? exporting::Paper::Letter
                                                                                 : exporting::Paper::A4;
  options.marginMillimeters = app_settings::exportMarginMillimeters(preferences_.exportMargin);
  options.embedImages = preferences_.exportEmbedImages;
  options.printLight = preferences_.exportPrintLight;
  options.pngScale = app_settings::pngScaleFactor(preferences_.pngScale);
  auto* job = new exporting::Job(kind, draftMarkdown_, documentPath_, target, options, this);
  exportJob_ = job;
  const auto progress = [this, kind](int percent) {
    const QString label = kind == exporting::Format::Pdf ? ui::tr("正在导出 PDF… %1%")
        : kind == exporting::Format::Png                 ? ui::tr("正在导出 PNG… %1%")
                                                         : ui::tr("正在导出 HTML… %1%");
    exportStatus_ = label.arg(percent);
    exportStatusTip_.clear();
    refreshIdentity();
  };
  connect(job, &exporting::Job::progressChanged, this, progress);
  connect(job, &exporting::Job::finished, this, [this, job](bool ok, const QString& error) {
    job->deleteLater();
    if (exportJob_ == job) exportJob_ = nullptr;
    const quint64 notice = ++exportNotice_;
    const int skipped = ok ? job->skippedImages() : 0;
    const QString exported = QFileInfo(job->target()).fileName();
    // The status line holds a short summary; the reasons are its tooltip, so
    // they stay readable when the line is elided.
    exportStatus_ = !ok ? QString()
        : skipped > 0 ? ui::tr("已导出到 %1（%n 张图片未导出）", skipped).arg(exported)
                      : ui::tr("已导出到 %1").arg(exported);
    exportStatusTip_ = ok && skipped > 0
        ? ui::tr("有 %n 张图片未导出：只有文档所在文件夹内能找到的本地图片和安全的网络图片会写入导出文件；"
                 "../ 等文档目录之外的路径、绝对路径、不安全的来源和找不到的文件都会被跳过。",
                 skipped)
        : QString();
    refreshIdentity();
    if (!ok) {
      if (modalOpen_) {
        pendingErrors_ << error;
        runTreeWork(true);
      } else {
        showError(error);
      }
      return;
    }
    runTreeWork(true);
    // A warning stays up longer than the plain confirmation.
    QTimer::singleShot(skipped > 0 ? 12000 : 4000, this, [this, notice] {
      if (notice != exportNotice_ || exportJob_) return;
      exportStatus_.clear();
      refreshIdentity();
    });
  });
  progress(0);
  job->start();
  return job;
}

void MainWindow::openLink(const QString& href) {
  if (isAsyncBusy()) return;
  const quint64 initialRequest = openRequestId_;
  afterComposition([this, href, initialRequest] {
    if (documentPath_.isEmpty() || href.isEmpty()) return;
    if (href.startsWith(kWikiLinkScheme)) {
      openWikiLink(href.mid(kWikiLinkScheme.size()));
      return;
    }
    if (href.startsWith('#')) {
      collectDraft(false);
      refreshOutlineForDraft(true);
      const QString target = QUrl::fromPercentEncoding(href.mid(1).toUtf8());
      for (int i=0;i<headings_.size();++i) {
        if (headings_[i].toObject().value("id").toString() == target) {
          syncHeadingTopInset();
          documentView_->revealHeading(i);
          return;
        }
      }
      return;
    }
    const QJsonObject inspected = bridge::inspectLink(documentPath_, href);
    if (!inspected.value("ok").toBool()) { showError(inspected.value("message").toString()); return; }
    if (inspected.value("action").toString() == QStringLiteral("external")) {
      const QString url = inspected.value("url").toString();
      if (ask(ui::tr("安全提示"), ui::tr("您即将访问外部链接，确认离开此应用程序吗？\n\n%1").arg(url),
              ui::tr("继续访问"), ui::tr("取消")) != 2) return;
      // The link checker above only lets http and https through. The system
      // opens it the same way as the links in Settings, and when it cannot,
      // offers to copy the link.
      const QUrl target(url, QUrl::StrictMode);
      if (!target.isValid() || (target.scheme() != QStringLiteral("http") && target.scheme() != QStringLiteral("https"))) {
        showError(ui::tr("链接无效。"));
        return;
      }
      openUrlOrExplain(this, target);
    } else {
      if (initialRequest != openRequestId_) return;
      const QString originDocument = documentPath_;
      if (opensInNewTab()) {
        // The link is followed from this document, into a new tab.
        const QString target = inspected.value("document").toObject().value("path").toString();
        const int existing = tabIndexOf(target);
        if (existing >= 0) { activateTab(existing); return; }
        if (!tabSwitchAllowed()) return;
        closeSettings();
        ++openRequestId_;
        // Through the core's link open, from the document now parked in its
        // tab: the link is checked again as it is opened, so a folder swapped
        // for a link meanwhile never leads outside.
        newTabPending_ = true;
        startOpen([originDocument, href] { return bridge::openLink(originDocument, href); }, openSourceByDefault());
        return;
      }
      const quint64 expectedSession = session_;
      const quint64 request = ++openRequestId_;
      const bool discard = confirmSwitch();
      if (request != openRequestId_ || session_ != expectedSession || documentPath_ != originDocument) return;
      if (!discard) {
        refreshIdentity();
        notifyIfAsyncIdle();
        return;
      }
      const int existing = tabIndexOf(inspected.value("document").toObject().value("path").toString());
      if (existing >= 0 && existing != activeTab_) { activateTab(existing); return; }
      noteHistory(inspected.value("document").toObject().value("path").toString());
      startOpen([originDocument, href] { return bridge::openLink(originDocument, href); }, openSourceByDefault());
    }
  });
}


void MainWindow::openSearchPanel(bool replaceMode) {
  if (documentPath_.isEmpty() || modalOpen_ || busy_ || compositionActive()) return;
  QWidget* editor = documentMode_ ? static_cast<QWidget*>(documentView_) : sourceView_;
  QWidget* focused = QApplication::focusWidget();
  QString selection;
  if (focused == editor || (focused && editor->isAncestorOf(focused)))
    selection = documentMode_ ? documentView_->selectedText() : sourceView_->selectedText();
  if (selection.trimmed().isEmpty() || selection.contains(QRegularExpression(QStringLiteral("[\r\n\u2028\u2029]")))) selection.clear();
  toolbar_->setSearchChecked(true);
  search_->openWith(replaceMode,replaceMode ? QString() : selection);
  refreshSearch(true);
  positionSearchPanel();
  updateToolbarAutoHide();
}

void MainWindow::refreshSearch(bool resetIndex) {
  if (refreshingSearch_ || !search_->isVisible()) return;
  QScopedValueRollback<bool> refreshing(refreshingSearch_,true);
  const QString query=search_->query().trimmed();
  const bool queryChanged=query!=searchQuery_;
  searchQuery_=query;
  if(documentMode_) {
    const int previous=documentView_->searchActiveIndex();
    documentView_->setSearchQuery(query,true);
    if(!resetIndex && !queryChanged && previous>=0) documentView_->focusSearchResult(previous);
    search_->setCounter(documentView_->searchActiveIndex()+1,documentView_->searchMatchCount());
  } else {
    sourceMatches_.clear();
    if(!query.isEmpty()) {
      QTextCursor cursor(sourceView_->document());
      while(true) { cursor=sourceView_->document()->find(query,cursor); if(cursor.isNull())break;sourceMatches_.append(cursor); }
    }
    if(resetIndex||queryChanged)sourceSearchIndex_=sourceMatches_.isEmpty()?-1:0;
    if(sourceSearchIndex_>=sourceMatches_.size())sourceSearchIndex_=sourceMatches_.isEmpty()?-1:0;
    QList<QTextEdit::ExtraSelection> selections;
    for(int i=0;i<sourceMatches_.size();++i) {
      if (i >= 1000 && i != sourceSearchIndex_) continue;
      QTextEdit::ExtraSelection selected;selected.cursor=sourceMatches_[i];
      selected.format.setBackground(i==sourceSearchIndex_?theme::searchCurrentBg():theme::hit());
      selected.format.setForeground(i==sourceSearchIndex_?theme::searchCurrentText():theme::text());
      selections.append(selected);
    }
    sourceView_->setExtraSelections(selections);
    search_->setCounter(sourceSearchIndex_+1,sourceMatches_.size());
    if((resetIndex||queryChanged)&&sourceSearchIndex_>=0) {sourceView_->setTextCursor(sourceMatches_[sourceSearchIndex_]);sourceView_->ensureCursorVisible();}
  }
  positionSearchPanel();
}

void MainWindow::showSourceMatch(int index) {
  if(sourceMatches_.isEmpty())return;
  sourceSearchIndex_=(index%sourceMatches_.size()+sourceMatches_.size())%sourceMatches_.size();
  sourceView_->setTextCursor(sourceMatches_[sourceSearchIndex_]);
  sourceView_->ensureCursorVisible();
  refreshSearch(false);
}

void MainWindow::replaceCurrent() {
  if (isBusy() || search_->query().trimmed().isEmpty()) return;
  int changed = 0;
  if (documentMode_) {
    changed = documentView_->replaceCurrent(search_->replacement()) ? 1 : 0;
  } else {
    refreshSearch(false);
    if (sourceSearchIndex_ < 0 || sourceSearchIndex_ >= sourceMatches_.size()) return;
    QTextCursor cursor = sourceMatches_[sourceSearchIndex_];
    const int start = cursor.selectionStart();
    const int oldLength = cursor.selectionEnd() - start;
    const int nextOriginal = sourceSearchIndex_ + 1 < sourceMatches_.size()
        ? sourceMatches_[sourceSearchIndex_ + 1].selectionStart() : -1;
    int delta = 0;
    if (cursor.selectedText() != search_->replacement()) {
      cursor.beginEditBlock();
      cursor.insertText(search_->replacement());
      cursor.endEditBlock();
      delta = cursor.position() - start - oldLength;
      sourceView_->setTextCursor(cursor);
      changed = 1;
    }
    refreshSearch(false);
    sourceSearchIndex_ = -1;
    if (nextOriginal >= 0) {
      for (int i = 0; i < sourceMatches_.size(); ++i) {
        if (sourceMatches_[i].selectionStart() == nextOriginal + delta) {
          sourceSearchIndex_ = i;
          break;
        }
      }
    }
    if (sourceSearchIndex_ >= 0) showSourceMatch(sourceSearchIndex_);
  }
  collectDraft(false);
  refreshSearch(false);
  search_->setFeedback(changed ? ui::tr("已替换 %n 处", changed) : ui::tr("内容未变化"));
}

void MainWindow::replaceAll() {
  if (isBusy() || search_->query().trimmed().isEmpty() || !collectDraft()) return;
  refreshSearch(false);
  const QString replacement = search_->replacement();
  int count = 0;
  if (documentMode_) count = documentView_->replacementChangeCount(replacement);
  else for (const QTextCursor& match : sourceMatches_) if (match.selectedText() != replacement) ++count;
  if (count == 0) { search_->setFeedback(ui::tr("内容未变化")); return; }
  const quint64 expectedSession = session_;
  const QString expectedContent = draftMarkdown_;
  const QString query = search_->query();
  const bool expectedMode = documentMode_;
  if (ask(ui::tr("全部替换"), ui::tr("将替换当前文档的 %n 处内容。", count),
          ui::tr("全部替换"), ui::tr("取消")) != 2) return;
  if (session_ != expectedSession || documentMode_ != expectedMode || query != search_->query() ||
      replacement != search_->replacement() || !collectDraft() || draftMarkdown_ != expectedContent) return;
  if (documentMode_) count = documentView_->replaceAll(replacement);
  else {
    QTextCursor group(sourceView_->document());
    group.beginEditBlock();
    for (int i = sourceMatches_.size() - 1; i >= 0; --i) {
      QTextCursor cursor = sourceMatches_[i];
      if (cursor.selectedText() != replacement) cursor.insertText(replacement);
    }
    group.endEditBlock();
  }
  collectDraft(false);
  refreshSearch(true);
  search_->setFeedback(count ? ui::tr("已替换 %n 处", count) : ui::tr("内容未变化"));
}
void MainWindow::closeSearch() {
  search_->closePanel();toolbar_->setSearchChecked(false);
  documentView_->setSearchQuery(QString(),false);
  sourceView_->setExtraSelections({});
  if (!applying_) focusActiveView();
  updateToolbarAutoHide();
}


void MainWindow::restoreWorkspace() {
  settingsEnabled_ = true;
  // Nothing is written back while it is read: the folders coming back would
  // otherwise save the sidebar's defaults over the saved visibility and tab.
  QScopedValueRollback<bool> restoring(restoringWorkspace_, true);
  const auto settings = app_settings::open();
  // Without the window size the sidebar would never be wide enough to dock.
  if (restoreGeometry(settings->value(QStringLiteral("window/geometry")).toByteArray()) && hasRealScreens() &&
      !isMaximized() && !isFullScreen()) {
    // A monitor unplugged or rearranged since: bring the title bar back on screen.
    const QRect visible = window_placement::keepVisible(geometry(), availableGeometries(), QCursor::pos());
    if (visible != geometry()) setGeometry(visible);
  }
  QStringList folders;
  const int count = settings->beginReadArray(QStringLiteral("sidebar/folders"));
  for (int i = 0; i < count; ++i) {
    settings->setArrayIndex(i);
    folders << app_settings::loadFolder(*settings, QStringLiteral("path"));
  }
  settings->endArray();
  // Earlier versions saved one sidebar folder.
  if (count == 0) folders << app_settings::loadFolder(*settings, QStringLiteral("sidebar/root"));
  folders.removeIf([](const QString& folder) { return folder.isEmpty() || !QFileInfo(folder).isDir(); });
  if (!folders.isEmpty()) fileTree_->setRoots(folders);
  const QString tab = settings->value(QStringLiteral("sidebar/tab")).toString();
  side_->setCurrentTab(tab == QStringLiteral("outline") ? SidePanel::Outline : SidePanel::Files);
  sidePreferred_ = settings->value(QStringLiteral("sidebar/visible"), false).toBool();
  lastFile_ = app_settings::loadLastFile(*settings);
  lastViewSource_ = app_settings::loadLastViewSource(*settings);
  applyPreferences(app_settings::loadPreferences(*settings));
  lastUpdateCheck_ = app_settings::loadLastUpdateCheck(*settings, QCoreApplication::applicationVersion());
  if (lastUpdateCheck_.isValid()) latestRelease_.status = update_check::Result::Status::UpToDate;
  // Off by default: no network access at startup unless the user turned it on.
  if (preferences_.checkUpdatesAtStartup) {
    QTimer::singleShot(3000, this, [this] { checkForUpdates(true); });
  }
  layoutSidebar();
  // Decided in showEvent(), once a maximised window has its real width. A
  // remembered sidebar opens only where it docks, never over the document.
  restoreSidebarPending_ = sidePreferred_;
}

bool MainWindow::openLastFile() {
  if (!preferences_.restoreLastFile || !documentPath_.isEmpty()) return false;
  const QFileInfo info(lastFile_);
  const bool lastAvailable = !lastFile_.isEmpty() && info.isFile() && WikiIndex::isMarkdownPath(lastFile_);
  // The tabs open one at a time, in their order; the one shown last is shown
  // again. Its file gone, the others still come back.
  const auto settings = app_settings::open();
  restoreTabs_ = app_settings::loadOpenTabs(*settings);
  restoreTabsActive_ = lastAvailable ? info.absoluteFilePath() : QString();
  restorePinned_.clear();
  for (const app_settings::OpenTab& tab : std::as_const(restoreTabs_))
    if (tab.pinned) restorePinned_ << tab.path;
  if (restoreTabs_.isEmpty()) {
    if (!lastAvailable) return false;
    openPath(info.absoluteFilePath());
    return true;
  }
  const app_settings::OpenTab first = restoreTabs_.takeFirst();
  restoringTabs_ = true;
  restoreRetries_ = 0;
  connect(this, &MainWindow::asyncIdle, this, &MainWindow::restoreNextTab, Qt::QueuedConnection);
  openPath(first.path);
  // A single tab: nothing else opens, so finish (pins included) once it has.
  if (!isAsyncBusy()) QTimer::singleShot(0, this, &MainWindow::restoreNextTab);
  return true;
}

void MainWindow::rememberLastFile() {
  // Kept only while the choice is on; turning it off removes it (app_settings).
  if (!settingsEnabled_ || !preferences_.restoreLastFile) return;
  lastFile_ = documentPath_;
  const auto settings = app_settings::open();
  app_settings::saveLastFile(*settings, documentPath_);
  if (restoringTabs_) return;
  QVector<app_settings::OpenTab> open;
  for (int i = 0; i < int(tabs_.size()); ++i)
    if (!tabPath(i).isEmpty()) open << app_settings::OpenTab{tabPath(i), tabs_[i]->pinned};
  app_settings::saveOpenTabs(*settings, open);
}

void MainWindow::applyTextSize() {
  if (!textSizeStale_) return;
  // Nothing open: the next document is laid out at the new size anyway.
  if (documentPath_.isEmpty()) { textSizeStale_ = false; return; }
  // Unsaved edits in the reading view live in its blocks; laying it out again
  // would drop them, so wait for the next save or open.
  if (compositionActive() || busy_ || planning_ || (documentMode_ && dirty_)) return;
  const QString markdown = documentViewMarkdown_;
  QJsonObject result = bridge::planFor(markdown);
  if (!result.value("ok").toBool()) return;
  textSizeStale_ = false;
  const bool atTop = documentView_->scrollValue() <= 0;
  const QJsonObject anchor = documentView_->readingAnchor();
  const auto selection = documentView_->selectionState();
  {
    QScopedValueRollback<bool> applying(applying_, true);
    documentBaselineMarkdown_ = markdown;
    applyDocumentPlan(result, markdown);
    documentView_->restoreSelectionState(selection);
    if (atTop) documentView_->setScrollValue(0);
    else if (!anchor.isEmpty()) documentView_->restoreReadingAnchor(anchor);
  }
  heap_trim::releaseSoon(this);
  lastDocumentScroll_ = documentView_->verticalScrollBar()->value();
  if (!documentMode_) documentScroll_ = documentView_->scrollValue();
  if (search_->isVisible()) refreshSearch(true);
}

void MainWindow::saveWorkspace() {
  if (!settingsEnabled_ || restoringWorkspace_) return;
  const auto settings = app_settings::open();
  settings->setValue(QStringLiteral("window/geometry"), saveGeometry());
  const QStringList folders = fileTree_->rememberedRoots();
  app_settings::saveFolder(*settings, QStringLiteral("sidebar/root"), folders.value(0));
  settings->remove(QStringLiteral("sidebar/folders"));
  settings->beginWriteArray(QStringLiteral("sidebar/folders"), int(folders.size()));
  for (int i = 0; i < folders.size(); ++i) {
    settings->setArrayIndex(i);
    app_settings::saveFolder(*settings, QStringLiteral("path"), folders.at(i));
  }
  settings->endArray();
  settings->setValue(QStringLiteral("sidebar/visible"), sidePreferred_);
  const SidePanel::Tab tab = side_->preferredTab();
  settings->setValue(QStringLiteral("sidebar/tab"), tab == SidePanel::Outline ? QStringLiteral("outline") : QStringLiteral("files"));
}

void MainWindow::positionSearchPanel() {
  if(!search_->isVisible())return;
  search_->setMaximumWidth(qMax(200,content_->width()-32));
  search_->move(qMax(8,content_->width()-search_->width()-16),8);search_->raise();
  avoidSearchPanel();
}

void MainWindow::avoidSearchPanel() {
  if (!search_->isVisible()) return;
  auto* viewport = documentMode_ ? documentView_->viewport() : sourceView_->viewport();
  const QRect panel(viewport->mapFromGlobal(search_->mapToGlobal(QPoint())), search_->size());
  const auto matches = documentMode_ ? documentView_->activeSearchMatchRects()
                                     : sourceView_->activeSearchMatchRects();
  bool overlaps = false;
  qreal top = std::numeric_limits<qreal>::max();
  for (const auto& rect : matches) {
    overlaps = overlaps || rect.intersects(panel);
    top = qMin(top, rect.top());
  }
  if (!overlaps) return;
  const int pixels = qCeil(panel.bottom() + 9 - top);
  if (documentMode_)
    documentView_->verticalScrollBar()->setValue(documentView_->scrollValue() - pixels);
  else sourceView_->scrollSearchMatchDown(pixels);
}

bool MainWindow::eventFilter(QObject* watched,QEvent* event) {
  QWidget* widget=qobject_cast<QWidget*>(watched);
  if ((widget == search_ && (event->type() == QEvent::Show || event->type() == QEvent::Resize)) ||
      ((widget == documentView_->viewport() || widget == sourceView_->viewport()) && event->type() == QEvent::Resize)) {
    QTimer::singleShot(0, this, [this] { avoidSearchPanel(); });
  }
  if ((widget == body_ || widget == content_) && event->type() == QEvent::Resize) {
    QTimer::singleShot(0, this, [this] {
      layoutSidebar();
      positionSearchPanel();
      if (updateNotice_) updateNotice_->place();
    });
  }
  // The document column too: the floating tab strip spans it.
  if (widget && event->type() == QEvent::Resize &&
      (widget == centralWidget() || (tabStrip_ && widget == tabStrip_->parentWidget())))
    placeFloatingToolbar();
  if (preferences_.autoHideToolbar && widget && widget->window() == this) {
    switch (event->type()) {
      case QEvent::Enter:
      case QEvent::FocusIn:
        // The pointer reached the top edge, or Tab reached the bar.
        if (widget == toolbarHotZone_ || widget == toolbar_ || toolbar_->isAncestorOf(widget)) revealToolbar();
        break;
      case QEvent::Leave:
      case QEvent::MouseMove:
        if (toolbarHidden_ && pointerAtTop()) revealToolbar();
        break;
      case QEvent::KeyPress:
        if (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Alt) revealToolbar();
        break;
      default:
        break;
    }
  }
  if(widget && widget->window()==this && event->type()==QEvent::KeyPress) {
    auto* key=static_cast<QKeyEvent*>(event);
    if(modalOpen_)return false;
    // The settings page is recording a new shortcut: every key is for it.
    if(shortcuts::recording())return false;
    // Esc on the settings page: back to its list (narrow), else to the document.
    if(key->key()==Qt::Key_Escape&&key->modifiers()==Qt::NoModifier&&settingsPage_&&
       (widget==settingsPage_||settingsPage_->isAncestorOf(widget))) {
      if(!settingsPage_->goBack())closeSettings();
      return true;
    }
    if(compositionActive()&&(key->key()==Qt::Key_Escape||key->key()==Qt::Key_Return))return false;
    // Window shortcuts (Settings > Shortcuts) win over the focused widget.
    if (matchWindowShortcut(key) != shortcuts::Action::Count) {
      keyPressEvent(key);return true;
    }
    // Esc in the rename field or inline math editor only cancels that edit.
    // A docked sidebar stays. An open link completion list takes Esc itself.
    if(key->key()==Qt::Key_Escape && key->modifiers()==Qt::NoModifier &&
       !search_->isAncestorOf(widget) && !fileTree_->isRenameEditor(widget) &&
       !(documentMode_ && documentView_->mathEditorOpen()) &&
       !(wikiCompleter_ && wikiCompleter_->isOpen()) &&
       (search_->isVisible()||(sideFloating_&&side_->isVisible()))) {
      keyPressEvent(key);return true;
    }
  }
  // A press outside the floating sidebar closes it. Judged by where the press
  // is, not by the widget that sees it: a press nothing inside the sidebar
  // accepts (a folder's name, the gaps) travels on to the sidebar's parents.
  if(widget&&widget->window()==this&&event->type()==QEvent::MouseButtonPress&&sideFloating_&&side_->isVisible()&&!modalOpen_&&
      !side_->isAncestorOf(widget)&&widget!=side_&&!toolbar_->isAncestorOf(widget)&&
      !side_->rect().contains(side_->mapFromGlobal(static_cast<QMouseEvent*>(event)->globalPosition().toPoint()))) {
    setSidebarVisible(false,false);
  }
  return QMainWindow::eventFilter(watched,event);
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
  if(modalOpen_){event->ignore();return;}
  using shortcuts::Action;
  const Action action = matchWindowShortcut(event);
  // Document shortcuts (open, find, mode, sidebar) leave the settings page first;
  // saving works from either.
  if(settingsPage_&&action!=Action::Count&&action!=Action::Settings&&action!=Action::Save)closeSettings();
  // Any other window shortcut closes the backlinks card first.
  if(action!=Action::Count&&action!=Action::Backlinks&&backlinksPopup_->isVisible())backlinksPopup_->dismiss();
  if(event->key()==Qt::Key_Escape&&event->modifiers()==Qt::NoModifier){if(compositionActive())return;if(search_->isVisible())closeSearch();else if(sideFloating_&&side_->isVisible())setSidebarVisible(false,false);else QMainWindow::keyPressEvent(event);return;}
  switch(action) {
    case Action::Open: chooseFile(); return;
    case Action::Save: afterComposition([this]{save();}); return;
    case Action::Find: openSearchPanel(false); return;
    case Action::Settings: openSettings(); return;
    case Action::Replace: openSearchPanel(true); return;
    case Action::RevealFile: showFiles(true); return;
    case Action::Export: showExportMenu(); return;
    case Action::ToggleSidebar: toggleSidebar(); return;
    case Action::ToggleMode: setMode(documentMode_?kModeSource:kModeDocument); return;
    case Action::Backlinks: toggleBacklinks(true); return;
    case Action::NextTab: if (tabs_.size() > 1) activateTab((activeTab_ + 1) % int(tabs_.size())); return;
    case Action::PreviousTab:
      if (tabs_.size() > 1) activateTab((activeTab_ + int(tabs_.size()) - 1) % int(tabs_.size()));
      return;
    case Action::CloseTab: if (!tabs_[activeTab_]->pinned) closeTab(activeTab_); return;
    case Action::ReopenTab: reopenClosedTab(); return;
    case Action::Back: navigateHistory(-1); return;
    case Action::Forward: navigateHistory(1); return;
    default: break;
  }
  QMainWindow::keyPressEvent(event);
}


void MainWindow::closeEvent(QCloseEvent* event) {
  if (settingsPage_) closeSettings();
  if(modalOpen_||busy_||isAsyncBusy()||exportJob_){event->ignore();return;}
  if(compositionActive()) {
    event->ignore();
    if(!deferredClose_){deferredClose_=true;afterComposition([this]{deferredClose_=false;close();});}
    return;
  }
  if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。"), ui::tr("保存并退出"), ui::tr("不保存并退出")) ||
      !confirmCloseAllTabs()) {
    event->ignore();
    return;
  }
  if(installOnClose_) {
    installOnClose_=false;
    const QString error=app_update::install(app_update::currentKind(),downloadedUpdate_);
    if(!error.isEmpty()) {
      downloadedUpdate_.clear(); updateFailure_=error;
      ask(ui::tr("无法完成更新"),error,ui::tr("知道了"),QString());
      event->ignore(); return;
    }
  }
  saveWorkspace();
  discardFreshFiles(false);
  event->accept();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
  bool isDir = false;
  if (!findDropTarget(event->mimeData(), &isDir).isEmpty()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
  bool isDir = false;
  const QString path = findDropTarget(event->mimeData(), &isDir);
  if (path.isEmpty()) return;
  if (isDir) openFolder(path);
  else openPath(path);
  event->acceptProposedAction();
}

void MainWindow::resizeEvent(QResizeEvent* event) {
  QMainWindow::resizeEvent(event);
  layoutSidebar();
  positionSearchPanel();
}

void MainWindow::showEvent(QShowEvent* event) {
  QMainWindow::showEvent(event);
  syncWindowFrameTheme();
  if (restoreSidebarPending_) {
    // Restored geometry, maximised state included, is applied by now.
    QTimer::singleShot(0, this, [this] {
      if (!std::exchange(restoreSidebarPending_, false)) return;
      layoutSidebar();
      if (sidePreferred_ && !sideFloating_) setSidebarVisible(true, false);
    });
  }
}

void MainWindow::applyTheme() {
  setStyleSheet(QStringLiteral("QMainWindow { background: %1; }").arg(theme::bg().name()));
  syncWindowFrameTheme();
  if (!documentMode_ && search_ && search_->isVisible()) {
    refreshSearch(false);
  }
  update();
}

void MainWindow::syncWindowFrameTheme() {
#ifdef Q_OS_WIN
  if (!testAttribute(Qt::WA_WState_Created) ||
      QGuiApplication::platformName() != QStringLiteral("windows")) {
    return;
  }
  const WId id = internalWinId();
  if (!id) return;
  const BOOL dark = theme::isDark() ? TRUE : FALSE;
  constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
  constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
  if (FAILED(motion_detail::setDwmWindowAttribute(id, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
    motion_detail::setDwmWindowAttribute(id, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
  }
#endif
}

