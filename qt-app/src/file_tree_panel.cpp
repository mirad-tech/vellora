#include "file_tree_panel.h"

#include <utility>

#include <QAbstractFileIconProvider>
#include <QClipboard>
#include <QCursor>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QAction>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStyleHints>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>

#include "chrome.h"
#include "hairline.h"
#include "shortcuts.h"
#include "theme.h"
#include "ui_text.h"
#include "wiki_index.h"

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <string>
#endif

namespace {

constexpr int kRowHeight = theme::rowHeight();
constexpr int kIconInset = theme::kSpaceXs;
constexpr int kTextInset = kIconInset + theme::iconSize() + theme::kSpaceSm;
// The tree's indentation, and how far a section's entries sit in from its folder.
constexpr int kSectionIndent = theme::kSpaceLg;
constexpr int kGlyphFolder = 0;
constexpr int kGlyphFolderOpen = 1;
constexpr int kGlyphFile = 2;

Qt::CaseSensitivity pathCase() {
#ifdef Q_OS_WIN
  return Qt::CaseInsensitive;
#else
  return Qt::CaseSensitive;
#endif
}

const char* const kFolderSvg = "<path d='M2.5 5.5a1 1 0 0 1 1-1h4l2 2h7a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1h-13a1 1 0 0 1-1-1Z'/>";
const char* const kFolderOpenSvg = "<path d='M2.5 15V5.5a1 1 0 0 1 1-1h4l2 2h6a1 1 0 0 1 1 1V9'/><path d='M2.5 15.5 5 9.5h13l-2.5 6Z'/>";
const char* const kFileSvg = "<path d='M5.5 2.5h6l4 4v10a1 1 0 0 1-1 1h-9a1 1 0 0 1-1-1v-13a1 1 0 0 1 1-1Z'/><path d='M11.5 2.5v4h4'/>";

// The file-info thread asks the provider for icons. Shell icons are slow and a
// pixmap may not be created off the GUI thread, so the delegate paints glyphs.
class NoShellIcons final : public QAbstractFileIconProvider {
 public:
  QIcon icon(IconType) const override { return {}; }
  QIcon icon(const QFileInfo&) const override { return {}; }
};

// Hides dot-entries and hidden entries inside the root. The root's ancestors
// always pass so the root index stays reachable, even under a hidden folder.
class VisibleEntryFilter final : public QSortFilterProxyModel {
 public:
  using QSortFilterProxyModel::QSortFilterProxyModel;
  QString root;

 protected:
  bool filterAcceptsRow(int row, const QModelIndex& parent) const override {
    const auto* files = static_cast<const QFileSystemModel*>(sourceModel());
    const QModelIndex index = files->index(row, 0, parent);
    if (!index.isValid()) return false;
    if (!FileTreePanel::isInside(files->filePath(index), root)) return true;
    if (files->fileName(index).startsWith(QLatin1Char('.'))) return false;
    return !files->fileInfo(index).isHidden();
  }

#ifdef Q_OS_MACOS
  // QFileSystemModel mixes folders in with files on macOS, as Finder does;
  // keep folders first like on Windows and Linux, in the model's name order.
  bool lessThan(const QModelIndex& left, const QModelIndex& right) const override {
    const auto* files = static_cast<const QFileSystemModel*>(sourceModel());
    const bool leftDir = files->isDir(left);
    if (leftDir != files->isDir(right)) return leftDir;
    return left.row() < right.row();
  }
#endif
};

class FileTreeDelegate final : public QStyledItemDelegate {
 public:
  explicit FileTreeDelegate(FileTreePanel* panel) : QStyledItemDelegate(panel), panel_(panel) {}

  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const override {
    return {option.rect.width(), kRowHeight};
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    // The row's background is one strip painted by FileTreeView::drawRow.
    const QRect row = option.rect.adjusted(0, 1, -6, -1);
    const bool current = panel_->isCurrentIndex(index);

    const bool directory = panel_->isDirectory(index);
    const int kind = directory ? (panel_->isExpandedIndex(index) ? kGlyphFolderOpen : kGlyphFolder) : kGlyphFile;
    panel_->glyph(kind).paint(painter, QRect(row.left() + kIconInset, row.top() + (row.height() - 16) / 2, 16, 16));

    const QFont font = theme::uiFont(13, current ? QFont::Medium : QFont::Normal);
    painter->setFont(font);
    const QFontMetrics metrics(font);
    const bool dot = current && panel_->isCurrentDirty();
    // A hovered folder shows its own "new document" button at the right.
    const QRect add = directory ? panel_->addButtonRect(index) : QRect();
    if (add.isValid()) panel_->addIcon().paint(painter, add.adjusted(5, 5, -5, -5));
    const int left = row.left() + kTextInset;
    const int right = add.isValid() ? add.left() - 2 : row.right() - (dot ? 16 : 4);
    const QRect text(left, row.top(), qMax(0, right - left), row.height());
    const QString name = index.data(Qt::DisplayRole).toString();
    const int split = directory ? -1 : name.lastIndexOf(QLatin1Char('.'));
    // One baseline for the name and its extension: centring each part on its
    // own puts a Chinese name (a fallback font) and ".md" at different heights.
    const qreal baseline = text.top() + (text.height() + metrics.ascent() - metrics.descent()) / 2.0;
    if (split > 0 && metrics.horizontalAdvance(name) <= text.width()) {
      const QString base = name.left(split);
      painter->setPen(theme::text());
      painter->drawText(QPointF(text.left(), baseline), base);
      painter->setPen(theme::faintText());
      painter->drawText(QPointF(text.left() + metrics.horizontalAdvance(base), baseline), name.mid(split));
    } else {
      painter->setPen(theme::text());
      painter->drawText(QPointF(text.left(), baseline), metrics.elidedText(name, Qt::ElideMiddle, text.width()));
    }
    if (dot) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(theme::muted());
      painter->drawEllipse(QPointF(row.right() - 9, row.top() + row.height() / 2.0), 3.5, 3.5);
    }
    painter->restore();
  }

 private:
  FileTreePanel* panel_;
};

// Paints each row's background as one strip across the whole width, under the
// indentation and the expand arrows too, so a nested row never shows a cut-off
// highlight. The open document gets the warm selection colour; hover and the
// keyboard position get the light hover tint. There is no focus ring.
class FileTreeView final : public QTreeView {
 public:
  explicit FileTreeView(FileTreePanel* panel) : QTreeView(panel), panel_(panel) {
    // Entries are dragged onto folders to move them. The model stays read-only:
    // drops are handled here and moved by MainWindow through the core.
    setDragDropMode(QAbstractItemView::DragDrop);
    setDefaultDropAction(Qt::MoveAction);
    setDropIndicatorShown(false);
    viewport()->setAcceptDrops(true);
    // Hovering over a closed folder during a drag opens it.
    setAutoExpandDelay(700);
  }

 protected:
  void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    const QModelIndex row = index.siblingAtColumn(0);
    QColor fill;
    if (dropTarget_.isValid() && dropTarget_ == row) {
      fill = theme::pressed();
    } else if (panel_->isCurrentIndex(row)) {
      fill = theme::pressed();
    } else {
      const bool keyboard = hasFocus() && currentIndex().siblingAtColumn(0) == row;
      const bool hovered = viewport()->underMouse() &&
                           indexAt(viewport()->mapFromGlobal(QCursor::pos())).siblingAtColumn(0) == row;
      if (keyboard || hovered) fill = theme::hover();
    }
    if (fill.isValid()) {
      const QRect item = visualRect(row);
      painter->save();
      painter->setRenderHint(QPainter::Antialiasing, true);
      painter->setPen(Qt::NoPen);
      painter->setBrush(fill);
      // On whole device pixels: at 150 % the row's own offset can put its
      // edges on half a pixel, which shows as a soft line.
      const QRectF row(0, item.top() + 1, qMax(0, viewport()->width() - 6), item.height() - 2);
      painter->drawRoundedRect(theme::snapToDevice(*painter, row), theme::radiusRow(), theme::radiusRow());
      painter->restore();
    }
    QTreeView::drawRow(painter, option, index);
  }

  // A folder's arrow, drawn here so it is the same solid triangle as a
  // sidebar folder's own caret on every level.
  void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override {
    if (!panel_->isDirectory(index)) return;
    const int column = indentation();
    const QRect cell(rect.right() + 1 - column, rect.top(), column, rect.height());
    const QRect icon(cell.left() + (cell.width() - 12) / 2, cell.top() + (cell.height() - 12) / 2, 12, 12);
    panel_->chevron(isExpanded(index)).paint(painter, icon);
  }

  void currentChanged(const QModelIndex& current, const QModelIndex& previous) override {
    QTreeView::currentChanged(current, previous);
    // The strip reaches past the item's own rectangle.
    viewport()->update();
  }
  void focusInEvent(QFocusEvent* event) override {
    QTreeView::focusInEvent(event);
    viewport()->update();
  }
  void focusOutEvent(QFocusEvent* event) override {
    QTreeView::focusOutEvent(event);
    viewport()->update();
  }

  // Offers only the panel's own data type: nothing outside the panel accepts it.
  void startDrag(Qt::DropActions) override {
    const QModelIndex index = currentIndex().siblingAtColumn(0);
    const QString path = panel_->pathForIndex(index);
    if (path.isEmpty()) return;
    auto* data = new QMimeData;
    data->setData(FileTreePanel::moveMimeType(), path.toUtf8());
    auto* drag = new QDrag(this);
    drag->setMimeData(data);
    const QRect item = visualRect(index);
    const QRect strip(0, item.top(), qMax(1, viewport()->width() - 6), item.height());
    const QPixmap row = viewport()->grab(strip);
    QPixmap faded(row.size());
    faded.setDevicePixelRatio(row.devicePixelRatio());
    faded.fill(Qt::transparent);
    {
      QPainter painter(&faded);
      painter.setOpacity(0.85);
      painter.drawPixmap(0, 0, row);
    }
    drag->setPixmap(faded);
    const QPoint grip = viewport()->mapFromGlobal(QCursor::pos()) - strip.topLeft();
    drag->setHotSpot(QPoint(qBound(0, grip.x(), strip.width() - 1), qBound(0, grip.y(), strip.height() - 1)));
    drag->exec(Qt::MoveAction, Qt::MoveAction);
  }

  static bool acceptMove(QDropEvent* event, bool allow = true) {
    if (allow && event->mimeData()->hasFormat(FileTreePanel::moveMimeType())) {
      event->setDropAction(Qt::MoveAction);
      event->accept();
      return true;
    }
    event->ignore();
    return false;
  }

  void dragEnterEvent(QDragEnterEvent* event) override {
    // Files from other programs go on to the window, which opens them.
    if (acceptMove(event)) setState(DraggingState);
  }

  void dragMoveEvent(QDragMoveEvent* event) override {
    if (!event->mimeData()->hasFormat(FileTreePanel::moveMimeType())) { event->ignore(); return; }
    // Scrolls near the edges and opens a hovered folder. It refuses the drop
    // itself, as the model is read-only; the decision is made below.
    QTreeView::dragMoveEvent(event);
    const QString directory = directoryAt(event->position().toPoint());
    const bool allowed = panel_->canMoveInto(draggedPath(event->mimeData()), directory);
    setDropTarget(allowed ? panel_->indexForPath(directory) : QModelIndex());
    acceptMove(event, allowed);
  }

  void dragLeaveEvent(QDragLeaveEvent* event) override {
    setDropTarget(QModelIndex());
    QTreeView::dragLeaveEvent(event);
  }

  void dropEvent(QDropEvent* event) override {
    stopAutoScroll();
    setState(NoState);
    setDropTarget(QModelIndex());
    if (!event->mimeData()->hasFormat(FileTreePanel::moveMimeType())) { event->ignore(); return; }
    const QString path = draggedPath(event->mimeData());
    const QString directory = directoryAt(event->position().toPoint());
    if (!acceptMove(event, panel_->canMoveInto(path, directory))) return;
    // After the drag has ended: the move may ask a question first.
    QTimer::singleShot(0, panel_, [panel = panel_, path, directory] { panel->requestMove(path, directory); });
  }

 private:
  static QString draggedPath(const QMimeData* data) {
    return QString::fromUtf8(data->data(FileTreePanel::moveMimeType()));
  }
  QString directoryAt(const QPoint& position) const {
    const QModelIndex index = indexAt(position);
    return panel_->targetDirectory(index.isValid() ? index.siblingAtColumn(0) : QModelIndex());
  }
  void setDropTarget(const QModelIndex& index) {
    if (dropTarget_ == index) return;
    dropTarget_ = QPersistentModelIndex(index);
    viewport()->update();
  }

  FileTreePanel* panel_;
  // The folder row a drop would move into, tinted while the drag is over it.
  QPersistentModelIndex dropTarget_;
};

}  // namespace

// ---------------------------------------------------------------- paths

QString FileTreePanel::normalizedPath(QString path) { return WikiIndex::normalizedPath(std::move(path)); }

QString FileTreePanel::canonicalExisting(const QString& normal) {
  if (normal.isEmpty()) return {};
#ifdef Q_OS_WIN
  // QFileInfo does not always follow NTFS junctions. Match Rust's canonicalize.
  const std::wstring native = QDir::toNativeSeparators(normal).toStdWString();
  const HANDLE handle = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle != INVALID_HANDLE_VALUE) {
    QString resolved;
    const DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed > 0) {
      std::wstring buffer(needed, L'\0');
      const DWORD written =
          GetFinalPathNameByHandleW(handle, buffer.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
      if (written > 0 && written < needed) {
        buffer.resize(written);
        resolved = normalizedPath(QString::fromStdWString(buffer));
      }
    }
    CloseHandle(handle);
    if (!resolved.isEmpty()) return resolved;
  }
#endif
  return normalizedPath(QFileInfo(normal).canonicalFilePath());
}

QString FileTreePanel::expandedPath(const QString& path) {
  const QString normal = normalizedPath(path);
#ifdef Q_OS_WIN
  // GetLongPathNameW needs an existing path: expand the longest existing
  // prefix and keep the rest as written. A short name always contains '~', so
  // once the remaining prefix has none there is nothing left to expand.
  QString prefix = normal;
  QString rest;
  while (prefix.contains(QLatin1Char('~'))) {
    const std::wstring native = QDir::toNativeSeparators(prefix).toStdWString();
    const DWORD size = GetLongPathNameW(native.c_str(), nullptr, 0);
    if (size > 0) {
      std::wstring buffer(size, L'\0');
      const DWORD written = GetLongPathNameW(native.c_str(), buffer.data(), size);
      if (written > 0 && written < size) {
        buffer.resize(written);
        return normalizedPath(QString::fromStdWString(buffer) + rest);
      }
    }
    const int slash = prefix.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0) break;
    rest.prepend(prefix.mid(slash));
    prefix.truncate(slash);
  }
#endif
  return normal;
}

bool FileTreePanel::samePath(const QString& a, const QString& b) {
  const QString left = normalizedPath(a);
  return !left.isEmpty() && left.compare(normalizedPath(b), pathCase()) == 0;
}

bool FileTreePanel::isInside(const QString& child, const QString& parent) {
  const QString base = normalizedPath(parent);
  if (base.isEmpty()) return false;
  const QString prefix = base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/');
  const QString candidate = normalizedPath(child);
  return candidate.size() > prefix.size() && candidate.startsWith(prefix, pathCase());
}

// ---------------------------------------------------------------- panel

QString ElidedLabel::displayedText() const {
  return fontMetrics().elidedText(text(), Qt::ElideMiddle, qMax(0, contentsRect().width()));
}

void ElidedLabel::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setPen(palette().color(foregroundRole()));
  painter.setFont(font());
  painter.drawText(contentsRect(), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, displayedText());
}

FileTreePanel::FileTreePanel(QWidget* parent) : QFrame(parent), icons_(new NoShellIcons) {
  setObjectName(QStringLiteral("fileTreePanel"));
  setAccessibleName(ui::tr("文件"));
  setAttribute(Qt::WA_StyledBackground, true);

  auto* layout = zeroLayout<QVBoxLayout>(this, 4);

  auto* header = new QWidget(this);
  header_ = header;
  header->setFixedHeight(32);
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(theme::kSpaceSm, 0, theme::kSpaceMd, 0);
  // 2px keeps the section's folder icon and title aligned with the tree's first-level entries.
  headerLayout->setSpacing(2);
  caretButton_ = makeIconButton(header, ui::tr("折叠"), 20, 12);
  caretButton_->setObjectName(QStringLiteral("fileTreeCaret"));
  caretButton_->hide();
  headerLayout->addWidget(caretButton_);
  // A section's folder icon: the root reads as the tree's first level.
  folderIcon_ = new QLabel(header);
  folderIcon_->setObjectName(QStringLiteral("fileTreeFolderIcon"));
  folderIcon_->setFixedSize(18, 16);
  folderIcon_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  folderIcon_->hide();
  headerLayout->addWidget(folderIcon_);
  titleLabel_ = new ElidedLabel(ui::tr("文件"), header);
  titleLabel_->setObjectName(QStringLiteral("fileTreeTitle"));
  titleLabel_->setTextFormat(Qt::PlainText);
  titleLabel_->setMinimumWidth(0);
  titleLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  headerLayout->addWidget(titleLabel_, 1);
  newButton_ = makeIconButton(header, ui::tr("新建"), theme::compactControlHeight(), theme::iconSize());
  folderButton_ = makeIconButton(header, ui::tr("打开文件夹"), theme::compactControlHeight(), theme::iconSize());
  collapseButton_ = makeIconButton(header, ui::tr("全部折叠"), theme::compactControlHeight(), theme::iconSize());
  for (auto* button : {newButton_, folderButton_, collapseButton_}) headerLayout->addWidget(button);
  layout->addWidget(header);

  tree_ = new FileTreeView(this);
  tree_->setObjectName(QStringLiteral("fileTree"));
  tree_->setAccessibleName(ui::tr("文件列表"));
  tree_->setHeaderHidden(true);
  tree_->setIndentation(kSectionIndent);
  tree_->setUniformRowHeights(true);
  tree_->setAnimated(false);
  tree_->setExpandsOnDoubleClick(false);
  tree_->setMouseTracking(true);
  tree_->setFrameShape(QFrame::NoFrame);
  tree_->setSelectionMode(QAbstractItemView::SingleSelection);
  tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  tree_->setContextMenuPolicy(Qt::CustomContextMenu);
  tree_->setItemDelegate(new FileTreeDelegate(this));
  tree_->installEventFilter(this);
  tree_->viewport()->installEventFilter(this);
  tree_->viewport()->setMouseTracking(true);
  layout->addWidget(tree_, 1);

  empty_ = new QWidget(this);
  auto* emptyLayout = new QVBoxLayout(empty_);
  emptyLayout->setContentsMargins(theme::kSpaceSm, theme::kSpaceSm, theme::kSpaceMd, theme::kSpaceSm);
  emptyLayout->setSpacing(theme::kSpaceSm);
  emptyButton_ = new QPushButton(ui::tr("打开文件夹"), empty_);
  emptyButton_->setCursor(Qt::PointingHandCursor);
  emptyButton_->setFixedHeight(theme::controlHeight());
  emptyHint_ = new QLabel(ui::tr("或将文件夹拖到这里"), empty_);
  emptyHint_->setObjectName(QStringLiteral("fileTreeEmptyHint"));
  emptyHint_->setWordWrap(true);
  emptyLayout->addWidget(emptyButton_, 0, Qt::AlignLeft);
  emptyLayout->addWidget(emptyHint_);
  emptyLayout->addStretch(1);
  layout->addWidget(empty_, 1);

  connect(newButton_, &QToolButton::clicked, this, [this] {
    emit newFileRequested(targetDirectory(tree_->currentIndex()));
  });
  connect(caretButton_, &QToolButton::clicked, this, [this] { setCollapsed(!collapsed_); });
  header->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(header, &QWidget::customContextMenuRequested, this, [this, header](const QPoint& position) {
    if (section_) emit sectionMenuRequested(header->mapToGlobal(position));
  });
  titleLabel_->installEventFilter(this);
  header->installEventFilter(this);
  {
    // A section's "new document" button shows only while the mouse is over
    // its folder's row; its place is kept so the name does not shift.
    QSizePolicy policy = newButton_->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    newButton_->setSizePolicy(policy);
  }
  connect(tree_, &QTreeView::expanded, this, &FileTreePanel::scheduleFit);
  connect(tree_, &QTreeView::collapsed, this, &FileTreePanel::scheduleFit);
  connect(folderButton_, &QToolButton::clicked, this, &FileTreePanel::openFolderRequested);
  connect(emptyButton_, &QPushButton::clicked, this, &FileTreePanel::openFolderRequested);
  connect(collapseButton_, &QToolButton::clicked, this, [this] {
    cancelRename();
    tree_->collapseAll();
    expanded_.clear();
  });
  connect(tree_, &QTreeView::clicked, this, [this](const QModelIndex& index) {
    if (std::exchange(pressOnBranch_, false)) return;
    activate(index, true);
  });
  connect(tree_, &QTreeView::customContextMenuRequested, this, &FileTreePanel::showContextMenu);
  connect(tree_, &QTreeView::expanded, this, [this](const QModelIndex& index) {
    expanded_.insert(pathForIndex(index));
    QTimer::singleShot(0, this, &FileTreePanel::positionRenameEditor);
  });
  connect(tree_, &QTreeView::collapsed, this, [this](const QModelIndex& index) {
    expanded_.remove(pathForIndex(index));
    QTimer::singleShot(0, this, &FileTreePanel::positionRenameEditor);
  });
  connect(tree_->verticalScrollBar(), &QScrollBar::valueChanged, this, &FileTreePanel::positionRenameEditor);
  renameTimer_.setInterval(50);
  connect(&renameTimer_, &QTimer::timeout, this, &FileTreePanel::tryBeginRename);

  applyTheme();
  theme::onColorSchemeChanged(this, &FileTreePanel::applyTheme);
  refreshHeader();
}

FileTreePanel::~FileTreePanel() {
  renameTimer_.stop();
  if (renameEditor_) renameEditor_->removeEventFilter(this);
  releaseModel();
  delete icons_;
}

void FileTreePanel::applyTheme() {
  setStyleSheet(
      QStringLiteral(
          "#fileTreePanel { background: transparent; border: 0; }"
          "QLabel#fileTreeTitle { color: %1; font-size: 12px; }"
          "QLabel#fileTreeTitle[section=\"true\"] { color: %3; font-weight: 600; }"
          "QLabel#fileTreeTitle[temporary=\"true\"] { font-style: italic; }"
          "QLabel#fileTreeEmptyHint { color: %5; font-size: 12px; }"
          "#fileTreePanel QPushButton { border: 1px solid transparent; border-radius: 8px; padding: 0 12px;"
          "  background: %6; color: %3; font-size: 13px; }"
          "#fileTreePanel QPushButton:hover { background: %7; }"
          "#fileTreePanel QPushButton:focus { outline: 0; }"
          "QTreeView { background: transparent; border: 0; outline: 0; show-decoration-selected: 0;"
          "  selection-background-color: transparent; }"
          // A section's entries sit one level in from its folder.
          "QTreeView#fileTree[section=\"true\"] { padding-left: %8px; }"
          "QTreeView::item { border: 0; }"
          "QTreeView::item:hover, QTreeView::item:selected { background: transparent; }"
          "QLineEdit#fileTreeRenameEditor { border: 1px solid transparent; border-radius: 6px; padding: 0 5px;"
          "  background: %2; color: %3; font-size: 13px; selection-background-color: %4; selection-color: %3; }")
          .arg(theme::muted().name(), theme::raised().name(), theme::text().name(),
               theme::selectionBg().name(), theme::faintText().name(),
               theme::rgbaCss(theme::secondaryFill()), theme::rgbaCss(theme::secondaryFillHover())).arg(kSectionIndent) +
      chromeGhostButtonStyle(QStringLiteral("QToolButton"), 6, QColor(),
                             QStringLiteral(" color: %1; font-size: 16px;").arg(theme::muted().name())) +
      theme::verticalScrollBarCss(true));
  newButton_->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M10 4.5v11M4.5 10h11'/>"), theme::muted()));
  addIcon_ = newButton_->icon();
  folderButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(kFolderOpenSvg), theme::muted()));
  collapseButton_->setIcon(chromeStrokeIcon(QStringLiteral("<path d='M6 8l4-4 4 4M6 16l4-4 4 4'/>"), theme::muted()));
  // Small solid triangles, like the platform's tree arrows.
  const QString fill = theme::muted().name();
  chevrons_[0] = chromeStrokeIcon(QStringLiteral("<path d='M7.5 5.5l5 4.5-5 4.5z' fill='%1' stroke-width='1'/>").arg(fill),
                                  theme::muted());
  chevrons_[1] = chromeStrokeIcon(QStringLiteral("<path d='M5.5 7.5l4.5 5 4.5-5z' fill='%1' stroke-width='1'/>").arg(fill),
                                  theme::muted());
  caretButton_->setIcon(chevron(!collapsed_));
  glyphs_[kGlyphFolder] = chromeStrokeIcon(QString::fromLatin1(kFolderSvg), theme::muted());
  glyphs_[kGlyphFolderOpen] = chromeStrokeIcon(QString::fromLatin1(kFolderOpenSvg), theme::muted());
  glyphs_[kGlyphFile] = chromeStrokeIcon(QString::fromLatin1(kFileSvg), theme::faint());
  folderIcon_->setPixmap(glyphs_[collapsed_ ? kGlyphFolder : kGlyphFolderOpen].pixmap(QSize(16, 16), devicePixelRatioF()));
  tree_->viewport()->update();
  update();
}

const QIcon& FileTreePanel::glyph(int kind) const { return glyphs_[qBound(0, kind, 2)]; }

const QIcon& FileTreePanel::chevron(bool open) const { return chevrons_[open ? 1 : 0]; }

const QIcon& FileTreePanel::addIcon() const { return addIcon_; }

void FileTreePanel::clearHover() {
  if (headerHovered_) {
    headerHovered_ = false;
    newButton_->setVisible(!rootPath_.isEmpty() && !section_);
  }
  if (hoveredRow_.isValid()) {
    hoveredRow_ = QPersistentModelIndex();
    tree_->viewport()->update();
  }
}

QRect FileTreePanel::addButtonRect(const QModelIndex& index) const {
  // Only on the folder under the mouse, and only in a sidebar section: the
  // same 24 px button as the section's own, in the same column.
  if (!section_ || !index.isValid() || !isDirectory(index)) return {};
  if (!hoveredRow_.isValid() || QModelIndex(hoveredRow_) != index.siblingAtColumn(0)) return {};
  const QRect item = tree_->visualRect(index);
  const QPoint headerButton = tree_->viewport()->mapFromGlobal(newButton_->mapToGlobal(QPoint(0, 0)));
  return QRect(headerButton.x(), item.top() + (item.height() - 24) / 2, 24, 24);
}

void FileTreePanel::focusTree() {
  if (rootPath_.isEmpty()) emptyButton_->setFocus(Qt::OtherFocusReason);
  // A folded section keeps the fold the user chose: its caret takes focus.
  else if (section_ && collapsed_) caretButton_->setFocus(Qt::OtherFocusReason);
  else tree_->setFocus(Qt::OtherFocusReason);
}

bool FileTreePanel::isUnderRoot(const QString& path) const {
  return isInside(path, rootPath_) || (!rootResolved_.isEmpty() && isInside(path, rootResolved_));
}

void FileTreePanel::refreshHeader() {
  const bool open = !rootPath_.isEmpty();
  if (open) {
    const QString name = QFileInfo(rootPath_).fileName();
    titleLabel_->setText(name.isEmpty() ? QDir::toNativeSeparators(rootPath_) : name);
    titleLabel_->setToolTip(QDir::toNativeSeparators(rootPath_));
  } else {
    titleLabel_->setText(ui::tr("文件"));
    titleLabel_->setToolTip(QString());
  }
  newButton_->setVisible(open && (!section_ || headerHovered_));
  collapseButton_->setVisible(open && !section_);
  folderButton_->setVisible(!section_);
  caretButton_->setVisible(section_);
  folderIcon_->setVisible(section_);
  tree_->setVisible(open && !(section_ && collapsed_));
  empty_->setVisible(!open && !section_);
  if (section_ && temporary_)
    titleLabel_->setToolTip(QDir::toNativeSeparators(rootPath_) + QLatin1Char('\n') + ui::tr("临时显示：右键可保留在侧边栏。"));
  scheduleFit();
}

// ---------------------------------------------------------------- section

void FileTreePanel::setSectionMode(bool section) {
  if (section_ == section) return;
  section_ = section;
  titleLabel_->setProperty("section", section);
  tree_->setProperty("section", section);
  // A section's header is laid out like a first-level row of the tree: the
  // caret where the tree's arrows are, the folder icon and name after it, and
  // the entries one level in (kSectionIndent) below.
  if (auto* headerLayout = qobject_cast<QHBoxLayout*>(header_->layout())) {
    headerLayout->setContentsMargins(section ? 0 : 8, 0, 12, 0);
  }
  caretButton_->setFixedWidth(section ? kSectionIndent : 20);
  // Caret, spacing, the 18 px icon slot and spacing before the name: the name
  // then starts where a first-level row's name does (indentation + kTextInset).
  titleLabel_->setContentsMargins(section ? kSectionIndent + kTextInset - (kSectionIndent + 2 + 18 + 2) : 0, 0, 0, 0);
  tree_->setVerticalScrollBarPolicy(section ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
  if (section) {
    tree_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    static_cast<QBoxLayout*>(layout())->setStretchFactor(tree_, 0);
    titleLabel_->setCursor(Qt::PointingHandCursor);
  }
  applyTheme();
  refreshHeader();
}

void FileTreePanel::setCollapsed(bool collapsed) {
  if (collapsed_ == collapsed) return;
  collapsed_ = collapsed;
  caretButton_->setAccessibleName(collapsed ? ui::tr("展开") : ui::tr("折叠"));
  caretButton_->setToolTip(caretButton_->accessibleName());
  if (collapsed) cancelRename();
  applyTheme();
  refreshHeader();
  emit contentHeightChanged();
}

void FileTreePanel::setTemporary(bool temporary) {
  temporary_ = temporary;
  titleLabel_->setProperty("temporary", temporary);
  applyTheme();
  refreshHeader();
}

void FileTreePanel::scheduleFit() {
  if (!section_ || fitQueued_) return;
  fitQueued_ = true;
  QTimer::singleShot(0, this, &FileTreePanel::fitHeight);
}

void FileTreePanel::fitHeight() {
  fitQueued_ = false;
  if (!section_) return;
  int rows = 0;
  int rowHeight = kRowHeight;
  if (tree_->model()) {
    QModelIndex index = tree_->model()->index(0, 0, tree_->rootIndex());
    if (index.isValid()) rowHeight = qMax(1, tree_->visualRect(index).height() > 0 ? tree_->visualRect(index).height()
                                                                                   : tree_->sizeHintForRow(0));
    for (; index.isValid(); index = tree_->indexBelow(index)) ++rows;
  }
  const int height = qMax(rowHeight, rows * rowHeight) + 4;
  if (tree_->height() != height || tree_->minimumHeight() != height) {
    tree_->setFixedHeight(height);
    emit contentHeightChanged();
  }
}

void FileTreePanel::showRow(const QModelIndex& index) {
  if (!section_ || !index.isValid()) return;
  // Just unfolded or grown: the sidebar lays the sections out again first, or
  // the row would be placed where it was before. Each pass lays out one level
  // (tree, section, list of sections, scroll area) and asks the next.
  for (int level = 0; level < 4; ++level) QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
  const QRect rect = tree_->visualRect(index);
  if (rect.isEmpty()) return;
  emit rowShown(QRect(tree_->viewport()->mapTo(this, rect.topLeft()), rect.size()));
}

// ---------------------------------------------------------------- model

void FileTreePanel::replaceTreeModel(QAbstractItemModel* model) {
  QItemSelectionModel* selection = tree_->selectionModel();
  tree_->setModel(model);
  delete selection;
}

void FileTreePanel::resolveRoot() {
  // Read once here: never while painting or on every keystroke.
  const QString resolved = canonicalExisting(rootPath_);
  rootResolved_ = samePath(resolved, rootPath_) ? QString() : resolved;
}

QString FileTreePanel::modelPath(const QString& path) const {
  const QString normal = normalizedPath(path);
  if (rootResolved_.isEmpty() || isInside(normal, rootPath_) || samePath(normal, rootPath_)) return normal;
  if (samePath(normal, rootResolved_)) return rootPath_;
  if (!isInside(normal, rootResolved_)) return normal;
  return QDir(rootPath_).filePath(normal.mid(rootResolved_.size() + (rootResolved_.endsWith('/') ? 0 : 1)));
}

void FileTreePanel::requestDelete(const QString& path) {
  cancelRename();
  emit deleteRequested(path);
}

void FileTreePanel::releaseModel() {
  cancelRename();
  if (!model_) return;
  replaceTreeModel(nullptr);
  // Deleting the model stops its file-info thread and closes every directory
  // watch before this returns.
  delete std::exchange(proxy_, nullptr);
  delete std::exchange(model_, nullptr);
}

void FileTreePanel::rebuildModel() {
  releaseModel();
  if (rootPath_.isEmpty()) return;
  model_ = new QFileSystemModel(this);
  model_->setIconProvider(icons_);
  model_->setOption(QFileSystemModel::DontUseCustomDirectoryIcons);
  model_->setReadOnly(true);
  model_->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden);
  model_->setNameFilters({QStringLiteral("*.md"), QStringLiteral("*.markdown")});
  model_->setNameFilterDisables(false);
  auto* filter = new VisibleEntryFilter(this);
  filter->root = rootPath_;
  filter->setSourceModel(model_);
  proxy_ = filter;
  replaceTreeModel(proxy_);
  for (int column = 1; column < model_->columnCount(); ++column) tree_->setColumnHidden(column, true);
  const QModelIndex root = model_->setRootPath(rootPath_);
  model_->sort(0, Qt::AscendingOrder);
#ifdef Q_OS_MACOS
  proxy_->sort(0, Qt::AscendingOrder);
#endif
  tree_->setRootIndex(proxy_->mapFromSource(root));
  connect(model_, &QFileSystemModel::directoryLoaded, this, [this](const QString& path) {
    if (pendingScroll_ >= 0 && samePath(path, rootPath_)) {
      tree_->verticalScrollBar()->setValue(std::exchange(pendingScroll_, -1));
    }
    // Folders open before the listing was released come back as their
    // parents are listed again.
    if (!expanded_.isEmpty()) restoreExpanded();
    positionRenameEditor();
  });
  connect(proxy_, &QAbstractItemModel::rowsInserted, this, &FileTreePanel::positionRenameEditor, Qt::QueuedConnection);
  connect(proxy_, &QAbstractItemModel::rowsRemoved, this, &FileTreePanel::positionRenameEditor, Qt::QueuedConnection);
  connect(proxy_, &QAbstractItemModel::layoutChanged, this, &FileTreePanel::positionRenameEditor, Qt::QueuedConnection);
  connect(proxy_, &QAbstractItemModel::rowsInserted, this, &FileTreePanel::scheduleFit);
  connect(proxy_, &QAbstractItemModel::rowsRemoved, this, &FileTreePanel::scheduleFit);
  connect(proxy_, &QAbstractItemModel::layoutChanged, this, &FileTreePanel::scheduleFit);
  connect(proxy_, &QAbstractItemModel::modelReset, this, &FileTreePanel::scheduleFit);
  connect(tree_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this](const QModelIndex& current) {
            // Keyboard moves in the list; a reveal shows its row itself.
            if (tree_->hasFocus()) QTimer::singleShot(0, this, [this, current = QPersistentModelIndex(current)] {
              if (tree_->hasFocus()) showRow(current);
            });
          });
  scheduleFit();
  restoreExpanded();
  // Returning from a suspended listing keeps the user's scroll place unless
  // another file was explicitly revealed meanwhile.
  if (revealPending_.isEmpty() && pendingScroll_ < 0 && isUnderRoot(currentFile_))
    revealPending_ = currentFile_;
  applyReveal();
}

void FileTreePanel::restoreExpanded() {
  QStringList paths(expanded_.cbegin(), expanded_.cend());
  std::sort(paths.begin(), paths.end(), [](const QString& a, const QString& b) { return a.size() < b.size(); });
  for (const QString& path : paths) {
    const QModelIndex index = indexForPath(path);
    if (index.isValid() && isDirectory(index)) {
      if (!tree_->isExpanded(index)) tree_->expand(index);
    } else if (!QFileInfo(path).isDir()) {
      // Gone from disk. One not listed yet stays until its parent is.
      expanded_.remove(path);
    }
  }
}

void FileTreePanel::setRootPath(const QString& path) {
  // Model paths are built on this root, so it must use the core's long names.
  const QString root = expandedPath(path);
  if (root == rootPath_) return;
  rootPath_ = root;
  resolveRoot();
  expanded_.clear();
  pendingScroll_ = -1;
  revealPending_.clear();
  if (isVisible()) rebuildModel();
  else releaseModel();
  refreshHeader();
  emit rootPathChanged(rootPath_);
}

void FileTreePanel::showEvent(QShowEvent* event) {
  QFrame::showEvent(event);
  if (!model_ && !rootPath_.isEmpty()) rebuildModel();
}

void FileTreePanel::hideEvent(QHideEvent* event) {
  QFrame::hideEvent(event);
  // A minimised window keeps its listing; only a real hide releases it.
  if (event->spontaneous() || (window() && window()->isMinimized())) return;
  suspendWatching();
}

void FileTreePanel::suspendWatching() {
  if (!model_) return;
  pendingScroll_ = tree_->verticalScrollBar()->value();
  releaseModel();
}

void FileTreePanel::resumeWatching(const QString& renamedFrom, const QString& renamedTo) {
  const QString from = modelPath(expandedPath(renamedFrom));
  const QString to = modelPath(expandedPath(renamedTo));
  if (!from.isEmpty() && !to.isEmpty()) {
    const auto rebase = [&](const QString& path) {
      if (samePath(path, from)) return to;
      if (isInside(path, from)) return QString(to + path.mid(from.size()));
      return path;
    };
    QSet<QString> rebased;
    for (const QString& path : std::as_const(expanded_)) rebased.insert(rebase(path));
    expanded_ = rebased;
    const QString before = rootPath_;
    rootPath_ = rebase(rootPath_);
    currentFile_ = rebase(currentFile_);
    resolveRoot();
    if (rootPath_ != before) emit rootPathChanged(rootPath_);
  }
  if (isVisible() && !rootPath_.isEmpty()) rebuildModel();
  refreshHeader();
}

QModelIndex FileTreePanel::indexForPath(const QString& path) const {
  if (!model_ || !proxy_) return {};
  const QString normal = modelPath(path);
  if (samePath(normal, rootPath_)) return tree_->rootIndex();
  if (!isInside(normal, rootPath_)) return {};
  return proxy_->mapFromSource(model_->index(normal));
}

QString FileTreePanel::pathForIndex(const QModelIndex& index) const {
  if (!model_ || !proxy_ || !index.isValid()) return {};
  return normalizedPath(model_->filePath(proxy_->mapToSource(index)));
}

bool FileTreePanel::isDirectory(const QModelIndex& index) const {
  return model_ && proxy_ && index.isValid() && model_->isDir(proxy_->mapToSource(index));
}

bool FileTreePanel::isExpandedIndex(const QModelIndex& index) const { return tree_->isExpanded(index); }

bool FileTreePanel::isCurrentIndex(const QModelIndex& index) const {
  return !currentFile_.isEmpty() && samePath(pathForIndex(index), modelPath(currentFile_));
}

QStringList FileTreePanel::visibleChildNames(const QString& directory) const {
  QStringList names;
  const QModelIndex parent = indexForPath(directory);
  if (!proxy_ || !parent.isValid()) return names;
  for (int row = 0; row < proxy_->rowCount(parent); ++row) {
    names << proxy_->index(row, 0, parent).data(Qt::DisplayRole).toString();
  }
  return names;
}

void FileTreePanel::expandAncestors(const QString& path) {
  QStringList chain;
  for (QString folder = QFileInfo(modelPath(path)).absolutePath(); isInside(folder, rootPath_);
       folder = QFileInfo(folder).absolutePath()) {
    chain.prepend(folder);
  }
  for (const QString& folder : chain) {
    const QModelIndex index = indexForPath(folder);
    if (index.isValid()) tree_->expand(index);
  }
}

void FileTreePanel::revealFile(const QString& path) {
  const QString file = expandedPath(path);
  if (file.isEmpty()) return;
  // Opened from elsewhere (Ctrl+O, a drop, a link, another window): the panel
  // follows the document to its folder, so it is always listed.
  if (!section_ && (rootPath_.isEmpty() || !isUnderRoot(file))) setRootPath(QFileInfo(file).absolutePath());
  // A folded section opens now, not only once its listing has arrived.
  if (section_) setCollapsed(false);
  revealPending_ = file;
  applyReveal();
}

void FileTreePanel::applyReveal() {
  if (!model_ || revealPending_.isEmpty()) return;
  const QString file = std::exchange(revealPending_, QString());
  expandAncestors(file);
  QTimer::singleShot(0, this, [this, file] {
    const QModelIndex index = indexForPath(file);
    if (index.isValid()) {
      tree_->setCurrentIndex(index);
      tree_->scrollTo(index);
      if (section_) {
        setCollapsed(false);
        fitHeight();
        showRow(index);
      }
    }
  });
}

void FileTreePanel::setCurrentFile(const QString& path, bool dirty) {
  const QString file = normalizedPath(path);
  if (file == currentFile_ && dirty == currentDirty_) return;
  currentFile_ = file;
  currentDirty_ = dirty;
  tree_->viewport()->update();
}

// ---------------------------------------------------------------- interaction

void FileTreePanel::activate(const QModelIndex& index, bool fromMouse) {
  if (!index.isValid()) return;
  if (isDirectory(index)) {
    // The second press of a double click must not undo the first toggle.
    if (fromMouse && lastToggle_ == index && lastToggleClock_.isValid() &&
        lastToggleClock_.elapsed() < QGuiApplication::styleHints()->mouseDoubleClickInterval()) {
      return;
    }
    lastToggle_ = index;
    lastToggleClock_.restart();
    tree_->setExpanded(index, !tree_->isExpanded(index));
    return;
  }
  emit fileActivated(pathForIndex(index));
}

QString FileTreePanel::moveMimeType() { return QStringLiteral("application/x-vellora-file-tree-entry"); }

bool FileTreePanel::canMoveInto(const QString& path, const QString& directory) const {
  if (path.isEmpty() || directory.isEmpty() || rootPath_.isEmpty()) return false;
  if (!isInside(path, rootPath_) && !(acceptsForeign && acceptsForeign(path))) return false;
  if (!samePath(directory, rootPath_) && !isInside(directory, rootPath_)) return false;
  if (samePath(QFileInfo(path).absolutePath(), directory)) return false;
  return !samePath(path, directory) && !isInside(directory, path);
}

void FileTreePanel::requestMove(const QString& path, const QString& directory) {
  cancelRename();
  if (canMoveInto(path, directory)) emit moveRequested(path, directory);
}

QString FileTreePanel::targetDirectory(const QModelIndex& index) const {
  if (!index.isValid()) return rootPath_;
  const QString path = pathForIndex(index);
  return isDirectory(index) ? path : QFileInfo(path).absolutePath();
}

void FileTreePanel::showContextMenu(const QPoint& position) {
  if (rootPath_.isEmpty()) return;
  const QModelIndex index = tree_->indexAt(position);
  const QString path = index.isValid() ? pathForIndex(index) : rootPath_;
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("fileTreeMenu"));
  styleMenu(&menu);
  QAction* create = menu.addAction(ui::tr("新建"));
  QAction* rename = nullptr;
  QAction* remove = nullptr;
  if (index.isValid()) {
    rename = menu.addAction(ui::tr("重命名"));
    rename->setShortcut(shortcuts::sequence(shortcuts::Action::Rename));
    remove = menu.addAction(ui::tr("删除"));
    remove->setShortcut(shortcuts::sequence(shortcuts::Action::Delete));
  }
  menu.addSeparator();
  QAction* copy = menu.addAction(ui::tr("复制路径"));
  QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(position));
  if (chosen == create) emit newFileRequested(targetDirectory(index));
  else if (chosen && chosen == rename) beginRename(path);
  else if (chosen && chosen == remove) requestDelete(path);
  else if (chosen == copy) QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path));
}

bool FileTreePanel::eventFilter(QObject* watched, QEvent* event) {
  if (watched == header_ && (event->type() == QEvent::Enter || event->type() == QEvent::Leave)) {
    const bool hovered = event->type() == QEvent::Enter;
    if (hovered != headerHovered_) {
      headerHovered_ = hovered;
      newButton_->setVisible(!rootPath_.isEmpty() && (!section_ || headerHovered_));
    }
    return QFrame::eventFilter(watched, event);
  }
  if (watched == titleLabel_) {
    if (section_ && event->type() == QEvent::MouseButtonRelease &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
      setCollapsed(!collapsed_);
      return true;
    }
    return QFrame::eventFilter(watched, event);
  }
  if (watched == tree_->viewport()) {
    const QEvent::Type type = event->type();
    if (type == QEvent::MouseMove || type == QEvent::HoverMove || type == QEvent::Leave || type == QEvent::HoverLeave) {
      QModelIndex row;
      if (type == QEvent::MouseMove)
        row = tree_->indexAt(static_cast<QMouseEvent*>(event)->position().toPoint()).siblingAtColumn(0);
      else if (type == QEvent::HoverMove)
        row = tree_->indexAt(static_cast<QHoverEvent*>(event)->position().toPoint()).siblingAtColumn(0);
      if (QModelIndex(hoveredRow_) != row) {
        hoveredRow_ = row;
        tree_->viewport()->update();
      }
    }
    if (event->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
      const auto* mouse = static_cast<const QMouseEvent*>(event);
      const QModelIndex index = tree_->indexAt(mouse->pos());
      if (addButtonRect(index).contains(mouse->pos())) {
        // A new document in this folder, as the context menu's "New" does.
        emit newFileRequested(pathForIndex(index));
        return true;
      }
    }
    if (event->type() == QEvent::MouseButtonPress) {
      const auto* mouse = static_cast<const QMouseEvent*>(event);
      const QModelIndex index = tree_->indexAt(mouse->pos());
      pressOnBranch_ =
          index.isValid() && isDirectory(index) && mouse->pos().x() < tree_->visualRect(index).left();
    } else if (event->type() == QEvent::MouseButtonRelease) {
      QTimer::singleShot(0, this, [this] { pressOnBranch_ = false; });
    }
    return QFrame::eventFilter(watched, event);
  }
  if (watched == renameEditor_) {
    if (event->type() == QEvent::KeyPress) {
      const auto* key = static_cast<QKeyEvent*>(event);
      if (key->key() == Qt::Key_Escape) { cancelRename(true); return true; }
      if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) { commitRename(true); return true; }
    } else if (event->type() == QEvent::FocusOut) {
      const auto* focus = static_cast<const QFocusEvent*>(event);
      if (focus->reason() != Qt::PopupFocusReason && focus->reason() != Qt::ActiveWindowFocusReason) {
        commitRename(false);
      }
    }
    return QFrame::eventFilter(watched, event);
  }
  if (watched == tree_ && event->type() == QEvent::KeyPress) {
    const auto* key = static_cast<QKeyEvent*>(event);
    const QModelIndex current = tree_->currentIndex();
    if ((key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier) &&
        (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
      activate(current, false);
      return true;
    }
    if (current.isValid() && shortcuts::matches(shortcuts::Action::Rename, key)) {
      beginRename(pathForIndex(current));
      return true;
    }
    if (current.isValid() && shortcuts::matches(shortcuts::Action::Delete, key)) {
      requestDelete(pathForIndex(current));
      return true;
    }
  }
  return QFrame::eventFilter(watched, event);
}

// ---------------------------------------------------------------- rename

void FileTreePanel::beginRename(const QString& path) {
  cancelRename();
  pendingRename_ = expandedPath(path);
  renameAttempts_ = 0;
  if (pendingRename_.isEmpty()) return;
  // The field needs its row on screen: a folded section opens first.
  if (section_) setCollapsed(false);
  renameTimer_.start();
  tryBeginRename();
}

void FileTreePanel::tryBeginRename() {
  if (pendingRename_.isEmpty()) { renameTimer_.stop(); return; }
  // The model lists a new or renamed entry asynchronously; give up after ~3 s.
  if (++renameAttempts_ > 60) { pendingRename_.clear(); renameTimer_.stop(); return; }
  const QModelIndex index = indexForPath(pendingRename_);
  if (!index.isValid() || !tree_->isVisible()) return;
  expandAncestors(pendingRename_);
  tree_->scrollTo(index);
  const QRect rect = tree_->visualRect(index);
  if (!rect.isValid() || rect.isEmpty()) return;
  renameTimer_.stop();
  // In the sidebar's scrolled list of folders, the row is brought into view.
  showRow(index);
  openRenameEditor(index, std::exchange(pendingRename_, QString()));
}

void FileTreePanel::openRenameEditor(const QModelIndex& index, const QString& path) {
  renamePath_ = path;
  renameIndex_ = QPersistentModelIndex(index);
  tree_->setCurrentIndex(index);
  renameEditor_ = new QLineEdit(tree_->viewport());
  renameEditor_->setObjectName(QStringLiteral("fileTreeRenameEditor"));
  hairline::set(renameEditor_, theme::HairlineAll, theme::radiusRow(), true);
  renameEditor_->setAccessibleName(ui::tr("重命名"));
  const QString name = QFileInfo(path).fileName();
  renameEditor_->setText(name);
  const int dot = isDirectory(index) ? -1 : name.lastIndexOf(QLatin1Char('.'));
  renameEditor_->setSelection(0, dot > 0 ? dot : name.size());
  renameEditor_->installEventFilter(this);
  positionRenameEditor();
  renameEditor_->show();
  renameEditor_->setFocus(Qt::OtherFocusReason);
}

void FileTreePanel::positionRenameEditor() {
  if (!renameEditor_) return;
  const bool focused = renameEditor_->hasFocus();
  // The entry is gone, or an ancestor folder was collapsed: the field has no
  // row left to stand on. Cancel rather than hide it: hiding a focused field
  // moves focus away, which used to commit a name the user never confirmed.
  // A row that has only scrolled out of view keeps its rect and its field,
  // which scrolls back with it.
  if (!renameIndex_.isValid()) { cancelRename(focused); return; }
  const QRect rect = tree_->visualRect(renameIndex_);
  if (rect.isEmpty()) { cancelRename(focused); return; }
  renameEditor_->setGeometry(rect.left() + kTextInset - 6, rect.top() + 2,
                             qMax(64, rect.width() - kTextInset), rect.height() - 4);
  renameEditor_->show();
}

void FileTreePanel::commitRename(bool refocus) {
  if (!renameEditor_) return;
  const QString path = std::exchange(renamePath_, QString());
  const QString name = renameEditor_->text();
  closeRenameEditor(refocus);
  if (path.isEmpty() || name.trimmed().isEmpty() || name == QFileInfo(path).fileName()) return;
  emit renameRequested(path, name);
}

void FileTreePanel::cancelRename(bool refocus) {
  pendingRename_.clear();
  renameTimer_.stop();
  renamePath_.clear();
  closeRenameEditor(refocus);
}

void FileTreePanel::closeRenameEditor(bool refocus) {
  renameIndex_ = QPersistentModelIndex();
  QLineEdit* editor = std::exchange(renameEditor_, nullptr);
  if (!editor) return;
  editor->removeEventFilter(this);
  editor->hide();
  editor->deleteLater();
  if (refocus) tree_->setFocus(Qt::OtherFocusReason);
}

// ---------------------------------------------------------------- sidebar

SidePanel::SidePanel(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("sidePanel"));
  setAccessibleName(ui::tr("侧边栏"));
  setAttribute(Qt::WA_StyledBackground, true);
  setFixedWidth(232);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(theme::kSpaceSm, theme::kSpaceSm, 0, theme::kSpaceMd);
  layout->setSpacing(theme::kSpaceSm);

  auto* header = new QWidget(this);
  header->setFixedHeight(theme::controlHeight());
  auto* row = new QHBoxLayout(header);
  row->setContentsMargins(theme::kSpaceXs, 0, theme::kSpaceMd, 0);
  row->setSpacing(theme::kSpaceXs);
  const auto makeTab = [this, header, row](Tab kind, const QString& text) {
    auto* tab = new QToolButton(header);
    tab->setObjectName(QStringLiteral("sideTab"));
    tab->setText(text);
    tab->setAccessibleName(text);
    tab->setCheckable(true);
    tab->setAutoExclusive(true);
    tab->setToolButtonStyle(Qt::ToolButtonTextOnly);
    tab->setFixedHeight(theme::controlHeight());
    tab->setCursor(Qt::PointingHandCursor);
    tab->setFocusPolicy(Qt::TabFocus);
    connect(tab, &QToolButton::clicked, this, [this, kind] {
      preferred_ = kind;
      showTab(kind);
      emit tabChosen(kind);
    });
    row->addWidget(tab);
    return tab;
  };
  filesTab_ = makeTab(Files, ui::tr("文件"));
  outlineTab_ = makeTab(Outline, ui::tr("大纲"));
  row->addStretch(1);
  closeButton_ = makeIconButton(header, ui::tr("关闭侧边栏"), theme::compactControlHeight(), theme::iconSize());
  closeButton_->setObjectName(QStringLiteral("sideClose"));
  row->addWidget(closeButton_);
  layout->addWidget(header);

  stack_ = new QStackedWidget(this);
  roots_ = new RootsPanel(stack_);
  outline_ = new OutlinePanel(stack_);
  outline_->setEmbedded(true);
  stack_->addWidget(roots_);
  stack_->addWidget(outline_);
  layout->addWidget(stack_, 1);

  connect(closeButton_, &QToolButton::clicked, this, &SidePanel::closeRequested);

  applyTheme();
  theme::onColorSchemeChanged(this, &SidePanel::applyTheme);
  refreshTabs();
}

FileTreePanel* SidePanel::files() const {
  return roots_->panels().isEmpty() ? nullptr : roots_->panels().first();
}

SidePanel::Tab SidePanel::currentTab() const {
  return stack_->currentWidget() == outline_ ? Outline : Files;
}

void SidePanel::setCurrentTab(Tab tab) {
  preferred_ = tab;
  showTab(tab);
}

void SidePanel::setOutlineAvailable(bool available) {
  if (outlineAvailable_ == available) return;
  outlineAvailable_ = available;
  showTab(preferred_);
}

void SidePanel::showTab(Tab tab) {
  const Tab shown = tab == Outline && outlineAvailable_ ? Outline : Files;
  const bool changed = currentTab() != shown;
  stack_->setCurrentWidget(shown == Outline ? static_cast<QWidget*>(outline_) : roots_);
  // In from the side of its tab: the outline from the right, files from the left.
  if (changed) enterSurface(stack_->currentWidget(), QPointF(shown == Outline ? 8 : -8, 0));
  refreshTabs();
  if (changed) emit currentTabChanged(shown);
}

void SidePanel::refreshTabs() {
  outlineTab_->setEnabled(outlineAvailable_);
  outlineTab_->setToolTip(outlineAvailable_ ? QString() : ui::tr("打开文档后可查看大纲"));
  (currentTab() == Outline ? outlineTab_ : filesTab_)->setChecked(true);
}

void SidePanel::focusCurrent() {
  if (currentTab() == Files) roots_->focusTree();
  else outlineTab_->setFocus(Qt::OtherFocusReason);
}

void SidePanel::setTopInset(int inset) {
  QMargins margins = layout()->contentsMargins();
  if (margins.top() == theme::kSpaceSm + inset) return;
  margins.setTop(theme::kSpaceSm + inset);
  layout()->setContentsMargins(margins);
}

void SidePanel::setFloating(bool floating) {
  if (floating_ == floating) return;
  floating_ = floating;
  setFixedWidth(floating ? 248 : 232);
  // Floating: the card shadow, and in from the window's left edge, where
  // the docked sidebar lives.
  setGraphicsEffect(floating ? createSurfaceEffect(this, theme::Elevation::Card, QPointF(-12, 0)) : nullptr);
  applyTheme();
}

void SidePanel::applyTheme() {
  const QString hover = theme::rgbaCss(theme::hover());
  const QString panel = applySidebarPanelChrome(this, "sidePanel", floating_);
  setStyleSheet(panel + QStringLiteral(
      "QToolButton#sideTab { border: 1px solid transparent; border-radius: %6px; background: transparent;"
      "  color: %1; padding: 0 12px; font-size: 13px; }"
      "QToolButton#sideTab:hover:enabled { background: %2; color: %4; }"
      "QToolButton#sideTab:checked { background: %3; color: %4; font-weight: 500; }"
      "QToolButton#sideTab:disabled { color: %5; }"
      "QToolButton#sideTab:focus { outline: 0; }")
      .arg(theme::muted().name(), hover, theme::rgbaCss(theme::pressed()), theme::text().name(),
           theme::disabled().name())
      .arg(theme::radiusRow()) +
      chromeGhostButtonStyle(QStringLiteral("QToolButton#sideClose"), theme::radiusRow()));
  closeButton_->setIcon(chromeStrokeIcon(QString::fromLatin1(chrome_icons::kClose), theme::muted()));
  update();
}

// ---------------------------------------------------------------- folders

RootsPanel::RootsPanel(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("rootsPanel"));
  setAccessibleName(ui::tr("文件"));
  setAttribute(Qt::WA_StyledBackground, true);
  auto* layout = zeroLayout<QVBoxLayout>(this, theme::kSpaceXs);

  auto* header = new QWidget(this);
  header->setFixedHeight(theme::controlHeight());
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(theme::kSpaceSm, 0, theme::kSpaceMd, 0);
  headerLayout->setSpacing(theme::kSpaceXs);
  titleLabel_ = new QLabel(ui::tr("文件夹"), header);
  titleLabel_->setObjectName(QStringLiteral("rootsTitle"));
  headerLayout->addWidget(titleLabel_, 1);
  addButton_ = makeIconButton(header, ui::tr("添加文件夹"), theme::compactControlHeight(), theme::iconSize());
  collapseButton_ = makeIconButton(header, ui::tr("全部折叠"), theme::compactControlHeight(), theme::iconSize());
  headerLayout->addWidget(addButton_);
  headerLayout->addWidget(collapseButton_);
  layout->addWidget(header);

  scroll_ = new QScrollArea(this);
  scroll_->setObjectName(QStringLiteral("rootsScroll"));
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setWidgetResizable(true);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_->viewport()->setAutoFillBackground(false);
  list_ = new QWidget(scroll_);
  list_->setObjectName(QStringLiteral("rootsList"));
  list_->setAutoFillBackground(false);
  listLayout_ = new QVBoxLayout(list_);
  listLayout_->setContentsMargins(0, 0, 0, theme::kSpaceSm);
  listLayout_->setSpacing(theme::kSpaceSm);
  listLayout_->addStretch(1);
  scroll_->setWidget(list_);
  layout->addWidget(scroll_, 1);

  empty_ = new QWidget(this);
  auto* emptyLayout = new QVBoxLayout(empty_);
  emptyLayout->setContentsMargins(theme::kSpaceSm, theme::kSpaceSm, theme::kSpaceMd, theme::kSpaceSm);
  emptyLayout->setSpacing(theme::kSpaceSm);
  emptyButton_ = new QPushButton(ui::tr("添加文件夹"), empty_);
  emptyButton_->setCursor(Qt::PointingHandCursor);
  emptyButton_->setFixedHeight(theme::controlHeight());
  emptyHint_ = new QLabel(ui::tr("或将文件夹拖到这里"), empty_);
  emptyHint_->setObjectName(QStringLiteral("fileTreeEmptyHint"));
  emptyHint_->setWordWrap(true);
  emptyLayout->addWidget(emptyButton_, 0, Qt::AlignLeft);
  emptyLayout->addWidget(emptyHint_);
  emptyLayout->addStretch(1);
  layout->addWidget(empty_, 1);

  connect(addButton_, &QToolButton::clicked, this, &RootsPanel::addFolderRequested);
  connect(emptyButton_, &QPushButton::clicked, this, &RootsPanel::addFolderRequested);
  connect(collapseButton_, &QToolButton::clicked, this, &RootsPanel::collapseAll);
  connect(scroll_->verticalScrollBar(), &QScrollBar::rangeChanged, this, &RootsPanel::restoreScroll);
  connect(scroll_->verticalScrollBar(), &QScrollBar::actionTriggered, this, [this] { pendingScroll_ = -1; });
  // The rows moved under a still mouse: no folder's "+" stays on the wrong row.
  connect(scroll_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
    for (FileTreePanel* panel : std::as_const(panels_)) panel->clearHover();
  });
  applyTheme();
  theme::onColorSchemeChanged(this, &RootsPanel::applyTheme);
  refreshEmpty();
}

void RootsPanel::applyTheme() {
  setStyleSheet(
      QStringLiteral(
          "#rootsPanel { background: transparent; border: 0; }"
          "QLabel#rootsTitle { color: %1; font-size: 12px; }"
          "QLabel#fileTreeEmptyHint { color: %2; font-size: 12px; }"
          "#rootsPanel QPushButton { border: 1px solid transparent; border-radius: 8px; padding: 0 12px;"
          "  background: %4; color: %3; font-size: 13px; }"
          "#rootsPanel QPushButton:hover { background: %5; }"
          "#rootsPanel QPushButton:focus { outline: 0; }"
          "QScrollArea#rootsScroll, QWidget#rootsList { background: transparent; border: 0; }")
          .arg(theme::muted().name(), theme::faintText().name(), theme::text().name(),
               theme::rgbaCss(theme::secondaryFill()), theme::rgbaCss(theme::secondaryFillHover())) +
      chromeGhostButtonStyle(QStringLiteral("QToolButton"), 6, QColor(),
                             QStringLiteral(" color: %1; font-size: 16px;").arg(theme::muted().name())) +
      theme::verticalScrollBarCss(true));
  addButton_->setIcon(chromeStrokeIcon(
      QStringLiteral("<path d='M2.5 5.5a1 1 0 0 1 1-1h4l2 2h7a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1h-13a1 1 0 0 1-1-1Z'/>"
                     "<path d='M10 9v5M7.5 11.5h5'/>"),
      theme::muted()));
  collapseButton_->setIcon(QIcon());  // drawn again in the new colours
  refreshCollapseButton();
}

int RootsPanel::indexOfRoot(const QString& root) const {
  for (int i = 0; i < panels_.size(); ++i)
    if (FileTreePanel::samePath(panels_.at(i)->rootPath(), root)) return i;
  return -1;
}

QStringList RootsPanel::roots() const {
  QStringList list;
  for (const FileTreePanel* panel : panels_) list << panel->rootPath();
  return list;
}

QStringList RootsPanel::rememberedRoots() const {
  QStringList list;
  for (const FileTreePanel* panel : panels_)
    if (!panel->isTemporary()) list << panel->rootPath();
  return list;
}

QString RootsPanel::rootPath() const { return panels_.isEmpty() ? QString() : panels_.first()->rootPath(); }

FileTreePanel* RootsPanel::panelFor(const QString& path) const {
  FileTreePanel* best = nullptr;
  const QString normal = FileTreePanel::normalizedPath(path);
  for (FileTreePanel* panel : panels_) {
    const QString root = panel->rootPath();
    if (!FileTreePanel::samePath(normal, root) && !FileTreePanel::isInside(normal, root)) {
      // Resolved once per folder, not on every call (drags ask on each move).
      const QString resolved = panel->resolvedRootPath();
      if (resolved.isEmpty() || (!FileTreePanel::samePath(normal, resolved) && !FileTreePanel::isInside(normal, resolved)))
        continue;
    }
    if (!best || root.size() > best->rootPath().size()) best = panel;
  }
  return best;
}

FileTreePanel* RootsPanel::makePanel(const QString& root) {
  auto* panel = new FileTreePanel(list_);
  panel->setSectionMode(true);
  panel->setRootPath(root);
  panel->setCurrentFile(currentFile_, currentDirty_);
  panel->acceptsForeign = [this, panel](const QString& path) {
    FileTreePanel* owner = panelFor(path);
    return owner && owner != panel;
  };
  connect(panel, &FileTreePanel::fileActivated, this, &RootsPanel::fileActivated);
  connect(panel, &FileTreePanel::contentHeightChanged, this, &RootsPanel::refreshCollapseButton);
  connect(panel, &FileTreePanel::openFolderRequested, this, &RootsPanel::addFolderRequested);
  connect(panel, &FileTreePanel::newFileRequested, this, &RootsPanel::newFileRequested);
  connect(panel, &FileTreePanel::renameRequested, this, &RootsPanel::renameRequested);
  connect(panel, &FileTreePanel::deleteRequested, this, &RootsPanel::deleteRequested);
  connect(panel, &FileTreePanel::moveRequested, this, &RootsPanel::moveRequested);
  connect(panel, &FileTreePanel::sectionMenuRequested, this,
          [this, panel](const QPoint& global) { showSectionMenu(panel, global); });
  connect(panel, &FileTreePanel::rowShown, this, [this, panel](const QRect& rect) {
    // A row the user should see wins over the position kept for a rename.
    pendingScroll_ = -1;
    const QPoint top = panel->mapTo(list_, rect.topLeft());
    scroll_->ensureVisible(top.x(), top.y() + rect.height() / 2, 0, rect.height() / 2 + 4);
  });
  connect(panel, &FileTreePanel::rootPathChanged, this, [this, panel](const QString&) {
    sectionsUpdated(!panel->isTemporary());
  });
  return panel;
}

namespace {
// How a folder being added stands to one already in the sidebar, compared as
// written and with links / junctions resolved, so an alias is caught too.
enum class Relation { None, Same, Inside, Contains };

Relation relationOf(const QString& root, const QString& rootResolved, const QString& existing) {
  const QString existingResolved = FileTreePanel::canonicalExisting(existing);
  const auto same = [](const QString& a, const QString& b) { return !a.isEmpty() && FileTreePanel::samePath(a, b); };
  if (same(root, existing) || same(rootResolved, existingResolved)) return Relation::Same;
  if (FileTreePanel::isInside(root, existing) ||
      (!rootResolved.isEmpty() && FileTreePanel::isInside(rootResolved, existingResolved)))
    return Relation::Inside;
  if (FileTreePanel::isInside(existing, root) ||
      (!existingResolved.isEmpty() && FileTreePanel::isInside(existingResolved, rootResolved)))
    return Relation::Contains;
  return Relation::None;
}
}  // namespace

RootsPanel::AddResult RootsPanel::addRoot(const QString& path, bool remembered, QString* other) {
  const QString root = FileTreePanel::expandedPath(path);
  if (root.isEmpty() || !QFileInfo(root).isDir()) return AddResult::Missing;
  const QString resolved = FileTreePanel::canonicalExisting(root);
  // Read only first: nothing is removed unless the folder is then added.
  QList<FileTreePanel*> givingWay;
  for (FileTreePanel* panel : std::as_const(panels_)) {
    const QString existing = panel->rootPath();
    const Relation relation = relationOf(root, resolved, existing);
    if (relation == Relation::None) continue;
    if (relation == Relation::Same) {
      if (other) *other = existing;
      if (remembered && panel->isTemporary()) keepRoot(existing);
      return AddResult::Exists;
    }
    // A temporary folder gives way to the one around it, and to a folder
    // inside it the user adds.
    if (panel->isTemporary() && (relation == Relation::Contains || remembered)) {
      givingWay << panel;
      continue;
    }
    if (other) *other = existing;
    return relation == Relation::Inside ? AddResult::Inside : AddResult::Contains;
  }
  // The next temporary folder takes the place of the last.
  if (!remembered) {
    for (FileTreePanel* panel : std::as_const(panels_))
      if (panel->isTemporary() && !givingWay.contains(panel)) givingWay << panel;
  }
  for (FileTreePanel* panel : std::as_const(givingWay)) takeRoot(int(panels_.indexOf(panel)));
  FileTreePanel* panel = makePanel(root);
  panel->setTemporary(!remembered);
  panels_.append(panel);
  sectionsUpdated(remembered);
  return AddResult::Added;
}

bool RootsPanel::takeRoot(int index) {
  if (index < 0 || index >= panels_.size()) return false;
  FileTreePanel* panel = panels_.takeAt(index);
  const bool remembered = !panel->isTemporary();
  panel->hide();
  panel->deleteLater();
  return remembered;
}

void RootsPanel::sectionsUpdated(bool rememberedChanged) {
  relayout();
  updateActiveRoot();
  emit sectionsChanged();
  if (rememberedChanged) emit rememberedRootsChanged();
}

void RootsPanel::removeRoot(const QString& root) {
  const int index = indexOfRoot(root);
  if (index < 0) return;
  sectionsUpdated(takeRoot(index));
}

void RootsPanel::moveRoot(const QString& root, int delta) {
  const int index = indexOfRoot(root);
  const int target = index + delta;
  if (index < 0 || target < 0 || target >= panels_.size()) return;
  const QStringList before = rememberedRoots();
  const bool firstMoves = index == 0 || target == 0;
  panels_.move(index, target);
  relayout();
  // Without an open document the first folder is the active one.
  if (firstMoves) updateActiveRoot();
  if (rememberedRoots() != before) emit rememberedRootsChanged();
}

void RootsPanel::keepRoot(const QString& root) {
  const int index = indexOfRoot(root);
  if (index < 0 || !panels_.at(index)->isTemporary()) return;
  panels_.at(index)->setTemporary(false);
  emit rememberedRootsChanged();
}

void RootsPanel::setRoots(const QStringList& roots) {
  for (FileTreePanel* panel : std::exchange(panels_, {})) {
    panel->hide();
    panel->deleteLater();
  }
  for (const QString& path : roots) {
    const QString root = FileTreePanel::expandedPath(path);
    if (root.isEmpty() || !QFileInfo(root).isDir()) continue;
    // Saved by hand or by another version: the same rules as adding one.
    const QString resolved = FileTreePanel::canonicalExisting(root);
    const bool clash = std::any_of(panels_.cbegin(), panels_.cend(), [&](const FileTreePanel* panel) {
      return relationOf(root, resolved, panel->rootPath()) != Relation::None;
    });
    if (!clash) panels_.append(makePanel(root));
  }
  sectionsUpdated(false);
}

void RootsPanel::relayout() {
  for (int i = listLayout_->count() - 1; i >= 0; --i) {
    QLayoutItem* item = listLayout_->itemAt(i);
    if (item->widget()) listLayout_->removeItem(item), delete item;
  }
  for (int i = 0; i < panels_.size(); ++i) {
    listLayout_->insertWidget(i, panels_.at(i));
    panels_.at(i)->show();
  }
  refreshEmpty();
}

void RootsPanel::refreshEmpty() {
  const bool none = panels_.isEmpty();
  scroll_->setVisible(!none);
  empty_->setVisible(none);
  collapseButton_->setVisible(!none);
  refreshCollapseButton();
}

void RootsPanel::updateActiveRoot() {
  QString root;
  if (FileTreePanel* panel = currentFile_.isEmpty() ? nullptr : panelFor(currentFile_)) root = panel->rootPath();
  else if (!currentFile_.isEmpty()) root = QFileInfo(currentFile_).absolutePath();
  else if (!panels_.isEmpty()) root = panels_.first()->rootPath();
  if (root == activeRoot_) return;
  activeRoot_ = root;
  emit activeRootChanged(root);
}

void RootsPanel::revealFile(const QString& path) {
  const QString file = FileTreePanel::expandedPath(path);
  if (file.isEmpty()) return;
  FileTreePanel* panel = panelFor(file);
  if (!panel) {
    // Opened from elsewhere (Ctrl+O, a drop, a link, another window): its
    // folder shows too. The first folder of all is remembered; later ones are
    // temporary until the user keeps them.
    addRoot(QFileInfo(file).absolutePath(), panels_.isEmpty());
    panel = panelFor(file);
  }
  if (!panel) {
    // Its folder holds a sidebar folder, and sections never nest: no section
    // lists it, and the temporary one, for a file no longer open, goes.
    for (int i = int(panels_.size()) - 1; i >= 0; --i)
      if (panels_.at(i)->isTemporary()) {
        takeRoot(i);
        sectionsUpdated(false);
      }
    return;
  }
  panel->revealFile(file);
}

void RootsPanel::setCurrentFile(const QString& path, bool dirty) {
  currentFile_ = FileTreePanel::normalizedPath(path);
  currentDirty_ = dirty;
  for (FileTreePanel* panel : std::as_const(panels_)) panel->setCurrentFile(path, dirty);
  updateActiveRoot();
}

void RootsPanel::showEvent(QShowEvent* event) {
  QFrame::showEvent(event);
  if (event->spontaneous()) return;
  armScrollRestore();
}

void RootsPanel::hideEvent(QHideEvent* event) {
  QFrame::hideEvent(event);
  // A minimised window keeps its listing; only a real hide releases it.
  if (event->spontaneous() || (window() && window()->isMinimized())) return;
  rememberScroll();
}

void RootsPanel::rememberScroll() {
  if (pendingScroll_ < 0) {
    const int value = scroll_->verticalScrollBar()->value();
    if (value > 0) pendingScroll_ = value;
  }
  ++scrollGeneration_;
}

void RootsPanel::armScrollRestore() {
  if (pendingScroll_ < 0 || !isVisible()) return;
  // Put back by restoreScroll() as the listings grow again; given up once
  // they had time to (a folder now shorter never reaches the old position).
  QTimer::singleShot(3000, this, [this, generation = ++scrollGeneration_] {
    if (generation == scrollGeneration_) pendingScroll_ = -1;
  });
}

void RootsPanel::suspendWatching() {
  // Each listing goes and comes back shorter at first: keep the place in the
  // sidebar too, not only in each (unscrolled) tree.
  rememberScroll();
  for (FileTreePanel* panel : std::as_const(panels_)) panel->suspendWatching();
}

void RootsPanel::resumeWatching(const QString& renamedFrom, const QString& renamedTo) {
  for (FileTreePanel* panel : std::as_const(panels_)) panel->resumeWatching(renamedFrom, renamedTo);
  armScrollRestore();
}

void RootsPanel::restoreScroll() {
  QScrollBar* bar = scroll_->verticalScrollBar();
  if (pendingScroll_ < 0 || bar->maximum() < pendingScroll_) return;
  bar->setValue(std::exchange(pendingScroll_, -1));
}

void RootsPanel::beginRename(const QString& path) {
  if (FileTreePanel* panel = panelFor(path)) panel->beginRename(path);
}

bool RootsPanel::isRenameEditor(const QWidget* widget) const {
  if (!widget) return false;
  for (const FileTreePanel* panel : panels_)
    if (panel->renameEditor() == widget) return true;
  return false;
}

void RootsPanel::focusTree() {
  if (panels_.isEmpty()) { emptyButton_->setFocus(Qt::OtherFocusReason); return; }
  FileTreePanel* panel = currentFile_.isEmpty() ? nullptr : panelFor(currentFile_);
  (panel ? panel : panels_.first())->focusTree();
}

bool RootsPanel::allFolded() const {
  if (panels_.isEmpty()) return false;
  for (FileTreePanel* panel : std::as_const(panels_))
    if (!panel->isCollapsed()) return false;
  return true;
}

void RootsPanel::collapseAll() {
  if (!allFolded()) {
    // Remember which folders were open, so the same button can bring them
    // back. What was open inside each folder stays with its section anyway.
    foldSnapshot_.clear();
    for (FileTreePanel* panel : std::as_const(panels_)) foldSnapshot_.insert(panel->rootPath(), panel->isCollapsed());
    for (FileTreePanel* panel : std::as_const(panels_)) panel->setCollapsed(true);
  } else {
    // Back to how they were before folding all; a folder added since, or
    // nothing to go back to, opens.
    bool anyOpen = false;
    for (FileTreePanel* panel : std::as_const(panels_)) {
      const bool folded = foldSnapshot_.value(panel->rootPath(), false);
      panel->setCollapsed(folded);
      anyOpen = anyOpen || !folded;
    }
    if (!anyOpen)
      for (FileTreePanel* panel : std::as_const(panels_)) panel->setCollapsed(false);
    foldSnapshot_.clear();
  }
  refreshCollapseButton();
}

void RootsPanel::refreshCollapseButton() {
  const bool expand = allFolded();
  if (collapseButton_->property("expandAll").toBool() == expand && !collapseButton_->icon().isNull()) return;
  collapseButton_->setProperty("expandAll", expand);
  collapseButton_->setAccessibleName(expand ? ui::tr("全部展开") : ui::tr("全部折叠"));
  collapseButton_->setToolTip(collapseButton_->accessibleName());
  collapseButton_->setIcon(chromeStrokeIcon(expand ? QStringLiteral("<path d='M6 4l4 4 4-4M6 12l4 4 4-4'/>")
                                                   : QStringLiteral("<path d='M6 8l4-4 4 4M6 16l4-4 4 4'/>"),
                                            theme::muted()));
}

void RootsPanel::showSectionMenu(FileTreePanel* section, const QPoint& global) {
  // The menu runs its own event loop: the section may be removed meanwhile.
  const QPointer<FileTreePanel> panel(section);
  const QString root = panel->rootPath();
  const int index = int(panels_.indexOf(panel));
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("rootsMenu"));
  menu.setToolTipsVisible(true);
  styleMenu(&menu);
  QAction* create = menu.addAction(ui::tr("新建"));
  QAction* fold = menu.addAction(panel->isCollapsed() ? ui::tr("展开") : ui::tr("折叠"));
  QAction* copy = menu.addAction(ui::tr("复制路径"));
  QAction* keep = nullptr;
  if (panel->isTemporary()) {
    menu.addSeparator();
    keep = menu.addAction(ui::tr("保留在侧边栏"));
  }
  menu.addSeparator();
  QAction* up = menu.addAction(ui::tr("上移"));
  up->setEnabled(index > 0);
  QAction* down = menu.addAction(ui::tr("下移"));
  down->setEnabled(index >= 0 && index < panels_.size() - 1);
  menu.addSeparator();
  QAction* remove = menu.addAction(ui::tr("从侧边栏移除"));
  remove->setToolTip(ui::tr("只是不再显示，文件夹里的文件不会删除。"));
  QAction* chosen = menu.exec(global);
  if (!chosen || !panel || !panels_.contains(panel.data())) return;
  if (chosen == create) emit newFileRequested(root);
  else if (chosen == fold) panel->setCollapsed(!panel->isCollapsed());
  else if (chosen == copy) QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(root));
  else if (chosen == keep) keepRoot(root);
  else if (chosen == up) moveRoot(root, -1);
  else if (chosen == down) moveRoot(root, 1);
  else if (chosen == remove) removeRoot(root);
}
