// Selection-to-image share card generator (on-demand modal dialog + QPainter
// renderer). Nothing here is constructed until the user clicks the context
// menu action; closing the dialog releases all preview and rendering state.
#pragma once

#include <QDialog>
#include <QImage>
#include <QSize>
#include <QString>

#include <memory>

class QEvent;
class QKeyEvent;
class QResizeEvent;
class QWidget;

namespace share_card {

enum class Template {
  MinimalWhite = 0,
  WarmPaper = 1,
  DarkReading = 2,
  CodeShare = 3,
  QuoteCard = 4,
  Count = 5,
};

struct Limits {
  static constexpr int kCardInnerWidth = 560;
  static constexpr int kMinMargin = 16;
  static constexpr int kDefaultMargin = 40;
  static constexpr int kMaxMargin = 96;

  static constexpr int kSoftLongTextChars = 800;
  static constexpr int kSoftLongTextLines = 24;
  static constexpr int kMaxTextChars = 4000;
  static constexpr int kMaxLines = 120;
  static constexpr int kMaxSignatureChars = 80;

  static constexpr int kMaxLogicalHeight = 2400;
  static constexpr int kMaxPixelWidth = 2400;
  static constexpr int kMaxPixelHeight = 4800;
  static constexpr qint64 kMaxImageBytes = 32LL * 1024 * 1024;

  static constexpr qreal kPreviewScale = 1.0;
  static constexpr qreal kExportScale = 2.0;
};

struct Options {
  Template tmpl = Template::MinimalWhite;
  int margin = Limits::kDefaultMargin;
  bool showSignature = false;
  QString signature;
};

enum class Quality {
  Preview = 0,
  HighRes = 1,
};

struct PreparedText {
  QString text;
  int originalChars = 0;
  int originalLines = 0;
  bool longText = false;
  bool truncated = false;
};

struct RenderResult {
  QImage image;
  QSize logicalSize;
  qreal appliedScale = 1.0;
  bool longText = false;
  bool textTruncated = false;
  bool heightClamped = false;
  QString error;

  bool isOk() const { return !image.isNull() && error.isEmpty(); }
};

struct SaveResult {
  bool ok = false;
  QString error;
};

// User-visible name of each card template (translated through ui::tr).
QString templateName(Template tmpl);

// Normalizes line breaks, removes control/replacement glyphs, and enforces
// character and line limits while flagging long-text advisories.
PreparedText prepareText(const QString& raw);

// Renders a share card at Preview (1x * previewDpr) or HighRes (2x) scale with
// strict text, dimension and memory bounds.
RenderResult render(const QString& text, const Options& options, Quality quality,
                    qreal previewDpr = 1.0);

// Returns an empty string when `target` is a valid `.png` destination path,
// or a user-facing reason why it is refused.
QString validateSavePath(const QString& target);

// Streams PNG data into an atomic save file.
SaveResult savePng(const QString& target, const QImage& image);

// Copies `image` (including lossless image/png payload) to the clipboard.
bool copyImageToClipboard(const QImage& image);

// Opens the modal share-card dialog for `text`. Safe no-op on empty/blank text.
void show(QWidget* parent, const QString& text);

// Modal share-card preview and export dialog. Created on demand by show().
class Dialog final : public QDialog {
 public:
  explicit Dialog(const QString& text, QWidget* parent = nullptr);
  ~Dialog() override;

  Options options() const;
  void setTemplate(Template tmpl);
  void setMargin(int margin);
  void setShowSignature(bool enabled);
  void setSignature(const QString& signature);

  const RenderResult& lastPreview() const { return previewResult_; }
  QString statusText() const;
  QString noticeText() const;
  bool isNoticeVisible() const;

  bool copyHighResImage();
  SaveResult saveHighResPngTo(const QString& target);

 protected:
  bool event(QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  void buildUi();
  void applyTheme();
  void syncPreviewDpr();
  void schedulePreviewUpdate(bool immediate = false);
  void refreshPreview();
  void updateNotice();
  void updateStatus(const QString& transientMessage = QString(), bool isError = false);
  void chooseAndSavePng();
  QString defaultSaveFilePath() const;

  QString sourceText_;
  Options options_;
  RenderResult previewResult_;

  struct Ui;
  std::unique_ptr<Ui> ui_;
};

}  // namespace share_card
