// Wiki link interface: the `[[` completion list shared by the document and
// source views, and the backlinks card opened from the top bar.
#pragma once

#include <QFrame>
#include <QPointer>
#include <QPushButton>
#include <QVector>
#include <functional>

#include "wiki_index.h"

namespace motion {
class SpringAnimation;
}

class DocumentView;
class SourceView;
class QEnterEvent;
class QKeyEvent;
class QLabel;
class QScrollArea;
class QTextLayout;
class QVBoxLayout;
class QVariantAnimation;

// A card under the caret listing notes (or one note's headings). It never
// takes the focus: the editor keeps typing and hands it the navigation keys.
class WikiCompletionPopup : public QFrame {
  Q_OBJECT
 public:
  struct Item {
    QString title;
    QString detail;
    bool operator==(const Item& other) const { return title == other.title && detail == other.detail; }
  };
  explicit WikiCompletionPopup(QWidget* parent);
  void showItems(const QVector<Item>& items, const QRect& caretGlobal);
  void dismiss();
  int current() const { return current_; }
  void setCurrent(int index);
  void move(int delta);
  void applyTheme();
  const QVector<Item>& items() const { return items_; }

 signals:
  void chosen(int index);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  int rowAt(const QPoint& position) const;
  QRect rowRect(int row) const;
  int visibleRows() const;
  QVector<Item> items_;
  int current_ = -1;
  int hovered_ = -1;
  int first_ = 0;
  // Touchpads scroll in small steps: they add up to whole rows.
  int wheelRemainder_ = 0;
};

// Watches the two editors and opens the list when `[[` (or `[[note#`) is
// typed. Choosing an entry writes the link: `[[name]]`, or `[[note#heading]]`.
class WikiCompleter : public QObject {
  Q_OBJECT
 public:
  WikiCompleter(WikiIndex* index, std::function<QString()> documentPath, QWidget* window);
  // The sidebar folder of the open document changed: complete from its notes.
  void setIndex(WikiIndex* index) { index_ = index; }
  ~WikiCompleter() override;
  // Each tab's views are attached once; only the shown pair (setActive)
  // completes. A destroyed view is forgotten by itself.
  void attach(DocumentView* view);
  void attach(SourceView* view);
  void setActive(DocumentView* document, SourceView* source);
  // The open note's headings as the editor holds them now, for [[# (and
  // [[its name#); unset, the index's saved copy is used.
  void setCurrentHeadings(std::function<QStringList()> headings) { currentHeadings_ = std::move(headings); }
  // The editor's text or caret changed; `edited` when text was typed.
  void refresh(bool edited);
  void dismiss();
  bool isOpen() const;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  enum class Kind { None, Notes, Headings };
  struct Context {
    Kind kind = Kind::None;
    int typed = 0;        // characters after the caret's `[[`, brackets included
    QString query;        // what to match
    QString note;         // the note part typed before `#`
    QRect caret;
    bool document = true;
  };
  bool handleKey(QKeyEvent* event);
  void scheduleRefresh();
  Context context() const;
  void choose(int index);
  bool composing() const;

  WikiIndex* index_;
  std::function<QString()> documentPath_;
  std::function<QStringList()> currentHeadings_;
  QPointer<QWidget> window_;
  QPointer<DocumentView> documentView_;
  QPointer<SourceView> sourceView_;
  // Every attached view, so none keeps calling into a destroyed completer.
  QVector<QPointer<DocumentView>> documentViews_;
  QVector<QPointer<SourceView>> sourceViews_;
  WikiCompletionPopup* popup_;
  Context open_;
  QVector<QString> targets_;
};

// One backlink: the linking note's name and the line around the link, the
// link itself in the accent colour. Painted whole (fill included), so no
// platform button look shows through.
class BacklinkButton : public QPushButton {
  Q_OBJECT
 public:
  BacklinkButton(const WikiBacklink& backlink, QWidget* parent);
  QSize sizeHint() const override;
  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int width) const override;
  const WikiBacklink& backlink() const { return backlink_; }
  void setCurrent(bool current);
  bool clickNewTab() const { return clickNewTab_; }

 signals:
  void pointerMoved(const QPoint& globalPos);
  void pointerLeft();

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void enterEvent(QEnterEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  int layoutContext(QTextLayout& layout, int textWidth, int lineStep,
                    qreal ellipsisWidth = 0, bool* cut = nullptr) const;
  int contextLines(int width) const;
  WikiBacklink backlink_;
  bool current_ = false;
  bool clickNewTab_ = false;
};

// The card under the top bar's "N links" count: who links to the open note.
// A frameless pop-up window with its own rounded card and shadow; it holds the
// keyboard while open, so Up, Down and Return choose a row. Esc, a click
// anywhere else or the shortcut again close it.
class BacklinksPopup : public QWidget {
  Q_OBJECT
 public:
  explicit BacklinksPopup(QWidget* parent);
  void setBacklinks(const QVector<WikiBacklink>& backlinks, bool truncated = false);
  // Shows the card under `anchor`, left-aligned with it and kept inside the
  // window `anchor` belongs to. Preselects the first row only when opened from
  // the keyboard (`selectFirst`).
  void open(QWidget* anchor, bool selectFirst = false);
  void dismiss();
  // Follows the anchor after the window or the top bar moved.
  void reposition();
  int rowCount() const { return int(rows_.size()); }
  BacklinkButton* row(int index) const { return rows_.value(index); }
  int current() const { return current_; }
  void setCurrent(int index);
  // The card itself, inside the room kept around it for its shadow.
  QWidget* card() const { return card_; }
  QRect cardGeometry() const;
  // A press on the anchor just closed the card: that click must not open it
  // again. Reading it clears it.
  bool takeClosedByAnchorPress();
  void applyTheme();

 signals:
  void backlinkActivated(const WikiBacklink& backlink, bool newTab);
  void visibilityChanged(bool visible);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  void setCurrentRow(int index, bool ensureVisible, bool fromMouse);
  void updateHoverAt(const QPoint& globalPos);
  void updateMask();
  void activate(int index, bool newTab = false);
  void watch(bool on);
  QPointer<QWidget> anchor_;
  QVector<QPointer<QWidget>> watched_;
  QFrame* card_ = nullptr;
  QLabel* note_ = nullptr;
  QScrollArea* scroll_ = nullptr;
  QVBoxLayout* list_ = nullptr;
  QVector<BacklinkButton*> rows_;
  int current_ = -1;
  bool hovered_ = false;
  bool hasLastMouse_ = false;
  QPoint lastMouseGlobal_;
  bool syncHoverOnWheel_ = false;
  QPoint wheelHoverGlobal_;
  qint64 anchorPressAt_ = -1;
  motion::SpringAnimation* entrance_ = nullptr;
  // Where reposition() put the window, and how far above it the entrance
  // animation holds it for now.
  QPoint placed_;
  int entranceLift_ = 0;
};
