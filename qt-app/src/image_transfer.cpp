#include "image_transfer.h"

#include <algorithm>

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>
#include <QPair>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QVector>

#include "bridge.h"
#include "theme.h"
#include "ui_text.h"

namespace image_transfer {
namespace {

constexpr qint64 kMaxSingleImageBytes = 10 * 1024 * 1024;
constexpr qint64 kMaxOutputUtf8Bytes = 64 * 1024 * 1024;
constexpr int kMaxImageDimension = 32768;
constexpr qint64 kMaxImagePixels = 100000000;

QMutex& pickerMutex() {
  static QMutex mutex;
  return mutex;
}

std::function<QStringList(QWidget*, const QString&)>& pickerHook() {
  static std::function<QStringList(QWidget*, const QString&)> hook;
  return hook;
}

QString sniffRasterMime(const QByteArray& bytes) {
  if (bytes.size() >= 8 && bytes.startsWith("\x89PNG\r\n\x1a\n")) return QStringLiteral("image/png");
  if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
      static_cast<unsigned char>(bytes[1]) == 0xD8 && static_cast<unsigned char>(bytes[2]) == 0xFF)
    return QStringLiteral("image/jpeg");
  if (bytes.size() >= 6 && (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a")))
    return QStringLiteral("image/gif");
  if (bytes.size() >= 12 && bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP")
    return QStringLiteral("image/webp");
  if (bytes.size() >= 2 && bytes.startsWith("BM")) return QStringLiteral("image/bmp");
  return {};
}

QString escapeAltText(QString alt) {
  alt.replace(QLatin1Char('\r'), QLatin1Char(' '));
  alt.replace(QLatin1Char('\n'), QLatin1Char(' '));
  alt.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
  alt.replace(QLatin1Char('['), QStringLiteral("\\["));
  alt.replace(QLatin1Char(']'), QStringLiteral("\\]"));
  return alt;
}

struct ScanItem {
  int id = -1;
  int line = 0;
  QString syntax;
  QString alt;
  QString displaySource;
  QString refKey;
  bool sharedWithLink = false;
  bool selectable = false;
  QString mime;
  QString extension;
  QString suggestedName;
  QString contentHash;
  int width = 0;
  int height = 0;
  qint64 binaryBytes = 0;
  qint64 currentRefBytes = 0;
  qint64 usageBytes = 0;
  qint64 inlineFrameBytes = 0;
  QString reasonCode;
  QString reason;
};

QString formatBytes(qint64 bytes) {
  const bool negative = bytes < 0;
  const qint64 absVal = negative ? -bytes : bytes;
  QString formatted;
  if (absVal < 1024) {
    formatted = QStringLiteral("%1 B").arg(absVal);
  } else if (absVal < 1024 * 1024) {
    formatted = QStringLiteral("%1 KB").arg(double(absVal) / 1024.0, 0, 'f', 1);
  } else {
    formatted = QStringLiteral("%1 MB").arg(double(absVal) / (1024.0 * 1024.0), 0, 'f', 2);
  }
  return negative ? (QLatin1Char('-') + formatted) : formatted;
}

QString formatSignedDelta(qint64 delta) {
  if (delta > 0) return QLatin1Char('+') + formatBytes(delta);
  if (delta < 0) return formatBytes(delta);
  return QStringLiteral("0 B");
}

QString shortFormatTag(const QString& mime, const QString& ext) {
  if (!ext.isEmpty()) return ext.toUpper();
  if (mime.startsWith(QLatin1String("image/"))) return mime.mid(6).toUpper();
  return {};
}

QString syntaxBadge(const QString& syntax) {
  if (syntax == QLatin1String("reference")) return ui::tr("引用");
  if (syntax == QLatin1String("html")) return QStringLiteral("HTML");
  return {};
}

QString stripExtendedPrefix(QString path) {
  path = QDir::fromNativeSeparators(path);
  if (path.startsWith(QLatin1String("//?/UNC/"), Qt::CaseInsensitive))
    path = QStringLiteral("//") + path.mid(8);
  else if (path.startsWith(QLatin1String("//?/")))
    path = path.mid(4);
  return path;
}

constexpr Qt::CaseSensitivity pathCaseSensitivity() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
  return Qt::CaseInsensitive;
#else
  return Qt::CaseSensitive;
#endif
}

bool isPathInsideDir(const QString& child, const QString& parent) {
  const QString c = QDir::cleanPath(stripExtendedPrefix(child));
  const QString p = QDir::cleanPath(stripExtendedPrefix(parent));
  if (c.isEmpty() || p.isEmpty()) return false;
  const Qt::CaseSensitivity cs = pathCaseSensitivity();
  if (c.compare(p, cs) == 0) return true;
  const QString prefix = p.endsWith(QLatin1Char('/')) ? p : (p + QLatin1Char('/'));
  return c.startsWith(prefix, cs);
}

void paintCheckIndicator(QPainter& painter, const QRectF& rect, Qt::CheckState state, bool enabled, bool hovered) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  const qreal side = qMin<qreal>(16.0, qMin(rect.width(), rect.height()));
  const QRectF box(rect.center().x() - side / 2.0, rect.center().y() - side / 2.0, side, side);
  constexpr qreal kRadius = 3.5;

  if (state == Qt::Checked || state == Qt::PartiallyChecked) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(enabled ? theme::primaryFill() : theme::disabled());
    painter.drawRoundedRect(box, kRadius, kRadius);

    QPen markPen(theme::raised(), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(markPen);
    painter.setBrush(Qt::NoBrush);
    if (state == Qt::Checked) {
      QPainterPath tick;
      tick.moveTo(box.left() + side * 0.24, box.top() + side * 0.52);
      tick.lineTo(box.left() + side * 0.43, box.top() + side * 0.70);
      tick.lineTo(box.left() + side * 0.77, box.top() + side * 0.31);
      painter.drawPath(tick);
    } else {
      const qreal y = box.center().y();
      painter.drawLine(QPointF(box.left() + side * 0.26, y), QPointF(box.right() - side * 0.26, y));
    }
  } else {
    const QColor borderColor = !enabled ? theme::border()
                                        : (hovered ? theme::text() : theme::borderStrong());
    painter.setPen(QPen(borderColor, 1.3));
    painter.setBrush(enabled && hovered ? QBrush(theme::hover()) : QBrush(Qt::NoBrush));
    painter.drawRoundedRect(box.adjusted(0.65, 0.65, -0.65, -0.65), kRadius, kRadius);
  }

  painter.restore();
}

class StyledCheckBox final : public QCheckBox {
 public:
  explicit StyledCheckBox(const QString& text, QWidget* parent = nullptr) : QCheckBox(text, parent) {
    setAttribute(Qt::WA_Hover, true);
    setCursor(Qt::PointingHandCursor);
  }

  QSize sizeHint() const override {
    const QFontMetrics fm(font());
    return QSize(16 + 8 + fm.horizontalAdvance(text()) + 4, qMax(20, fm.height() + 4));
  }

  QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const bool enabled = isEnabled();
    const bool hovered = enabled && underMouse();
    const QRectF boxRect(0.0, (height() - 16.0) / 2.0, 16.0, 16.0);
    paintCheckIndicator(painter, boxRect, checkState(), enabled, hovered);

    painter.setFont(font());
    painter.setPen(enabled ? theme::text() : theme::disabled());
    const QRect textRect(24, 0, qMax(0, width() - 24), height());
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text());
  }
};

class ImageItemDelegate final : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    opt.state &= ~QStyle::State_HasFocus;

    const QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
    const bool hasCheck = (opt.features & QStyleOptionViewItem::HasCheckIndicator) != 0;
    const QRect checkRect =
        hasCheck ? style->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &opt, opt.widget) : QRect();
    const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);

    QStyleOptionViewItem bgOpt(opt);
    bgOpt.text.clear();
    bgOpt.icon = QIcon();
    bgOpt.features &= ~(QStyleOptionViewItem::HasCheckIndicator | QStyleOptionViewItem::HasDisplay |
                        QStyleOptionViewItem::HasDecoration);
    style->drawControl(QStyle::CE_ItemViewItem, &bgOpt, painter, opt.widget);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
    if (hasCheck && !checkRect.isEmpty()) {
      const bool hovered = enabled && (opt.state & QStyle::State_MouseOver) != 0;
      paintCheckIndicator(*painter, QRectF(checkRect), opt.checkState, enabled, hovered);
    }

    if (!textRect.isEmpty() && !opt.text.isEmpty()) {
      painter->setFont(opt.font);
      painter->setPen(enabled ? theme::text() : theme::faint());
      painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, opt.text);
    }

    painter->restore();
  }
};

// Checks whether `rawFolder` is inside `documentPath`'s directory (accepting
// both the raw and canonical document root for symlinked workspaces, while
// strictly enforcing canonical ancestor confinement). Final authoritative
// confinement is still enforced in Rust.
struct FolderCheck {
  bool valid = false;
  QString relativePrefix;  // e.g. "" or "doc.assets/"
  QString error;
};

FolderCheck validateExtractFolder(const QString& documentPath, const QString& rawFolder) {
  if (documentPath.trimmed().isEmpty()) {
    return {false, {}, ui::tr("请先保存当前 Markdown 文档，再提取图片。")};
  }
  const QString trimmed = rawFolder.trimmed();
  if (trimmed.isEmpty()) {
    return {false, {}, ui::tr("请输入或选择有效的图片提取文件夹。")};
  }

  const QFileInfo docInfo(documentPath);
  const QDir docDirObj = docInfo.dir();
  const QString rawDocDir = QDir::cleanPath(stripExtendedPrefix(docDirObj.absolutePath()));
  const QString canonicalDocDir = QDir::cleanPath(stripExtendedPrefix(docDirObj.canonicalPath()));
  if (canonicalDocDir.isEmpty() || !QFileInfo(canonicalDocDir).isDir()) {
    return {false, {}, ui::tr("无法访问当前文档所在目录。")};
  }

  // Reject Windows drive-relative paths like "C:foo".
  if (trimmed.size() >= 2 && trimmed.at(0).isLetter() && trimmed.at(1) == QLatin1Char(':') &&
      (trimmed.size() == 2 || (trimmed.at(2) != QLatin1Char('/') && trimmed.at(2) != QLatin1Char('\\')))) {
    return {false, {}, ui::tr("提取文件夹必须位于当前文档所在目录内。")};
  }

  const QString normalizedInput = stripExtendedPrefix(trimmed);
#ifdef Q_OS_WIN
  // Reject drive-root-relative paths like "\foo" or "/foo".
  if (normalizedInput.startsWith(QLatin1Char('/')) && !normalizedInput.startsWith(QLatin1String("//"))) {
    return {false, {}, ui::tr("提取文件夹必须位于当前文档所在目录内。")};
  }
#endif

  const QString baseDocDir = !rawDocDir.isEmpty() ? rawDocDir : canonicalDocDir;
  const QString combined = QFileInfo(normalizedInput).isAbsolute()
                               ? QDir::cleanPath(normalizedInput)
                               : QDir::cleanPath(baseDocDir + QLatin1Char('/') + normalizedInput);

  if (!isPathInsideDir(combined, canonicalDocDir) && !isPathInsideDir(combined, rawDocDir)) {
    return {false, {},
            ui::tr("提取文件夹必须位于当前 Markdown 文件所在目录内，否则文档无法加载相对路径图片。")};
  }

  // Walk upward to the deepest existing ancestor (including dangling symlinks)
  // and verify canonical containment against the real document directory.
  QString probe = combined;
  QStringList missingSegments;
  while (!probe.isEmpty()) {
    const QFileInfo probeInfo(probe);
    if (probeInfo.exists() || probeInfo.isSymLink()) break;
    const QString seg = probeInfo.fileName();
    if (!seg.isEmpty()) missingSegments.append(seg);
    const QString parent = QDir::cleanPath(probeInfo.path());
    if (parent.isEmpty() || parent == probe) break;
    probe = parent;
  }

  const QFileInfo probeInfo(probe);
  if (!probeInfo.exists() && !probeInfo.isSymLink()) {
    return {false, {}, ui::tr("提取文件夹必须位于当前文档所在目录内。")};
  }
  if (probeInfo.isSymLink() && !probeInfo.exists()) {
    return {false, {}, ui::tr("提取文件夹（含符号链接目标）超出了当前文档目录边界。")};
  }
  if (!probeInfo.isDir()) {
    return {false, {}, ui::tr("目标路径已存在且不是文件夹。")};
  }
  const QString canonicalProbe = QDir::cleanPath(stripExtendedPrefix(probeInfo.canonicalFilePath()));
  if (canonicalProbe.isEmpty() || !isPathInsideDir(canonicalProbe, canonicalDocDir)) {
    return {false, {}, ui::tr("提取文件夹（含符号链接目标）超出了当前文档目录边界。")};
  }

  QString resolvedTarget = canonicalProbe;
  for (int i = missingSegments.size() - 1; i >= 0; --i) {
    resolvedTarget = QDir::cleanPath(resolvedTarget + QLatin1Char('/') + missingSegments.at(i));
  }

  QString rel = QDir(canonicalDocDir).relativeFilePath(resolvedTarget);
  if (rel == QLatin1String(".")) {
    rel.clear();
  } else if (rel == QLatin1String("..") || rel.startsWith(QLatin1String("../"))) {
    return {false, {}, ui::tr("提取文件夹必须位于当前文档所在目录内。")};
  } else if (!rel.endsWith(QLatin1Char('/'))) {
    rel += QLatin1Char('/');
  }
  return {true, rel, {}};
}

QString defaultExtractFolder(const QString& documentPath) {
  if (documentPath.trimmed().isEmpty()) return {};
  const QFileInfo info(documentPath);
  const QString dir = info.absolutePath();
  if (dir.isEmpty()) return {};
  const QString stem = info.completeBaseName().trimmed();
  const QString folderName = (stem.isEmpty() ? QStringLiteral("images") : stem) + QStringLiteral(".assets");
  return QDir::toNativeSeparators(QDir(dir).filePath(folderName));
}

QByteArray percentEncodePreviewPath(const QString& relPath) {
  QString out;
  out.reserve(relPath.size());
  static const char kHex[] = "0123456789ABCDEF";
  for (const QChar ch : relPath) {
    const ushort u = ch.unicode();
    if (u < 128) {
      const char c = (u == '\\') ? '/' : char(u);
      const bool esc = c <= 0x20 || c == 0x7F || c == '(' || c == ')' || c == '[' || c == ']' ||
                       c == '<' || c == '>' || c == '"' || c == '\'' || c == '#' || c == '?' ||
                       c == '%' || c == '|';
      if (esc) {
        out += QLatin1Char('%');
        out += QLatin1Char(kHex[(uchar(c) >> 4) & 0xF]);
        out += QLatin1Char(kHex[uchar(c) & 0xF]);
      } else {
        out += QLatin1Char(c);
      }
    } else {
      out += ch;
    }
  }
  return out.toUtf8();
}

class ImageTransferDialog final : public QDialog {
 public:
  ImageTransferDialog(QWidget* parent, const QString& documentPath, const QString& markdown, const QJsonObject& scan)
      : QDialog(parent),
        documentPath_(documentPath),
        markdown_(markdown),
        originalUtf8Bytes_(scan.value(QStringLiteral("originalUtf8Bytes")).toInteger()),
        truncated_(scan.value(QStringLiteral("truncated")).toBool()) {
    parseScanItems(scan.value(QStringLiteral("items")).toArray());
    buildUi();
    applyTheme();
    theme::onColorSchemeChanged(this, [this] { applyTheme(); });
    theme::onWindowActivityChanged(this, [this] { applyTheme(); });
    populateList();
    updateState();
  }

  std::optional<ExtractResult> result() const { return result_; }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched == list_ && event->type() == QEvent::KeyPress) {
      const auto* key = static_cast<QKeyEvent*>(event);
      if (key->key() == Qt::Key_Space && !list_->selectedItems().isEmpty()) {
        toggleSelectedRows();
        return true;
      }
    }
    return QDialog::eventFilter(watched, event);
  }

 private:
  void parseScanItems(const QJsonArray& array) {
    items_.reserve(array.size());
    for (const QJsonValue& value : array) {
      const QJsonObject obj = value.toObject();
      ScanItem item;
      item.id = obj.value(QStringLiteral("id")).toInt(-1);
      item.line = obj.value(QStringLiteral("line")).toInt(0);
      item.syntax = obj.value(QStringLiteral("syntax")).toString();
      item.alt = obj.value(QStringLiteral("alt")).toString();
      item.displaySource = obj.value(QStringLiteral("displaySource")).toString();
      item.refKey = obj.value(QStringLiteral("refKey")).toString();
      item.sharedWithLink = obj.value(QStringLiteral("sharedWithLink")).toBool();
      item.selectable = obj.value(QStringLiteral("selectable")).toBool();
      item.mime = obj.value(QStringLiteral("mime")).toString();
      item.extension = obj.value(QStringLiteral("extension")).toString();
      item.suggestedName = obj.value(QStringLiteral("suggestedName")).toString();
      item.contentHash = obj.value(QStringLiteral("contentHash")).toString();
      item.width = obj.value(QStringLiteral("width")).toInt(0);
      item.height = obj.value(QStringLiteral("height")).toInt(0);
      item.binaryBytes = obj.value(QStringLiteral("binaryBytes")).toInteger(0);
      item.currentRefBytes = obj.value(QStringLiteral("currentRefBytes")).toInteger(0);
      item.usageBytes = obj.value(QStringLiteral("usageBytes")).toInteger(0);
      item.inlineFrameBytes = obj.value(QStringLiteral("inlineFrameBytes")).toInteger(0);
      item.reasonCode = obj.value(QStringLiteral("reasonCode")).toString();
      item.reason = obj.value(QStringLiteral("reason")).toString();
      if (item.syntax == QLatin1String("reference") && !item.refKey.isEmpty()) {
        refGroupTotals_[item.refKey] += 1;
      }
      if (item.selectable) ++selectableCount_;
      items_.append(std::move(item));
    }
  }

  void buildUi() {
    setWindowTitle(ui::tr("提取图片"));
    setModal(true);
    resize(600, 520);
    setMinimumSize(480, 380);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(12);

    // Header
    titleLabel_ = new QLabel(ui::tr("将内嵌图片提取到文件夹"), this);
    titleLabel_->setFont(theme::uiFont(16, QFont::DemiBold));
    root->addWidget(titleLabel_);

    subtitleLabel_ = new QLabel(
        ui::tr("勾选需要提取的 Base64 内嵌图片。已有同名文件会自动重命名，不会覆盖。"),
        this);
    subtitleLabel_->setFont(theme::uiFont(12));
    subtitleLabel_->setWordWrap(true);
    root->addWidget(subtitleLabel_);

    // Extract target folder picker
    {
      auto* folderBox = new QVBoxLayout;
      folderBox->setContentsMargins(0, 0, 0, 0);
      folderBox->setSpacing(6);

      auto* folderLabel = new QLabel(ui::tr("提取到文件夹（须在当前文档目录内）"), this);
      folderLabel->setFont(theme::uiFont(12, QFont::Medium));
      folderBox->addWidget(folderLabel);

      auto* row = new QHBoxLayout;
      row->setContentsMargins(0, 0, 0, 0);
      row->setSpacing(8);

      folderEdit_ = new QLineEdit(defaultExtractFolder(documentPath_), this);
      folderEdit_->setFont(theme::uiFont(13));
      folderEdit_->setFixedHeight(theme::controlHeight());
      folderEdit_->setPlaceholderText(ui::tr("选择或输入文档目录内的文件夹路径"));
      row->addWidget(folderEdit_, 1);

      browseButton_ = new QPushButton(ui::tr("浏览…"), this);
      browseButton_->setFont(theme::uiFont(13));
      browseButton_->setFixedHeight(theme::controlHeight());
      browseButton_->setCursor(Qt::PointingHandCursor);
      row->addWidget(browseButton_);
      folderBox->addLayout(row);

      folderHintLabel_ = new QLabel(this);
      folderHintLabel_->setFont(theme::uiFont(12));
      folderHintLabel_->setWordWrap(true);
      folderHintLabel_->hide();
      folderBox->addWidget(folderHintLabel_);

      root->addLayout(folderBox);

      connect(folderEdit_, &QLineEdit::textChanged, this, [this] {
        clearBannerError();
        updateState();
      });
      connect(browseButton_, &QPushButton::clicked, this, [this] { browseFolder(); });
    }

    // Selection bar
    auto* selectRow = new QHBoxLayout;
    selectRow->setContentsMargins(0, 0, 0, 0);
    selectRow->setSpacing(8);

    selectAllCheck_ = new StyledCheckBox(ui::tr("全选"), this);
    selectAllCheck_->setFont(theme::uiFont(13));
    selectAllCheck_->setTristate(true);
    selectAllCheck_->setEnabled(selectableCount_ > 0);
    selectRow->addWidget(selectAllCheck_);

    clearSelectButton_ = new QPushButton(ui::tr("清空选择"), this);
    clearSelectButton_->setObjectName(QStringLiteral("secondaryButton"));
    clearSelectButton_->setFont(theme::uiFont(12));
    clearSelectButton_->setFixedHeight(26);
    clearSelectButton_->setCursor(Qt::PointingHandCursor);
    selectRow->addWidget(clearSelectButton_);

    selectRow->addStretch(1);

    countLabel_ = new QLabel(this);
    countLabel_->setFont(theme::uiFont(12));
    selectRow->addWidget(countLabel_);

    root->addLayout(selectRow);

    // Image list or empty message
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("imageTransferList"));
    list_->setFont(theme::uiFont(13));
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setUniformItemSizes(false);
    list_->setWordWrap(true);
    list_->setSpacing(2);
    list_->setItemDelegate(new ImageItemDelegate(list_));
    list_->installEventFilter(this);
    root->addWidget(list_, 1);

    emptyLabel_ = new QLabel(ui::tr("当前文档中未检测到可提取的内嵌 Base64 图片。"), this);
    emptyLabel_->setFont(theme::uiFont(13));
    emptyLabel_->setAlignment(Qt::AlignCenter);
    emptyLabel_->setWordWrap(true);
    emptyLabel_->setMinimumHeight(140);
    emptyLabel_->setVisible(items_.isEmpty());
    list_->setVisible(!items_.isEmpty());
    root->addWidget(emptyLabel_, items_.isEmpty() ? 1 : 0);

    if (truncated_) {
      truncatedLabel_ = new QLabel(ui::tr("文档图片数量超过单次扫描上限，仅显示前 %1 处。").arg(items_.size()), this);
      truncatedLabel_->setFont(theme::uiFont(12));
      truncatedLabel_->setWordWrap(true);
      root->addWidget(truncatedLabel_);
    }

    // UTF-8 size estimation summary card
    summaryCard_ = new QFrame(this);
    summaryCard_->setObjectName(QStringLiteral("summaryCard"));
    auto* summaryLayout = new QVBoxLayout(summaryCard_);
    summaryLayout->setContentsMargins(12, 10, 12, 10);
    summaryLayout->setSpacing(4);

    sizeEstimateLabel_ = new QLabel(this);
    sizeEstimateLabel_->setObjectName(QStringLiteral("sizeEstimateLabel"));
    sizeEstimateLabel_->setFont(theme::uiFont(13, QFont::Medium));
    sizeEstimateLabel_->setWordWrap(true);
    summaryLayout->addWidget(sizeEstimateLabel_);

    sizeNoteLabel_ = new QLabel(this);
    sizeNoteLabel_->setFont(theme::uiFont(12));
    sizeNoteLabel_->setWordWrap(true);
    sizeNoteLabel_->hide();
    summaryLayout->addWidget(sizeNoteLabel_);

    root->addWidget(summaryCard_);

    // Inline error banner
    errorBanner_ = new QLabel(this);
    errorBanner_->setObjectName(QStringLiteral("errorBanner"));
    errorBanner_->setFont(theme::uiFont(12));
    errorBanner_->setWordWrap(true);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    // Action buttons
    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(0, 4, 0, 0);
    footer->setSpacing(8);
    footer->addStretch(1);

    cancelButton_ = new QPushButton(ui::tr("取消"), this);
    cancelButton_->setObjectName(QStringLiteral("secondaryButton"));
    cancelButton_->setFont(theme::uiFont(13));
    cancelButton_->setFixedHeight(theme::controlHeight());
    cancelButton_->setCursor(Qt::PointingHandCursor);
    footer->addWidget(cancelButton_);

    applyButton_ = new QPushButton(ui::tr("提取图片"), this);
    applyButton_->setObjectName(QStringLiteral("primaryButton"));
    applyButton_->setFont(theme::uiFont(13, QFont::Medium));
    applyButton_->setFixedHeight(theme::controlHeight());
    applyButton_->setCursor(Qt::PointingHandCursor);
    applyButton_->setDefault(true);
    footer->addWidget(applyButton_);

    root->addLayout(footer);

    connect(selectAllCheck_, &QCheckBox::clicked, this, [this] {
      const bool checkAll = checkedCount() < selectableCount_;
      setAllChecked(checkAll);
    });
    connect(clearSelectButton_, &QPushButton::clicked, this, [this] { setAllChecked(false); });
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem*) {
      if (updatingList_) return;
      clearBannerError();
      updateState();
    });
    connect(cancelButton_, &QPushButton::clicked, this, [this] { reject(); });
    connect(applyButton_, &QPushButton::clicked, this, [this] { executeTransfer(); });
  }

  void applyTheme() {
    setPalette(theme::appPalette(palette()));
    const QString css =
        QStringLiteral(
            "QDialog { background: %1; color: %2; }"
            "QLabel { color: %2; }"
            "QLineEdit { background: %3; color: %2; border: 1px solid %4; border-radius: %5px; padding: 0 10px; }"
            "QLineEdit:focus { outline: 0; }"
            "#imageTransferList { background: %3; color: %2; border: 1px solid %4; border-radius: %5px; padding: 4px; outline: none; }"
            "#imageTransferList::item { padding: 6px 8px; border-radius: 6px; }"
            "#imageTransferList::item:selected { background: %6; color: %2; }"
            "#imageTransferList::item:hover:!selected { background: %7; }"
            "#summaryCard { background: %8; border: 1px solid %4; border-radius: %5px; }"
            "#errorBanner { background: %9; color: %10; border-radius: %5px; padding: 8px 10px; }"
            "#secondaryButton, QPushButton { background: %11; color: %2; border: 0; border-radius: %5px; padding: 0 14px; outline: none; }"
            "#secondaryButton:hover, QPushButton:hover { background: %12; }"
            "#secondaryButton:disabled, QPushButton:disabled { color: %13; }"
            "#primaryButton { background: %14; color: %15; border: 0; border-radius: %5px; padding: 0 16px; outline: none; }"
            "#primaryButton:hover { background: %16; }"
            "#primaryButton:disabled { background: %11; color: %13; }")
            .arg(theme::raised().name(),
                 theme::text().name(),
                 theme::surface().name(),
                 theme::rgbaCss(theme::border()),
                 QString::number(theme::radiusControl()),
                 theme::selectionBg().name(),
                 theme::rgbaCss(theme::hover()),
                 theme::bg().name(),
                 theme::dangerBg().name(),
                 theme::dangerText().name(),
                 theme::rgbaCss(theme::secondaryFill()),
                 theme::rgbaCss(theme::secondaryFillHover()),
                 theme::disabled().name(),
                 theme::primaryFill().name(),
                 theme::raised().name(),
                 theme::primaryFillHover().name()) +
        theme::verticalScrollBarCss(true);
    setStyleSheet(css);

    const QString mutedCss = QStringLiteral("color: %1;").arg(theme::muted().name());
    if (subtitleLabel_) subtitleLabel_->setStyleSheet(mutedCss);
    if (countLabel_) countLabel_->setStyleSheet(mutedCss);
    if (emptyLabel_) emptyLabel_->setStyleSheet(mutedCss);
    if (truncatedLabel_) truncatedLabel_->setStyleSheet(mutedCss);
    if (folderHintLabel_)
      folderHintLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(theme::dangerText().name()));
    if (sizeNoteLabel_) sizeNoteLabel_->setStyleSheet(mutedCss);
    if (selectAllCheck_) selectAllCheck_->update();
    if (list_) list_->viewport()->update();
  }

  void populateList() {
    updatingList_ = true;
    list_->clear();
    for (int i = 0; i < items_.size(); ++i) {
      const ScanItem& item = items_.at(i);
      auto* row = new QListWidgetItem(list_);
      row->setData(Qt::UserRole, i);

      QString title = QStringLiteral("L%1 · %2").arg(
          item.line + 1).arg(item.suggestedName.isEmpty() ? item.displaySource : item.suggestedName);
      const QString badge = syntaxBadge(item.syntax);
      if (!badge.isEmpty()) title += QStringLiteral("  [%1]").arg(badge);

      QString detail;
      if (item.selectable) {
        QStringList parts;
        const QString fmt = shortFormatTag(item.mime, item.extension);
        if (!fmt.isEmpty()) parts << fmt;
        if (item.width > 0 && item.height > 0)
          parts << QStringLiteral("%1×%2").arg(item.width).arg(item.height);
        parts << formatBytes(item.binaryBytes);
        parts << ui::tr("原内嵌 %1").arg(formatBytes(item.currentRefBytes));
        if (!item.alt.trimmed().isEmpty()) {
          const QString trimmedAlt = item.alt.trimmed();
          const QString shortAlt = trimmedAlt.size() > 32 ? (trimmedAlt.left(32) + QStringLiteral("…")) : trimmedAlt;
          parts << QStringLiteral("alt: %1").arg(shortAlt);
        }
        detail = parts.join(QStringLiteral(" · "));
        row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        row->setCheckState(Qt::Checked);
      } else {
        detail = item.reason.isEmpty() ? ui::tr("不可转换") : item.reason;
        row->setFlags(Qt::ItemIsSelectable);  // disabled, non-checkable
      }

      row->setText(title + QLatin1Char('\n') + detail);
      row->setToolTip(title + QLatin1Char('\n') + detail);
    }
    updatingList_ = false;
  }

  void setAllChecked(bool checked) {
    updatingList_ = true;
    for (int i = 0; i < list_->count(); ++i) {
      QListWidgetItem* row = list_->item(i);
      if (!(row->flags() & Qt::ItemIsUserCheckable)) continue;
      row->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
    updatingList_ = false;
    clearBannerError();
    updateState();
  }

  void toggleSelectedRows() {
    const QList<QListWidgetItem*> selected = list_->selectedItems();
    bool anyUnchecked = false;
    for (QListWidgetItem* row : selected) {
      if ((row->flags() & Qt::ItemIsUserCheckable) && row->checkState() != Qt::Checked) {
        anyUnchecked = true;
        break;
      }
    }
    updatingList_ = true;
    for (QListWidgetItem* row : selected) {
      if (!(row->flags() & Qt::ItemIsUserCheckable)) continue;
      row->setCheckState(anyUnchecked ? Qt::Checked : Qt::Unchecked);
    }
    updatingList_ = false;
    clearBannerError();
    updateState();
  }

  QVector<int> checkedIndices() const {
    QVector<int> indices;
    for (int i = 0; i < list_->count(); ++i) {
      const QListWidgetItem* row = list_->item(i);
      if ((row->flags() & Qt::ItemIsUserCheckable) && row->checkState() == Qt::Checked) {
        indices.append(row->data(Qt::UserRole).toInt());
      }
    }
    return indices;
  }

  int checkedCount() const {
    int count = 0;
    for (int i = 0; i < list_->count(); ++i) {
      const QListWidgetItem* row = list_->item(i);
      if ((row->flags() & Qt::ItemIsUserCheckable) && row->checkState() == Qt::Checked) ++count;
    }
    return count;
  }

  qint64 estimateAfterUtf8Bytes(const QVector<int>& selected, const QString& extractRelPrefix) const {
    if (selected.isEmpty()) return originalUtf8Bytes_;

    QHash<QString, int> selectedPerRef;
    for (int idx : selected) {
      const ScanItem& item = items_.at(idx);
      if (item.syntax == QLatin1String("reference") && !item.refKey.isEmpty()) {
        selectedPerRef[item.refKey] += 1;
      }
    }

    QHash<QPair<QString, QString>, qint64> dedupProjectedBytes;
    QSet<QString> accountedDefs;
    qint64 delta = 0;

    for (int idx : selected) {
      const ScanItem& item = items_.at(idx);
      const QString name = item.suggestedName.isEmpty() ? QStringLiteral("image.png") : item.suggestedName;
      qint64 projectedDestBytes = 0;
      if (!item.contentHash.isEmpty() && !item.mime.isEmpty()) {
        const QPair<QString, QString> dedupKey{item.contentHash, item.mime};
        const auto it = dedupProjectedBytes.constFind(dedupKey);
        if (it != dedupProjectedBytes.constEnd()) {
          projectedDestBytes = it.value();
        } else {
          projectedDestBytes = percentEncodePreviewPath(extractRelPrefix + name).size();
          dedupProjectedBytes.insert(dedupKey, projectedDestBytes);
        }
      } else {
        projectedDestBytes = percentEncodePreviewPath(extractRelPrefix + name).size();
      }

      if (item.syntax == QLatin1String("reference") && !item.refKey.isEmpty()) {
        const bool allSelected = selectedPerRef.value(item.refKey) == refGroupTotals_.value(item.refKey);
        if (!item.sharedWithLink && allSelected) {
          if (!accountedDefs.contains(item.refKey)) {
            accountedDefs.insert(item.refKey);
            delta += (projectedDestBytes - item.currentRefBytes);
          }
        } else {
          delta += (item.inlineFrameBytes + projectedDestBytes - item.usageBytes);
        }
      } else {
        delta += (projectedDestBytes - item.currentRefBytes);
      }
    }
    return qMax<qint64>(0, originalUtf8Bytes_ + delta);
  }

  void browseFolder() {
    const QString docDir = documentPath_.isEmpty() ? QString() : QFileInfo(documentPath_).absolutePath();
    QString startDir = folderEdit_->text().trimmed();
    if (!startDir.isEmpty() && QFileInfo(startDir).isRelative() && !docDir.isEmpty()) {
      startDir = QDir(docDir).filePath(startDir);
    }
    if (startDir.isEmpty() || !QFileInfo::exists(startDir)) {
      startDir = docDir.isEmpty() ? QDir::homePath() : docDir;
    }
    const QString chosen =
        QFileDialog::getExistingDirectory(this, ui::tr("选择图片提取文件夹"), startDir,
                                          QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!chosen.isEmpty()) {
      folderEdit_->setText(QDir::toNativeSeparators(chosen));
    }
  }

  void showBannerError(const QString& message) {
    errorBanner_->setText(message);
    errorBanner_->setVisible(!message.isEmpty());
  }

  void clearBannerError() { errorBanner_->hide(); }

  void updateState() {
    const QVector<int> selected = checkedIndices();
    const int selectedNum = int(selected.size());
    const int unavailableNum = int(items_.size()) - selectableCount_;

    // Sync tri-state select-all checkbox
    if (selectableCount_ == 0 || selectedNum == 0) {
      selectAllCheck_->setCheckState(Qt::Unchecked);
    } else if (selectedNum == selectableCount_) {
      selectAllCheck_->setCheckState(Qt::Checked);
    } else {
      selectAllCheck_->setCheckState(Qt::PartiallyChecked);
    }
    clearSelectButton_->setEnabled(selectedNum > 0);

    QString summary = ui::tr("已选 %1 / %2 项").arg(selectedNum).arg(selectableCount_);
    if (unavailableNum > 0) summary += ui::tr("（另有 %1 项不可转换）").arg(unavailableNum);
    countLabel_->setText(summary);

    const FolderCheck folderCheck = validateExtractFolder(documentPath_, folderEdit_->text());
    if (!folderCheck.valid) {
      folderHintLabel_->setText(folderCheck.error);
      folderHintLabel_->show();
    } else {
      folderHintLabel_->hide();
    }

    const qint64 afterBytes = estimateAfterUtf8Bytes(selected, folderCheck.relativePrefix);
    const qint64 delta = afterBytes - originalUtf8Bytes_;
    sizeEstimateLabel_->setText(
        ui::tr("预计 UTF-8 大小：%1 → %2（%3）")
            .arg(formatBytes(originalUtf8Bytes_), formatBytes(afterBytes), formatSignedDelta(delta)));

    if (selectedNum > 0 && folderCheck.valid) {
      const QString prefixHint = folderCheck.relativePrefix.isEmpty()
                                     ? ui::tr("当前文档目录")
                                     : folderCheck.relativePrefix;
      sizeNoteLabel_->setText(ui::tr("相对路径前缀：%1（实际大小可能因同名自动编号略有差异）").arg(prefixHint)
                              + '\n' + ui::tr("撤销仅恢复文档，已提取的图片会保留在磁盘上。"));
      sizeNoteLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(theme::muted().name()));
      sizeNoteLabel_->show();
    } else {
      sizeNoteLabel_->hide();
    }

    const bool canApply = selectedNum > 0 && folderCheck.valid;
    applyButton_->setEnabled(canApply);
    if (selectedNum > 0) {
      applyButton_->setText(ui::tr("提取所选 (%1)").arg(selectedNum));
    } else {
      applyButton_->setText(ui::tr("提取图片"));
    }
  }

  void executeTransfer() {
    const QVector<int> selected = checkedIndices();
    if (selected.isEmpty()) return;

    QJsonArray ids;
    for (int idx : selected) {
      const int id = items_.at(idx).id;
      if (id >= 0) ids.append(id);
    }
    if (ids.isEmpty()) return;

    const FolderCheck check = validateExtractFolder(documentPath_, folderEdit_->text());
    if (!check.valid) {
      showBannerError(check.error);
      return;
    }

    applyButton_->setEnabled(false);
    cancelButton_->setEnabled(false);
    QGuiApplication::setOverrideCursor(Qt::WaitCursor);
    const auto restoreUi = qScopeGuard([this] {
      QGuiApplication::restoreOverrideCursor();
      cancelButton_->setEnabled(true);
      updateState();
    });

    const QJsonObject reply =
        bridge::extractImages(documentPath_, folderEdit_->text().trimmed(), markdown_, ids);

    if (!reply.value(QStringLiteral("ok")).toBool()) {
      const QString msg = reply.value(QStringLiteral("message")).toString();
      showBannerError(msg.isEmpty() ? ui::tr("图片转换失败。") : msg);
      return;
    }

    const bool changed = reply.value(QStringLiteral("changed")).toBool();
    const int converted = reply.value(QStringLiteral("converted")).toInt();
    const int skipped = reply.value(QStringLiteral("skipped")).toInt();
    const QJsonArray errors = reply.value(QStringLiteral("errors")).toArray();

    if (!changed || !reply.contains(QStringLiteral("content"))) {
      QString detail;
      if (!errors.isEmpty()) {
        detail = errors.first().toObject().value(QStringLiteral("message")).toString();
      }
      showBannerError(detail.isEmpty() ? ui::tr("没有图片被转换，文档未发生变化。") : detail);
      return;
    }

    ExtractResult extracted;
    extracted.content = reply.value(QStringLiteral("content")).toString();
    extracted.createdDir = reply.value(QStringLiteral("createdDir")).toString();
    const auto files = reply.value("files").toArray();
    const auto hashes = reply.value("fileHashes").toArray();
    for (qsizetype i = 0; i < files.size(); ++i) {
      const QString filePath = files.at(i).toString();
      const auto sha256 = QByteArray::fromHex(hashes.at(i).toString().toLatin1());
      if (!filePath.isEmpty()) extracted.writtenFiles.append({filePath, sha256});
    }
    result_ = std::move(extracted);

    if (skipped > 0) {
      QMessageBox::information(
          this,
          windowTitle(),
          ui::tr("已转换 %1 项图片，另有 %2 项因状态变化或校验未通过已跳过。").arg(converted).arg(skipped));
    }
    accept();
  }

  QString documentPath_;
  QString markdown_;
  qint64 originalUtf8Bytes_ = 0;
  bool truncated_ = false;
  int selectableCount_ = 0;
  bool updatingList_ = false;

  QVector<ScanItem> items_;
  QHash<QString, int> refGroupTotals_;
  std::optional<ExtractResult> result_;

  QLabel* titleLabel_ = nullptr;
  QLabel* subtitleLabel_ = nullptr;
  QLineEdit* folderEdit_ = nullptr;
  QPushButton* browseButton_ = nullptr;
  QLabel* folderHintLabel_ = nullptr;
  QCheckBox* selectAllCheck_ = nullptr;
  QPushButton* clearSelectButton_ = nullptr;
  QLabel* countLabel_ = nullptr;
  QListWidget* list_ = nullptr;
  QLabel* emptyLabel_ = nullptr;
  QLabel* truncatedLabel_ = nullptr;
  QFrame* summaryCard_ = nullptr;
  QLabel* sizeEstimateLabel_ = nullptr;
  QLabel* sizeNoteLabel_ = nullptr;
  QLabel* errorBanner_ = nullptr;
  QPushButton* cancelButton_ = nullptr;
  QPushButton* applyButton_ = nullptr;
};

}  // namespace

std::optional<ExtractResult> run(QWidget* parent, const QString& documentPath, const QString& markdown) {
  const QJsonObject scan = bridge::scanImageTransfer(documentPath, markdown);
  if (!scan.value(QStringLiteral("ok")).toBool()) {
    const QString message = scan.value(QStringLiteral("message")).toString();
    QMessageBox::warning(
        parent,
        ui::tr("提取图片"),
        message.isEmpty() ? ui::tr("扫描文档中的图片失败。") : message);
    return std::nullopt;
  }

  ImageTransferDialog dialog(parent, documentPath, markdown, scan);
  if (dialog.exec() != QDialog::Accepted) return std::nullopt;
  return dialog.result();
}

QStringList rollbackExtracted(const ExtractResult& result) {
  QStringList remaining;
  QSet<QString> candidateDirs;

  QString stopDir;
  if (!result.createdDir.trimmed().isEmpty()) {
    const QFileInfo stopInfo(result.createdDir);
    if (!stopInfo.isSymLink() && !stopInfo.isJunction() && stopInfo.isDir()) {
      const QString canonical = QDir::cleanPath(stripExtendedPrefix(stopInfo.canonicalFilePath()));
      if (canonical.compare(QDir::cleanPath(stripExtendedPrefix(result.createdDir)), pathCaseSensitivity()) == 0)
        stopDir = canonical;
    }
  }

  const Qt::CaseSensitivity cs = pathCaseSensitivity();
  const auto collectDirsUpToStop = [&](const QString& startDir) {
    if (stopDir.isEmpty() || startDir.isEmpty()) return;
    QString cur = QDir::cleanPath(stripExtendedPrefix(startDir));
    const QFileInfo startInfo(cur);
    if (startInfo.exists() && !startInfo.isSymLink()) {
      const QString canonical = QDir::cleanPath(stripExtendedPrefix(startInfo.canonicalFilePath()));
      if (!canonical.isEmpty()) cur = canonical;
    }
    while (!cur.isEmpty() && isPathInsideDir(cur, stopDir)) {
      candidateDirs.insert(cur);
      if (cur.compare(stopDir, cs) == 0) break;
      const QString parent = QDir::cleanPath(QFileInfo(cur).path());
      if (parent.isEmpty() || parent == cur) break;
      cur = parent;
    }
  };

  for (const auto& written : result.writtenFiles) {
    const QString& rawPath = written.path;
    const QFileInfo info(rawPath);
    if (!info.exists() && !info.isSymLink()) {
      collectDirsUpToStop(info.absolutePath());
      continue;
    }
    // Rust returns canonical paths and hashes of the bytes it wrote. A
    // redirected parent, missing hash or changed contents must prevent removal.
    QFile file(rawPath);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (info.isSymLink() || !info.isFile() ||
        stripExtendedPrefix(info.canonicalFilePath()).compare(stripExtendedPrefix(rawPath), cs) != 0 ||
        written.sha256.size() != 32 || !file.open(QIODevice::ReadOnly) ||
        !hash.addData(&file) || hash.result() != written.sha256) {
      remaining.append(rawPath);
      continue;
    }
    file.close();

    const QString parentDir = info.absolutePath();
    if (!QFile::remove(rawPath)) {
      if (QFileInfo::exists(rawPath)) remaining.append(rawPath);
      continue;
    }
    collectDirsUpToStop(parentDir);
  }

  if (!stopDir.isEmpty()) {
    candidateDirs.insert(stopDir);
    QStringList dirs = candidateDirs.values();
    std::sort(dirs.begin(), dirs.end(), [](const QString& a, const QString& b) {
      const int depthA = a.count(QLatin1Char('/'));
      const int depthB = b.count(QLatin1Char('/'));
      if (depthA != depthB) return depthA > depthB;
      return a.size() > b.size();
    });
    for (const QString& dirPath : std::as_const(dirs)) {
      const QFileInfo dirInfo(dirPath);
      if (dirInfo.isSymLink() || dirInfo.isJunction() || !dirInfo.isDir()) continue;
      const QDir dir(dirPath);
      if (!dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty()) {
        continue;
      }
      if (!QDir().rmdir(dirPath) && QFileInfo::exists(dirPath)) {
        remaining.append(dirPath);
      }
    }
  }

  return remaining;
}

QString formatEmbeddedMarkdown(const QVector<PreparedEmbeddedImage>& images, const QString& lineEnding) {
  const QString sep = lineEnding.isEmpty() ? QStringLiteral("\n\n") : (lineEnding + lineEnding);
  QStringList parts;
  parts.reserve(images.size());
  for (const auto& img : images) {
    parts.append(QStringLiteral("![%1](%2)").arg(escapeAltText(img.alt), img.dataUri));
  }
  return parts.join(sep);
}

QVector<PreparedEmbeddedImage> pickAndPrepareLocalImages(
    QWidget* parent, const QString& documentPath, qint64 currentUtf8Bytes) {
  const QFileInfo docInfo(documentPath);
  const QString startDir = docInfo.absolutePath().isEmpty() ? QDir::homePath() : docInfo.absolutePath();
  QStringList chosen;
  std::function<QStringList(QWidget*, const QString&)> hook;
  {
    QMutexLocker lock(&pickerMutex());
    hook = pickerHook();
  }
  if (hook) {
    chosen = hook(parent, startDir);
  } else {
    chosen = QFileDialog::getOpenFileNames(
        parent,
        ui::tr("选择要内嵌的本地图片"),
        startDir,
        ui::tr("图片文件 (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"));
  }
  if (chosen.isEmpty()) return {};

  QVector<PreparedEmbeddedImage> prepared;
  prepared.reserve(chosen.size());
  qint64 projectedUtf8 = qMax<qint64>(0, currentUtf8Bytes);
  int skipped = 0;
  QString firstError;
  auto recordError = [&](const QString& message) {
    ++skipped;
    if (firstError.isEmpty()) firstError = message;
  };

  for (const QString& filePath : std::as_const(chosen)) {
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
      recordError(ui::tr("无法读取所选图片文件。"));
      continue;
    }
    if (info.size() <= 0) {
      recordError(ui::tr("图片文件为空或已损坏。"));
      continue;
    }
    if (info.size() > kMaxSingleImageBytes) {
      recordError(ui::tr("单张图片超过 %1 上限。").arg(formatBytes(kMaxSingleImageBytes)));
      continue;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
      recordError(ui::tr("无法读取所选图片文件。"));
      continue;
    }
    const QByteArray bytes = file.read(kMaxSingleImageBytes + 1);
    file.close();
    if (bytes.isEmpty() || bytes.size() > kMaxSingleImageBytes) {
      recordError(ui::tr("单张图片超过 %1 上限。").arg(formatBytes(kMaxSingleImageBytes)));
      continue;
    }
    const QString mime = sniffRasterMime(bytes);
    if (mime.isEmpty()) {
      recordError(ui::tr("仅支持 PNG、JPEG、GIF、WebP 和 BMP 格式的图片。"));
      continue;
    }
    QByteArray copy = bytes;
    QBuffer buffer(&copy);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0 ||
        size.width() > kMaxImageDimension || size.height() > kMaxImageDimension ||
        qint64(size.width()) * size.height() > kMaxImagePixels) {
      recordError(ui::tr("图片尺寸无效或超出安全上限。"));
      continue;
    }
    QString alt = info.completeBaseName().trimmed();
    if (alt.isEmpty()) alt = QStringLiteral("image");
    const QString dataUri = QStringLiteral("data:%1;base64,%2").arg(mime, QString::fromLatin1(bytes.toBase64()));
    const qint64 addedBytes = escapeAltText(alt).toUtf8().size() + dataUri.size() + 8;
    if (projectedUtf8 + addedBytes > kMaxOutputUtf8Bytes) {
      recordError(ui::tr("预计结果超过 %1 安全上限，请减少选择的图片数量。").arg(formatBytes(kMaxOutputUtf8Bytes)));
      continue;
    }
    projectedUtf8 += addedBytes;
    const QString sha256Hex =
        QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    prepared.push_back({alt, dataUri, sha256Hex, size, bytes.size()});
  }

  if (prepared.isEmpty()) {
    if (!firstError.isEmpty()) {
      QMessageBox::warning(parent, ui::tr("内嵌图片"), firstError);
    }
    return {};
  }
  if (skipped > 0) {
    QMessageBox::information(
        parent,
        ui::tr("内嵌图片"),
        ui::tr("已内嵌 %1 张图片，另有 %2 张因格式不支持、超过限制或无法读取已跳过。")
            .arg(prepared.size())
            .arg(skipped));
  }
  return prepared;
}

void setFilePickerForTesting(std::function<QStringList(QWidget* parent, const QString& startDir)> picker) {
  QMutexLocker lock(&pickerMutex());
  pickerHook() = std::move(picker);
}

}  // namespace image_transfer
