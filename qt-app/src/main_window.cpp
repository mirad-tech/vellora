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
#include <QSet>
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

// Replaces only the part of `editor` that differs from `text`, as one undo
// step, so the caret and the rest of the undo history stay where they were.
void replaceChangedText(QPlainTextEdit* editor, const QString& text) {
  const QString old = editor->toPlainText();
  if (old == text) return;
  int head = 0;
  const int shortest = qMin(old.size(), text.size());
  while (head < shortest && old.at(head) == text.at(head)) ++head;
  int tail = 0;
  while (tail < shortest - head && old.at(old.size() - 1 - tail) == text.at(text.size() - 1 - tail)) ++tail;
  QTextCursor cursor(editor->document());
  cursor.beginEditBlock();
  cursor.setPosition(head);
  cursor.setPosition(old.size() - tail, QTextCursor::KeepAnchor);
  cursor.insertText(text.mid(head, text.size() - tail - head));
  cursor.endEditBlock();
}

// A UTF-8 byte order mark stays in block 0 of SourceView while the core's
// column offsets skip it.
int sourceColumnOffset(const QTextBlock& block) {
  return block.blockNumber() == 0 && block.text().startsWith(QChar(0xFEFF)) ? 1 : 0;
}

// Rewrites only the wiki links that changed between `old` (the editor's text)
// and `rewritten` (the core's rewrite of it), right to left inside one undo
// step, so the caret, the selection and the text between links stay. Returns
// false (changing nothing) when the two texts do not line up link by link.
bool replaceWikiLinks(QPlainTextEdit* editor, const QString& old, const QString& rewritten,
                      const QVector<WikiLinkRef>& links) {
  QTextDocument* document = editor->document();
  struct Span {
    int start;
    int end;
    QString text;
  };
  QVector<QPair<int, int>> spans;
  for (const WikiLinkRef& link : links) {
    const QTextBlock block = document->findBlockByNumber(link.line);
    if (!block.isValid()) return false;
    const int start = block.position() + link.column + sourceColumnOffset(block);
    if (old.mid(start, 2) != QStringLiteral("[[")) return false;
    const int close = old.indexOf(QStringLiteral("]]"), start + 2);
    if (close < 0 || close > block.position() + block.length()) return false;
    spans.append({start, close + 2});
  }
  std::sort(spans.begin(), spans.end());
  QVector<Span> changes;
  QString rebuilt;
  int oldAt = 0;
  int newAt = 0;
  for (const auto& span : spans) {
    if (span.first < oldAt) return false;
    const int between = span.first - oldAt;
    if (rewritten.mid(newAt, between) != old.mid(oldAt, between)) return false;
    newAt += between;
    if (rewritten.mid(newAt, 2) != QStringLiteral("[[")) return false;
    const int close = rewritten.indexOf(QStringLiteral("]]"), newAt + 2);
    if (close < 0) return false;
    const QString before = old.mid(span.first, span.second - span.first);
    const QString after = rewritten.mid(newAt, close + 2 - newAt);
    if (before != after) changes.append({span.first, span.second, after});
    rebuilt += old.mid(oldAt, between) + after;
    oldAt = span.second;
    newAt = close + 2;
  }
  if (rewritten.mid(newAt) != old.mid(oldAt) || rebuilt + old.mid(oldAt) != rewritten) return false;
  if (changes.isEmpty()) return true;
  QTextCursor cursor(document);
  cursor.beginEditBlock();
  for (auto it = changes.crbegin(); it != changes.crend(); ++it) {
    cursor.setPosition(it->start);
    cursor.setPosition(it->end, QTextCursor::KeepAnchor);
    cursor.insertText(it->text);
  }
  cursor.endEditBlock();
  return true;
}

QString normalizedLines(QString text) {
  return text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace('\r', '\n');
}

bool isMarkdownPath(const QString& path) {
  return path.endsWith(QLatin1String(".md"), Qt::CaseInsensitive) ||
         path.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive);
}

QString findDropTarget(const QMimeData* mime, bool* isDir) {
  for (const auto& url : mime->urls()) {
    if (!url.isLocalFile()) continue;
    const QString path = url.toLocalFile();
    if (QFileInfo(path).isDir()) { *isDir = true; return path; }
    if (isMarkdownPath(path)) { *isDir = false; return path; }
  }
  return {};
}

shortcuts::Action matchWindowShortcut(const QKeyEvent* event) {
  using shortcuts::Action;
  return shortcuts::matchAny(event, {Action::Settings, Action::Save, Action::Open, Action::Find, Action::Replace,
                                     Action::RevealFile, Action::ToggleSidebar, Action::ToggleMode,
                                     Action::Export, Action::Backlinks});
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
    pendingOpenTimer_.stop();
    openPath(path, source, offerSave);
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
  // Leaving Vellora for another window saves, when auto-save says so.
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
    if (state != Qt::ApplicationActive && preferences_.autoSave != app_settings::AutoSave::Off) {
      QTimer::singleShot(0, this, &MainWindow::autoSaveNow);
    }
    if (state == Qt::ApplicationActive) externalChangeTimer_.start();
  });
  qApp->installEventFilter(this);
}

void MainWindow::buildUi() {
  auto* central = new QWidget(this);
  auto* outer = new QVBoxLayout(central);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);
  toolbar_ = new Toolbar(central);
  outer->addWidget(toolbar_);
  auto* body = new QWidget(central);
  body_ = body;
  auto* bodyLayout = new QHBoxLayout(body);
  bodyLayout_ = bodyLayout;
  bodyLayout->setContentsMargins(0, 0, 0, 0);
  bodyLayout->setSpacing(0);
  // Files and outline share one sidebar column behind two tabs.
  side_ = new SidePanel(body);
  side_->hide();
  bodyLayout->addWidget(side_);
  fileTree_ = side_->files();
  outline_ = side_->outline();
  content_ = new QWidget(body);
  stack_ = new QStackedLayout(content_);
  stack_->setContentsMargins(0, 0, 0, 0);
  documentView_ = new DocumentView(content_);
  documentView_->setObjectName(QStringLiteral("documentView"));
  documentView_->setEmptyState();
  sourceView_ = new SourceView(content_);
  sourceView_->setObjectName(QStringLiteral("sourceView"));
  stack_->addWidget(documentView_);
  stack_->addWidget(sourceView_);
  bodyLayout->addWidget(content_, 1);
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
  connect(fileTree_, &FileTreePanel::openFolderRequested, this, &MainWindow::chooseFolder);
  connect(fileTree_, &FileTreePanel::fileActivated, this, &MainWindow::openFromTree);
  connect(fileTree_, &FileTreePanel::renameRequested, this, &MainWindow::renameFromTree);
  connect(fileTree_, &FileTreePanel::deleteRequested, this, &MainWindow::deleteFromTree);
  connect(fileTree_, &FileTreePanel::moveRequested, this, &MainWindow::moveFromTree);
  connect(fileTree_, &FileTreePanel::newFileRequested, this, &MainWindow::createFileIn);
  connect(toolbar_, &Toolbar::modeChanged, this, [this](int mode) { closeSettings(); setMode(mode); });
  connect(documentView_, &DocumentView::openRequested, this, &MainWindow::chooseFile);
  connect(documentView_, &DocumentView::linkActivated, this, &MainWindow::openLink);
  connect(documentView_, &DocumentView::exportRequested, this, &MainWindow::exportDocument);
  connect(sourceView_, &QPlainTextEdit::textChanged, this, [this] {
    if (applying_ || documentMode_) return;
    draftMarkdown_ = sourceMarkdown();
    if (!outline_->isVisible() && outlineMarkdown_ != draftMarkdown_) {
      outlineMarkdown_.clear();
      outlineSynced_ = false;
    }
    dirty_ = compositionActive() || draftMarkdown_ != savedMarkdown_;
    noteDocumentEdited();
  });
  connect(documentView_, &DocumentView::contentEdited, this, [this] {
    if (applying_ || !documentMode_) return;
    // Optimistically protect the document immediately, including a close in
    // the same input turn. The debounced serializer then handles undo-to-clean.
    dirty_ = true;
    noteDocumentEdited();
  });
  connect(sourceView_, &SourceView::compositionStateChanged, this, [this](bool composing) {
    if (composing) { dirty_ = true; savedFeedback_ = false; refreshIdentity(); }
    else dirtyTimer_.start();
  });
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
    if (documentMode_) documentView_->revealHeading(index);
    else if (index < sourceHeadingPositions_.size()) {
      QTextCursor cursor(sourceView_->document());
      cursor.setPosition(qBound(0, sourceHeadingPositions_.at(index), sourceView_->document()->characterCount()-1));
      sourceView_->setTextCursor(cursor);
      sourceView_->ensureCursorVisible();
    }
    outline_->setCurrentHeading(index);
    if (sideFloating_) setSidebarVisible(false, false);
  });
  connect(documentView_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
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
  connect(sourceView_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { updateActiveHeading(); });

  // Wiki links: the open folder's index, link state in the reading view,
  // `[[` completion in both views and the backlinks card under the top bar.
  wikiIndex_ = new WikiIndex(this);
  connect(fileTree_, &FileTreePanel::rootPathChanged, this, [this](const QString& root) { wikiIndex_->setRoot(root); });
  wikiChangedTimer_.setSingleShot(true);
  wikiChangedTimer_.setInterval(120);
  connect(&wikiChangedTimer_, &QTimer::timeout, this, [this] {
    documentView_->refreshWikiLinks();
    refreshBacklinks();
  });
  connect(wikiIndex_, &WikiIndex::changed, this, [this] { wikiChangedTimer_.start(); });
  documentView_->setWikiLinkResolver([this](const QString& label) {
    const QString note = WikiIndex::splitLabel(label).first;
    if (note.isEmpty() || documentPath_.isEmpty() || !wikiIndex_->ready()) return true;
    return !wikiIndex_->resolve(note, documentPath_).isEmpty();
  });
  wikiCompleter_ = new WikiCompleter(wikiIndex_, [this] { return documentPath_; }, this);
  wikiCompleter_->attach(documentView_);
  wikiCompleter_->attach(sourceView_);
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
  connect(toolbar_, &Toolbar::backlinksRequested, this, [this] { closeSettings(); toggleBacklinks(); });
  // Changes other programs make to the folder: looked for when Vellora comes
  // back to the front, and every 15 seconds while it is there.
  wikiRefreshTimer_.setInterval(15000);
  connect(&wikiRefreshTimer_, &QTimer::timeout, this, [this] {
    if (settingsEnabled_ && isActiveWindow()) wikiIndex_->refresh();
  });
  wikiRefreshTimer_.start();
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
    if (settingsEnabled_ && state == Qt::ApplicationActive) wikiIndex_->refresh();
  });
  refreshIdentity();
}

bool MainWindow::compositionActive() const {
  return (search_ && search_->isComposing()) || (documentMode_ ? documentView_->isComposing() : sourceView_->isComposing());
}

void MainWindow::afterComposition(std::function<void()> action) {
  if (isOperationBusy()) return;
  if (!compositionActive()) { action(); return; }
  const quint64 expectedSession = session_;
  compositionActions_.append([this, expectedSession, action] {
    if (session_ == expectedSession && !modalOpen_ && !busy_ && !opening_ && !planning_) action();
  });
  compositionTimer_.start();
  if (QGuiApplication::inputMethod()) QGuiApplication::inputMethod()->commit();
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

void MainWindow::afterConfirmedSwitch(std::function<void(quint64)> action) {
  if (isAsyncBusy()) return;
  const quint64 request = ++openRequestId_;
  afterComposition([this, request, action = std::move(action)] {
    pendingOpenPath_.clear();
    pendingOpenTimer_.stop();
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
    startOpen([path] { return bridge::openDocument(path); }, openSourceByDefault());
  });
}

void MainWindow::openPath(const QString& path, bool sourceMode, bool offerSave) {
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
    pendingOpenTimer_.start();
    return;
  }
  pendingOpenPath_.clear();
  pendingOpenTimer_.stop();
  if (compositionActive()) {
    // Earlier IME-deferred actions may start a plan. Re-enter the open queue
    // when this request runs instead of dropping it through the generic gate.
    compositionActions_.append([this, path, sourceMode, offerSave, request] {
      if (request == openRequestId_) openPath(path, sourceMode, offerSave);
    });
    compositionTimer_.start();
    if (QGuiApplication::inputMethod()) QGuiApplication::inputMethod()->commit();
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
  startOpen([path] { return bridge::openDocument(path); }, sourceMode || openSourceByDefault());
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

void MainWindow::startOpen(std::function<QJsonObject()> openDocument, bool sourceMode) {
  runWorker(opening_, std::move(openDocument), [this, sourceMode](QJsonObject payload) {
    if (payload.value("ok").toBool()) {
      const QJsonObject openedPlan =
          sourceMode ? anchorPlan(payload.value("plan").toObject()) : QJsonObject();
      applyDocument(std::move(payload));
      opening_ = false;
      heap_trim::releaseSoon(this);
      if (sourceMode) {
        setModeWithPlan(kModeSource, &openedPlan);
        return;
      }
    } else {
      opening_ = false;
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
  const QString folderBefore = fileTree_->rootPath();
  fileTree_->revealFile(documentPath_);
  // The panel followed the document to another folder: remember it.
  if (fileTree_->rootPath() != folderBefore) saveWorkspace();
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
    if (!splicePendingEdits(&content)) {
      dirty_ = true;
      refreshIdentity();
      if (showFailure) showError(failure_);
      return false;
    }
    documentViewMarkdown_ = content;
  } else content = sourceMarkdown();
  draftMarkdown_ = content;
  if (!outline_->isVisible() && outlineMarkdown_ != draftMarkdown_) {
    outlineMarkdown_.clear();
    outlineSynced_ = false;
  }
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
        wikiIndex_->updateFile(path);
      } else {
        savedMarkdown_ = content;
        savedFeedback_ = true;
        wikiIndex_->updateFile(path);
        freshFiles_.removeIf([this](const QString& fresh) { return FileTreePanel::samePath(fresh, documentPath_); });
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
  if (result.value("code").toString() == QStringLiteral("NOT_FOUND")) return recoverMissingDocument();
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
  if (documentPath_.isEmpty() || target.isEmpty() || modalOpen_ || busy_ || isAsyncBusy() ||
      compositionActive() || !collectDraft())
    return false;
  const auto fail = [this](const QString& message) {
    failure_ = message;
    savedFeedback_ = false;
    refreshIdentity();
    showError(message);
    return false;
  };
  QString path = target;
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
        if (headings_[i].toObject().value("id").toString() == target) { documentView_->revealHeading(i); return; }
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
      const quint64 expectedSession = session_;
      const quint64 request = ++openRequestId_;
      const bool discard = confirmSwitch();
      if (request != openRequestId_ || session_ != expectedSession || documentPath_ != originDocument) return;
      if (!discard) {
        refreshIdentity();
        notifyIfAsyncIdle();
        return;
      }
      startOpen([originDocument, href] { return bridge::openLink(originDocument, href); }, openSourceByDefault());
    }
  });
}

void MainWindow::refreshOutlineForDraft(bool force) {
  if (documentPath_.isEmpty() || (!force && !outline_->isVisible()) ||
      (outlineSynced_ && outlineMarkdown_ == draftMarkdown_))
    return;
  const QJsonObject result = bridge::planFor(draftMarkdown_);
  if (result.value("ok").toBool()) refreshOutline(result.value("plan").toObject());
  heap_trim::releaseSoon(this);
}

void MainWindow::refreshOutline(const QJsonObject& plan) {
  outlineMarkdown_ = draftMarkdown_;
  outlineSynced_ = true;
  headings_ = QJsonArray();
  sourceHeadingPositions_.clear();
  // The parser supplies normalized-LF UTF-16 source offsets. Visible text is
  // not a valid source locator: duplicates, inline marks and HTML all differ.
  // It also names each heading's anchor (md/src/anchor.rs), the id "#id"
  // links and the exported HTML and PDF use.
  for (const auto& value : plan.value("outline").toArray()) {
    const QJsonObject heading = value.toObject();
    headings_.append(QJsonObject{{"level", heading.value("level").toInt(1)},
                                 {"text", heading.value("text").toString()},
                                 {"id", heading.value("id").toString()}});
    sourceHeadingPositions_.append(qMax(0, heading.value("sourceOffset").toInt()));
  }
  outline_->setHeadings(headings_);
  updateActiveHeading();
}
void MainWindow::updateActiveHeading() {
  if (!outline_->isVisible() || headings_.isEmpty()) return;
  if (documentMode_) { outline_->setCurrentHeading(documentView_->currentHeadingIndex()); return; }
  const int top = sourceView_->cursorForPosition(QPoint(0,0)).position();
  int index=0;
  for(int i=0;i<sourceHeadingPositions_.size();++i) {
    if(sourceHeadingPositions_[i]<=top) index=i; else break;
  }
  outline_->setCurrentHeading(index);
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

void MainWindow::layoutSidebar() {
  if (!body_ || !side_ || !bodyLayout_) return;
  // The original outline rule: below 1024 px the sidebar floats over the
  // document, and switching between docked and floating keeps it open or shut.
  const bool floating = width() < 1024;
  if (floating != sideFloating_) {
    finishSidebarMotion();
    const bool wasVisible = !side_->isHidden();
    const QRect from = side_->geometry();
    sideFloating_ = floating;
    // An open sidebar moves between its places: docked to floating lifts it
    // off the edge as the document takes the room back, floating to docked
    // sets it down at the edge as the document makes room.
    const bool animate = wasVisible && isVisible() && surfaceMotionEnabled();
    auto between = [](const QRect& a, const QRect& b, qreal t) {
      auto mix = [t](int x, int y) { return qRound(x + (y - x) * t); };
      return QRect(mix(a.x(), b.x()), mix(a.y(), b.y()), mix(a.width(), b.width()), mix(a.height(), b.height()));
    };
    if (floating) {
      bodyLayout_->removeWidget(side_);
      side_->setFloating(true);
      side_->setVisible(wasVisible);
      bodyLayout_->activate();
      if (animate) {
        side_->setMinimumWidth(0); side_->setMaximumWidth(QWIDGETSIZE_MAX);
        side_->raise();
        runSidebarMotion(from.width(), 0, [this, from, between](qreal t, int) {
          side_->setGeometry(between(from, floatingSidebarRect(), t));
        }, [this] {
          if (sideFloating_) side_->setFixedWidth(248);
        });
      }
    } else if (animate) {
      side_->setMinimumWidth(0); side_->setMaximumWidth(QWIDGETSIZE_MAX);
      side_->raise();
      runSidebarMotion(0, 232, [this, from, between](qreal t, int) {
        side_->setGeometry(between(from, QRect(0, 0, 232, body_->height()), t));
      }, [this] {
        if (sideFloating_) return;
        side_->setFloating(false);
        side_->setFixedWidth(232);
        bodyLayout_->insertWidget(0, side_);
        bodyLayout_->activate();
      });
    } else {
      bodyLayout_->insertWidget(0, side_);
      side_->setFloating(false);
      side_->setVisible(wasVisible);
      bodyLayout_->activate();
    }
  }
  if (floating) {
    if (side_->isVisible()) side_->raise();
  }
  updateSidebarInset();
}

void MainWindow::setSidebarVisible(bool visible, bool remember) {
  if (remember) sidePreferred_ = visible;
  toolbar_->setSidebarChecked(visible);
  if (side_->isHidden() == !visible) {
    if (remember) saveWorkspace();
    return;
  }
  if (!visible && side_->isAncestorOf(QApplication::focusWidget())) {
    if (documentMode_) documentView_->setFocus();
    else sourceView_->setFocus();
  }
  finishSidebarMotion();
  const bool motion = isVisible() && surfaceMotionEnabled();
  // Away to the left edge, where it came from. Floating, it fades as it goes;
  // docked, it slides out while the document takes its room back.
  QPointer<QLabel> leaving;
  if (!visible && motion && side_->isVisible()) {
    if (sideFloating_) {
      leaveSurface(side_, QPointF(-12, 0), theme::Elevation::Card);
    } else {
      leaving = new QLabel(body_);
      leaving->setObjectName(QStringLiteral("sidebarGhost"));
      leaving->setAttribute(Qt::WA_TransparentForMouseEvents, true);
      leaving->setPixmap(side_->grab());
      leaving->setGeometry(side_->geometry());
    }
  }
  side_->setVisible(visible);
  if (leaving) {
    const QRect from = leaving->geometry();
    leaving->show();
    leaving->raise();
    runSidebarMotion(from.width(), 0, [leaving, from](qreal, int slot) {
      if (leaving) leaving->move(slot - from.width(), from.y());
    }, [leaving] { if (leaving) leaving->deleteLater(); });
  }
  if (visible) {
    layoutSidebar();
    if (sideFloating_) {
      side_->raise();
      side_->focusCurrent();
    } else if (motion) {
      // Docked, it slides in from the left edge as the document makes room.
      bodyLayout_->removeWidget(side_);
      side_->raise();
      const int width = side_->width();
      runSidebarMotion(0, width, [this, width](qreal, int slot) {
        side_->setGeometry(slot - width, 0, width, body_->height());
      }, [this] {
        if (sideFloating_ || bodyLayout_->indexOf(side_) >= 0) return;
        bodyLayout_->insertWidget(0, side_);
        bodyLayout_->activate();
      });
    }
    sidebarShown();
  }
  positionSearchPanel();
  if (remember) saveWorkspace();
}

QRect MainWindow::floatingSidebarRect() const {
  const int inset = toolbarFloating_ && !toolbarHidden_ ? theme::toolbarHeight() : 0;
  return QRect(12, 8 + inset, qMin(248, qMax(0, body_->width() - 24)), qMax(0, body_->height() - 16 - inset));
}

void MainWindow::runSidebarMotion(int slotFrom, int slotTo, std::function<void(qreal, int)> frame,
                                  std::function<void()> done) {
  finishSidebarMotion();
  if (!surfaceMotionEnabled() || !isVisible() || !body_->isVisible()) {
    if (done) done();
    return;
  }
  if (!sideSlot_) {
    sideSlot_ = new QWidget(body_);
    sideSlot_->setObjectName(QStringLiteral("sidebarSlot"));
    sideSlot_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  }
  sideSlot_->setFixedWidth(slotFrom);
  bodyLayout_->insertWidget(0, sideSlot_);
  sideSlot_->show();
  sideMotionDone_ = std::move(done);
  auto* motion = new QVariantAnimation(this);
  motion->setObjectName(QStringLiteral("sidebarMotion"));
  motion->setDuration(kSurfaceMotionMs);
  motion->setEasingCurve(surfaceEasing());
  motion->setStartValue(0.0);
  motion->setEndValue(1.0);
  auto step = [this, slotFrom, slotTo, frame](qreal t) {
    const int slot = qRound(slotFrom + (slotTo - slotFrom) * t);
    if (sideSlot_) sideSlot_->setFixedWidth(slot);
    bodyLayout_->activate();
    if (frame) frame(t, slot);
  };
  connect(motion, &QVariantAnimation::valueChanged, this, [step](const QVariant& value) { step(value.toReal()); });
  connect(motion, &QVariantAnimation::finished, this, [this] { finishSidebarMotion(); });
  sideMotion_ = motion;
  step(0);
  motion->start(QAbstractAnimation::DeleteWhenStopped);
}

void MainWindow::finishSidebarMotion() {
  if (QVariantAnimation* motion = sideMotion_) {
    sideMotion_.clear();
    motion->stop();
  }
  if (sideSlot_ && bodyLayout_->indexOf(sideSlot_) >= 0) {
    bodyLayout_->removeWidget(sideSlot_);
    sideSlot_->hide();
  }
  if (auto done = std::exchange(sideMotionDone_, {})) done();
  if (bodyLayout_) bodyLayout_->activate();
}

void MainWindow::sidebarShown() {
  // The outline is only kept current while it is on screen.
  if (applying_ || !outline_->isVisible()) return;
  collectDraft(false);
  refreshOutlineForDraft();
  updateActiveHeading();
}

void MainWindow::toggleSidebar() {
  if (modalOpen_) return;
  setSidebarVisible(side_->isHidden(), true);
}

void MainWindow::showFiles(bool focus) {
  if (modalOpen_) return;
  side_->setCurrentTab(SidePanel::Files);
  setSidebarVisible(true, true);
  if (focus) fileTree_->focusTree();
}

void MainWindow::openFolder(const QString& path) {
  const QFileInfo info(path);
  if (path.isEmpty() || !info.isDir()) return;
  closeSettings();
  fileTree_->setRootPath(info.absoluteFilePath());
  showFiles(false);
  saveWorkspace();
}

void MainWindow::chooseFolder() {
  if (modalOpen_) return;
  QString folder;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    QString start = fileTree_->rootPath();
    if (start.isEmpty() && !documentPath_.isEmpty())
      start = QFileInfo(FileTreePanel::normalizedPath(documentPath_)).absolutePath();
    folder = QFileDialog::getExistingDirectory(this, ui::tr("打开文件夹"), start);
  }
  restoreFocusAfterDialog();
  if (!folder.isEmpty()) openFolder(folder);
}

void MainWindow::openFromTree(const QString& path) {
  if (path.isEmpty()) return;
  if (sideFloating_) setSidebarVisible(false, false);
  if (!documentPath_.isEmpty() && FileTreePanel::samePath(path, documentPath_)) return;
  openPath(path, false, true);
}

void MainWindow::renameFromTree(const QString& path, const QString& newName) {
  pendingRenames_.append({path, newName});
  // Called from inside the rename field's key or focus handling: rename now if
  // nothing is busy, but leave any dialog until that input event has finished.
  runTreeWork(false);
}

void MainWindow::runTreeWork(bool showErrors) {
  // A dialog, save, open or IME composition owns the session path right now.
  // Keep the names the user typed and retry when that work ends.
  while (!pendingRenames_.isEmpty() && !modalOpen_ && !busy_ && !isAsyncBusy() && !exportJob_ && !compositionActive()) {
    const PendingRename next = pendingRenames_.first();
    // Checked first, read only: a name that cannot be used or is taken is an
    // error, never a question about links.
    const QJsonObject inspected = bridge::inspectRename(next.path, next.name);
    if (!inspected.value("ok").toBool()) {
      pendingRenames_.removeFirst();
      const QString message = inspected.value("message").toString();
      if (!message.isEmpty()) pendingErrors_ << message;
      continue;
    }
    // One plan per rename: one made while waiting for the input event to end
    // is used again unless the index or the open document changed since.
    const bool reuse = next.planned && next.revision == wikiIndex_->revision() && next.document == documentPath_;
    const WikiRename plan = reuse ? next.plan : planWikiRename(renameMoves(inspected));
    // A rename that asks about wiki links asks outside the input event.
    if (!showErrors && (!plan.files.isEmpty() || plan.blocked > 0 || plan.unreachable > 0 ||
                        plan.incomplete != WikiRename::Incomplete::None)) {
      PendingRename& waiting = pendingRenames_.first();
      waiting.plan = plan;
      waiting.planned = true;
      waiting.revision = wikiIndex_->revision();
      waiting.document = documentPath_;
      break;
    }
    pendingRenames_.removeFirst();
    const QJsonObject result = renameWithPlan(next.path, next.name, plan);
    const QString message = result.value("message").toString();
    if (!result.value("ok").toBool() && !message.isEmpty()) pendingErrors_ << message;
  }
  // ask() refuses to stack dialogs, so an error waits for any open one to close.
  if (showErrors) {
    while (!pendingErrors_.isEmpty() && !modalOpen_) showError(pendingErrors_.takeFirst());
    // A deletion asks first, so it runs outside the key or menu event that
    // requested it, after the renames and errors queued before it.
    if (!pendingDelete_.isEmpty() && pendingRenames_.isEmpty() && pendingErrors_.isEmpty() && !modalOpen_ &&
        !busy_ && !isAsyncBusy() && !exportJob_ && !compositionActive()) {
      deleteEntry(std::exchange(pendingDelete_, QString()));
    }
    if (!pendingMovePath_.isEmpty() && pendingRenames_.isEmpty() && pendingErrors_.isEmpty() &&
        pendingDelete_.isEmpty() && !modalOpen_ && !busy_ && !isAsyncBusy() && !exportJob_ && !compositionActive()) {
      const QString directory = std::exchange(pendingMoveDirectory_, QString());
      moveEntry(std::exchange(pendingMovePath_, QString()), directory);
    }
  }
  if (pendingRenames_.isEmpty() && pendingErrors_.isEmpty() && pendingDelete_.isEmpty() &&
      pendingMovePath_.isEmpty()) {
    treeWorkTimer_.stop();
  } else if (!showErrors) {
    QTimer::singleShot(0, this, [this] { runTreeWork(true); });
  } else if (!treeWorkTimer_.isActive()) {
    treeWorkTimer_.start();
  }
}

void MainWindow::discardFreshFiles(bool keepCurrent) {
  QStringList kept;
  for (const QString& fresh : std::as_const(freshFiles_)) {
    if (keepCurrent && FileTreePanel::samePath(fresh, documentPath_)) {
      kept << fresh;
      continue;
    }
    // The core removes it only while it is still an empty regular file.
    bridge::removeEmptyMarkdown(fresh);
    if (!QFileInfo::exists(fresh)) wikiIndex_->removePath(fresh);
  }
  freshFiles_ = kept;
}

void MainWindow::moveFromTree(const QString& path, const QString& directory) {
  if (path.isEmpty() || directory.isEmpty()) return;
  pendingMovePath_ = path;
  pendingMoveDirectory_ = directory;
  QTimer::singleShot(0, this, [this] { runTreeWork(true); });
}

void MainWindow::moveEntry(const QString& path, const QString& directory) {
  // The warning counts links in the latest typing too.
  if (!collectDraft()) return;
  const QString draft = currentMarkdown();
  const QJsonObject target = bridge::inspectMove(path, directory, documentPath_.isEmpty() ? nullptr : &draft);
  if (!target.value("ok").toBool()) {
    showError(target.value("message").toString());
    return;
  }
  if (target.value("sameFolder").toBool()) return;
  const bool folder = target.value("isDir").toBool();
  const int links = target.value("relativeReferences").toInt();
  // A folder moves together with what it links to inside it, so only files warn.
  if (!folder && links > 0) {
    QStringList examples;
    for (const auto& value : target.value("examples").toArray()) examples << value.toString();
    const QString destination =
        QFileInfo(QFileInfo(FileTreePanel::normalizedPath(target.value("target").toString())).absolutePath()).fileName();
    const QString message =
        ui::tr("“%1”里有 %2 处用相对路径写的图片或链接，例如 %3。移到“%4”后，它们可能找不到。\n\n要继续移动吗？")
            .arg(target.value("name").toString())
            .arg(links)
            .arg(examples.join(ui::tr("、")), destination);
    if (ask(ui::tr("移动文件"), message, ui::tr("仍然移动"), ui::tr("取消")) != 2) return;
  }
  // The core's canonical paths, the same form as the index's root: links,
  // junctions and /var -> /private/var name the entries the index holds.
  const WikiRename plan = planWikiRename(renameMoves(target));
  bool update = false;
  // Links would have to spell the folder too: name the path inside the open
  // folder, where the # [ ] or | is, not just the moved file's name.
  const QString movedName = target.value("name").toString();
  const QString spelled = folderRelative(WikiIndex::normalizedPath(target.value("target").toString()));
  if (!confirmWikiPlan(plan, movedName, spelled.isEmpty() ? movedName : spelled, true, &update)) return;
  // Windows refuses to move a folder the file panel is watching.
  const QJsonObject result = runTreeMutation(folder, path, [&] { return bridge::moveEntry(path, directory); });
  if (!result.value("ok").toBool()) {
    showError(result.value("message").toString());
    return;
  }
  // A new file the user moved is theirs to keep, as after a rename.
  pruneFreshFiles(path, target.value("path").toString());
  // The index first: the session's new path then counts its backlinks at once.
  wikiIndex_->applyMoves(plan.moves);
  retargetSessionPath(result.value("sessionPath").toString());
  if (update) applyWikiRename(plan);
  wikiIndex_->refresh();
}

void MainWindow::deleteFromTree(const QString& path) {
  if (path.isEmpty()) return;
  // A newer request replaces one that is still waiting.
  pendingDelete_ = path;
  QTimer::singleShot(0, this, [this] { runTreeWork(true); });
}

void MainWindow::deleteEntry(const QString& path) {
  // dirty_ must include the latest typing before the prompt mentions it.
  if (!collectDraft()) return;
  const QJsonObject target = bridge::inspectDelete(path);
  if (!target.value("ok").toBool()) {
    showError(target.value("message").toString());
    return;
  }
  const QString name = target.value("name").toString();
  const bool folder = target.value("isDir").toBool();
  const bool closes = target.value("containsSession").toBool() && !documentPath_.isEmpty();
  const bool unsaved = closes && dirty_;
  // Settings > Editing: deleting may skip the recycle bin, after this one prompt.
  const bool permanent = !preferences_.moveToTrash;
  QString message;
  if (permanent) {
    message = folder ? ui::tr("要永久删除文件夹“%1”及其中的全部内容吗？文件列表里不显示的其他文件（例如图片）也会一起删除。").arg(name)
                     : ui::tr("要永久删除“%1”吗？").arg(name);
    message += ui::tr("删除后无法恢复。");
  } else {
    message = folder
        ? ui::trTrash("要把文件夹“%1”及其中的全部内容移到回收站吗？文件列表里不显示的其他文件（例如图片）也会一起删除。").arg(name)
        : ui::trTrash("要把“%1”移到回收站吗？").arg(name);
    message += ui::trTrash("之后可以从回收站还原。");
  }
  if (unsaved) message += ui::tr("\n\n当前文档有未保存的更改，删除后这些更改会丢失。");
  else if (closes) message += ui::tr("\n\n当前打开的文档会被关闭。");
  const QString title = folder ? ui::tr("删除文件夹") : ui::tr("删除文件");
  const QString primary = unsaved ? ui::tr("放弃更改并删除") : permanent ? ui::tr("永久删除") : ui::tr("删除");
  if (ask(title, message, primary, ui::tr("取消"), true) != 2) return;
  QJsonObject result = removeEntry(path, permanent);
  if (!result.value("ok").toBool() && result.value("code").toString() == QStringLiteral("RECYCLE_UNAVAILABLE")) {
    const QString again = ui::trTrash("“%1”所在的位置不支持回收站，或者内容太大，回收站放不下。\n\n"
                                      "要永久删除吗？永久删除后无法恢复。").arg(name);
    if (ask(ui::trTrash("无法移到回收站"), again, ui::tr("永久删除"), ui::tr("取消"), true) != 2) {
      return;
    }
    result = removeEntry(path, true);
  }
  if (!result.value("ok").toBool()) showError(result.value("message").toString());
}

QJsonObject MainWindow::removeEntry(const QString& path, bool permanent) {
  QJsonObject result;
  {
    // The shell may dispatch window messages while it works. Nothing may save,
    // open or prompt meanwhile: the core holds the session lock.
    QScopedValueRollback<bool> modal(modalOpen_, true);
    result = runTreeMutation(QFileInfo(path).isDir(), QString(),
                             [&] { return bridge::deleteEntry(path, permanent); });
  }
  if (!result.value("ok").toBool()) return result;
  pruneFreshFiles(path, result.value("path").toString());
  // The core's canonical path is the form the index holds; the panel's too.
  const QString removed = result.value("path").toString();
  if (!removed.isEmpty()) wikiIndex_->removePath(removed);
  wikiIndex_->removePath(path);
  wikiIndex_->refresh();
  if (result.value("closedSession").toBool()) closeDeletedDocument();
  return result;
}

void MainWindow::closeDeletedDocument() {
  // The core already closed the session; only the view is left to reset.
  QScopedValueRollback<bool> applying(applying_, true);
  wikiReveal_ = WikiReveal();
  resetSessionState();
  setDocumentFields();
  documentView_->setEmptyState();
  sourceView_->setMarkdown(QString());
  refreshOutline(QJsonObject());
  refreshIdentity();
  rememberLastFile();
  refreshBacklinks();
}

void MainWindow::createFileIn(const QString& directory) {
  if (directory.isEmpty()) return;
  // Ask before anything touches the disk: a declined switch leaves no file.
  afterConfirmedSwitch([this, directory](quint64) {
    const QJsonObject result = bridge::createMarkdown(directory, QString());
    if (!result.value("ok").toBool()) {
      showError(result.value("message").toString());
      return;
    }
    const QString path = result.value("path").toString();
    const QString real = result.value("realPath").toString(path);
    wikiIndex_->updateFile(real);
    // Removed again if it is left empty: switched away from, not opened, or closed.
    freshFiles_ << real;
    pendingTreeRename_ = path;
    pendingTreeRenameReal_ = real;
    // The switch was confirmed above, so open it directly, as chooseFile() does.
    startOpen([path] { return bridge::openDocument(path); }, false);
  });
}

void MainWindow::restoreWorkspace() {
  settingsEnabled_ = true;
  const auto settings = app_settings::open();
  // Without the window size the sidebar would never be wide enough to dock.
  if (restoreGeometry(settings->value(QStringLiteral("window/geometry")).toByteArray()) && hasRealScreens() &&
      !isMaximized() && !isFullScreen()) {
    // A monitor unplugged or rearranged since: bring the title bar back on screen.
    const QRect visible = window_placement::keepVisible(geometry(), availableGeometries(), QCursor::pos());
    if (visible != geometry()) setGeometry(visible);
  }
  const QString folder = app_settings::loadFolder(*settings, QStringLiteral("sidebar/root"));
  if (!folder.isEmpty() && QFileInfo(folder).isDir()) fileTree_->setRootPath(folder);
  const QString tab = settings->value(QStringLiteral("sidebar/tab")).toString();
  side_->setCurrentTab(tab == QStringLiteral("outline") ? SidePanel::Outline : SidePanel::Files);
  sidePreferred_ = settings->value(QStringLiteral("sidebar/visible"), false).toBool();
  lastFile_ = app_settings::loadLastFile(*settings);
  lastViewSource_ = app_settings::loadLastViewSource(*settings);
  applyPreferences(app_settings::loadPreferences(*settings));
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
  if (!preferences_.restoreLastFile || lastFile_.isEmpty() || !documentPath_.isEmpty()) return false;
  const QFileInfo info(lastFile_);
  if (!info.isFile() || !isMarkdownPath(lastFile_)) return false;
  openPath(info.absoluteFilePath());
  return true;
}

void MainWindow::rememberLastFile() {
  // Kept only while the choice is on; turning it off removes it (app_settings).
  if (!settingsEnabled_ || !preferences_.restoreLastFile) return;
  lastFile_ = documentPath_;
  const auto settings = app_settings::open();
  app_settings::saveLastFile(*settings, documentPath_);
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
  if (!settingsEnabled_) return;
  const auto settings = app_settings::open();
  settings->setValue(QStringLiteral("window/geometry"), saveGeometry());
  app_settings::saveFolder(*settings, QStringLiteral("sidebar/root"), fileTree_->rootPath());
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
  if (widget && widget == centralWidget() && event->type() == QEvent::Resize) placeFloatingToolbar();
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
    // Esc in the rename field only cancels the rename. A docked sidebar stays.
    // An open link completion list takes Esc itself.
    if(key->key()==Qt::Key_Escape && !search_->isAncestorOf(widget) && widget!=fileTree_->renameEditor() &&
       !(wikiCompleter_ && wikiCompleter_->isOpen()) &&
       (search_->isVisible()||(sideFloating_&&side_->isVisible()))) {
      keyPressEvent(key);return true;
    }
  }
  if(widget&&widget->window()==this&&event->type()==QEvent::MouseButtonPress&&sideFloating_&&side_->isVisible()&&!modalOpen_&&
      !side_->isAncestorOf(widget)&&widget!=side_&&!toolbar_->isAncestorOf(widget)) {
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
    case Action::Backlinks: toggleBacklinks(); return;
    default: break;
  }
  QMainWindow::keyPressEvent(event);
}

// ---------------------------------------------------------------- Settings > Editing

void MainWindow::scheduleAutoSave() {
  if (!settingsEnabled_ || preferences_.autoSave != app_settings::AutoSave::AfterPause) return;
  autoSaveTimer_.start(preferences_.autoSaveDelaySeconds * 1000);
}

void MainWindow::autoSaveNow() {
  if (!settingsEnabled_ || preferences_.autoSave == app_settings::AutoSave::Off) return;
  if (documentPath_.isEmpty() || !dirty_ || !failure_.isEmpty() || externalPromptOpen_) return;
  // Busy, a prompt or an IME composition: try again once it is over.
  if (isBusy()) {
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
  save();
}

bool MainWindow::autoSavePaused() const {
  return !autoSavePausedPath_.isEmpty() && autoSavePausedPath_ == documentPath_ &&
         autoSavePausedSession_ == session_;
}

bool MainWindow::autoSaveBeforeLeaving() {
  if (!settingsEnabled_ || preferences_.autoSave == app_settings::AutoSave::Off) return false;
  if (documentPath_.isEmpty() || !dirty_ || !failure_.isEmpty()) return false;
  autoSaveTimer_.stop();
  return save();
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
  return normalizedLines(std::move(text));
}

QString diskText(const QString& path, bool* ok) {
  QFile file(path);
  *ok = file.open(QIODevice::ReadOnly);
  if (!*ok) return QString();
  // Decoded as the core reads it, a leading BOM kept as U+FEFF, so exactly one
  // is dropped from each side.
  QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
  return comparableText(utf8(file.readAll()));
}
}  // namespace

bool MainWindow::externalChangePromptPending() const {
  // The same tests checkExternalChange makes before it asks.
  if (!settingsEnabled_ || documentPath_.isEmpty() || externalPromptOpen_) return false;
  bool ok = false;
  const QString disk = diskText(documentPath_, &ok);
  if (!ok || disk == comparableText(savedMarkdown_) || disk == declinedDiskContent_) return false;
  return dirty_ || preferences_.externalChange != app_settings::ExternalChange::Reload;
}

void MainWindow::checkExternalChange() {
  // Saving replaces the file, which can drop it from the watcher: watch again.
  watchDocument();
  if (!settingsEnabled_ || documentPath_.isEmpty() || externalPromptOpen_) return;
  if (isBusy()) {
    externalChangeTimer_.start(500);
    return;
  }
  bool ok = false;
  const QString disk = diskText(documentPath_, &ok);
  // Gone or unreadable: the file panel and the next save deal with that.
  if (!ok) return;
  if (disk == comparableText(savedMarkdown_) || disk == declinedDiskContent_) return;
  collectDraft(false);
  if (!dirty_ && preferences_.externalChange == app_settings::ExternalChange::Reload) {
    reloadFromDisk();
    return;
  }
  const QString message = dirty_
      ? ui::tr("“%1”已被其他程序修改。\n\n你还有未保存的更改，重新加载会丢失这些更改。").arg(documentName_)
      : ui::tr("“%1”已被其他程序修改。要重新加载吗？").arg(documentName_);
  int answer = 0;
  {
    QScopedValueRollback<bool> prompt(externalPromptOpen_, true);
    answer = ask(ui::tr("文件已在别处修改"), message,
                 dirty_ ? ui::tr("放弃更改并重新加载") : ui::tr("重新加载"), ui::tr("保留当前内容"), dirty_);
  }
  if (answer == 2) reloadFromDisk();
  else declinedDiskContent_ = disk;
}

void MainWindow::reloadFromDisk() {
  if (documentPath_.isEmpty() || isAsyncBusy()) return;
  declinedDiskContent_.clear();
  autoSaveTimer_.stop();
  const QString path = documentPath_;
  // The file changed elsewhere: its links and headings in the index too.
  wikiIndex_->updateFile(path);
  startOpen([path] { return bridge::openDocument(path); }, !documentMode_);
}

void MainWindow::closeEvent(QCloseEvent* event) {
  if (settingsPage_) closeSettings();
  if(modalOpen_||busy_||isAsyncBusy()||exportJob_){event->ignore();return;}
  if(compositionActive()) {
    event->ignore();
    if(!deferredClose_){deferredClose_=true;afterComposition([this]{deferredClose_=false;close();});}
    return;
  }
  if (!confirmSaveOrDiscard(ui::tr("当前文档有未保存更改。"), ui::tr("保存并退出"), ui::tr("不保存并退出"))) {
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
  using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static const DwmSetWindowAttributeFn setAttr = []() -> DwmSetWindowAttributeFn {
    HMODULE module = GetModuleHandleW(L"dwmapi.dll");
    if (!module) module = LoadLibraryW(L"dwmapi.dll");
    if (!module) return nullptr;
    return reinterpret_cast<DwmSetWindowAttributeFn>(
        GetProcAddress(module, "DwmSetWindowAttribute"));
  }();
  if (!setAttr) return;
  const BOOL dark = theme::isDark() ? TRUE : FALSE;
  const HWND hwnd = reinterpret_cast<HWND>(id);
  constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
  constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
  if (FAILED(setAttr(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
    setAttr(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
  }
#endif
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
  // The page takes the document area's place below the top bar. The document
  // widgets are only hidden: their text, undo history, mode, scroll and
  // selection stay exactly as they are, and nothing marks the document changed.
  auto* page = new SettingsPage(preferences_, centralWidget());
  settingsPage_ = page;
  connect(page, &SettingsPage::preferencesChanged, this, &MainWindow::setPreferences);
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
  else if (documentMode_) documentView_->setFocus();
  else sourceView_->setFocus();
  updateToolbarAutoHide();
}

void MainWindow::setPreferences(const app_settings::Preferences& preferences) {
  applyPreferences(preferences);
  if (settingsPage_ && settingsPage_->preferences() != preferences)
    settingsPage_->setPreferences(preferences);
  if (!settingsEnabled_) return;
  const auto settings = app_settings::open();
  app_settings::savePreferences(*settings, preferences_);
}

void MainWindow::applyPreferences(const app_settings::Preferences& preferences) {
  const app_settings::Preferences previous = std::exchange(preferences_, preferences);
  shortcuts::setOverrides(preferences.shortcuts);
  toolbar_->refreshShortcutHints();
  if (preferences.autoSave != app_settings::AutoSave::AfterPause) autoSaveTimer_.stop();
  theme::setMode(preferences.theme == app_settings::ThemeChoice::Light  ? theme::Mode::Light
                 : preferences.theme == app_settings::ThemeChoice::Dark ? theme::Mode::Dark
                                                                        : theme::Mode::System);
  const int width = app_settings::readingWidthPixels(preferences.readingWidth);
  if (width != theme::documentMaxWidth()) {
    theme::setDocumentMaxWidth(width);
    documentView_->applyReadingWidth();
    sourceView_->applyReadingWidth();
  }
  const qreal scale = app_settings::textScale(preferences.textSize);
  if (!qFuzzyCompare(scale, theme::textScale())) {
    theme::setTextScale(scale);
    sourceView_->applyTextSize();
    textSizeStale_ = true;
    applyTextSize();
  }
  // Network images change how image runs are built: lay the document out
  // again (after a save when the reading view holds unsaved edits).
  if (preferences.showNetworkImages != remote_images::enabled()) {
    remote_images::setEnabled(preferences.showNetworkImages);
    textSizeStale_ = true;
    applyTextSize();
  }
  // Turned on with a document open: that is the one to reopen. (At startup
  // nothing is open yet and the stored file stays.)
  if (preferences.restoreLastFile && !previous.restoreLastFile && !documentPath_.isEmpty()) rememberLastFile();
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
  if (result.status == Status::NewVersion &&
      (latestRelease_.status != Status::NewVersion || latestRelease_.version != result.version)) {
    // A different release than the one downloaded: start over.
    if (updateDownloader_) updateDownloader_->cancel();
    downloadedUpdate_.clear();
    updateFailure_.clear();
  }
  if (result.status != Status::Error) latestRelease_ = result;
  if (silent) {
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
  if (result.status == Status::NewVersion) { syncUpdateState(); return; }
  settingsPage_->setUpdateState(
      result.status == Status::UpToDate ? SettingsPage::UpdateState::UpToDate
                                        : SettingsPage::UpdateState::Failed,
      result.status == Status::Error ? result.error : result.version, result.page);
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

void MainWindow::syncUpdateState() {
  if (!settingsPage_ || latestRelease_.status != update_check::Result::Status::NewVersion) return;
  settingsPage_->setUpdateInstallable(updateInstallable());
  using State = SettingsPage::UpdateState;
  if (updateDownloader_ && updateDownloader_->isRunning())
    settingsPage_->setUpdateState(State::Downloading, QString::number(updateProgress_), latestRelease_.page);
  else if (!downloadedUpdate_.isEmpty())
    settingsPage_->setUpdateState(State::ReadyToInstall, QString(), latestRelease_.page);
  else if (!updateFailure_.isEmpty())
    settingsPage_->setUpdateState(State::DownloadFailed, updateFailure_, latestRelease_.page);
  else
    settingsPage_->setUpdateState(State::NewVersion, latestRelease_.version, latestRelease_.page);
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
              if (ok) downloadedUpdate_ = pathOrError;
              else updateFailure_ = pathOrError;
              syncUpdateState();
            });
  }
  updateFailure_.clear();
  updateProgress_ = 0;
  updateDownloader_->start(*asset, app_update::downloadPath(app_update::currentKind(), *asset));
  syncUpdateState();
}

void MainWindow::restartToUpdate() {
  if (downloadedUpdate_.isEmpty()) return;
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
  if (search_->isVisible() || compositionActive() || dirty_ || !failure_.isEmpty()) return false;
  if (modalOpen_ || busy_ || isAsyncBusy() || exportJob_ || !exportStatus_.isEmpty() || settingsPage_ || updateNotice_)
    return false;
  if (backlinksPopup_ && backlinksPopup_->isVisible()) return false;
  return true;
}

bool MainWindow::toolbarMayHide() const {
  // Nor while the pointer or keyboard focus is on the bar.
  if (!toolbarAutoHideAllowed()) return false;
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

void MainWindow::keepDocumentStill(int documentTopShift) {
  // The document area's top edge moved by this much (up is negative): scroll
  // by the same amount so the text stays exactly where it was on screen.
  // Hold `keepingDocumentStill_` across `activate()` and snapshot the scroll
  // position beforehand: enlarging the viewport shrinks the scrollbar's maximum,
  // which can clamp `value()` and emit `valueChanged` (bouncing the bar back
  // or double-shifting the scroll position).
  QScrollBar* bar = documentView_->verticalScrollBar();
  const bool keep = documentMode_ && documentView_->isVisible() && documentTopShift != 0;
  const int before = keep ? bar->value() : 0;
  const QScopedValueRollback<bool> still(keepingDocumentStill_, true);
  QWidget* central = centralWidget();
  if (central && central->layout()) central->layout()->activate();
  if (!keep) return;
  bar->setValue(before + documentTopShift);
  lastDocumentScroll_ = bar->value();
}

void MainWindow::setToolbarFloating(bool floating) {
  if (floating == toolbarFloating_ || !toolbar_) return;
  QWidget* central = centralWidget();
  auto* layout = central ? static_cast<QBoxLayout*>(central->layout()) : nullptr;
  if (!layout) return;
  const int height = toolbar_->height();
  toolbarFloating_ = floating;
  if (floating) {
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
    keepDocumentStill(-height);
  } else {
    if (toolbarHotZone_) toolbarHotZone_->hide();
    toolbar_->show();
    layout->insertWidget(0, toolbar_);
    keepDocumentStill(height);
  }
  updateSidebarInset();
}

void MainWindow::updateSidebarInset() {
  // While the bar floats in view, the sidebar starts below it, docked or
  // floating, so the bar never covers it. The document stays where it is.
  if (!side_ || !toolbar_ || !body_) return;
  const int inset = toolbarFloating_ && !toolbarHidden_ ? theme::toolbarHeight() : 0;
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
  if (toolbarHotZone_) {
    toolbarHotZone_->setGeometry(0, 0, central->width(), 6);
    toolbarHotZone_->raise();
  }
}

void MainWindow::setToolbarHidden(bool hidden, bool animate) {
  if (hidden == toolbarHidden_ && (!toolbarFade_ || toolbarFade_->state() != QAbstractAnimation::Running)) return;
  toolbarHidden_ = hidden;
  if (toolbarFade_) toolbarFade_->stop();
  // Hiding hands the bar's space to the document. Showing it again floats
  // the bar over the document (the text stays put) until something needs it
  // in its own place again (updateToolbarAutoHide).
  if (hidden) setToolbarFloating(true);
  if (toolbarHotZone_) toolbarHotZone_->hide();
  if (!hidden) updateSidebarInset();
  const bool wasHidden = toolbar_->isHidden();
  toolbar_->show();
  if (toolbarFloating_) placeFloatingToolbar();
  if (!toolbarOpacity_) {
    if (!hidden && !wasHidden) return;
    toolbarOpacity_ = new QGraphicsOpacityEffect(toolbar_);
    toolbarOpacity_->setOpacity(wasHidden ? 0.0 : 1.0);
    toolbar_->setGraphicsEffect(toolbarOpacity_);
  }
  const qreal target = hidden ? 0.0 : 1.0;
  auto finish = [this] {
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
  };
  if (!animate || !isVisible()) {
    toolbarOpacity_->setOpacity(target);
    finish();
    return;
  }
  auto* fade = new QPropertyAnimation(toolbarOpacity_, "opacity", toolbarOpacity_);
  toolbarFade_ = fade;
  fade->setDuration(kSurfaceMotionMs);
  fade->setEasingCurve(surfaceEasing());
  fade->setStartValue(toolbarOpacity_->opacity());
  fade->setEndValue(target);
  // Over the document the bar comes down from the window's top edge and goes
  // back up into it as it fades.
  connect(fade, &QPropertyAnimation::valueChanged, this, [this](const QVariant& value) {
    if (toolbarFloating_) toolbar_->move(0, -qRound((1 - value.toReal()) * toolbar_->height()));
  });
  connect(fade, &QPropertyAnimation::finished, this, finish);
  fade->start(QAbstractAnimation::DeleteWhenStopped);
}

// ---------------------------------------------------------------- Wiki links

QString MainWindow::folderRelative(const QString& path) const {
  const QString normal = WikiIndex::normalizedPath(path);
  const QString root = wikiIndex_ ? wikiIndex_->root() : QString();
  if (!root.isEmpty() && !WikiIndex::samePath(normal, root) && WikiIndex::isWithin(normal, root))
    return normal.mid(root.endsWith(QLatin1Char('/')) ? root.size() : root.size() + 1);
  return QFileInfo(normal).fileName();
}

namespace {
// What a link naming `note`, written in `fromPath`, should say once `moves`
// have happened, or empty when it can stay as written. `before` and `after`
// are the folder as it is and as it will be. A link changes when what it
// names moves, and also when the same words would name another note
// afterwards (a note of the same name moved next to the linking one, or the
// linking note moved next to one): it keeps naming the note it named, with
// the shortest text that does. `blocked` says that text cannot be written
// inside [[ ]] (it holds # [ ] or |), so the link cannot be updated.
QString retargetLink(const WikiIndex& before, const WikiIndex& after, const QVector<QPair<QString, QString>>& moves,
                     const QString& note, const QString& fromPath, bool* blocked, bool* unreachable = nullptr) {
  if (blocked) *blocked = false;
  if (unreachable) *unreachable = false;
  const QString target = before.resolve(note, fromPath);
  if (target.isEmpty()) return {};
  const QString expected = WikiIndex::movedPath(target, moves);
  const QString from = WikiIndex::movedPath(fromPath, moves);
  if (WikiIndex::samePath(after.resolve(note, from), expected)) return {};
  QString written = note.trimmed();
  written.replace(QLatin1Char('\\'), QLatin1Char('/'));
  const int slash = written.lastIndexOf(QLatin1Char('/'));
  const QString name = WikiIndex::noteName(expected);
  // Keep the folders the link was written with while they still lead there.
  const QString kept = slash >= 0 ? written.left(slash + 1) + name : name;
  const QString chosen =
      WikiIndex::samePath(after.resolve(kept, from), expected) ? kept : after.targetFor(expected, from);
  if (chosen.contains(QLatin1Char('#')) || chosen.contains(QLatin1Char('|')) || chosen.contains(QLatin1Char('[')) ||
      chosen.contains(QLatin1Char(']'))) {
    if (blocked) *blocked = true;
    return {};
  }
  // No spelling names it any more: a note at the folder's top with the same
  // name as one in the linking note's folder (links match path endings, so
  // the nearer one always wins). The link is left as written and counted.
  if (chosen.isEmpty() || !WikiIndex::samePath(after.resolve(chosen, from), expected)) {
    if (unreachable) *unreachable = true;
    return {};
  }
  if (chosen == written) return {};
  return chosen;
}
}  // namespace

MainWindow::WikiRename MainWindow::planWikiRename(const QVector<QPair<QString, QString>>& moves) {
  WikiRename plan;
  plan.moves = moves;
  plan.document = documentPath_;
  if (!wikiIndex_ || wikiIndex_->root().isEmpty()) return plan;
  // A note or a folder in the opened folder, while the index cannot vouch for
  // every link to it: the rename goes ahead only once the user has been told.
  bool linkable = false;
  for (const auto& move : moves) {
    const QString& source = move.first;
    if (wikiIndex_->isInside(source) &&
        (QFileInfo(source).isDir() || source.endsWith(QLatin1String(".md"), Qt::CaseInsensitive) ||
         source.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive)))
      linkable = true;
  }
  if (!wikiIndex_->ready()) {
    plan.incomplete = linkable ? WikiRename::Incomplete::Building : WikiRename::Incomplete::None;
    return plan;
  }
  plan.incomplete =
      linkable && wikiIndex_->truncated() ? WikiRename::Incomplete::Truncated : WikiRename::Incomplete::None;
  const QStringList paths = wikiIndex_->paths();
  bool moving = false;
  for (const QString& path : paths) {
    if (WikiIndex::pathKey(WikiIndex::movedPath(path, moves)) != WikiIndex::pathKey(path)) {
      moving = true;
      break;
    }
  }
  if (!moving) return plan;
  // The folder as it is, and as it will be: a link is updated when what it
  // names would change, and it gets the shortest text that still names it.
  auto before = std::make_shared<WikiIndex>();
  before->copyFrom(*wikiIndex_);
  auto after = std::make_shared<WikiIndex>();
  after->copyFrom(*wikiIndex_);
  after->applyMoves(moves);
  plan.retarget = [before, after, moves](const QString& note, const QString& fromPath) -> QString {
    return retargetLink(*before, *after, moves, note, fromPath, nullptr);
  };
  const QString documentKey = documentPath_.isEmpty() ? QString() : WikiIndex::pathKey(documentPath_);
  for (const QString& path : paths) {
    // The open document's links are counted from what the editor holds.
    if (WikiIndex::pathKey(path) == documentKey) continue;
    const WikiNote* note = wikiIndex_->note(path);
    if (!note) continue;
    QJsonArray edits;
    for (const WikiLinkRef& link : note->links) {
      if (link.note.isEmpty()) continue;
      bool blocked = false;
      bool unreachable = false;
      const QString next = retargetLink(*before, *after, moves, link.note, path, &blocked, &unreachable);
      if (blocked) ++plan.blocked;
      if (unreachable) ++plan.unreachable;
      if (next.isEmpty()) continue;
      edits.append(QJsonObject{{"id", link.id}, {"note", link.note}, {"target", next}});
    }
    if (edits.isEmpty()) continue;
    const QString file = WikiIndex::movedPath(path, moves);
    plan.edits.insert(file, edits);
    plan.files << file;
    plan.count += int(edits.size());
  }
  if (!documentKey.isEmpty() && wikiIndex_->isInside(documentPath_) && !compositionActive()) {
    collectDraft(false);
    int count = 0;
    for (const WikiLinkRef& link : WikiIndex::linksFrom(bridge::wikiScan(currentMarkdown()))) {
      if (link.note.isEmpty()) continue;
      bool blocked = false;
      bool unreachable = false;
      if (!retargetLink(*before, *after, moves, link.note, documentPath_, &blocked, &unreachable).isEmpty()) ++count;
      if (blocked) ++plan.blocked;
      if (unreachable) ++plan.unreachable;
    }
    if (count > 0) {
      plan.files << WikiIndex::movedPath(documentPath_, moves);
      plan.count += count;
    }
  }
  std::sort(plan.files.begin(), plan.files.end(),
            [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
  return plan;
}

bool MainWindow::confirmWikiRename(const WikiRename& plan, const QString& name, bool move) {
  QStringList files;
  for (const QString& file : plan.files) files << QStringLiteral("· ") + folderRelative(file);
  const QString message = ui::tr("其他笔记里有指向“%1”的链接。").arg(name) + QLatin1Char('\n') +
                          ui::tr("将更新 %1中的 %2：")
                              .arg(ui::tr("%n 个文件", int(plan.files.size())), ui::tr("%n 处引用", plan.count)) +
                          QStringLiteral("\n\n") + files.join(QLatin1Char('\n'));
  return ask(move ? ui::tr("移动笔记") : ui::tr("重命名笔记"), message, ui::tr("更新链接"), ui::tr("取消")) == 2;
}

bool MainWindow::confirmWikiPlan(const WikiRename& plan, const QString& name, const QString& newName, bool move,
                                 bool* update) {
  *update = false;
  // A name links cannot spell, links no spelling can keep on their note, or
  // links the index has not read yet: say so before anything else is asked.
  if (plan.blocked > 0 || plan.unreachable > 0 || plan.incomplete != WikiRename::Incomplete::None) {
    QString message;
    if (plan.incomplete != WikiRename::Incomplete::None)
      message += (plan.incomplete == WikiRename::Incomplete::Truncated
                      ? ui::tr("这个文件夹的笔记太多，链接索引只收录了一部分。")
                      : ui::tr("链接索引还在建立中。")) +
                 QLatin1Char('\n') + ui::tr("未收录的笔记里指向“%1”的链接不会自动更新。").arg(name) +
                 QStringLiteral("\n\n");
    if (plan.blocked > 0)
      message += ui::tr("“%1”含有 #、[、] 或 |，链接里写不出这个名称。").arg(newName) + QLatin1Char('\n') +
                 ui::tr("指向它的 %n 处引用无法自动更新，之后会找不到这篇笔记。", plan.blocked) +
                 QStringLiteral("\n\n");
    if (plan.unreachable > 0)
      message += ui::tr("文件夹顶层和子文件夹里有同名笔记，链接写不出只指向“%1”的名称。").arg(name) + QLatin1Char('\n') +
                 ui::tr("%n 处引用无法自动更新，之后会指向另一篇同名笔记。", plan.unreachable) +
                 QStringLiteral("\n\n");
    message += ui::tr("仍要继续吗？");
    if (ask(move ? ui::tr("移动笔记") : ui::tr("重命名笔记"), message,
            move ? ui::tr("仍然移动") : ui::tr("仍然重命名"), ui::tr("取消")) != 2)
      return false;
  }
  if (!plan.files.isEmpty()) {
    if (!confirmWikiRename(plan, name, move)) return false;
    *update = true;
  }
  return true;
}

int MainWindow::retargetOpenDocument(const WikiRename& plan) {
  if (documentPath_.isEmpty() || !plan.retarget || plan.document.isEmpty() || compositionActive()) return 0;
  // A document outside the opened folder is not one of its notes: the
  // confirmation never listed it, so it is neither changed nor saved.
  if (!wikiIndex_ || !wikiIndex_->isInside(plan.document)) return 0;
  collectDraft(false);
  const bool wasDirty = dirty_;
  const QString from = plan.document;
  int changed = 0;
  if (documentMode_) {
    changed = documentView_->retargetWikiLinks([&](const QString& label) {
      const QString note = WikiIndex::splitLabel(label).first;
      return note.isEmpty() ? QString() : plan.retarget(note, from);
    });
  } else {
    const QString text = sourceView_->toPlainText();
    const QVector<WikiLinkRef> links = WikiIndex::linksFrom(bridge::wikiScan(text));
    QJsonArray edits;
    for (const WikiLinkRef& link : links) {
      if (link.note.isEmpty()) continue;
      const QString next = plan.retarget(link.note, from);
      if (!next.isEmpty()) edits.append(QJsonObject{{"id", link.id}, {"note", link.note}, {"target", next}});
    }
    if (!edits.isEmpty()) {
      const QJsonObject rewritten = bridge::wikiRewrite(text, edits);
      changed = rewritten.value("changed").toInt();
      if (changed > 0) {
        const QString content = rewritten.value("content").toString();
        // Link by link, so the caret and undo history stay; the whole changed
        // stretch only if the texts cannot be lined up.
        if (!replaceWikiLinks(sourceView_, text, content, links)) replaceChangedText(sourceView_, content);
      }
    }
  }
  if (changed == 0) return 0;
  collectDraft(false);
  // A document without other changes is saved, so the folder matches;
  // unsaved edits (or a failed/cancelled save) stay unsaved with updated links.
  if (!wasDirty) {
    if (!save() && dirty_) {
      savedFeedback_ = false;
      refreshIdentity();
      refreshBacklinkCount();
    }
  } else {
    noteDocumentEdited();
  }
  return changed;
}

void MainWindow::applyWikiRename(const WikiRename& plan) {
  QStringList failures;
  const QString documentKey = documentPath_.isEmpty() ? QString() : WikiIndex::pathKey(documentPath_);
  for (const QString& file : plan.files) {
    if (WikiIndex::pathKey(file) == documentKey) continue;
    const QJsonObject result = bridge::wikiRewriteFile(file, plan.edits.value(file));
    const QString code = result.value("code").toString();
    // The open document under another name: the core never overwrites it, and
    // its links are updated in the editor below.
    if (code == QStringLiteral("DOCUMENT_OPEN")) continue;
    const int skipped = result.value("skipped").toInt();
    if (result.value("ok").toBool() && skipped == 0) {
      wikiIndex_->updateFile(file);
      continue;
    }
    // Changed on disk since the plan (or a link no longer where it was): the
    // core wrote nothing, and the user hears which file kept its old links.
    QString why = result.value("message").toString();
    if (code == QStringLiteral("FILE_CHANGED") || result.value("ok").toBool())
      why = ui::tr("文件在此期间被修改，%n 处引用没有更新", qMax(1, skipped));
    failures << ui::tr("%1：%2").arg(folderRelative(file), why);
    wikiIndex_->updateFile(file);
  }
  retargetOpenDocument(plan);
  if (!failures.isEmpty()) {
    ask(ui::tr("部分链接没有更新"),
        ui::tr("这些文件里的链接没有更新，仍是原来的名称：") + QStringLiteral("\n\n") + failures.join(QLatin1Char('\n')),
        ui::tr("知道了"), QString());
  }
}

QVector<QPair<QString, QString>> MainWindow::renameMoves(const QJsonObject& inspected) {
  // The core's canonical paths: the same form as the index's own root.
  return {{WikiIndex::normalizedPath(inspected.value("path").toString()),
           WikiIndex::normalizedPath(inspected.value("target").toString())}};
}

QJsonObject MainWindow::renameWithLinks(const QString& path, const QString& newName) {
  if (isBusy()) return renameEntry(path, newName);
  // A name that cannot be used, or one already taken, fails here: nothing is
  // asked about links that would never be updated.
  const QJsonObject inspected = bridge::inspectRename(path, newName);
  if (!inspected.value("ok").toBool()) return inspected;
  return renameWithPlan(path, newName, planWikiRename(renameMoves(inspected)));
}

QJsonObject MainWindow::renameWithPlan(const QString& path, const QString& newName, const WikiRename& plan) {
  const QString oldName = QFileInfo(FileTreePanel::normalizedPath(path)).fileName();
  bool update = false;
  if (oldName != newName && !confirmWikiPlan(plan, oldName, newName, false, &update))
    return QJsonObject{{"ok", false}, {"code", "CANCELLED"}, {"message", QString()}};
  const QJsonObject result = renameEntry(path, newName);
  if (!result.value("ok").toBool()) return result;
  wikiIndex_->applyMoves(plan.moves);
  if (update) applyWikiRename(plan);
  wikiIndex_->refresh();
  refreshBacklinks();
  return result;
}

void MainWindow::openWikiLink(const QString& label) {
  // Only a switch the user confirms may leave a place to go once it opens.
  wikiReveal_ = WikiReveal();
  const auto parts = WikiIndex::splitLabel(label);
  const QString note = parts.first;
  const QString heading = parts.second;
  if (note.isEmpty()) {
    if (!heading.isEmpty()) revealHeadingNamed(heading);
    return;
  }
  if (wikiIndex_->root().isEmpty() || !wikiIndex_->ready()) {
    showError(ui::tr("正在建立链接索引，请稍后再试。"));
    return;
  }
  const QString target = wikiIndex_->resolve(note, documentPath_);
  if (!target.isEmpty() && WikiIndex::samePath(target, documentPath_)) {
    if (!heading.isEmpty()) revealHeadingNamed(heading);
    return;
  }
  if (target.isEmpty()) {
    // A note that does not exist yet: offer to create it beside this one, or
    // in the folder the link names, which must exist inside the open folder.
    QString name = note;
    name.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString root = WikiIndex::normalizedPath(wikiIndex_->root());
    QString folder = QFileInfo(FileTreePanel::normalizedPath(documentPath_)).absolutePath();
    const int slash = name.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) {
      const QString named = name.left(slash);
      // Never outside the open folder: no "..", no absolute path or drive.
      bool outside = named.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(named) ||
                     named.contains(QLatin1Char(':'));
      QStringList segments;
      for (const QString& segment : named.split(QLatin1Char('/'))) {
        if (segment.trimmed() == QStringLiteral("..")) outside = true;
        else if (!segment.isEmpty() && segment != QStringLiteral(".")) segments << segment;
      }
      if (outside) {
        showError(ui::tr("链接里的文件夹“%1”不在打开的文件夹内，无法在那里新建笔记。").arg(named));
        return;
      }
      folder = segments.isEmpty() ? root : QDir(root).filePath(segments.join(QLatin1Char('/')));
      if (!QFileInfo(folder).isDir()) {
        // Never quietly somewhere else: the user makes the folder first.
        showError(ui::tr("文件夹“%1”不存在。请先在文件列表里新建这个文件夹，再按住 Ctrl 点击链接新建笔记。")
                      .arg(segments.join(QLatin1Char('/'))));
        return;
      }
      name = name.mid(slash + 1);
    }
    for (const QLatin1String extension : {QLatin1String(".markdown"), QLatin1String(".md")})
      if (name.endsWith(extension, Qt::CaseInsensitive)) name.chop(extension.size());
    name = name.trimmed();
    if (name.isEmpty()) return;
    // Where the note would really land, symbolic links and junctions followed:
    // the open folder itself or a folder inside it.
    const QString canonicalRoot = WikiIndex::normalizedPath(QFileInfo(root).canonicalFilePath());
    const QString canonical = WikiIndex::normalizedPath(QFileInfo(folder).canonicalFilePath());
    if (canonicalRoot.isEmpty() || canonical.isEmpty() || !WikiIndex::isWithin(canonical, canonicalRoot)) {
      showError(ui::tr("“%1”不在打开的文件夹内，无法在那里新建笔记。").arg(QFileInfo(folder).fileName()));
      return;
    }
    QString where;
    if (WikiIndex::samePath(canonical, canonicalRoot)) {
      where = QFileInfo(canonicalRoot).fileName();
      if (where.isEmpty()) where = canonicalRoot;
    } else {
      where = canonical.mid(canonicalRoot.endsWith(QLatin1Char('/')) ? canonicalRoot.size() : canonicalRoot.size() + 1);
    }
    if (ask(ui::tr("新建笔记"), ui::tr("“%1”还不存在。要在“%2”里新建这篇笔记吗？").arg(name, where),
            ui::tr("新建"), ui::tr("取消")) != 2)
      return;
    const QString fileName = name + QStringLiteral(".md");
    afterConfirmedSwitch([this, canonical, fileName](quint64) {
      const QJsonObject created = bridge::createMarkdown(canonical, fileName);
      if (!created.value("ok").toBool()) {
        showError(created.value("message").toString());
        return;
      }
      const QString path = created.value("path").toString();
      wikiIndex_->updateFile(created.value("realPath").toString(path));
      startOpen([path] { return bridge::openDocument(path); }, openSourceByDefault());
    });
    return;
  }
  afterConfirmedSwitch([this, target, heading](quint64) {
    wikiReveal_ = WikiReveal{target, heading, -1, -1, 0, QString()};
    startOpen([target] { return bridge::openDocument(target); }, openSourceByDefault());
  });
}

void MainWindow::openBacklink(const WikiBacklink& backlink) {
  if (isAsyncBusy() || modalOpen_) return;
  const QString label = backlink.link.heading.isEmpty()
      ? backlink.link.note : backlink.link.note + QLatin1Char('#') + backlink.link.heading;
  const WikiReveal reveal{backlink.path, QString(), backlink.link.id, backlink.link.line, backlink.link.column, label};
  // Only a switch the user confirms may leave a place to go once it opens.
  wikiReveal_ = WikiReveal();
  if (!documentPath_.isEmpty() && WikiIndex::samePath(backlink.path, documentPath_)) {
    wikiReveal_ = reveal;
    revealPendingWikiTarget();
    return;
  }
  // Opened from the source view, the note opens there too, its link selected.
  const QString path = backlink.path;
  const bool sourceMode = !documentMode_;
  afterConfirmedSwitch([this, reveal, path, sourceMode](quint64) {
    wikiReveal_ = reveal;
    startOpen([path] { return bridge::openDocument(path); }, sourceMode || openSourceByDefault());
  });
}

void MainWindow::revealPendingWikiTarget(int attempt) {
  if (wikiReveal_.path.isEmpty()) return;
  if (isAsyncBusy() || compositionActive()) {
    if (attempt < 200) QTimer::singleShot(25, this, [this, attempt] { revealPendingWikiTarget(attempt + 1); });
    else wikiReveal_ = WikiReveal();
    return;
  }
  const WikiReveal reveal = std::exchange(wikiReveal_, WikiReveal());
  if (documentPath_.isEmpty() || !WikiIndex::samePath(reveal.path, documentPath_)) return;
  if (!reveal.heading.isEmpty()) {
    revealHeadingNamed(reveal.heading);
    return;
  }
  if (reveal.line < 0) return;
  if (documentMode_) {
    documentView_->revealWikiLink(reveal.linkId, reveal.label);
    documentView_->setFocus();
    return;
  }
  const QTextBlock block = sourceView_->document()->findBlockByNumber(reveal.line);
  if (!block.isValid()) return;
  QTextCursor cursor(block);
  const int start = qBound(0, reveal.column + sourceColumnOffset(block), qMax(0, block.length() - 1));
  cursor.setPosition(block.position() + start);
  const int close = block.text().indexOf(QStringLiteral("]]"), start);
  if (close >= 0) cursor.setPosition(block.position() + close + 2, QTextCursor::KeepAnchor);
  sourceView_->setTextCursor(cursor);
  sourceView_->ensureCursorVisible();
  sourceView_->setFocus();
}

bool MainWindow::revealHeadingNamed(const QString& heading) {
  if (documentPath_.isEmpty()) return false;
  collectDraft(false);
  refreshOutlineForDraft(true);
  const QString wanted = heading.simplified().toCaseFolded();
  int found = -1;
  for (int i = 0; i < headings_.size() && found < 0; ++i)
    if (headings_[i].toObject().value("text").toString().simplified().toCaseFolded() == wanted) found = i;
  // Outline ids, with or without their "heading-" prefix, normalized the way
  // the outline makes them (what completion writes for awkward headings).
  // The prefix comes off the text as written: folding first would turn ß into
  // ss before the outline's own (lower-case) rule sees it.
  QString slug = heading.trimmed();
  if (slug.startsWith(QStringLiteral("heading-"), Qt::CaseInsensitive)) slug.remove(0, 8);
  const QString wantedId = QStringLiteral("heading-") + WikiIndex::headingSlug(slug);
  for (int i = 0; i < headings_.size() && found < 0; ++i) {
    const QString id = headings_[i].toObject().value("id").toString();
    if (id.compare(QStringLiteral("heading-") + wanted, Qt::CaseInsensitive) == 0 ||
        id.compare(wantedId, Qt::CaseInsensitive) == 0)
      found = i;
  }
  if (found < 0) return false;
  if (documentMode_) {
    documentView_->revealHeading(found);
    documentView_->setFocus();
  } else if (found < sourceHeadingPositions_.size()) {
    QTextCursor cursor(sourceView_->document());
    cursor.setPosition(qBound(0, sourceHeadingPositions_.at(found), sourceView_->document()->characterCount() - 1));
    sourceView_->setTextCursor(cursor);
    sourceView_->ensureCursorVisible();
    sourceView_->setFocus();
  }
  updateActiveHeading();
  return true;
}

void MainWindow::refreshBacklinks() {
  if (!backlinksPopup_ || !wikiIndex_) return;
  // The top bar's count follows the index; so does the card while it is open.
  QVector<WikiBacklink> backlinks;
  if (!documentPath_.isEmpty() && !wikiIndex_->root().isEmpty() && wikiIndex_->ready())
    backlinks = wikiIndex_->backlinks(documentPath_);
  backlinkCount_ = int(backlinks.size());
  backlinkCountPath_ = documentPath_;
  if (backlinksPopup_->isVisible()) {
    if (backlinks.isEmpty()) backlinksPopup_->dismiss();
    else backlinksPopup_->setBacklinks(backlinks, wikiIndex_->truncated());
  }
  refreshBacklinkCount();
}

void MainWindow::refreshBacklinkCount() {
  if (!toolbar_) return;
  // Only beside the steady states ("Markdown document", unsaved, saved), for
  // the document it was counted for; never while opening, saving or failing.
  const bool steady = !opening_ && !busy_ && failure_.isEmpty() && !(dirty_ && autoSavePaused());
  const bool current = !documentPath_.isEmpty() && backlinkCountPath_ == documentPath_;
  toolbar_->setBacklinkCount(steady && current ? backlinkCount_ : 0);
}

void MainWindow::toggleBacklinks() {
  if (backlinksPopup_->isVisible()) {
    backlinksPopup_->dismiss();
    return;
  }
  // The press on the count that just closed the card is not a new request.
  if (backlinksPopup_->takeClosedByAnchorPress()) return;
  if (modalOpen_ || isAsyncBusy() || documentPath_.isEmpty() || toolbar_->backlinkCount() == 0) return;
  const QVector<WikiBacklink> backlinks = wikiIndex_->backlinks(documentPath_);
  if (backlinks.isEmpty()) return;
  // An auto-hidden top bar comes back to hold the count the card hangs from.
  revealToolbar();
  backlinksPopup_->setBacklinks(backlinks, wikiIndex_->truncated());
  backlinksPopup_->open(toolbar_->backlinksButton());
}
