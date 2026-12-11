// Reading surface for the neutral block plan produced by the Rust engine.
//
// The document is laid out by QTextDocument, but every surface decoration that
// the legacy stylesheet expresses with CSS (12px rounded code blocks, the 2px
// quote rule, the rounded table frame with hairline grid, 6px rounded images and
// the thin overlay scrollbar) is painted here instead of being approximated with
// square QTextFormat backgrounds. That is the whole point of this class: Qt's
// text formats cannot express those shapes, so the widget draws them.
#pragma once

#include <QAbstractScrollArea>
#include <QAbstractTextDocumentLayout>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QPointer>
#include <QCache>
#include <QImage>
#include <QBuffer>
#include <QMovie>
#include <QElapsedTimer>
#include <QTextObjectInterface>
#include <functional>
#include <QSet>
#include <QTextCursor>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QVector>

class QTextDocument;
class QTextTable;
class QPainter;
class QPropertyAnimation;
class QSyntaxHighlighter;
class AccessibleDocumentView;

class RawPreviewObject final : public QObject, public QTextObjectInterface {
  Q_OBJECT
  Q_INTERFACES(QTextObjectInterface)
 public:
  explicit RawPreviewObject(QObject* parent) : QObject(parent) {}
  std::function<QSizeF(const QTextFormat&)> measure;
  std::function<void(QPainter*, const QRectF&, const QTextFormat&)> paint;
  QSizeF intrinsicSize(QTextDocument*, int, const QTextFormat& format) override;
  void drawObject(QPainter* painter, const QRectF& rect, QTextDocument*, int, const QTextFormat& format) override { if (paint) paint(painter, rect, format); }
};

class DocumentView : public QAbstractScrollArea {
  friend class AccessibleDocumentView;
  friend class FeedbackDocumentRegressions;
  friend class ParityDocumentRegressions;
  friend class BodyLayoutRegressions;
  friend class ImeRawRegressions;
  friend class FidelityRegressions;
  Q_OBJECT

 public:
  explicit DocumentView(QWidget* parent = nullptr);

  // By value: a caller that std::moves its only reference lets the parsed plan
  // be freed before the document is laid out, instead of after.
  void setPlan(QJsonObject plan, const QString& documentPath);
  // Rebases image and link resolution after the open file, or a folder that
  // contains it, was renamed in place. The document, undo history, selection
  // and image caches stay: cache keys are identities only, and every read
  // re-authorizes the original source against this path.
  void setDocumentPath(const QString& documentPath);
  QString documentPath() const { return documentPath_; }
  void setPreviewContext(const QString& markdown);
  void setReadOnly(bool readOnly);
  bool isReadOnly() const { return readOnly_; }
  void setEmptyState();
  void setErrorState(const QString& message);
  void setSearchQuery(const QString& query, bool active);
  int searchMatchCount() const { return matchCount_; }
  int searchActiveIndex() const { return activeMatch_; }
  QString selectedText() const;
  QJsonObject selectionMime() const;
  bool isComposing() const { return !preedit_.isEmpty(); }
  bool replaceCurrent(const QString& replacement);
  int replaceAll(const QString& replacement);
  int replacementChangeCount(const QString& replacement) const;
  void focusSearchResult(int index);
  QVector<QRectF> activeSearchMatchRects() const;
  bool revealText(const QString& text);
  bool revealHeading(int index);
  int currentHeadingIndex() const;
  QJsonObject readingAnchor() const;
  bool restoreReadingAnchor(const QJsonObject& anchor);
  QPair<int,int> selectionState() const { return {cursor_.anchor(), cursor_.position()}; }
  void restoreSelectionState(const QPair<int,int>& state);
  void setScrollValue(int value);
  void applyTheme();
  // Settings > Reading width changed: reflow to the new column, keeping the
  // text being read at the top of the view.
  void applyReadingWidth();

  /// Document mode is editable: paragraphs and headings accept inline text
  /// edits that are spliced back per segment on save, so blocks the user did not
  /// touch keep their exact bytes.
  bool hasPendingEdits() const { return !pendingEdits().isEmpty(); }
  QVector<QPair<int, QString>> pendingEdits() const;
  int scrollValue() const;

  QTextDocument* document() const { return document_; }

  // Math (`$...$`, `$$...$$`). insertMath() is the Ctrl+Shift+M command: it
  // turns a selection into a formula, or inserts one (a display formula in an
  // empty paragraph) and opens its editor. editMathAt() opens the editor of the
  // formula at a document position; commitMathEditor() applies it.
  static QTextCharFormat mathFormat(const QTextCharFormat& base, const QString& tex, bool display,
                                    const QString& source, const QJsonObject& run = {});
  bool insertMath();
  bool editMathAt(int position);
  bool mathEditorOpen() const { return mathEditor_ != nullptr; }
  void setMathEditorText(const QString& tex);
  void commitMathEditor(bool apply = true);

  // Export as PDF prints through a hidden view: setExportWidth() before
  // setPlan() lays the document out that many pixels wide, wraps code
  // instead of scrolling it and decodes images at print resolution. The rest
  // is the reading view's own layout and painting.
  void setExportWidth(qreal width);
  qreal exportHeight() const;
  // Spans [top, bottom) a page break must not cut: every text line (with its
  // formulas and images), every table row, a heading with the line after it.
  QVector<QPair<qreal, qreal>> exportKeepTogether() const;
  struct ExportHeading {
    int level = 1;
    QString text;
    qreal y = 0;
  };
  // The outline's id and text of a heading (the plan's outline entries).
  struct ExportAnchor {
    QString id;
    QString text;
  };
  // Names each heading (an HTML block's too) with the anchor `anchorFor` gives
  // for its plan segment, in order, so "#id" links reach it; keeps the links
  // `linkAllowed` accepts, encoded for the PDF, and turns the rest into plain
  // text. Returns the headings, titled with the outline's text, by position.
  QVector<ExportHeading> prepareExport(const std::function<ExportAnchor(int segment)>& anchorFor,
                                       const std::function<bool(const QString&)>& linkAllowed);
  // Paints `region` of the document (document coordinates; the caller
  // translates) without caret, selection, search hits or scroll controls.
  void paintExport(QPainter* painter, const QRectF& region);

 signals:
  void linkActivated(const QString& href);
  void openRequested();
  void sourceEditRequested();
  void rawPreviewFocusEntered();
  void contentEdited();
  void viewportChanged();
  // The context menu's Export as HTML (0) or PDF (1).
  void exportRequested(int format);

 protected:
  // A platform writer can be substituted without touching the desktop clipboard.
  virtual bool writeCodeClipboard(const QString& text);
  void copyCodeText(int node, const QString& text);
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void inputMethodEvent(QInputMethodEvent* event) override;
  QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
  void focusInEvent(QFocusEvent* event) override;
  void hideEvent(QHideEvent* event) override;
  void focusOutEvent(QFocusEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  bool focusNextPrevChild(bool next) override;
  void leaveEvent(QEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct CodeBox {
    QRectF rect;
  };
  struct QuoteBar {
    QRectF rect;
  };
  struct ImageBox {
    QRectF rect;
    QString path;
  };
  struct TableBox {
    QRectF rect;
    QVector<qreal> rows;
    QVector<qreal> columns;
    qreal scroll = 0;
    QVector<QLineF> grid;
    bool header = true;
  };
  struct InlineBox {
    QRectF rect;
  };
  struct TableRef {
    QTextTable* table = nullptr;
  };

  struct BuildContext;
  void buildDocument(const QJsonObject& plan);
  void relayout();
  bool refreshParagraphIndents(const QTextBlock& only = QTextBlock());
  void rebuildDecorations();
  void updateScrollRange();
  int contentWidth() const;
  int topPadding() const { return previewMode_ ? 0 : 32; }
  int bottomPadding() const { return previewMode_ ? 0 : width() < 760 ? 64 : 80; }
  struct RawSurface {
    int node = -1;
    QPointer<DocumentView> preview;
    bool source = false;
    QJsonObject plan;
    // The authored alignment of the wrapper around this HTML block.
    QString align;
  };
  QHash<int, RawSurface> rawSurfaces_;
  bool previewMode_ = false;
  bool readOnly_ = false;
  void clearRawSurfaces();
  void layoutRawSurfaces();
  void setRawSourceVisible(int node, bool source, bool focusEditor = true);
  bool showPreviewsAwayFromCaret();
  int contentLeft() const;
  QSizeF mathObjectSize(const QTextFormat& format) const;
  void paintMathObject(QPainter* painter, const QRectF& rect, const QTextFormat& format) const;
  QTextFragment singleMathFragment(const QTextBlock& block) const;
  int mathObjectAt(const QPoint& viewportPosition) const;
  QRectF mathObjectViewportRect(int position) const;
  void placeMathEditor();
  QPointer<QWidget> mathEditor_;
  class QPlainTextEdit* mathEditorText_ = nullptr;
  class MathPreview* mathEditorPreview_ = nullptr;
  int mathEditorPosition_ = -1;
  bool mathEditorInserted_ = false;
  QPointF toDocument(const QPoint& viewportPosition) const;
  QPointF hitDocumentPoint(const QPoint& viewportPosition) const;
  struct HorizontalRegion {
    int node = -1;
    int blockPosition = -1;
    QRectF rect;
    qreal scroll = 0;
    qreal maximum = 0;
    QRectF track;
    QRectF thumb;
    QRectF copy;
  };
  QVector<HorizontalRegion> horizontalRegions_;
  QHash<int, qreal> horizontalOffsets_;
  int draggingRegion_ = -1;
  int copiedNode_ = -1;
  int copyErrorNode_ = -1;
  QTimer* copyFeedbackTimer_ = nullptr;
  void updateCopyAccessibleDescription(const QString& description);
  void resetCodeCopyFeedback();
  QRectF codeTextBounds(const QTextBlock& block, const QRectF& blockRect) const;

  void clearImageCaches();
  void releaseLayoutVectors();
  qreal horizontalScrollForNode(int node) const;
  QRectF cachedBlockRect(const QTextBlock& block) const;
  QString rawBlockSource(int node) const;
  void shiftDecorationsBelow(const QRectF& oldRect, qreal delta, int afterBlockNumber, int skipTableIndex = -1);
  void appendInlineCodeBoxes(const QTextBlock& block, const QRectF& blockRect, qreal scrollOffset = 0);
  void clipHorizontalRegion(QPainter& painter, const HorizontalRegion& region) const;
  QString linkAtCursor(const QTextCursor& cursor) const;
  void finishComposition();
  void finishCaretAction();
  QString serializeBlockBody(const QTextBlock& block) const;

  void clearSearchHighlight();
  void stopHeadingScroll();
  void scrollToHeadingPosition(int position);
  QPropertyAnimation* headingScroll_ = nullptr;
  void applySearchHighlight(const QString& query);
  void paintDecorations(QPainter& painter, const QRectF& clip);
  // List bullets are painted shapes; their marker glyphs are hidden.
  struct VisibleBullet {
    QPointF centre;
    bool nested = false;
    QColor colour;
  };
  QVector<VisibleBullet> hideBulletMarkers(QAbstractTextDocumentLayout::PaintContext& context) const;
  static void paintBullets(QPainter& painter, const QVector<VisibleBullet>& bullets);
  qreal exportWidth_ = 0;
  void paintCaret(QPainter& painter);

  int segmentOf(const QTextBlock& block) const;
  bool blockEditable(const QTextBlock& block) const;
  QString serializeSegment(int segment) const;
  QString serializeNode(const QJsonObject& node) const;
  QString serializeFlatSegment(int segment) const;
  void changeListLevel(int delta, bool exitList = false);
  void snapshotBlocks();
  void replaceRange(QTextCursor& range, const QString& text);
  void refreshAfterEdit();
  void refreshBlockGeometry(const QTextBlock& block);
  void refreshTableGeometry(const QTextBlock& block);
  QString inlineMarkdown(const QTextBlock& block) const;
  QRectF caretRectangleAt(const QTextBlock& block, int localPosition) const;
  QRectF caretRectangle() const;
  void ensureCaretVisible();
  void moveCursor(QTextCursor::MoveOperation operation, QTextCursor::MoveMode mode);
  bool handleReadOnlyOrEmptyKey(QKeyEvent* event);
  bool applyBlockStructureAction(int action);
  bool handleBlockStructureShortcut(QKeyEvent* event, bool editable);
  bool handleInlineMarkShortcut(QKeyEvent* event, bool editable);
  bool handleCodeBlockKey(QKeyEvent* event, bool editable);
  bool handleStructuralKey(QKeyEvent* event, bool editable);
  bool handleClipboardAndHistoryKey(QKeyEvent* event, bool editable);
  bool handleNavigationAndEditKey(QKeyEvent* event);
  void insertTyped(const QString& text);
  void deleteBackward();
  void deleteForward();
  void splitBlockAtCursor();
  // Cross-block selection edits (delete, type, paste, IME, line breaks) go
  // through these so a merge never leaves text in a rule, code, raw or
  // placeholder block whose serialization would drop or rewrite it.
  enum class SelectionEdit { Refused, Collapsed, Ready };
  SelectionEdit prepareSelectionEdit(QTextCursor& range) const;
  bool removeSelectionForEdit(QTextCursor& range);
  bool holdsEditableText(const QTextBlock& block) const;
  bool mergesSafely(const QTextBlock& block) const;
  bool protectNestedStructure(const QTextCursor& range);
  void resetCaretBlink();
  void clearPreeditLayout();
  void copySelection();
  void paintEmptyState(QPainter& painter);

  QTextDocument* document_ = nullptr;
  QSyntaxHighlighter* highlighter_ = nullptr;
  QTextCursor cursor_;
  QString documentPath_;
  QString previewContext_;
  QSet<QString> authorizedImages_;
  QHash<QString,QString> imageSources_;
  QHash<QString,QSize> imageSizes_;
  struct ImageStat {
    bool ok = false;
    qint64 size = -1;
    QString modifiedAt;
    bool operator==(const ImageStat& other) const {
      return ok == other.ok && size == other.size && modifiedAt == other.modifiedAt;
    }
    bool operator!=(const ImageStat& other) const { return !(*this == other); }
  };
  QHash<QString, ImageStat> imageStats_;
  bool refreshImagesOnFocus();
  // A network image finished downloading: size it wherever this document
  // (or one of its HTML previews) shows it. True when anything changed.
  bool applyRemoteImage(const QString& url);
  struct AnimatedImage { QBuffer buffer; QMovie movie; AnimatedImage(const QByteArray& bytes): movie(&buffer) { buffer.setData(bytes); buffer.open(QIODevice::ReadOnly); } };
  QCache<QString,AnimatedImage> animationCache_{32 * 1024};
  QSet<QString> paintedImages_;
  QCache<QString, QImage> imageCache_{64 * 1024};
  QImage decodedImage(const QString& path);
  QString query_;
  int matchCount_ = 0;
  QVector<QTextCursor> matches_;
  int activeMatch_ = -1;
  bool searchSelection_ = false;
  bool empty_ = true;
  QString errorMessage_;

  QVector<CodeBox> codeBoxes_;
  QVector<QuoteBar> quoteBars_;
  QVector<QLineF> ruleLines_;
  QVector<ImageBox> imageBoxes_;
  QVector<TableBox> tableBoxes_;
  QVector<InlineBox> inlineBoxes_;
  QVector<TableRef> tableRefs_;
  qreal dragStartX_ = 0;
  qreal dragStartScroll_ = 0;
  QRectF emptyButtonRect_;
  bool dragging_ = false;
  QElapsedTimer doubleClickTimer_;
  int doubleClickedBlock_ = -1;
  QSet<int> editableSegments_;
  QSet<int> dirtySegments_;
  QJsonArray modelTree_;
  QHash<QByteArray, QByteArray> originalReferenceFingerprints_;
  QHash<int, QString> baselineSegments_;
  QHash<int, QVector<QTextBlock>> nodeBlocks_;
  QHash<int, QVector<QTextBlock>> segmentBlocks_;
  QHash<int, QJsonObject> segmentModels_;
  struct BlockSnapshot { int start; int end; int segment; int node; int role; };
  QVector<BlockSnapshot> blockSnapshot_;
  QHash<int,QRectF> blockRectCache_;
  qreal cachedDocumentHeight_ = -1;
  QTextBlock pendingGeometryBlock_;
  bool fullGeometryPending_ = false;
  QTimer* caretTimer_ = nullptr;
  bool caretOn_ = true;
  bool building_ = false;
  bool suppressEdits_ = false;
  bool layoutQueued_ = false;
  QString preedit_;
  QTextBlock preeditBlock_;
  QList<QTextLayout::FormatRange> preeditBaseFormats_;
  int preeditPosition_ = 0;
  int preeditCursor_ = 0;
  bool preeditCursorVisible_ = true;
  QColor preeditCursorColor_;
  bool typingContinuation_ = false;
  int lastTypingPosition_ = -1;
};
