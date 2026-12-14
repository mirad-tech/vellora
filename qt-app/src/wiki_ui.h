// Wiki link interface: the `[[` completion list shared by the document and
// source views, and the backlinks list in the sidebar.
#pragma once

#include <QFrame>
#include <QPointer>
#include <QPushButton>
#include <QVector>
#include <functional>

#include "wiki_index.h"

class DocumentView;
class SourceView;
class QKeyEvent;
class QLabel;
class QScrollArea;
class QVBoxLayout;

// A card under the caret listing notes (or one note's headings). It never
// takes the focus: the editor keeps typing and hands it the navigation keys.
class WikiCompletionPopup : public QFrame {
  Q_OBJECT
 public:
  struct Item {
    QString title;
    QString detail;
  };
  explicit WikiCompletionPopup(QWidget* parent);
  void showItems(const QVector<Item>& items, const QRect& caretGlobal);
  void dismiss();
  int current() const { return current_; }
  int count() const { return int(items_.size()); }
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
};

// Watches the two editors and opens the list when `[[` (or `[[note#`) is
// typed. Choosing an entry writes the link: `[[name]]`, or `[[note#heading]]`.
class WikiCompleter : public QObject {
  Q_OBJECT
 public:
  WikiCompleter(WikiIndex* index, std::function<QString()> documentPath, QWidget* window);
  void attach(DocumentView* view);
  void attach(SourceView* view);
  // The editor's text or caret changed; `edited` when text was typed.
  void refresh(bool edited);
  void dismiss();
  bool isOpen() const;
  WikiCompletionPopup* popup() const { return popup_; }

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
  Context context() const;
  void choose(int index);

  WikiIndex* index_;
  std::function<QString()> documentPath_;
  QPointer<DocumentView> documentView_;
  QPointer<SourceView> sourceView_;
  WikiCompletionPopup* popup_;
  Context open_;
  QVector<QString> targets_;
};

// One backlink: the linking note's name and the line around the link.
class BacklinkButton : public QPushButton {
  Q_OBJECT
 public:
  BacklinkButton(const WikiBacklink& backlink, QWidget* parent);
  QSize sizeHint() const override;
  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int width) const override;
  const WikiBacklink& backlink() const { return backlink_; }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  int contextLines(int width) const;
  WikiBacklink backlink_;
};

class BacklinksPanel : public QFrame {
  Q_OBJECT
 public:
  enum class State { NoDocument, NoFolder, Building, Ready };
  explicit BacklinksPanel(QWidget* parent = nullptr);
  void setBacklinks(State state, const QVector<WikiBacklink>& backlinks, bool truncated = false);
  int rowCount() const { return int(rows_.size()); }
  BacklinkButton* row(int index) const { return rows_.value(index); }
  QString emptyText() const;
  void applyTheme();

 signals:
  void backlinkActivated(const WikiBacklink& backlink);

 private:
  QLabel* summary_ = nullptr;
  QLabel* empty_ = nullptr;
  QLabel* note_ = nullptr;
  QScrollArea* scroll_ = nullptr;
  QVBoxLayout* list_ = nullptr;
  QVector<BacklinkButton*> rows_;
};
