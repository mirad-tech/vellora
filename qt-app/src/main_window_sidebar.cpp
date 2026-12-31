#include "main_window.h"

#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPropertyAnimation>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QTimer>
#include <QVariantAnimation>
#include <utility>

#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "heap_trim.h"
#include "motion.h"
#include "revisions.h"
#include "source_view.h"
#include "ui_text.h"
#include "wiki_index.h"

void MainWindow::invalidateHiddenOutline() {
  if (!outline_->isVisible() && outlineMarkdown_ != draftMarkdown_) {
    outlineMarkdown_.clear();
    outlineSynced_ = false;
  }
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


void MainWindow::dockSidebar() {
  if (sideFloating_) return;
  const QPointer<DocumentView> view(documentView_);
  if (view) view->beginInternalLayout();
  side_->setFloating(false);
  side_->setFixedWidth(232);
  if (bodyLayout_->indexOf(side_) < 0) bodyLayout_->insertWidget(0, side_);
  bodyLayout_->activate();
  if (view) view->endInternalLayout();
}

int MainWindow::floatingToolbarInset() const {
  return toolbarFloating_ && !toolbarHidden_ ? theme::toolbarHeight() : 0;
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
    auto animateTransition = [&](int slotFrom, int slotTo, auto target, std::function<void()> done) {
      side_->setMinimumWidth(0);
      side_->setMaximumWidth(QWIDGETSIZE_MAX);
      side_->raise();
      runSidebarMotion(slotFrom, slotTo, [this, from, target](qreal t, int) {
        const QRect to = target();
        auto mix = [t](int a, int b) { return qRound(a + (b - a) * t); };
        side_->setGeometry(mix(from.x(), to.x()), mix(from.y(), to.y()),
                           mix(from.width(), to.width()), mix(from.height(), to.height()));
      }, std::move(done));
    };
    if (floating) {
      const QPointer<DocumentView> view(documentView_);
      if (view) view->beginInternalLayout();
      bodyLayout_->removeWidget(side_);
      side_->setFloating(true);
      side_->setVisible(wasVisible);
      bodyLayout_->activate();
      if (view) view->endInternalLayout();
      if (animate) {
        animateTransition(from.width(), 0, [this] { return floatingSidebarRect(); },
                          [this] { if (sideFloating_) side_->setFixedWidth(248); });
      }
    } else if (animate) {
      animateTransition(0, 232, [this] { return QRect(0, 0, 232, body_->height()); },
                        [this] { dockSidebar(); });
    } else {
      side_->setVisible(wasVisible);
      dockSidebar();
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
  if (!visible && side_->isAncestorOf(QApplication::focusWidget())) focusActiveView();
  // Docked and still on its way: the way back starts where it is, not at
  // the end it was heading for.
  const SidebarCarry carry = sideFloating_ ? SidebarCarry(-1, 0) : takeSidebarCarry();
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
    }, [leaving] { if (leaving) leaving->deleteLater(); }, true, carry);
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
      }, [this] { dockSidebar(); }, true, carry);
    }
    sidebarShown();
  }
  positionSearchPanel();
  if (remember) saveWorkspace();
}

QRect MainWindow::floatingSidebarRect() const {
  const int inset = floatingToolbarInset();
  return QRect(12, 8 + inset, qMin(248, qMax(0, body_->width() - 24)), qMax(0, body_->height() - 16 - inset));
}

MainWindow::SidebarCarry MainWindow::takeSidebarCarry() const {
  auto* spring = dynamic_cast<motion::SpringAnimation*>(sideMotion_.data());
  if (!sideMotionDocked_ || !spring || spring->state() != QAbstractAnimation::Running || !sideSlot_)
    return SidebarCarry(-1, 0);
  return SidebarCarry(sideSlot_->width(), spring->velocity() * (sideSlotTo_ - sideSlotFrom_));
}

void MainWindow::runSidebarMotion(int slotFrom, int slotTo, std::function<void(qreal, int)> frame,
                                  std::function<void()> done, bool docked, SidebarCarry carry) {
  finishSidebarMotion();
  if (!surfaceMotionEnabled() || !isVisible() || !body_->isVisible()) {
    if (done) done();
    return;
  }
  // The document only moves aside while the slot opens or closes: draw it
  // from one picture instead of painting it every frame.
  if (docked && documentView_) documentView_->beginMotionSnapshot();
  if (documentView_) {
    sidebarLayoutView_ = documentView_;
    sidebarLayoutView_->beginInternalLayout();
  }
  if (!sideSlot_) {
    sideSlot_ = new QWidget(body_);
    sideSlot_->setObjectName(QStringLiteral("sidebarSlot"));
    sideSlot_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  }
  // Picking up a motion turned round part way: from its slot, at its speed.
  const int span = slotTo - slotFrom;
  const double startAt = carry.slot >= 0 && span ? qBound(0.0, double(carry.slot - slotFrom) / span, 1.0) : 0.0;
  const double startSpeed = carry.slot >= 0 && span ? carry.speed / span : 0.0;
  sideSlotFrom_ = slotFrom;
  sideSlotTo_ = slotTo;
  sideMotionDocked_ = docked;
  sideSlot_->setFixedWidth(qRound(slotFrom + span * startAt));
  bodyLayout_->insertWidget(0, sideSlot_);
  sideSlot_->show();
  sideMotionDone_ = std::move(done);
  // Opening glides in; closing takes the shorter exit spring.
  auto* motion = new motion::SpringAnimation(this, slotTo < slotFrom ? motion::kGlideExit : motion::kGlide);
  motion->setObjectName(QStringLiteral("sidebarMotion"));
  auto step = [this, slotFrom, slotTo, frame](qreal t) {
    const int slot = qRound(slotFrom + (slotTo - slotFrom) * t);
    if (sideSlot_) sideSlot_->setFixedWidth(slot);
    bodyLayout_->activate();
    if (frame) frame(t, slot);
  };
  connect(motion, &QVariantAnimation::valueChanged, this, [step](const QVariant& value) { step(value.toReal()); });
  connect(motion, &QVariantAnimation::finished, this, [this] { finishSidebarMotion(); });
  connect(motion, &QVariantAnimation::finished, motion, &QObject::deleteLater);
  sideMotion_ = motion;
  step(startAt);
  motion->animateFrom(startAt, startSpeed, 1.0);
}

void MainWindow::finishSidebarMotion() {
  if (QVariantAnimation* motion = sideMotion_) {
    sideMotion_.clear();
    motion->stop();
    motion->deleteLater();
  }
  if (sideSlot_ && bodyLayout_->indexOf(sideSlot_) >= 0) {
    bodyLayout_->removeWidget(sideSlot_);
    sideSlot_->hide();
  }
  if (auto done = std::exchange(sideMotionDone_, {})) done();
  if (bodyLayout_) bodyLayout_->activate();
  if (documentView_) documentView_->endMotionSnapshot();
  if (QPointer<DocumentView> view = std::exchange(sidebarLayoutView_, {})) view->endInternalLayout();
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
  QString other;
  switch (fileTree_->addRoot(info.absoluteFilePath(), true, &other)) {
    case RootsPanel::AddResult::Inside:
      showError(ui::tr("“%1”在侧边栏的“%2”里面，已经能看到了。")
                    .arg(QDir::toNativeSeparators(info.absoluteFilePath()), QDir::toNativeSeparators(other)));
      return;
    case RootsPanel::AddResult::Contains:
      showError(ui::tr("“%1”包含侧边栏里已有的“%2”。请先把“%2”从侧边栏移除。")
                    .arg(QDir::toNativeSeparators(info.absoluteFilePath()), QDir::toNativeSeparators(other)));
      return;
    default: break;
  }
  if (FileTreePanel* panel = fileTree_->panelFor(info.absoluteFilePath())) panel->setCollapsed(false);
  showFiles(false);
  saveWorkspace();
}

void MainWindow::chooseFolder() {
  if (modalOpen_) return;
  QString folder;
  {
    QScopedValueRollback<bool> modal(modalOpen_, true);
    QString start = fileTree_->activeRoot();
    if (!start.isEmpty()) start = QFileInfo(start).absolutePath();
    if (start.isEmpty() && !documentPath_.isEmpty())
      start = QFileInfo(FileTreePanel::normalizedPath(documentPath_)).absolutePath();
    folder = QFileDialog::getExistingDirectory(this, ui::tr("添加文件夹"), start);
  }
  restoreFocusAfterDialog();
  if (!folder.isEmpty()) openFolder(folder);
}

void MainWindow::openFromTree(const QString& path) {
  if (path.isEmpty()) return;
  if (sideFloating_) setSidebarVisible(false, false);
  if (!documentPath_.isEmpty() && FileTreePanel::samePath(path, documentPath_)) return;
  // Ctrl+click: in a new tab.
  openPath(path, false, true, QApplication::keyboardModifiers().testFlag(Qt::ControlModifier));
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
  while (!pendingRenames_.isEmpty() && !isBusy() && !exportJob_) {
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
    WikiIndex* index = wikiIndexFor(next.path);
    const bool reuse = next.planned && next.plan.index == index && next.revision == index->revision() &&
                       next.document == documentPath_;
    const WikiRename plan = reuse ? next.plan : planWikiRename(renameMoves(inspected), index);
    // A rename that asks about wiki links asks outside the input event.
    if (!showErrors && (!plan.files.isEmpty() || plan.blocked > 0 || plan.unreachable > 0 ||
                        plan.incomplete != WikiRename::Incomplete::None)) {
      PendingRename& waiting = pendingRenames_.first();
      waiting.plan = plan;
      waiting.planned = true;
      waiting.revision = index->revision();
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
    if (!pendingDelete_.isEmpty() && pendingRenames_.isEmpty() && pendingErrors_.isEmpty() && !isBusy() &&
        !exportJob_) {
      deleteEntry(std::exchange(pendingDelete_, QString()));
    }
    if (!pendingMovePath_.isEmpty() && pendingRenames_.isEmpty() && pendingErrors_.isEmpty() &&
        pendingDelete_.isEmpty() && !isBusy() && !exportJob_) {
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
    // Kept while it is open, in the shown tab or another one.
    if (keepCurrent && (FileTreePanel::samePath(fresh, documentPath_) || tabIndexOf(fresh) >= 0)) {
      kept << fresh;
      continue;
    }
    // The core removes it only while it is still an empty regular file.
    bridge::removeEmptyMarkdown(fresh);
    if (!QFileInfo::exists(fresh)) wikiIndexFor(fresh)->removePath(fresh);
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
  const bool warnLinks = !folder && links > 0;
  // Into another sidebar folder: [[links]] only find notes in their own
  // folder, so the notes left behind lose their links to what moves.
  int lostLinks = 0;
  const FileTreePanel* from = fileTree_->panelFor(path);
  const FileTreePanel* into = fileTree_->panelFor(directory);
  WikiIndex* sourceIndex = wikiIndexFor(path);
  if (from && into && from != into && sourceIndex->ready()) {
    const QVector<QPair<QString, QString>> moves = renameMoves(target);
    const auto moved = [&](const QString& note) {
      return WikiIndex::pathKey(WikiIndex::movedPath(note, moves)) != WikiIndex::pathKey(note);
    };
    for (const QString& note : sourceIndex->paths()) {
      if (!moved(note)) continue;
      for (const WikiBacklink& link : sourceIndex->backlinks(note))
        if (!moved(link.path)) ++lostLinks;
    }
  }
  if (lostLinks > 0) {
    const QString message =
        ui::tr("这个文件夹里有 %1 处链接指向“%2”。链接只在同一个侧边栏文件夹里查找，移到“%3”后，这些链接会失效。\n\n要继续移动吗？")
            .arg(lostLinks)
            .arg(target.value("name").toString(), QFileInfo(into->rootPath()).fileName());
    if (ask(folder ? ui::tr("移动文件夹") : ui::tr("移动文件"), message, ui::tr("仍然移动"), ui::tr("取消")) != 2) return;
  }
  // Settings > Editing: a drag is confirmed before anything moves, unless a
  // warning already asks about this move.
  if (preferences_.confirmMove && !warnLinks && lostLinks == 0) {
    const QString into = folderRelative(
        QFileInfo(FileTreePanel::normalizedPath(target.value("target").toString())).absolutePath(), wikiIndexFor(directory));
    const QString message =
        (folder ? ui::tr("要把文件夹“%1”移到“%2”吗？") : ui::tr("要把“%1”移到“%2”吗？"))
            .arg(target.value("name").toString(), QDir::toNativeSeparators(into)) +
        QStringLiteral("\n\n") + ui::tr("可以在设置里关闭移动前的确认。");
    if (ask(folder ? ui::tr("移动文件夹") : ui::tr("移动文件"), message, ui::tr("移动"), ui::tr("取消")) != 2) return;
  }
  if (warnLinks) {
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
  const WikiRename plan = planWikiRename(renameMoves(target), wikiIndexFor(path));
  bool update = false;
  // Links would have to spell the folder too: name the path inside the open
  // folder, where the # [ ] or | is, not just the moved file's name.
  const QString movedName = target.value("name").toString();
  const QString spelled = folderRelative(WikiIndex::normalizedPath(target.value("target").toString()), plan.index);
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
  // Guarded: a save or prompt below may let the folder be removed meanwhile.
  const QPointer<WikiIndex> index = plan.index ? plan.index.data() : wikiIndexFor(path);
  // Into another sidebar folder, this drops it from the source folder's index.
  if (index) index->applyMoves(plan.moves);
  retargetSessionPath(result.value("sessionPath").toString());
  retargetInactiveTabs(result.value("parked").toArray(), path, result.value("path").toString());
  if (update) applyWikiRename(plan);
  if (index) index->refresh();
  // That folder's index lists it once it has looked again.
  WikiIndex* destination = wikiIndexFor(directory);
  if (destination != index) destination->refresh();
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
  // Tabs in the background whose unsaved changes are in this file or folder.
  QStringList unsavedTabs;
  const QString removing = target.value("path").toString();
  for (int i = 0; i < tabCount(); ++i) {
    const QString open = tabPath(i);
    if (i == activeTab_ || open.isEmpty() || !tabDirty(i)) continue;
    const bool affected = FileTreePanel::samePath(open, removing) || FileTreePanel::samePath(open, path) ||
                          (folder && (FileTreePanel::isInside(open, removing) || FileTreePanel::isInside(open, path)));
    if (affected) unsavedTabs << QFileInfo(FileTreePanel::normalizedPath(open)).fileName();
  }
  // Only the shown tab's changes are given up; background tabs keep theirs.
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
  if (!unsavedTabs.isEmpty())
    message += ui::tr("\n\n其他标签中的“%1”有未保存的更改。删除后这些标签会保留更改，但只能另存为或在原位置重新创建。")
                   .arg(unsavedTabs.join(ui::tr("”、“")));
  const QString title = folder ? ui::tr("删除文件夹") : ui::tr("删除文件");
  const QString primary = unsaved ? ui::tr("放弃更改并删除") : permanent ? ui::tr("永久删除") : ui::tr("删除");
  enum class Deletion { Cancel, KeepHistory, ClearHistory };
  const auto confirm = [&](const QString& heading, QString text, const QString& label, bool permanentDelete) {
    if (permanentDelete && settingsEnabled_ && revisions::hasHistory(removing.isEmpty() ? path : removing, folder)) {
      text += ui::tr("\n\n永久删除时，可以保留或清除本机的历史版本。");
      const int answer = ask(heading, text, ui::tr("删除并清除历史"), ui::tr("取消"), true, ui::tr("删除并保留历史"));
      if (answer == 2) return Deletion::ClearHistory;
      return answer == 3 ? Deletion::KeepHistory : Deletion::Cancel;
    }
    return ask(heading, text, label, ui::tr("取消"), true) == 2 ? Deletion::KeepHistory : Deletion::Cancel;
  };
  const auto choice = confirm(title, message, primary, permanent);
  if (choice == Deletion::Cancel) return;
  QJsonObject result = removeEntry(path, permanent, choice == Deletion::ClearHistory);
  if (!result.value("ok").toBool() && result.value("code").toString() == QStringLiteral("RECYCLE_UNAVAILABLE")) {
    const QString again = ui::trTrash("“%1”所在的位置不支持回收站，或者内容太大，回收站放不下。\n\n"
                                      "要永久删除吗？永久删除后无法恢复。").arg(name);
    const auto retry = confirm(ui::trTrash("无法移到回收站"), again, ui::tr("永久删除"), true);
    if (retry == Deletion::Cancel) return;
    result = removeEntry(path, true, retry == Deletion::ClearHistory);
  }
  if (!result.value("ok").toBool()) showError(result.value("message").toString());
}

QJsonObject MainWindow::removeEntry(const QString& path, bool permanent, bool clearHistory) {
  QJsonObject result;
  const bool folder = QFileInfo(path).isDir();
  const auto legacy = permanent && clearHistory && folder
                          ? revisions::legacyBucketsForDirectory(path) : QStringList{};
  {
    // The shell may dispatch window messages while it works. Nothing may save,
    // open or prompt meanwhile: the core holds the session lock.
    QScopedValueRollback<bool> modal(modalOpen_, true);
    result = runTreeMutation(folder, QString(),
                             [&] { return bridge::deleteEntry(path, permanent); });
  }
  if (!result.value("ok").toBool()) return result;
  pruneFreshFiles(path, result.value("path").toString());
  // The core's canonical path is the form the index holds; the panel's too.
  const QString removed = result.value("path").toString();
  if (permanent && clearHistory && settingsEnabled_) {
    const QString key = removed.isEmpty() ? path : removed;
    if (folder) revisions::clearForDirectory(key, legacy);
    else revisions::clear(key);
  }
  WikiIndex* index = wikiIndexFor(path);
  if (!removed.isEmpty()) index->removePath(removed);
  index->removePath(path);
  index->refresh();
  // Remove clean siblings before selecting a replacement for the shown tab.
  closeDeletedTabs(removed.isEmpty() ? path : removed);
  if (result.value("closedSession").toBool()) {
    if (tabCount() > 1) dropShownTab();
    else closeDeletedDocument();
  }
  rememberLastFile();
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

void MainWindow::createAndOpenMarkdown(const QString& directory, const QString& fileName,
                                       bool trackFresh, bool sourceMode) {
  if (isAsyncBusy() || isOperationBusy() || exportJob_ || !pendingRenames_.isEmpty() || externalPromptOpen_) return;
  afterConfirmedSwitch([this, directory, fileName, trackFresh, sourceMode](quint64) {
    if (!tabSwitchAllowed()) return;
    const QJsonObject result = bridge::createMarkdown(directory, fileName);
    if (!result.value("ok").toBool()) {
      showError(result.value("message").toString());
      return;
    }
    const QString path = result.value("path").toString();
    const QString real = result.value("realPath").toString(path);
    wikiIndexFor(real)->updateFile(real);
    if (trackFresh) {
      // Removed again if it is left empty: switched away from, not opened, or closed.
      freshFiles_ << real;
      pendingTreeRename_ = path;
      pendingTreeRenameReal_ = real;
    }
    // The switch was confirmed above, so open it directly, as chooseFile() does.
    // Replacing the shown document, it goes into the tab's history.
    noteHistory(path);
    startOpenFile(path, sourceMode);
    if (!opening_ && !FileTreePanel::samePath(documentPath_, path) && tabIndexOf(path) < 0) {
      if (pendingTreeRename_ == path && pendingTreeRenameReal_ == real) {
        pendingTreeRename_.clear();
        pendingTreeRenameReal_.clear();
      }
      freshFiles_.removeAll(real);
      bridge::removeEmptyMarkdown(real);
      if (!QFileInfo::exists(real)) wikiIndexFor(real)->removePath(real);
    }
  });
}

void MainWindow::createFileIn(const QString& directory) {
  if (directory.isEmpty()) return;
  // Ask before anything touches the disk: a declined switch leaves no file.
  createAndOpenMarkdown(directory, QString(), true, false);
}

