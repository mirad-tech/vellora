// Markdown source editor: monospace, same 800px measure as the document view,
// plain text and search highlights, matching the legacy textarea.
#pragma once

#include <QPlainTextEdit>
#include <QPoint>
#include <QRectF>
#include <QTextBlock>
#include <QMenu>
#include <functional>

class QTimer;

class SourceView : public QPlainTextEdit {
  Q_OBJECT
 public:
  explicit SourceView(QWidget* parent = nullptr);

  void setMarkdown(const QString& text);
  // Keep a shared string until the hidden editor is first used.
  void deferMarkdown(const QString& text);
  bool hasDeferredMarkdown() const { return !deferredMarkdown_.isEmpty(); }
  void replaceAllUndoable(const QString& text);
  void cut();
  bool prepareForInsertion();
  QString selectedShareCardText() const;
  void setExtraSelections(const QList<QTextEdit::ExtraSelection>& selections);
  void revealOffset(int offset);
  int visibleTopOffset() const;
  void restoreReadingOffset(int offset, qreal fallbackRatio = -1.0);
  int topInset() const { return topInset_; }
  void restoreTopInset(int inset);
  // The text exactly as typed. toPlainText() turns NBSP into a space and
  // U+2028 into a line break; only the block separators become \n here.
  QString markdown();
  QString selectedText() const;
  // For a selection within one code block, return only its literal content.
  bool insideCodeBlock(QString* selectedCode = nullptr) const;
  QVector<QRectF> activeSearchMatchRects() const;
  void scrollSearchMatchDown(int pixels);
  bool isComposing() const { return composing_; }
  void applyTheme();
  void applyTextSize();
  // Settings > tab width (in spaces) and line wrapping.
  void setTabSpaces(int spaces);
  void setWrapLines(bool wrap);
  // Settings > Reading width: centre the column at the new maximum width.
  void applyReadingWidth() { rebuildMargins(); }
  // Inline Base64 image folding (visual only; underlying Markdown is never modified).
  bool hasFoldableBase64Images() const;
  int base64ImageCount() const;
  int collapsedBase64ImageCount() const;
  bool isBase64ImageFoldedAt(int position) const;
  bool toggleBase64ImageAtPosition(int position);
  void setAllBase64ImagesFolded(bool folded);
  // Keys go here first while a completion list is open; true when taken.
  std::function<bool(QKeyEvent*)> keyInterceptor;

 signals:
  void compositionStateChanged(bool composing);
  void documentStatsRequested();
  void exportRequested();
  void documentToolsRequested(QMenu* menu);
  void shareCardRequested(const QString& text);

 protected:
  void resizeEvent(QResizeEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void inputMethodEvent(QInputMethodEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dragMoveEvent(QDragMoveEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  void insertFromMimeData(const QMimeData* source) override;

 private:
  QString deferredMarkdown_;
  void rebuildMargins();
  void updateSelectionPalette();
  class Base64FoldHighlighter;
  struct ChipRef {
    int blockNumber = -1;
    quint64 key = 0;
    bool isValid() const { return blockNumber >= 0; }
    bool operator==(const ChipRef& other) const {
      return blockNumber == other.blockNumber && key == other.key;
    }
    bool operator!=(const ChipRef& other) const { return !(*this == other); }
  };

  void syncBase64FoldsNow();
  void refreshBase64BlockLayout(const QTextBlock& block);
  void armTransientLayoutCache(const QTextBlock& block);
  void disarmTransientLayoutCache();
  bool prepareForInsertion(QStringView text, bool allowPreedit);
  enum class Insertion { Edit, Preedit, Drag, Drop };
  int resolveInsertionPosition(const QTextCursor& cursor, QStringView text, Insertion mode) const;
  bool canInsertAtCursor(QTextCursor cursor, QStringView text, Insertion mode);
  void handleDrop(QDropEvent* event, Insertion mode);
  bool tryFastUpdateBase64OnEdit(int start, int charsRemoved, int charsAdded);
  bool clampCursorOutsideFoldedSpan(QTextCursor& cursor, int direction) const;
  bool expandSelectionToCoverFoldedSpans(QTextCursor& cursor) const;
  bool trySelectFoldedSpanForDeletion(const QTextCursor& cursor, bool backward, bool byWord);
  QRectF chipRectForSpan(const QTextBlock& block, int spanIndex) const;
  ChipRef chipAtViewportPos(const QPoint& viewportPos, QTextBlock* blockOut = nullptr) const;
  struct Base64Target {
    QTextBlock block;
    quint64 key = 0;
    bool folded = false;
  };
  Base64Target base64TargetAt(int position) const;
  Base64Target findBase64Target(const QPoint& viewportPos, bool fromKeyboard) const;
  void setSpanFolded(const QTextBlock& block, quint64 key, bool folded);

  Base64FoldHighlighter* base64Highlighter_ = nullptr;
  int transientCachedBlockNumber_ = -1;
  QTimer* transientCacheReleaseTimer_ = nullptr;
  ChipRef hoveredChip_;
  ChipRef pressedChip_;
  QPoint pressPos_;
  QTextCursor currentSearchMatch_;
  bool composing_ = false;
  bool inInputMethodEvent_ = false;
  int preeditBlockNumber_ = -1;
  bool marginPending_ = false;
  int topInset_ = 32;
  int tabSpaces_ = 2;
};
