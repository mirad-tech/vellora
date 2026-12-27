// On-demand document statistics calculation and floating summary card.
#pragma once

#include <QFrame>
#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

namespace motion {
class SpringAnimation;
}

class QJsonObject;
class QLabel;
class QScrollArea;

namespace doc_stats {

struct SelectionStats {
  qint64 cjkChars = 0;
  qint64 englishWords = 0;
  qint64 chars = 0;  // Unicode code points excluding CR/LF line breaks.
  double readingMinutes = 0.0;
};

struct DocumentStats {
  qint64 cjkChars = 0;
  qint64 englishWords = 0;
  qint64 headingCount = 0;
  qint64 tasksDone = 0;
  qint64 tasksTotal = 0;
  qint64 fileBytes = 0;  // Live UTF-8 byte length including unsaved edits.
  double readingMinutes = 0.0;
  bool parsedWithPlan = false;
  bool hasSelection = false;
  SelectionStats selection;
};

// Pure text counter: counts CJK ideographs and Latin-letter words
// (internal digits, hyphens, and apostrophes keep a word together).
void countTextMetrics(const QString& text, qint64* cjkChars, qint64* englishWords,
                      qint64* chars = nullptr);

// Calculates reading time in minutes using 300 CJK chars/min and 200 words/min.
double estimateReadingMinutes(qint64 cjkChars, qint64 englishWords);

// Counts statistics from a pre-parsed bridge plan plus the raw markdown text.
DocumentStats calculateFromPlan(const QJsonObject& plan, const QString& markdown);

// Calculates full document statistics on demand using bridge::planFor().
// Falls back to headingCountFallback if parsing fails.
DocumentStats calculateDocumentStats(const QString& markdown, qint64 headingCountFallback = 0);

// Calculates selection statistics (uses bridge::planFor() when selection is
// raw Markdown source).
SelectionStats calculateSelectionStats(const QString& selection, bool selectionIsMarkdown);

QString formatFileSize(qint64 bytes);
QString formatReadingTime(double minutes, qint64 cjkChars, qint64 englishWords);

}  // namespace doc_stats

// Lightweight frameless popup card anchored under the toolbar filename.
// Esc, clicking outside, or clicking the anchor again dismisses it.
class DocumentStatsPopup : public QWidget {
  Q_OBJECT
 public:
  explicit DocumentStatsPopup(QWidget* parent = nullptr);

  void setStats(const doc_stats::DocumentStats& stats);
  const doc_stats::DocumentStats& stats() const { return stats_; }

  // Opens under `anchor`, keeping the card inside the window and screen.
  // `returnFocus` receives focus back when dismissed via Escape.
  void open(QWidget* anchor, QWidget* returnFocus = nullptr);
  void dismiss();
  void reposition();
  QWidget* card() const { return card_; }
  QRect cardGeometry() const;
  // True when a press on the anchor just closed this popup, preventing the
  // subsequent release from immediately reopening it.
  bool takeClosedByAnchorPress();
  void applyTheme();

 signals:
  void visibilityChanged(bool visible);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  void updateMask();
  void watch(bool on);
  void restoreFocusIfRequested();

  doc_stats::DocumentStats stats_;
  QPointer<QWidget> anchor_;
  QPointer<QWidget> returnFocus_;
  QVector<QPointer<QWidget>> watched_;
  QFrame* card_ = nullptr;
  QScrollArea* scroll_ = nullptr;
  QWidget* content_ = nullptr;
  QLabel* titleLabel_ = nullptr;
  QWidget* documentSection_ = nullptr;
  QLabel* cjkValue_ = nullptr;
  QLabel* wordsValue_ = nullptr;
  QLabel* readingValue_ = nullptr;
  QLabel* headingsValue_ = nullptr;
  QLabel* tasksValue_ = nullptr;
  QLabel* sizeValue_ = nullptr;
  QWidget* selectionSection_ = nullptr;
  QLabel* selectionCjkValue_ = nullptr;
  QLabel* selectionWordsValue_ = nullptr;
  QLabel* selectionReadingValue_ = nullptr;
  QLabel* selectionCharsValue_ = nullptr;
  QVector<QLabel*> rowLabels_;
  QVector<QLabel*> valueLabels_;
  qint64 anchorPressAt_ = -1;
  bool closedByEscape_ = false;
  motion::SpringAnimation* entrance_ = nullptr;
  QPoint placed_;
  int entranceLift_ = 0;
};
