// Sidebar: one column with a file browser and the outline, switched by tabs.
// The file browser only lists entries. Opening, renaming and creating go through
// MainWindow and the Rust core, so the session and path rules still apply.
#pragma once

#include <QElapsedTimer>
#include <functional>
#include <QFrame>
#include <QPersistentModelIndex>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QSet>
#include <QTimer>

class OutlinePanel;
class QAbstractFileIconProvider;
class QStackedWidget;
class QFileSystemModel;
class QLineEdit;
class QPushButton;
class QSortFilterProxyModel;
class QToolButton;
class QTreeView;
class QWidget;

// The sidebar header's folder name: elided in the middle when it does not fit,
// like the names in the tree. text() keeps the whole name.
class ElidedLabel : public QLabel {
 public:
  using QLabel::QLabel;
  QString displayedText() const;

 protected:
  void paintEvent(QPaintEvent* event) override;
};

class FileTreePanel : public QFrame {
  Q_OBJECT
 public:
  explicit FileTreePanel(QWidget* parent = nullptr);
  ~FileTreePanel() override;

  // Paths from the Rust core are canonical Windows paths ("\\?\C:\..."). Every
  // comparison in the panel goes through this normal form, which on macOS is
  // also composed (NFC) so the core's decomposed names match the model's.
  static QString normalizedPath(QString path);
  // normalizedPath() plus, on Windows, 8.3 short names ("RUNNER~1") expanded
  // to the long names the Rust core reports. It touches the filesystem, so
  // only entry points that take an outside path call it, never painting.
  static QString expandedPath(const QString& path);
  static QString canonicalExisting(const QString& normal);
  static bool samePath(const QString& a, const QString& b);
  // True when `child` is strictly inside `parent`.
  static bool isInside(const QString& child, const QString& parent);

  void setRootPath(const QString& path);
  QString rootPath() const { return rootPath_; }
  // The folder with links / junctions resolved, read when the root was set;
  // empty when it is the same as rootPath().
  QString resolvedRootPath() const { return rootResolved_; }
  // Forgets the row and header under the mouse (the list scrolled under it).
  void clearHover();
  // Expands to the file and highlights it. A file outside the open folder,
  // or any file while no folder is open, switches the panel to the file's own
  // folder. It never shows the panel.
  void revealFile(const QString& path);
  void setCurrentFile(const QString& path, bool dirty);
  bool isCurrentDirty() const { return currentDirty_; }
  bool isCurrentIndex(const QModelIndex& index) const;
  void applyTheme();
  void focusTree();

  // Windows denies renaming a folder while it, or a folder inside it, is
  // watched. Suspending drops the model and every watch with it; resuming
  // rebuilds it and keeps expanded folders, rebased across a folder rename.
  void suspendWatching();
  void resumeWatching(const QString& renamedFrom = QString(), const QString& renamedTo = QString());

  // Opens an inline name editor once the entry is listed. Enter or leaving the
  // field commits through renameRequested; Esc cancels.
  void beginRename(const QString& path);
  QLineEdit* renameEditor() const { return renameEditor_; }

  QTreeView* tree() const { return tree_; }
  QModelIndex indexForPath(const QString& path) const;
  QString pathForIndex(const QModelIndex& index) const;
  bool isDirectory(const QModelIndex& index) const;
  bool isExpandedIndex(const QModelIndex& index) const;
  QStringList visibleChildNames(const QString& directory) const;
  const QIcon& glyph(int kind) const;
  // The folder arrow, closed (pointing right) or open (pointing down).
  const QIcon& chevron(bool open) const;
  // A section folder's "new document" button, shown on the folder row under
  // the mouse (viewport coordinates); empty for any other row.
  QRect addButtonRect(const QModelIndex& index) const;
  const QIcon& addIcon() const;

  // Data type of an entry dragged inside the panel. Only this is offered, never
  // file URLs, so a drag cannot let another program move or copy the entry.
  static QString moveMimeType();
  // The folder a drop or new-file action targets: a folder row, a file's
  // folder, or the open folder below the last row.
  QString targetDirectory(const QModelIndex& index) const;
  // Only into another folder within the open folder: never into itself, below
  // itself, or the folder it is already in.
  bool canMoveInto(const QString& path, const QString& directory) const;
  void requestMove(const QString& path, const QString& directory);

  // One folder among several in the sidebar (RootsPanel): the header names the
  // folder with a caret that folds it, the tree is as tall as its rows (the
  // sidebar scrolls them all together), and entries dragged from the other
  // folders may be dropped here.
  void setSectionMode(bool section);
  bool isSectionMode() const { return section_; }
  void setCollapsed(bool collapsed);
  bool isCollapsed() const { return collapsed_; }
  // Marks a folder shown only because a document outside every sidebar folder
  // is open: it is not remembered, and the next such document replaces it.
  void setTemporary(bool temporary);
  bool isTemporary() const { return temporary_; }
  // Whether `path` belongs to another folder of the sidebar and may move here.
  std::function<bool(const QString&)> acceptsForeign;

 signals:
  void fileActivated(const QString& path);
  void openFolderRequested();
  void newFileRequested(const QString& directory);
  void renameRequested(const QString& path, const QString& newName);
  // Delete key or the context menu. MainWindow asks before anything is deleted.
  void deleteRequested(const QString& path);
  // A drop inside the panel. MainWindow checks it and moves the entry.
  void moveRequested(const QString& path, const QString& directory);
  // The open folder changed (opened, followed a document, renamed).
  void rootPathChanged(const QString& root);
  // Section mode: the header was right-clicked (global position).
  void sectionMenuRequested(const QPoint& global);
  // Section mode: the rows' height changed, or a row wants to be seen
  // (`rect` in this panel's coordinates).
  void contentHeightChanged();
  void rowShown(const QRect& rect);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  // The file model, and with it every directory watch, exists only while the
  // panel is shown. A hidden panel never holds a handle on the user's folders.
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  void rebuildModel();
  void releaseModel();
  void replaceTreeModel(QAbstractItemModel* model);
  void resolveRoot();
  QString modelPath(const QString& path) const;
  void requestDelete(const QString& path);
  void restoreExpanded();
  void expandAncestors(const QString& path);
  void applyReveal();
  void refreshHeader();
  bool isUnderRoot(const QString& path) const;
  void activate(const QModelIndex& index, bool fromMouse);
  void showContextMenu(const QPoint& position);
  void tryBeginRename();
  void openRenameEditor(const QModelIndex& index, const QString& path);
  void positionRenameEditor();
  void commitRename(bool refocus);
  void cancelRename(bool refocus = false);
  void closeRenameEditor(bool refocus);
  void fitHeight();
  void scheduleFit();
  void showRow(const QModelIndex& index);

  QAbstractFileIconProvider* icons_ = nullptr;
  QFileSystemModel* model_ = nullptr;
  QSortFilterProxyModel* proxy_ = nullptr;
  QTreeView* tree_ = nullptr;
  QLabel* titleLabel_ = nullptr;
  QToolButton* newButton_ = nullptr;
  QToolButton* folderButton_ = nullptr;
  QToolButton* collapseButton_ = nullptr;
  QWidget* empty_ = nullptr;
  QLabel* emptyLabel_ = nullptr;
  QLabel* emptyHint_ = nullptr;
  QPushButton* emptyButton_ = nullptr;
  QLineEdit* renameEditor_ = nullptr;
  QPersistentModelIndex renameIndex_;
  QString renamePath_;
  QString pendingRename_;
  int renameAttempts_ = 0;
  QTimer renameTimer_;
  QString rootPath_;
  // The open folder with links resolved, as the core reports documents opened
  // through a linked folder. Updated whenever rootPath_ changes.
  QString rootResolved_;
  QString revealPending_;
  QString currentFile_;
  bool currentDirty_ = false;
  QSet<QString> expanded_;
  int pendingScroll_ = -1;
  bool pressOnBranch_ = false;
  QPersistentModelIndex lastToggle_;
  QElapsedTimer lastToggleClock_;
  QIcon glyphs_[3];
  QIcon chevrons_[2];
  QIcon addIcon_;
  // The row under the mouse, for its folder's "new document" button.
  QPersistentModelIndex hoveredRow_;
  // The mouse is over the section's header row (shows its "new" button).
  bool headerHovered_ = false;
  QWidget* header_ = nullptr;
  QToolButton* caretButton_ = nullptr;
  QLabel* folderIcon_ = nullptr;
  bool section_ = false;
  bool collapsed_ = false;
  bool temporary_ = false;
  bool fitQueued_ = false;
};

// The sidebar's folders: one FileTreePanel section per folder, in the order
// the user added them, scrolled together. Every document opened goes to the
// folder that holds it; one outside them all shows its own folder as a
// temporary section until another takes its place.
class RootsPanel : public QFrame {
  Q_OBJECT
 public:
  explicit RootsPanel(QWidget* parent = nullptr);

  enum class AddResult { Added, Exists, Inside, Contains, Missing };
  // `remembered` false: the temporary section (see FileTreePanel::setTemporary).
  // Folders are compared as given and with links / junctions resolved. Nothing
  // changes when the result is Inside or Contains: a temporary section gives
  // way only to a folder that is then added.
  AddResult addRoot(const QString& path, bool remembered = true, QString* other = nullptr);
  void removeRoot(const QString& root);
  void moveRoot(const QString& root, int delta);
  void keepRoot(const QString& root);
  // Restoring saved folders: all sections at once, announced once with
  // sectionsChanged() (the remembered list itself did not change).
  void setRoots(const QStringList& roots);
  QStringList roots() const;
  // The folders to save: every section but the temporary one.
  QStringList rememberedRoots() const;
  const QList<FileTreePanel*>& panels() const { return panels_; }
  FileTreePanel* panelFor(const QString& path) const;
  // The folder whose notes [[links]] and backlinks search: the section holding
  // the open document, else the document's own folder, else the first section.
  QString activeRoot() const { return activeRoot_; }
  // The first section's folder, as the single-folder sidebar had it.
  QString rootPath() const;

  // Lists `path` in the section holding it, expanding a folded one. A file in
  // no section shows its folder as the temporary section, unless that folder
  // holds a sidebar folder (sections never nest): then no section lists it and
  // the previous temporary section goes too.
  void revealFile(const QString& path);
  void setCurrentFile(const QString& path, bool dirty);
  void suspendWatching();
  void resumeWatching(const QString& renamedFrom = QString(), const QString& renamedTo = QString());
  void beginRename(const QString& path);
  bool isRenameEditor(const QWidget* widget) const;
  void focusTree();
  // Folds every folder, or, when all are folded, puts back the ones open
  // before (the header button toggles between the two).
  void collapseAll();
  bool allFolded() const;
  void applyTheme();

 signals:
  void fileActivated(const QString& path);
  void addFolderRequested();
  void newFileRequested(const QString& directory);
  void renameRequested(const QString& path, const QString& newName);
  void deleteRequested(const QString& path);
  void moveRequested(const QString& path, const QString& directory);
  // Any section added, removed, replaced or renamed, the temporary one too.
  void sectionsChanged();
  // The folders to save changed: added, removed, reordered, kept or renamed.
  void rememberedRootsChanged();
  void activeRootChanged(const QString& root);

 protected:
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  FileTreePanel* makePanel(const QString& root);
  void showSectionMenu(FileTreePanel* panel, const QPoint& global);
  void relayout();
  void refreshEmpty();
  void updateActiveRoot();
  int indexOfRoot(const QString& root) const;
  // Takes a section out without announcing it; true when it was remembered.
  bool takeRoot(int index);
  // Lays the sections out again and announces what changed.
  void sectionsUpdated(bool rememberedChanged);
  void rememberScroll();
  void refreshCollapseButton();
  void armScrollRestore();
  void restoreScroll();

  QLabel* titleLabel_ = nullptr;
  QToolButton* addButton_ = nullptr;
  QToolButton* collapseButton_ = nullptr;
  class QScrollArea* scroll_ = nullptr;
  QWidget* list_ = nullptr;
  class QVBoxLayout* listLayout_ = nullptr;
  QWidget* empty_ = nullptr;
  QLabel* emptyLabel_ = nullptr;
  QLabel* emptyHint_ = nullptr;
  QPushButton* emptyButton_ = nullptr;
  QList<FileTreePanel*> panels_;
  QString currentFile_;
  bool currentDirty_ = false;
  QString activeRoot_;
  // The sidebar's scroll position while the folders' listings are released
  // (folder rename, hidden sidebar or outline tab), restored once they are as
  // tall again.
  int pendingScroll_ = -1;
  int scrollGeneration_ = 0;
  // Each folder's folded state before "fold all", by root path.
  QHash<QString, bool> foldSnapshot_;
};

// The sidebar column: the file panel and the outline behind two tabs, opened by
// a single toolbar toggle. Docked beside the document, or floating when narrow.
class SidePanel : public QFrame {
  Q_OBJECT
 public:
  enum Tab { Files = 0, Outline = 1 };
  explicit SidePanel(QWidget* parent = nullptr);

  // The first folder's section (tests and single-folder callers).
  FileTreePanel* files() const;
  RootsPanel* roots() const { return roots_; }
  OutlinePanel* outline() const { return outline_; }
  Tab currentTab() const;
  // The tab the user chose. The outline needs an open document, so until one
  // is open the panel shows the files and returns to the outline afterwards.
  Tab preferredTab() const { return preferred_; }
  void setCurrentTab(Tab tab);
  void setOutlineAvailable(bool available);
  void setFloating(bool floating);
  bool isFloating() const { return floating_; }
  // Room kept above the tabs while the top bar floats over the window.
  void setTopInset(int inset);
  void applyTheme();
  void focusCurrent();

 signals:
  // The visible page changed, for any reason.
  void currentTabChanged(int tab);
  // The user picked a tab.
  void tabChosen(int tab);
  void closeRequested();

 private:
  void showTab(Tab tab);
  void refreshTabs();

  QToolButton* filesTab_ = nullptr;
  QToolButton* outlineTab_ = nullptr;
  QToolButton* closeButton_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  RootsPanel* roots_ = nullptr;
  OutlinePanel* outline_ = nullptr;
  Tab preferred_ = Files;
  bool outlineAvailable_ = false;
  bool floating_ = false;
};
