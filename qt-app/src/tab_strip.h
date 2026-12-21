// The row of document tabs above the document. It only draws and reports what
// the user does; MainWindow owns the tabs and decides what each action means.
#pragma once

#include <QHash>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QVector>
#include <QWidget>

#include "spring.h"

class QToolButton;

class TabStrip : public QWidget {
  Q_OBJECT
 public:
  struct Item {
    QString title;
    // Told apart from a tab of the same title: its folder.
    QString hint;
    QString tooltip;
    bool dirty = false;
    bool pinned = false;
    // Which tab this is, kept while its file, title or place changes, so its
    // motion follows it; 0 when the caller has none (told apart by name).
    quint64 id = 0;
    bool operator==(const Item& other) const {
      return title == other.title && hint == other.hint && tooltip == other.tooltip && dirty == other.dirty &&
             pinned == other.pinned && id == other.id;
    }
  };

  explicit TabStrip(QWidget* parent = nullptr);

  void setItems(const QVector<Item>& items, int current);
  const QVector<Item>& items() const { return items_; }
  int current() const { return current_; }
  int count() const { return int(items_.size()); }
  // Where tab `index` is drawn (widget coordinates), for tests and menus.
  QRect tabRect(int index) const;
  QRect closeRect(int index) const;
  // Where tab `index` is shown this frame, on its way to tabRect() while the
  // row moves (widget coordinates), for tests.
  QRect shownTabRect(int index) const;
  // Where tab `index` was last actually painted (widget coordinates), for tests.
  QRect paintedTabRect(int index) const;
  void applyTheme();

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

 signals:
  void activated(int index);
  void closeRequested(int index);
  void menuRequested(int index, const QPoint& global);
  // Dragged from `from` to `to` (both before the move).
  void moved(int from, int to);
  void listRequested(const QPoint& global);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;

 private:
  struct DrawnTab {
    QString key;
    QRect rect;
  };
  struct HitTab {
    int index = -1;
    QRect rect;
  };
  int tabWidth(int index) const;
  int indexForKey(const QString& key) const;
  HitTab hitTabAt(const QPoint& position) const;
  int stripWidth() const;
  void layoutTabs();
  void keepCurrentVisible();
  // Scrolls the row to offset_ on `spring`.
  void scrollTo(const motion::Spring& spring);
  // Where a drag of the pressed tab would land: never across the line between
  // pinned and other tabs.
  int dropIndex(int x) const;
  // Tells every tab's spring where it now belongs (its place in the row, or
  // the place a drag would leave it), from where and how fast it is moving.
  void retargetMotion(const motion::Spring& spring);
  QString keyOf(int index) const;
  // Where tab `index` is drawn this frame, widget coordinates.
  QRectF shownRect(int index, double now) const;
  QRect shownTabRectAt(int index, double now) const;
  static QRect closeRectForTab(const QRect& tab);
  void updateHover(const QPoint& position);
  void syncToolTip(const QString& tip);
  bool motionFrame(double now);

  // One tab's place on screen, on springs: its left edge and its width.
  struct TabMotion {
    motion::Lane x;
    motion::Lane width;
  };
  QHash<QString, TabMotion> motion_;
  // The row's scroll and the current tab's highlight, which slides from the
  // tab it was on (an offset from the current tab that springs to nothing).
  motion::Lane scroll_;
  motion::Lane highlightX_;
  motion::Lane highlightWidth_;
  QString highlightKey_;
  motion::SpringClock* clock_ = nullptr;

  QVector<Item> items_;
  QVector<QRect> rects_;
  // Tab rects cached from the last paintEvent in paint order (dragged tab last).
  QVector<DrawnTab> drawnTabs_;
  double drawnScroll_ = 0.0;
  int current_ = -1;
  int hover_ = -1;
  bool hoverClose_ = false;
  QPoint hoverPos_;
  bool hasHoverPos_ = false;
  QString lastTip_;
  int pressed_ = -1;
  QPoint pressPos_;
  double dragStartX_ = 0;
  bool dragging_ = false;
  int dragX_ = 0;
  int offset_ = 0;
  QToolButton* listButton_ = nullptr;
};
