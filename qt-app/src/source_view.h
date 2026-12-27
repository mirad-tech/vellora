// Markdown source editor: monospace, same 800px measure as the document view,
// plain text and search highlights, matching the legacy textarea.
#pragma once

#include <QPlainTextEdit>
#include <functional>


class SourceView : public QPlainTextEdit {
  Q_OBJECT
 public:
  explicit SourceView(QWidget* parent = nullptr);

  void setMarkdown(const QString& text);
  void setExtraSelections(const QList<QTextEdit::ExtraSelection>& selections);
  void revealOffset(int offset);
  int visibleTopOffset() const;
  void restoreReadingOffset(int offset, qreal fallbackRatio = -1.0);
  int topInset() const { return topInset_; }
  void restoreTopInset(int inset);
  QString markdown() const { return toPlainText(); }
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
  // Keys go here first while a completion list is open; true when taken.
  std::function<bool(QKeyEvent*)> keyInterceptor;

 signals:
  void compositionStateChanged(bool composing);
  void documentStatsRequested();

 protected:
  void resizeEvent(QResizeEvent* event) override;
  void inputMethodEvent(QInputMethodEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;

 private:
  void rebuildMargins();
  void updateSelectionPalette();
  QTextCursor currentSearchMatch_;
  bool composing_ = false;
  bool marginPending_ = false;
  int topInset_ = 32;
  int tabSpaces_ = 2;
};
