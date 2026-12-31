#include <QtTest>
#include <QApplication>
#include <QAccessible>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMenu>
#include <QMimeData>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTimer>
#include "document_view.h"
#include "bridge.h"
#include "share_card.h"
#include "ui_text.h"

class ClipboardView : public DocumentView {
 public:
  bool accepts = true;
  QString written;
  int writes = 0;
  using DocumentView::copyCodeText;
 protected:
  bool writeCodeClipboard(const QString& text) override {
    written = text; ++writes; return accepts;
  }
};

class CodeCopyRegressions : public QObject {
  Q_OBJECT
  static void load(DocumentView& view, const QString& text) {
    view.resize(900,600);
    view.setPlan(bridge::planFor(text).value("plan").toObject(), QString());
  }
 private slots:
  void copyPreservesContentSelectionAndUndo() {
    ClipboardView view; load(view,"```text\nhello\nworld\n```\n\nTail\n");
    const auto original=view.document()->toPlainText();
    view.revealText("Tail"); const auto selection=view.selectionState();
    QSignalSpy edits(&view,&DocumentView::contentEdited);
    view.copyCodeText(0,QString::fromUtf8("hello\n世界"));
    QCOMPARE(view.writes,1); QCOMPARE(view.written,QString::fromUtf8("hello\n世界"));
    QCOMPARE(view.accessibleDescription(),QString::fromUtf8("已复制"));
    auto* accessible=QAccessible::queryAccessibleInterface(&view);
    QVERIFY(accessible); QCOMPARE(accessible->text(QAccessible::Description),view.accessibleDescription());
    QCOMPARE(view.document()->toPlainText(),original); QCOMPARE(view.selectionState(),selection);
    QCOMPARE(edits.count(),0); QVERIFY(!view.hasPendingEdits()); QVERIFY(!view.document()->isUndoAvailable());
  }
  void failurePersistsAndCanRetry() {
    ClipboardView view; load(view,"```\nx\n```\n"); view.accepts=false;
    view.copyCodeText(0,"x");
    QVERIFY(view.accessibleDescription().contains(QString::fromUtf8("失败")));
    QTest::qWait(2600);
    QVERIFY(view.accessibleDescription().contains(QString::fromUtf8("失败")));
    view.accepts=true;view.copyCodeText(0,"x");
    QCOMPARE(view.writes,2); QCOMPARE(view.accessibleDescription(),QString::fromUtf8("已复制"));
    QTest::qWait(2100);
    QCOMPARE(view.accessibleDescription(),QString::fromUtf8("已复制"));
    QTRY_VERIFY_WITH_TIMEOUT(view.accessibleDescription().isEmpty(),1000);
  }
  void newerFeedbackOutlivesPreviousSuccessTimer() {
    ClipboardView view;load(view,"```\nx\n```\n");
    view.copyCodeText(0,"x"); QTest::qWait(1350);
    view.copyCodeText(1,"y"); QTest::qWait(1350);
    QCOMPARE(view.accessibleDescription(),QString::fromUtf8("已复制"));
    view.accepts=false;view.copyCodeText(1,"z"); QTest::qWait(1350);
    QVERIFY(view.accessibleDescription().contains(QString::fromUtf8("失败")));
  }
  void replacementPlanAndCloseResetFeedback() {
    ClipboardView view;load(view,"```\nx\n```\n");view.copyCodeText(0,"x");
    load(view,"Next\n");QVERIFY(view.accessibleDescription().isEmpty());
    view.accepts=false;view.copyCodeText(0,"y");view.setEmptyState();
    QVERIFY(!view.accessibleDescription().contains(QString::fromUtf8("复制失败")));
  }
  void replaceAdvancesToNextOriginalMatch() {
    DocumentView view;load(view,"a a a\n");view.setSearchQuery("a",true);
    QVERIFY(view.replaceCurrent("aa"));QCOMPARE(view.document()->lastBlock().text(),QString("aa a a"));
    QCOMPARE(view.searchActiveIndex(),2);
    QVERIFY(view.replaceCurrent("aa"));QCOMPARE(view.document()->lastBlock().text(),QString("aa aa a"));
    QCOMPARE(view.searchActiveIndex(),4);
    QVERIFY(view.replaceCurrent("aa"));QCOMPARE(view.document()->lastBlock().text(),QString("aa aa aa"));
    QCOMPARE(view.searchActiveIndex(),-1);
    QCoreApplication::processEvents();view.setSearchQuery("a",true);
    QCOMPARE(view.searchActiveIndex(),-1);QVERIFY(!view.replaceCurrent("aa"));
  }
  void replaceStopsWhenOldAdjacentRangeDisappears() {
    DocumentView view;load(view,"aaaa\n");view.setSearchQuery("aa",true);
    QVERIFY(view.replaceCurrent("a"));QCOMPARE(view.document()->lastBlock().text(),QString("aaa"));
    QCOMPARE(view.searchActiveIndex(),-1);QCoreApplication::processEvents();QCOMPARE(view.searchActiveIndex(),-1);
  }
  void noOpAdvancesWithoutDirtyOrUndo() {
    DocumentView view;load(view,"a a\n");view.setSearchQuery("a",true);
    QSignalSpy edits(&view,&DocumentView::contentEdited);
    QVERIFY(!view.replaceCurrent("a"));QCOMPARE(view.searchActiveIndex(),1);
    QVERIFY(!view.replaceCurrent("a"));QCOMPARE(view.searchActiveIndex(),-1);
    QCOMPARE(edits.count(),0);QVERIFY(!view.hasPendingEdits());QVERIFY(!view.document()->isUndoAvailable());
  }
  void shareCardRendersAllFiveTemplates() {
    const QString sample = QString::fromUtf8("Hello Vellora\n第二行测试内容\nconst x = 42;");
    QList<QImage> previews;
    for (int i = 0; i < static_cast<int>(share_card::Template::Count); ++i) {
      const auto tmpl = static_cast<share_card::Template>(i);
      QVERIFY(!share_card::templateName(tmpl).isEmpty());
      share_card::Options opt;
      opt.tmpl = tmpl;
      const auto preview = share_card::render(sample, opt, share_card::Quality::Preview);
      const auto hd = share_card::render(sample, opt, share_card::Quality::HighRes);
      QVERIFY2(preview.isOk(), qPrintable(preview.error));
      QVERIFY2(hd.isOk(), qPrintable(hd.error));
      QVERIFY(hd.image.width() > preview.image.width());
      QVERIFY(hd.image.height() > preview.image.height());
      for (const QImage& existing : previews) {
        QVERIFY(existing != preview.image);
      }
      previews.append(preview.image);
    }
  }
  void shareCardMarginAndSignatureAffectOutput() {
    const QString sample = QString::fromUtf8("一行用于验证边距与署名的摘录文本。");
    share_card::Options narrow;
    narrow.margin = share_card::Limits::kMinMargin;
    share_card::Options wide;
    wide.margin = share_card::Limits::kMaxMargin;
    share_card::Options overMax;
    overMax.margin = share_card::Limits::kMaxMargin + 200;

    const auto rNarrow = share_card::render(sample, narrow, share_card::Quality::Preview);
    const auto rWide = share_card::render(sample, wide, share_card::Quality::Preview);
    const auto rOver = share_card::render(sample, overMax, share_card::Quality::Preview);
    QVERIFY(rNarrow.isOk() && rWide.isOk() && rOver.isOk());
    QVERIFY(rWide.image.width() > rNarrow.image.width());
    QVERIFY(rWide.image.height() > rNarrow.image.height());
    QCOMPARE(rOver.image.size(), rWide.image.size());

    share_card::Options withDefaultSig;
    withDefaultSig.showSignature = true;
    share_card::Options withCustomSig;
    withCustomSig.showSignature = true;
    withCustomSig.signature = QString::fromUtf8("摘自读书笔记");

    const auto rNoSig = share_card::render(sample, share_card::Options{}, share_card::Quality::Preview);
    const auto rDefaultSig = share_card::render(sample, withDefaultSig, share_card::Quality::Preview);
    const auto rCustomSig = share_card::render(sample, withCustomSig, share_card::Quality::Preview);
    QVERIFY(rNoSig.isOk() && rDefaultSig.isOk() && rCustomSig.isOk());
    QCOMPARE(rDefaultSig.image, rNoSig.image);
    QVERIFY(rCustomSig.image.height() > rNoSig.image.height());
    QVERIFY(rCustomSig.image != rDefaultSig.image);
  }
  void shareCardEnforcesLimitsAndLongTextNotice() {
    const auto blank = share_card::render(QStringLiteral("   \n\t  "), {}, share_card::Quality::Preview);
    QVERIFY(!blank.isOk());
    // Must be an immediate no-op without blocking.
    share_card::show(nullptr, QStringLiteral("   \n"));

    const QString shortText = QString::fromUtf8("简短摘录。");
    share_card::Dialog shortDialog(shortText);
    QVERIFY(shortDialog.lastPreview().isOk());
    QVERIFY(!shortDialog.isNoticeVisible());

    // Long text above soft advisory threshold but below hard truncation limit.
    const QString mediumLong =
        QString::fromUtf8("文").repeated(share_card::Limits::kSoftLongTextChars + 60);
    const auto mediumPrepared = share_card::prepareText(mediumLong);
    QVERIFY(mediumPrepared.longText);
    QVERIFY(!mediumPrepared.truncated);
    share_card::Dialog mediumDialog(mediumLong);
    QVERIFY(mediumDialog.lastPreview().isOk());
    QVERIFY(mediumDialog.isNoticeVisible());
    QVERIFY(!mediumDialog.noticeText().isEmpty());

    // Oversized text exceeding both line and char hard limits.
    QStringList hugeLines;
    for (int i = 0; i < share_card::Limits::kMaxLines + 80; ++i) {
      hugeLines.append(QStringLiteral("Line %1: ").arg(i) + QString(60, QLatin1Char('A')));
    }
    const QString hugeText = hugeLines.join(QLatin1Char('\n'));
    const auto hugePrepared = share_card::prepareText(hugeText);
    QVERIFY(hugePrepared.longText);
    QVERIFY(hugePrepared.truncated);
    QVERIFY(hugePrepared.text.size() <= share_card::Limits::kMaxTextChars + 1);

    const auto hugeHd = share_card::render(hugeText, {}, share_card::Quality::HighRes);
    QVERIFY2(hugeHd.isOk(), qPrintable(hugeHd.error));
    QVERIFY(hugeHd.image.width() <= share_card::Limits::kMaxPixelWidth);
    QVERIFY(hugeHd.image.height() <= share_card::Limits::kMaxPixelHeight);
    const qint64 bytes =
        static_cast<qint64>(hugeHd.image.width()) * static_cast<qint64>(hugeHd.image.height()) * 4LL;
    QVERIFY(bytes <= share_card::Limits::kMaxImageBytes);

    share_card::Dialog hugeDialog(hugeText);
    QVERIFY(hugeDialog.isNoticeVisible());
    QVERIFY(hugeDialog.noticeText().contains(QString::fromUtf8("截取")));
  }
  void shareCardSafePngSaveAndClipboardCopy() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    // Path validation rejects empty, non-.png, directory, and missing parent paths.
    QVERIFY(!share_card::validateSavePath(QString()).isEmpty());
    QVERIFY(!share_card::validateSavePath(tempDir.path()).isEmpty());
    QVERIFY(!share_card::validateSavePath(tempDir.filePath(QStringLiteral("note.md"))).isEmpty());
    QVERIFY(!share_card::validateSavePath(tempDir.filePath(QStringLiteral("missing/card.png"))).isEmpty());

    const QString existingMd = tempDir.filePath(QStringLiteral("keep.md"));
    {
      QFile f(existingMd);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("original markdown");
    }

    share_card::Dialog dialog(QString::fromUtf8("高清导出与剪贴板复制验证"));
    dialog.setTemplate(share_card::Template::CodeShare);
    dialog.setMargin(56);
    dialog.setShowSignature(true);
    dialog.setSignature(QStringLiteral("Vellora Test"));
    QVERIFY(dialog.lastPreview().isOk());

    // Refused non-.png save must not touch existing file.
    const auto refused = dialog.saveHighResPngTo(existingMd);
    QVERIFY(!refused.ok);
    {
      QFile f(existingMd);
      QVERIFY(f.open(QIODevice::ReadOnly));
      QCOMPARE(f.readAll(), QByteArray("original markdown"));
    }

    // Valid atomic PNG save writes a readable high-res image.
    const QString pngPath = tempDir.filePath(QStringLiteral("card.png"));
    const auto saved = dialog.saveHighResPngTo(pngPath);
    QVERIFY2(saved.ok, qPrintable(saved.error));
    QImage reloaded(pngPath);
    QVERIFY(!reloaded.isNull());
    const QSizeF previewLogical = dialog.lastPreview().image.deviceIndependentSize();
    QVERIFY(qAbs(previewLogical.width() - dialog.lastPreview().logicalSize.width()) <= 1.0);
    QVERIFY(qAbs(previewLogical.height() - dialog.lastPreview().logicalSize.height()) <= 1.0);
    QCOMPARE(reloaded.devicePixelRatio(), 1.0);
    QVERIFY(reloaded.width() > dialog.lastPreview().logicalSize.width());
    QVERIFY(reloaded.height() > dialog.lastPreview().logicalSize.height());
    QVERIFY(dialog.statusText().contains(QStringLiteral("PNG")));

    // Clipboard copy writes high-res image payload.
    QVERIFY(dialog.copyHighResImage());
    QVERIFY(dialog.statusText().contains(QString::fromUtf8("已复制")));
    if (QClipboard* clipboard = QGuiApplication::clipboard()) {
      const QImage clipImg = clipboard->image();
      QVERIFY(!clipImg.isNull());
      QCOMPARE(clipImg.size(), reloaded.size());
      if (const QMimeData* mime = clipboard->mimeData()) {
        QVERIFY(!mime->data(QStringLiteral("image/png")).isEmpty());
      }
    }
  }
  void shareCardContextMenuAppearsOnlyWithSelection() {
    DocumentView view;
    load(view, QString::fromUtf8("第一段内容。\n\n第二段内容。\n"));

    auto collectMenuActions = [&view]() {
      QStringList labels;
      QTimer::singleShot(0, &view, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) menu = view.findChild<QMenu*>(QStringLiteral("documentMenu"));
        if (!menu) return;
        for (QAction* action : menu->actions()) {
          if (!action->isSeparator()) labels << action->text();
        }
        menu->close();
      });
      const QPoint pos(24, 24);
      QContextMenuEvent event(QContextMenuEvent::Keyboard, pos, view.viewport()->mapToGlobal(pos));
      QApplication::sendEvent(view.viewport(), &event);
      return labels;
    };

    const QString shareLabel = ui::tr("生成分享卡片");
    // No selection: no share card entry and no dialog constructed.
    const QStringList noSelectionActions = collectMenuActions();
    QVERIFY(!noSelectionActions.contains(shareLabel));
    QVERIFY(view.findChild<QDialog*>(QStringLiteral("shareCardDialog")) == nullptr);

    // Non-empty selection: entry appears and selectedShareCardText returns text.
    QVERIFY(view.revealText(QString::fromUtf8("第一段内容")));
    QCOMPARE(view.selectedShareCardText(), QString::fromUtf8("第一段内容"));
    const QStringList selectionActions = collectMenuActions();
    QVERIFY2(selectionActions.contains(shareLabel), qPrintable(selectionActions.join(QStringLiteral(", "))));
    // Menu closed without clicking: still zero share-card dialog instances.
    QVERIFY(view.findChild<QDialog*>(QStringLiteral("shareCardDialog")) == nullptr);
  }
  void shareCardPreviewPreservesLogicalSizeAtHiDpi() {
    const QString sample = QString::fromUtf8("高分屏逻辑尺寸回归验证\n第二行测试内容");
    share_card::Options opt;
    opt.tmpl = share_card::Template::WarmPaper;
    opt.margin = 40;
    opt.showSignature = true;
    opt.signature = QStringLiteral("Vellora");

    const auto preview1x = share_card::render(sample, opt, share_card::Quality::Preview, 1.0);
    const auto preview2x = share_card::render(sample, opt, share_card::Quality::Preview, 2.0);
    const auto highRes = share_card::render(sample, opt, share_card::Quality::HighRes, 2.0);
    QVERIFY2(preview1x.isOk(), qPrintable(preview1x.error));
    QVERIFY2(preview2x.isOk(), qPrintable(preview2x.error));
    QVERIFY2(highRes.isOk(), qPrintable(highRes.error));

    // 2x DPR preview renders 2x physical pixels while preserving the exact logical size.
    QCOMPARE(preview2x.logicalSize, preview1x.logicalSize);
    QCOMPARE(preview1x.appliedScale, 1.0);
    QCOMPARE(preview2x.appliedScale, 2.0);
    QCOMPARE(preview1x.image.devicePixelRatio(), 1.0);
    QCOMPARE(preview2x.image.devicePixelRatio(), 2.0);
    QCOMPARE(preview2x.image.width(), preview1x.image.width() * 2);
    QCOMPARE(preview2x.image.height(), preview1x.image.height() * 2);
    QCOMPARE(preview1x.image.deviceIndependentSize().toSize(), preview1x.logicalSize);
    QCOMPARE(preview2x.image.deviceIndependentSize().toSize(), preview2x.logicalSize);

    // HighRes export keeps DPR=1.0 so saved PNGs preserve full physical dimensions.
    QCOMPARE(highRes.logicalSize, preview1x.logicalSize);
    QCOMPARE(highRes.image.devicePixelRatio(), 1.0);
    QCOMPARE(highRes.image.size(), preview2x.image.size());

    // Dialog preview canvas sizes itself from device-independent logical dimensions, not physical pixels.
    share_card::Dialog dialog(sample);
    dialog.setTemplate(opt.tmpl);
    dialog.setMargin(opt.margin);
    dialog.setShowSignature(opt.showSignature);
    dialog.setSignature(opt.signature);
    QVERIFY(dialog.lastPreview().isOk());
    const QSizeF dlgLogical = dialog.lastPreview().image.deviceIndependentSize();
    QVERIFY(qAbs(dlgLogical.width() - dialog.lastPreview().logicalSize.width()) <= 1.0);
    QVERIFY(qAbs(dlgLogical.height() - dialog.lastPreview().logicalSize.height()) <= 1.0);
    auto* canvas = dialog.findChild<QWidget*>(QStringLiteral("shareCardPreviewCanvas"));
    QVERIFY(canvas != nullptr);
    QVERIFY(canvas->height() <= qMax(240, dialog.lastPreview().logicalSize.height() + 42));
  }
};
QTEST_MAIN(CodeCopyRegressions)
#include "code_copy_regressions.moc"
