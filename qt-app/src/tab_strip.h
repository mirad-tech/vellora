// The row of document tabs above the document. It only draws and reports what
// the user does; MainWindow owns the tabs and decides what each action means.
#pragma once

#include <QPoint>
#include <QRect>
#include <QString>
#include <QVector>
#include <QWidget>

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
    bool operator==(const Item& other) const {
      return title == other.title && hint == other.hint && tooltip == other.tooltip && dirty == other.dirty &&
             pinned == other.pinned;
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
  int tabWidth(int index) const;
  int indexAt(const QPoint& position) const;
  int stripWidth() const;
  void layoutTabs();
  void keepCurrentVisible();
  // Where a drag of the pressed tab would land: never across the line between
  // pinned and other tabs.
  int dropIndex(int x) const;

  QVector<Item> items_;
  QVector<QRect> rects_;
  int current_ = -1;
  int hover_ = -1;
  bool hoverClose_ = false;
  int pressed_ = -1;
  QPoint pressPos_;
  bool dragging_ = false;
  int dragX_ = 0;
  int offset_ = 0;
  QToolButton* listButton_ = nullptr;
};
