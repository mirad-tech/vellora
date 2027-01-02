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
#include <QAction>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QKeySequence>
#include <QMenu>
#include <QPointer>
#include <QCache>
#include <QImage>
#include <QBuffer>
#include <QMovie>
#include <QPixmap>
#include <QElapsedTimer>
#include <QTextObjectInterface>
#include <functional>
#include <optional>
#include <QSet>
#include <QTextCursor>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QTimer>
#include <QVector>

#include "ui_text.h"

class QTextTable;
class QPainter;
class QPropertyAnimation;
namespace motion {
class SpringAnimation;
}
class QSyntaxHighlighter;
class AccessibleDocumentView;

namespace doc_layout {

// Visits the visual rectangle of each laid-out line slice covering document
// offsets [start, end). `blockBounds(block)` supplies the block's bounding rect
// in the caller's coordinate system; `visit(block, rect)` receives each slice.
template <typename BoundsFn, typename VisitFn>
inline void forEachLineSliceRect(const QTextDocument* document, int start, int end,
                                 BoundsFn&& blockBounds, VisitFn&& visit,
                                 bool allowEmpty = false, qreal minWidth = 0) {
  if (!document || (!allowEmpty && end <= start)) return;
  const int limit = allowEmpty ? qMax(end, start + 1) : end;
  for (QTextBlock block = document->findBlock(start);
       block.isValid() && block.position() < limit; block = block.next()) {
    if (!block.isVisible() || !block.layout()) continue;
    const QRectF bounds = blockBounds(block);
    const QTextLayout* layout = block.layout();
    for (int index = 0; index < layout->lineCount(); ++index) {
      const QTextLine line = layout->lineAt(index);
      const int from = qMax(start - block.position(), line.textStart());
      const int to = qMin(end - block.position(), line.textStart() + line.textLength());
      if (to < from || (to == from && (!allowEmpty || start != end))) continue;
      const qreal left = line.cursorToX(from), right = line.cursorToX(to);
      visit(block, QRectF(bounds.left() + qMin(left, right), bounds.top() + line.y(),
                          qMax(minWidth, qAbs(right - left)), line.height()));
    }
  }
}

struct StandardEditState {
  bool undo = false, redo = false, cut = false, copy = false, paste = false, selectAll = false;
};

template <typename WireFn>
inline void addStandardEditActions(QMenu& menu, const StandardEditState& s, WireFn&& wire) {
  int index = 0;
  auto add = [&](const QString& label, QKeySequence::StandardKey key, bool enabled) {
    QAction* a = menu.addAction(label);
    a->setShortcut(QKeySequence(key));
    a->setEnabled(enabled);
    wire(a, key, index++);
  };
  add(ui::tr("撤销"), QKeySequence::Undo, s.undo);
  add(ui::tr("重做"), QKeySequence::Redo, s.redo);
  menu.addSeparator();
  add(ui::tr("剪切"), QKeySequence::Cut, s.cut);
  add(ui::tr("复制"), QKeySequence::Copy, s.copy);
  add(ui::tr("粘贴"), QKeySequence::Paste, s.paste);
  add(ui::tr("全选"), QKeySequence::SelectAll, s.selectAll);
}

}  // namespace doc_layout

class RawPreviewObject final : public QObject, public QTextObjectInterface {
  Q_OBJECT
  Q_INTERFACES(QTextObjectInterface)
 public:
  explicit RawPreviewObject(QObject* parent) : QObject(parent) {}
  std::function<QSizeF(const QTextFormat&)> measure;
  std::function<void(QPainter*, const QRectF&, const QTextFormat&)> paint;
  // Set instead of measure/paint when the size depends on where the object sits.
  std::function<QSizeF(int, const QTextFormat&)> measureAt;
  std::function<void(QPainter*, const QRectF&, int, const QTextFormat&)> paintAt;
  QSizeF intrinsicSize(QTextDocument*, int position, const QTextFormat& format) override;
  void drawObject(QPainter* painter, const QRectF& rect, QTextDocument*, int position, const QTextFormat& format) override {
    if (paintAt) paintAt(painter, rect, position, format); else if (paint) paint(painter, rect, format);
  }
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
  // Rebuilding the rendered plan starts a new QTextDocument undo stack.
  // Keep the Markdown on the other side of that boundary for undo/redo.
  void setReplacementHistory(const QString& markdown, bool redo) {
    replacementHistory_ = markdown;
    replacementIsRedo_ = redo;
  }
  int unavailableRemoteImages() const { return unavailableRemoteImages_; }
  const QSet<QString>& pendingRemoteImages() const { return pendingRemoteImages_; }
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
  // Plain text across the full selection for document statistics, excluding
  // markers, object placeholders, code, front matter, and raw source.
  QString selectedStatsText() const;
  // Visible selection text up to the share-card limit, preserving indentation.
  QString selectedShareCardText() const;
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
  const QJsonArray& readingAnchorBlocks() const { return modelTree_; }
  bool restoreReadingAnchor(const QJsonObject& anchor);
  // Compact, body-text-free reading position anchor for cross-session memory.
  struct ReadingPositionAnchor {
    bool atTop = true;
    int heading = -1;
    int headingStart = -1;
    int segment = -1;
    qreal segmentFraction = 0.0;
    int charOffset = -1;
    qreal ratio = -1.0;
  };
  ReadingPositionAnchor readingPositionAnchor() const;
  bool restoreReadingPositionAnchor(const ReadingPositionAnchor& anchor);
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

  // While the docked sidebar slides, the reading column keeps its width and
  // only moves: frames draw one picture of it taken at the start instead of
  // painting the document again. Anything that changes what it shows (a
  // scroll, an edit, the caret, a search, another width or height) goes back
  // to painting it, as does endMotionSnapshot().
  void beginMotionSnapshot();
  void endMotionSnapshot();
  // Keeps an active heading scroll running from the shifted scrollbar value
  // when the viewport height changes without reflowing the column (for
  // example, while the auto-hiding top bar docks or floats).
  void preserveHeadingScroll(const std::function<void()>& layoutChange);
  // Marks an internal layout transition (such as sidebar slide/dock changes)
  // so resizeEvent preserves an active heading scroll and retargets on reflow.
  void beginInternalLayout();
  void endInternalLayout();
  // Extra top pixels of this viewport currently occluded by floating chrome
  // (for example, the auto-hiding toolbar sliding back over the document).
  void setHeadingTopInset(int pixels);

  QTextDocument* document() const { return document_; }

  // Math (`$...$`, `$$...$$`). insertMath() is the Ctrl+Shift+M command: it
  // turns a selection into a formula, or inserts one (a display formula in an
  // empty paragraph) and opens its editor. editMathAt() opens the editor of the
  // formula at a document position; commitMathEditor() applies it.
  bool insertMath();

  // Inserts one or more validated Base64 data-URI images at the current caret
  // in an editable text block as a single undo step. Returns false if the
  // document has no editable text block to receive them.
  struct EmbeddedImage {
    QString alt;
    QString dataUri;
    QString sha256Hex;
    QSize size;
    qint64 binaryBytes = 0;
  };
  bool insertEmbeddedImages(const QVector<EmbeddedImage>& images);

  // Wiki links ([[note]]). The shell says which notes exist; a link to one that
  // does not is drawn faded with a dashed line. refreshWikiLinks() redraws
  // them after the folder index changed; the paragraph an input method is
  // composing in is redrawn once the composition ends.
  static bool isValidWikiInner(const QString& inner);
  void setWikiLinkResolver(std::function<bool(const QString& label)> resolves);
  void refreshWikiLinks();
  // Selects and shows the wiki link the core identified by `sourceId` (the
  // index's link id, never negative), or the first link labelled `label` when
  // ids moved.
  bool revealWikiLink(qint64 sourceId, const QString& label = QString());
  // The text of the caret's paragraph before the caret, for `[[` completion:
  // empty (and false) when the caret is not in editable text or has a selection.
  bool wikiCompletionContext(QString* before, QRect* caretGlobal) const;
  // Replaces the `typed` characters before the caret with a wiki link whose
  // inner text is `inner`, and puts the caret after it. Refused (false) while
  // an input method is composing.
  bool completeWikiLink(int typed, const QString& inner);
  // Points wiki links at other notes: `retarget(label)` returns the new note
  // for a link's label, or an empty string to keep it. Shown text follows when
  // it was the target; an alias stays. One undo step. Returns links changed.
  int retargetWikiLinks(const std::function<QString(const QString& label)>& retarget);
  // Keys go here first while a completion list is open; true when taken.
  std::function<bool(QKeyEvent*)> keyInterceptor;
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
  // A table's top, the bottom of its header row and its bottom, so a page
  // that continues a table can start with its header again.
  struct ExportTable {
    qreal top = 0;
    qreal headerBottom = 0;
    qreal bottom = 0;
  };
  QVector<ExportTable> exportTables() const;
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
  QVector<ExportHeading> prepareExport(
      const std::function<ExportAnchor(int segment)>& anchorFor,
      const std::function<bool(const QString&)>& linkAllowed,
      const std::function<QString(const QString&)>& wikiHeadingAnchor = {});
  // Paints `region` of the document (document coordinates; the caller
  // translates) without caret, selection, search hits or scroll controls.
  void paintExport(QPainter* painter, const QRectF& region);

 signals:
  void linkActivated(const QString& href);
  void openRequested();
  void sourceEditRequested();
  void rawPreviewFocusEntered();
  void contentEdited();
  void replacementRequested(const QString& markdown, bool undoing);
  void viewportChanged();
  void exportRequested();
  void documentStatsRequested();
  void documentToolsRequested(QMenu* menu);
  void shareCardRequested(const QString& text);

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
  struct MotionSnapshot {
    QPixmap pixmap;
    int offset = 0;  // its left edge, from the reading column's
    int width = 0;
    int height = 0;
    int scroll = 0;
    int revision = 0;
    int position = 0;
    int anchor = 0;
    int matches = 0;
    int activeMatch = -1;
  };
  bool motionSnapshotCurrent() const;
  std::optional<MotionSnapshot> motionSnapshot_;
  struct CodeBox {
    QRectF rect;
  };
  struct QuoteBar {
    QRectF rect;
    int callout = 0;  // 1..5 for a callout's outermost rule (theme::callout)
    QRectF icon;      // where its icon goes, on the first line, before the title
    bool revealed = false;  // the caret is on its first line: the marker shows as typed
    int owner = -1;   // outermost quote node id so inner code blocks join one box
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

  struct BuildContext;
  struct MathLayout;
  void resetDocumentState();
  std::optional<QString> replacementHistory_;
  bool replacementIsRedo_ = false;
  void buildDocument(QJsonObject plan);
  void relayout();
  bool refreshParagraphIndents(const QTextBlock& only = QTextBlock());
  void rebuildDecorations();
  void updateScrollRange();
  int contentWidth() const;
  int topPadding() const { return previewMode_ ? 0 : 32; }
  int bottomPadding() const { return previewMode_ ? 0 : width() < 760 ? 64 : 80; }
  struct RawSurface {
    int node = -1;
    int segment = -1;
    QPointer<DocumentView> preview;
    bool source = false;
    QJsonObject plan;
    // The authored alignment of the wrapper around this HTML block.
    QString align;
  };
  QHash<int, RawSurface> rawSurfaces_;
  bool previewMode_ = false;
  int unavailableRemoteImages_ = 0;
  QSet<QString> pendingRemoteImages_;
  bool readOnly_ = false;
  void clearRawSurfaces();
  void layoutRawSurfaces();
  void setRawSourceVisible(int node, bool source, bool focusEditor = true);
  bool showPreviewsAwayFromCaret();
  void syncCalloutReveal();
  void applyCalloutReveal();
  QRectF calloutBox(const QuoteBar& bar) const;
  int contentLeft() const;
  // position: the object's document position, or -1 when unknown (then the
  // column width is the room it has and its scrollable mark is trusted).
  MathLayout resolveMathLayout(const QTextFormat& format, int position) const;
  QSizeF mathObjectSize(const QTextFormat& format, int position = -1) const;
  void paintMathObject(QPainter* painter, const QRectF& rect, const QTextFormat& format, int position = -1) const;
  bool mathScrolls(const QTextFormat& format, int position) const;
  qreal mathAvailableWidth(int position) const;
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
    bool rounded = true;  // clipped to the code/table surface's rounded corners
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

  void clearDecodedImageCaches() { imageCache_.clear(); animationCache_.clear(); }
  void evictDecodedImage(const QString& key) { imageCache_.remove(key); animationCache_.remove(key); }
  void clearImageCaches();
  void releaseLayoutVectors();
  template <typename Fn>
  int forEachHeadingEntry(Fn&& visit) const;
  qreal horizontalScrollForNode(int node) const;
  qreal overflowingDisplayMathWidth(const QTextBlock& block) const;
  bool scrollableDisplayMathBlock(const QTextBlock& block, bool requireMark = true) const;
  QRectF cachedBlockRect(const QTextBlock& block) const;
  QString rawBlockSource(int node) const;
  void shiftDecorationsBelow(const QRectF& oldRect, qreal delta, int afterBlockNumber, int skipTableIndex = -1);
  void appendInlineCodeBoxes(const QTextBlock& block, const QRectF* updatedRect = nullptr);
  void clipHorizontalRegion(QPainter& painter, const HorizontalRegion& region) const;
  QString linkAtCursor(const QTextCursor& cursor) const;
  void finishComposition();
  void finishCaretAction();
  QString serializeBlockBody(const QTextBlock& block) const;

  void clearSearchHighlight();
  void stopHeadingScroll();
  void scrollToHeadingPosition(int position);
  bool headingTargetPosition(int index, int& outPosition) const;
  void retargetActiveHeadingScroll(bool reflowed);
  struct ActiveHeadingTarget {
    int index = -1;
    int position = 0;
  };
  motion::SpringAnimation* headingScroll_ = nullptr;
  std::optional<ActiveHeadingTarget> activeHeadingTarget_;
  bool preservingHeadingScroll_ = false;
  int internalLayoutDepth_ = 0;
  int headingTopInset_ = 0;
  void applySearchHighlight(const QString& query);
  void paintDecorations(QPainter& painter, const QRectF& clip);
  // List bullets and task checkboxes are painted shapes; their marker glyphs are hidden.
  struct VisibleBullet {
    QPointF centre;
    bool nested = false;
    QColor colour;
  };
  struct VisibleCheckbox {
    QRectF rect;
    bool checked = false;
    QColor colour;
  };
  struct VisibleListMarkers {
    QVector<VisibleBullet> bullets;
    QVector<VisibleCheckbox> checkboxes;
  };
  VisibleListMarkers hideListMarkers(QAbstractTextDocumentLayout::PaintContext& context,
                                     bool forExport = false) const;
  static void paintListMarkers(QPainter& painter, const VisibleListMarkers& markers);
  qreal exportWidth_ = 0;
  void paintCaret(QPainter& painter);

  int segmentOf(const QTextBlock& block) const;
  int readingSegment(const QTextBlock& block) const;
  QMap<int, QPair<qreal, qreal>> segmentBounds(int target = -1) const;
  QPair<int, qreal> topSegment(qreal top) const;
  bool scrollToSegment(int segment, qreal fraction);
  bool blockEditable(const QTextBlock& block) const;
  QString serializeSegment(int segment) const;
  QString frontMatterMarkdown(int segment) const;
  void fitFrontMatterKeyColumn();
  QString serializeNode(const QJsonObject& node) const;
  QString serializeFlatSegment(int segment) const;
  void changeListLevel(int delta, bool exitList = false);
  void snapshotBlocks(bool captureReferences = false);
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
  // Turns the `[[...]]` whose closing brackets end at `closeEnd` (a document
  // position) into a wiki link; returns where the link now ends, or -1.
  int convertWikiLinkEndingAt(int closeEnd);
  void finishDeletionEdit();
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
  bool calloutSyncPending_ = false;
  QTextBlock revealedCallout_;  // block whose callout marker shows as typed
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
  struct TableRef { QTextTable* table = nullptr; };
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
  // Set by serializeSegment from the segment's source (see respelledText).
  mutable bool backslashBreaks_ = false;
  mutable bool nbspEntities_ = false;
  struct BlockSnapshot { int start; int end; int segment; int node; int role; };
  QVector<BlockSnapshot> blockSnapshot_;
  // Block numbers are dense. Hidden raw blocks have no layout rectangle.
  QVector<std::optional<QRectF>> blockRectCache_;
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
  // Wiki link colours changed while an input method was composing.
  bool wikiRefreshPending_ = false;
  int lastTypingPosition_ = -1;
};
