#include <QtWidgets>
#include <QtTest>
#include "chrome.h"
#include "display_animation_driver.h"
#include "shortcuts.h"
#include "test_helpers.h"

namespace {
// `widget`'s window (or `root`) drawn at `ratio` device pixels per logical
// pixel, the way the screen draws it at that scale: a child at an odd
// logical position starts half a device pixel into a pixel at 150 %.
QImage renderAt(QWidget* root, qreal ratio, QPoint offset = QPoint()) {
  QImage image((QSizeF(root->size() + QSize(offset.x(), offset.y())) * ratio).toSize(), QImage::Format_ARGB32_Premultiplied);
  image.setDevicePixelRatio(ratio);
  image.fill(Qt::white);
  root->render(&image, offset);
  return image;
}
double grey(const QImage& image, int x, int y) { return qGray(image.pixel(x, y)); }
// The radius, in device pixels, of the rounded fill whose top-left corner is
// at the top-left of `rect` (device pixels): its coverage over the corner's
// `n` x `n` pixels fitted against an exact round corner.
double cornerRadius(const QImage& image, const QRectF& rect, int n) {
  const int cy = int(rect.center().y()), cx = int(rect.center().x());
  const double bg = grey(image, int(rect.left()) - 3, cy), fill = grey(image, int(rect.left()) + 3, cy);
  if (qAbs(fill - bg) < 4) return -1;
  auto covered = [&](int x, int y) { return qBound(0.0, (grey(image, x, y) - bg) / (fill - bg), 1.0); };
  int left = int(rect.left()) - 3, top = int(rect.top()) - 3;
  while (left < cx && covered(left, cy) < 0.02) ++left;
  while (top < cy && covered(cx, top) < 0.02) ++top;
  double best = -1, bestError = 1e9;
  for (int tenth = 10; tenth <= 10 * 2 * n; ++tenth) {
    const double r = tenth / 10.0;
    double error = 0;
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        int inside = 0;
        for (int sy = 0; sy < 4; ++sy)
          for (int sx = 0; sx < 4; ++sx) {
            const double x = i + (sx + 0.5) / 4, y = j + (sy + 0.5) / 4;
            inside += !(x < r && y < r && (x - r) * (x - r) + (y - r) * (y - r) > r * r);
          }
        const double d = inside / 16.0 - covered(left + i, top + j);
        error += d * d;
      }
    if (error < bestError) { bestError = error; best = r; }
  }
  return best;
}
QRectF deviceRect(QWidget* widget, QWidget* root, qreal ratio, QPoint offset = QPoint()) {
  return QRectF(QPointF(widget->mapTo(root, QPoint(0, 0)) + offset) * ratio, QSizeF(widget->size()) * ratio);
}
// The device-pixel span (first, last+1) of what differs from `background`
// inside `rect`, along x.
QPair<int, int> inkColumns(const QImage& image, const QRect& rect, QRgb background) {
  int first = -1, last = -1;
  for (int x = rect.left(); x <= rect.right(); ++x)
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
      const QRgb p = image.pixel(x, y);
      if (qAbs(qRed(p) - qRed(background)) + qAbs(qGreen(p) - qGreen(background)) + qAbs(qBlue(p) - qBlue(background)) > 24) {
        if (first < 0) first = x;
        last = x;
        break;
      }
    }
  return {first, last + 1};
}
}  // namespace

class ChromeUiRegressions : public QObject {
  Q_OBJECT
  static ModalDialog* visibleDialog(QWidget& host) {
    for (auto* d : host.findChildren<ModalDialog*>()) if (d->isVisible()) return d;
    return nullptr;
  }
  static QTimer* startWatchdog(QWidget& host) {
    auto* watchdog = new QTimer(&host);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, &host, [&host] { if (auto* d = visibleDialog(host)) d->close(); });
    watchdog->start(2000);
    return watchdog;
  }
  static void clickInside(ModalDialog* dialog) {
    QTest::mouseClick(dialog, Qt::LeftButton, Qt::NoModifier, QPoint(20, dialog->height()/2));
    QTest::mouseClick(dialog->findChild<QLabel*>("title"), Qt::LeftButton);
    QTest::mouseClick(dialog->findChild<QLabel*>("message"), Qt::LeftButton);
    auto* scroll = dialog->findChild<QScrollArea*>("modalBodyScroll");
    QTest::mouseClick(scroll->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(2,2));
  }
 private slots:
  void cleanup() {
    display_animation_driver::uninstall();
    qApp->setProperty("velloraTestSurfaceMotion", QVariant());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
  void normalCardClicksStayOpenBackdropCancels() {
    QWidget host;host.resize(820,900);host.show();bool checked=false;bool remained=false;
    QTimer* watchdog=startWatchdog(host);
    QTimer::singleShot(30,&host,[&]{
      auto* d=visibleDialog(host);if(!d)return;QSignalSpy finished(d,&ModalDialog::finished);
      clickInside(d);remained=d->isVisible()&&finished.count()==0;checked=true;
      QTest::mouseClick(d->parentWidget(),Qt::LeftButton,Qt::NoModifier,QPoint(4,4));
    });
    QCOMPARE(ModalDialog::ask(&host,QStringLiteral("未保存更改"),QStringLiteral("当前文档有未保存更改。"),QStringLiteral("放弃更改"),QStringLiteral("继续编辑")),1);
    QVERIFY(checked);QVERIFY(remained);QVERIFY(watchdog->isActive());
  }
  void conflictCardAndBackdropStayOpen() {
    QWidget host;host.resize(820,900);host.show();bool checked=false,remained=false;int calls=0;
    QTimer* watchdog=startWatchdog(host);
    QTimer::singleShot(30,&host,[&]{auto* d=visibleDialog(host);if(!d)return;QSignalSpy finished(d,&ModalDialog::finished);
      clickInside(d);QTest::mouseClick(d->parentWidget(),Qt::LeftButton,Qt::NoModifier,QPoint(4,4));
      remained=d->isVisible()&&finished.count()==0;checked=true;QTest::keyClick(d,Qt::Key_Escape);
    });
    ModalDialog::resolveConflict(&host,{{"message","Changed"},{"conflictToken","one"}},[&](bool,const QString&){++calls;return QJsonObject();},[]{return true;});
    QVERIFY(checked);QVERIFY(remained);QCOMPARE(calls,0);QVERIFY(watchdog->isActive());
  }
  void shortMessagesHaveIdenticalFinalSize() {
    QWidget host;host.resize(820,900);host.show();QSize expected;
    for(const QString& text : {QStringLiteral("当前文档有未保存更改。"),QStringLiteral("将替换当前文档中 1 处内容。"),QStringLiteral("将替换当前文档中 12345 处内容。")}) {
      ModalDialog dialog(&host,QStringLiteral("全部替换"),text,QStringLiteral("全部替换"),QStringLiteral("取消"));dialog.show();dialog.fitToParent();
      if(expected.isEmpty())expected=dialog.size();QCOMPARE(dialog.size(),expected);QCOMPARE(dialog.width(),440);
      auto* label=dialog.findChild<QLabel*>("message");QVERIFY(label->height()>=label->heightForWidth(label->width()));
    }
  }
  void conflictChoiceShrinksToSingleLineConfirmation() {
    QWidget host;host.resize(820,900);host.show();
    ModalDialog reference(&host,QStringLiteral("文件已被外部修改"),QStringLiteral("确认用当前草稿覆盖检测到的外部版本？"),QStringLiteral("确认覆盖"),QStringLiteral("继续编辑"),true);
    reference.fitToParent();const QSize expected=reference.size();bool checked=false,shrunk=false,resized=false;
    QTimer* watchdog=startWatchdog(host);
    QTimer::singleShot(30,&host,[&]{auto* d=visibleDialog(host);if(!d)return;const int initial=d->height();
      if(auto* b=test_helpers::findButtonByText(d,QStringLiteral("覆盖外部版本")))b->click();
      shrunk=d->height()<initial&&d->size()==expected;
      // Force wrapping even when the runner has no CJK fallback font.
      host.resize(200,900);QCoreApplication::processEvents();const int narrow=d->height();
      host.resize(820,900);QCoreApplication::processEvents();resized=d->size()==expected&&d->height()<narrow;checked=true;d->close();
    });
    ModalDialog::resolveConflict(&host,{{"message",QStringLiteral("文件内容已被外部修改。\n继续前请选择处理方式。")},{"conflictToken","one"}},[](bool,const QString&){return QJsonObject();},[]{return true;});
    QVERIFY(checked);QVERIFY(shrunk);QVERIFY(resized);QVERIFY(watchdog->isActive());
  }
  void titleAndBodyRemeasureAfterShorteningAndWidening() {
    QWidget host;host.resize(320,900);host.show();
    ModalDialog d(&host,QStringLiteral("很长的标题用于检查窄窗口换行后重新测量高度"),QStringLiteral("较长的消息用于检查正文换行和滚动，之后必须恢复正常高度。").repeated(30),QStringLiteral("确认"),QStringLiteral("取消"));
    d.show();d.fitToParent();QCoreApplication::processEvents();const int narrow=d.height();
    host.resize(820,900);d.fitToParent();QCoreApplication::processEvents();
    d.findChild<QLabel*>("title")->setText(QStringLiteral("标题"));d.findChild<QLabel*>("message")->setText(QStringLiteral("一行正文。"));d.fitToParent();QCoreApplication::processEvents();
    ModalDialog fresh(&host,QStringLiteral("标题"),QStringLiteral("一行正文。"),QStringLiteral("确认"),QStringLiteral("取消"));fresh.fitToParent();
    QCOMPARE(d.size(),fresh.size());QVERIFY(d.height()<narrow);QCOMPARE(d.findChild<QScrollArea*>("modalBodyScroll")->verticalScrollBar()->maximum(),0);
    QCOMPARE(d.findChild<QLabel*>("title")->height(),fresh.findChild<QLabel*>("title")->height());
    QCOMPARE(d.findChild<QLabel*>("message")->height(),fresh.findChild<QLabel*>("message")->height());
  }
  void longTextIsScrollableWithoutClipping_data() {
    QTest::addColumn<QSize>("size");QTest::newRow("normal")<<QSize(820,900);QTest::newRow("small")<<QSize(320,280);
  }
  void longTextIsScrollableWithoutClipping() {
    QFETCH(QSize,size);QWidget host;host.resize(size);host.show();
    ModalDialog d(&host,QStringLiteral("文件已被外部修改"),QStringLiteral("读取失败，草稿已保留。长路径 C:/documents/some-long-backup-name.md。\n").repeated(40),QStringLiteral("确认覆盖"),QStringLiteral("继续编辑"));
    d.show();d.fitToParent();QCoreApplication::processEvents();
    QVERIFY(host.rect().contains(d.geometry()));auto* area=d.findChild<QScrollArea*>("modalBodyScroll");QVERIFY(area);
    QVERIFY(area->verticalScrollBar()->maximum()>0);auto* label=d.findChild<QLabel*>("message");
    QVERIFY(label->height()>=label->heightForWidth(label->width()));area->verticalScrollBar()->setValue(area->verticalScrollBar()->maximum());
    QVERIFY(area->verticalScrollBar()->value()>0);
    auto* bar=area->verticalScrollBar();QCOMPARE(bar->width(),10);QCOMPARE(bar->sizeHint().width(),10);
    QCOMPARE(area->frameShape(),QFrame::NoFrame);
    VELLORA_TEST_STEP(test_helpers::verifyScrollBarHasNoArrows(bar));
    QVERIFY(label->width()<=area->viewport()->width());
    for(auto* button:d.findChildren<QPushButton*>())QVERIFY(d.rect().contains(QRect(button->mapTo(&d,QPoint()),button->size())));
  }
  void longConflictFailureUsesSameScrollableBody() {
    QWidget host;host.resize(400,300);host.show();bool checked=false,scrolls=false;int stage=0;
    QTimer* watchdog=startWatchdog(host);
    QTimer poll;connect(&poll,&QTimer::timeout,&host,[&]{auto* d=visibleDialog(host);if(!d||d->property("conflictBusy").toBool())return;
      QPushButton* action=nullptr;for(auto* b:d->findChildren<QPushButton*>())if(b->property("primary").toBool())action=b;
      if(stage<2){++stage;action->click();return;}
      auto* error=d->findChild<QLabel*>("conflictError");if(error->isHidden())return;
      auto* area=d->findChild<QScrollArea*>("modalBodyScroll");scrolls=area->verticalScrollBar()->maximum()>0&&host.rect().contains(d->geometry())&&error->height()>=error->heightForWidth(error->width());checked=true;d->close();
    });poll.start(10);
    ModalDialog::resolveConflict(&host,{{"message","Changed"},{"conflictToken","one"}},[](bool,const QString&){return QJsonObject{{"ok",false},{"code","SAVE_FAILED"},{"message",QStringLiteral("保存失败，草稿和备份已保留。\n").repeated(80)}};},[]{return true;});
    QVERIFY(checked);QVERIFY(scrolls);QVERIFY(watchdog->isActive());
  }
  void longBodyScrollsFromButtonFocusWithoutChangingDecisions() {
    QWidget host;host.resize(400,300);host.show();host.activateWindow();
    ModalDialog d(&host,QStringLiteral("文件已被外部修改"),QStringLiteral("读取失败，草稿已保留。\n").repeated(80),QStringLiteral("确认覆盖"),QStringLiteral("继续编辑"));
    d.show();d.fitToParent();QCoreApplication::processEvents();
    auto* bar=d.findChild<QScrollArea*>("modalBodyScroll")->verticalScrollBar();QVERIFY(bar->maximum()>0);
    auto* cancel=d.findChildren<QPushButton*>().first();cancel->setFocus();QSignalSpy finished(&d,&ModalDialog::finished);
    QTest::keyClick(cancel,Qt::Key_PageDown);QVERIFY(bar->value()>0);QCOMPARE(finished.count(),0);
    QTest::keyClick(cancel,Qt::Key_Home);QCOMPARE(bar->value(),0);
    QTest::keyClick(cancel,Qt::Key_Down);QVERIFY(bar->value()>0);
    QTest::keyClick(cancel,Qt::Key_Up);QCOMPARE(bar->value(),0);
    QTest::keyClick(cancel,Qt::Key_End);QCOMPARE(bar->value(),bar->maximum());
    QTest::keyClick(cancel,Qt::Key_PageUp);QVERIFY(bar->value()<bar->maximum());
    QCOMPARE(QApplication::focusWidget(),cancel);QCOMPARE(finished.count(),0);
    QTest::keyClick(cancel,Qt::Key_Return);QCOMPARE(finished.count(),1);QVERIFY(!d.isVisible());
    d.show();cancel->setFocus();QTest::keyClick(cancel,Qt::Key_Escape);QCOMPARE(finished.count(),2);QVERIFY(!d.isVisible());
  }
  void springsStartWhereToldAndComeToRest() {
    using namespace motion;
    // Under-, critically and over-damped: each leaves from exactly the offset
    // and speed it was given and is exactly at rest once settled.
    for (const Spring& spring : {kSnap, kSettle, kGlide, kMorph, kPop, Spring{0.3, -0.4}}) {
      const Segment segment(spring, 1.0, 2.0, kFractionEpsilon);
      const auto [x0, v0] = segment.sample(0);
      QVERIFY(qAbs(x0 - 1.0) < 1e-9); QVERIFY(qAbs(v0 - 2.0) < 1e-9);
      QVERIFY(segment.end() > 0 && segment.end() < 2);
      const auto [xEnd, vEnd] = segment.sample(segment.end());
      QCOMPARE(xEnd, 0.0); QCOMPARE(vEnd, 0.0);
    }
    // A new target part way keeps the place and the speed it had.
    Lane lane(0.0);
    lane.retarget(0, 100, kReflow, kPixelEpsilon);
    const double x = lane.value(0.05), v = lane.velocity(0.05);
    QVERIFY(x > 0 && v > 0);
    lane.retarget(0.05, -50, kReflowExit, kPixelEpsilon);
    QVERIFY(qAbs(lane.value(0.05) - x) < 1e-9); QVERIFY(qAbs(lane.velocity(0.05) - v) < 1e-9);
    // What waits for a surface to be in place waits long enough for the
    // slowest surface spring, whatever the presets are tuned to (rows
    // reflowing inside a surface are not surfaces and are not waited for).
    for (const Spring& spring : {kSettle, kGlide, kMorph})
      QVERIFY2(Segment(spring, 1.0, 0.0, kFractionEpsilon).end() * 1000 <= kSurfaceMotionMs,
               qPrintable(QStringLiteral("settles in %1 ms").arg(Segment(spring, 1.0, 0.0, kFractionEpsilon).end() * 1000)));
    // Picked up part way: from the place and speed handed over.
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    qApp->setProperty("velloraTestSurfaceMotion", true);
    SpringAnimation animation(nullptr, kGlide);
    animation.animateFrom(0.4, 3.0, 1.0);
    QCOMPARE(animation.state(), QAbstractAnimation::Running);
    QVERIFY(qAbs(animation.value() - 0.4) < 1e-6); QVERIFY(qAbs(animation.velocity() - 3.0) < 1e-6);
    animation.stop();
    // Under reduced motion it is there at once, still emitting both signals
    // even when setValueNow() moved the lane away from the cached value.
    qApp->setProperty("velloraTestSurfaceMotion", false);
    QSignalSpy changed(&animation, &QVariantAnimation::valueChanged);
    QSignalSpy finished(&animation, &QVariantAnimation::finished);
    animation.animateTo(5.0);
    QCOMPARE(changed.count(), 1); QCOMPARE(changed.last().first().toDouble(), 5.0);
    QCOMPARE(finished.count(), 1); QCOMPARE(animation.value(), 5.0);
    animation.setValueNow(0.0);
    animation.animateTo(5.0);
    QCOMPARE(changed.count(), 2); QCOMPARE(changed.last().first().toDouble(), 5.0);
    QCOMPARE(finished.count(), 2); QCOMPARE(animation.value(), 5.0);
    animation.setValueNow(1.0);
    animation.jumpTo(5.0);
    QCOMPARE(changed.count(), 3); QCOMPARE(changed.last().first().toDouble(), 5.0);
    QCOMPARE(finished.count(), 3); QCOMPARE(animation.value(), 5.0);
    QWidget host; host.resize(300, 80); SegmentedControl modes(&host); host.show(); QTest::qWait(20);
    modes.setCurrent(1, true);
    QCOMPARE(modes.slider(), 1.0);
    modes.setCurrent(0, false);
    QCOMPARE(modes.slider(), 0.0);
    modes.setCurrent(1, true);
    QCOMPARE(modes.slider(), 1.0);
  }
  void springAnimationNeverEmitsTargetBeforeStartAndPreservesReversal() {
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    qApp->setProperty("velloraTestSurfaceMotion", true);
    motion::SpringAnimation animation(nullptr, motion::kGlide, motion::kPixelEpsilon);
    QVector<double> seen;
    connect(&animation, &QVariantAnimation::valueChanged, this,
            [&seen](const QVariant& value) { seen.append(value.toDouble()); });

    animation.setValueNow(0.0);
    animation.animateTo(1000.0);
    QCOMPARE(animation.state(), QAbstractAnimation::Running);
    for (double value : seen) QVERIFY2(value < 1000.0, qPrintable(QString::number(value)));
    animation.setCurrentTime(50);
    const double mid = animation.value();
    const double forwardSpeed = animation.velocity();
    QVERIFY(mid > 0.0 && mid < 1000.0 && forwardSpeed > 0.0);

    // Turning round mid-flight keeps position and velocity without flashing the target.
    seen.clear();
    animation.animateTo(100.0);
    QCOMPARE(animation.state(), QAbstractAnimation::Running);
    QVERIFY(qAbs(animation.value() - mid) < 1e-6);
    QVERIFY(qAbs(animation.velocity() - forwardSpeed) < 1e-6);
    QVERIFY(qAbs(animation.startValue().toDouble() - mid) < 1e-6);
    QCOMPARE(animation.target(), 100.0);
    for (double value : seen) QVERIFY2(value > 100.0, qPrintable(QString::number(value)));

    // After finishing (leaving a stale end currentTime), restarting never flashes target first.
    QTRY_COMPARE_WITH_TIMEOUT(animation.state(), QAbstractAnimation::Stopped, 1500);
    QCOMPARE(animation.value(), 100.0);
    animation.setValueNow(0.0);
    seen.clear();
    animation.animateTo(2000.0);
    QCOMPARE(animation.currentTime(), 0);
    for (double value : seen) QVERIFY2(value < 2000.0, qPrintable(QString::number(value)));

    // Stopping mid-flight and restarting starts cleanly from t=0 at the new origin.
    animation.setCurrentTime(40);
    animation.stop();
    animation.setValueNow(50.0);
    seen.clear();
    animation.animateTo(800.0);
    QCOMPARE(animation.currentTime(), 0);
    QVERIFY(qAbs(animation.value() - 50.0) < 1e-6);
    for (double value : seen) QVERIFY2(value < 800.0 && value >= 50.0, qPrintable(QString::number(value)));
    animation.stop();
  }
  void displayAnimationDriverUninstallsCleanlyWhileAnimating() {
    static QStringList* captured = nullptr;
    QStringList warnings;
    captured = &warnings;
    QtMessageHandler previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&, const QString& message) {
      if (captured && (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg)) captured->append(message);
    });
    const auto restore = qScopeGuard([&] {
      display_animation_driver::uninstall();
      qInstallMessageHandler(previous);
      captured = nullptr;
      qApp->setProperty("velloraTestSurfaceMotion", QVariant());
    });
    qApp->setProperty("velloraTestSurfaceMotion", true);
    QWidget host;
    host.resize(300, 120);
    host.show();
    display_animation_driver::install();
    motion::SpringAnimation animation(&host, motion::kGlide, motion::kPixelEpsilon);
    animation.animate(0.0, 100.0);
    QCOMPARE(animation.state(), QAbstractAnimation::Running);
    QTest::qWait(40);
    // Uninstall while animating, verify idempotence, and ensure the stock driver finishes cleanly.
    display_animation_driver::uninstall();
    display_animation_driver::uninstall();
    QTRY_COMPARE_WITH_TIMEOUT(animation.state(), QAbstractAnimation::Stopped, 1500);
    QCOMPARE(animation.value(), 100.0);
    // Reinstall, animate, and uninstall again to verify timer/thread lifecycle reuse.
    display_animation_driver::install();
    animation.animate(100.0, 0.0);
    QCOMPARE(animation.state(), QAbstractAnimation::Running);
    QTest::qWait(30);
    display_animation_driver::uninstall();
    QTRY_COMPARE_WITH_TIMEOUT(animation.state(), QAbstractAnimation::Stopped, 1500);
    QCOMPARE(animation.value(), 0.0);
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
  }
  void segmentThumbKeepsSlidingThroughAResize() {
    qApp->setProperty("velloraTestSurfaceMotion", true);
    QWidget host; host.resize(300, 80); SegmentedControl modes(&host); host.show(); QTest::qWait(20);
    auto* thumb = modes.findChild<QVariantAnimation*>("segmentThumbMotion"); QVERIFY(thumb);
    modes.setCurrent(1);
    QCOMPARE(thumb->state(), QAbstractAnimation::Running);
    modes.resize(modes.width() + 10, modes.height());
    QCOMPARE(thumb->state(), QAbstractAnimation::Running);
    QVERIFY(modes.slider() < 1.0);
    QTRY_COMPARE_WITH_TIMEOUT(thumb->state(), QAbstractAnimation::Stopped, 1000);
    QCOMPARE(modes.slider(), 1.0);
  }
  void replacementHeightAnimatesAndReverses() {
    qApp->setProperty("velloraTestSurfaceMotion",true);QWidget host;host.resize(820,600);host.show();SearchPanel panel(&host);panel.openWith(false,"a");
    QTRY_COMPARE_WITH_TIMEOUT(panel.findChild<QVariantAnimation*>("searchNavigationAnimation")->state(),QAbstractAnimation::Stopped,1000);
    auto* row=panel.findChild<QWidget*>("replacementRow");auto* animation=panel.findChild<QVariantAnimation*>("searchReplacementAnimation");QVERIFY(row);QVERIFY(animation);auto* spring=dynamic_cast<motion::SpringAnimation*>(animation);QVERIFY(spring);
    const int collapsed=panel.height();panel.setReplaceVisible(true);QCOMPARE(animation->state(),QAbstractAnimation::Running);
    animation->setCurrentTime(40);const int middle=row->height();QVERIFY(middle>0&&middle<40);QVERIFY(panel.height()>collapsed&&panel.height()<collapsed+40);
    // Turned round part way, it carries on from the height and speed it had:
    // still opening for a moment, then closing, never jumping.
    const double opening=spring->velocity();QVERIFY(opening>0);
    panel.setReplaceVisible(false);QCOMPARE(qRound(animation->startValue().toDouble()),middle);QCOMPARE(spring->target(),0.0);
    QVERIFY(qAbs(spring->velocity()-opening)<1e-6);animation->setCurrentTime(25);QVERIFY(qAbs(row->height()-middle)<=8);
    panel.setReplaceVisible(true);QTRY_COMPARE_WITH_TIMEOUT(animation->state(),QAbstractAnimation::Stopped,1000);QCOMPARE(row->height(),40);QVERIFY(row->isVisible());
    panel.setReplaceVisible(false);QTRY_COMPARE_WITH_TIMEOUT(animation->state(),QAbstractAnimation::Stopped,1000);QVERIFY(row->isHidden());QCOMPARE(panel.height(),collapsed);
    QVERIFY(!row->graphicsEffect());
  }
  void replacementCloseReopenAndIme() {
    qApp->setProperty("velloraTestSurfaceMotion",true);QWidget host;host.resize(820,600);host.show();SearchPanel panel(&host);panel.openWith(false,"a");
    auto* animation=panel.findChild<QVariantAnimation*>("searchReplacementAnimation");auto* row=panel.findChild<QWidget*>("replacementRow");
    panel.setReplaceVisible(true);animation->setCurrentTime(40);panel.closePanel();QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
    panel.openWith(true);QCOMPARE(row->height(),40);QVERIFY(row->isVisible());auto* input=row->findChild<QLineEdit*>();input->setFocus();
    QInputMethodEvent composing(QStringLiteral("拼"),{});QCoreApplication::sendEvent(input,&composing);panel.setReplaceVisible(false);QVERIFY(panel.isReplaceMode());QVERIFY(row->isVisible());
    QInputMethodEvent commit;commit.setCommitString(QStringLiteral("拼"));QCoreApplication::sendEvent(input,&commit);QCOMPARE(input->text(),QStringLiteral("拼"));
    panel.setReplaceVisible(false);panel.closePanel();panel.openWith(false);QVERIFY(row->isHidden());QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
  }
  void replacementDisabledMotionIsImmediate() {
    qApp->setProperty("velloraTestSurfaceMotion",false);QWidget host;host.show();SearchPanel panel(&host);panel.openWith(false);
    auto* row=panel.findChild<QWidget*>("replacementRow");auto* animation=panel.findChild<QVariantAnimation*>("searchReplacementAnimation");
    panel.setReplaceVisible(true);QCOMPARE(row->height(),40);QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
    panel.setReplaceVisible(false);QVERIFY(row->isHidden());QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
  }
  void dialogButtonsKeepTheirRadiusAtFractionalScales() {
    // 8 logical px at every scale, wherever the card puts its buttons: an odd
    // logical position used to shave the corners to 6.7 at 150 %.
    qApp->setProperty("velloraTestSurfaceMotion",false);
    QWidget host;host.resize(821,600);host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    ModalDialog dialog(&host,QStringLiteral("文件已被外部修改"),QStringLiteral("文件已被其他程序修改。"),QStringLiteral("覆盖外部版本"),QStringLiteral("继续编辑"));
    dialog.show();dialog.fitToParent();
    for(const QPoint at:{QPoint(190,100),QPoint(191,101)}){
      dialog.move(at);QCoreApplication::processEvents();
      for(qreal ratio:{1.0,1.25,1.5,2.0}){
        const QImage image=renderAt(&host,ratio);
        for(auto* button:dialog.findChildren<QPushButton*>()){
          const double r=cornerRadius(image,deviceRect(button,&host,ratio),int(std::ceil(10*ratio)));
          QVERIFY2(qAbs(r-8*ratio)<=0.6,qPrintable(QStringLiteral("%1 at %2,%3 x%4: radius %5 device px, want %6")
                   .arg(button->text()).arg(at.x()).arg(at.y()).arg(ratio).arg(r).arg(8*ratio)));
        }
      }
    }
  }
  void replaceRuleIsOneDevicePixelAtAnyScale() {
    // Rendered through the host: the panel draws itself through its surface
    // effect, which a render of the panel alone leaves out (only its shadow).
    qApp->setProperty("velloraTestSurfaceMotion",false);
    QWidget host;host.resize(820,600);host.show();SearchPanel panel(&host);panel.openWith(true,"a");panel.setFeedback(QStringLiteral("已替换 2 处"));
    QCoreApplication::processEvents();
    auto* rule=panel.findChild<QWidget*>("replaceActionRule");QVERIFY(rule&&rule->isVisible());
    // Through the window (and the panel's surface effect), at each whole
    // logical offset phase: one column, never two soft ones.
    for(int shift:{0,1,2,3})for(qreal ratio:{1.0,1.25,1.5,1.75,2.0}){
      const QImage image=renderAt(&host,ratio,QPoint(shift,0));
      const QRectF r=deviceRect(rule,&host,ratio,QPoint(shift,0));
      const int y=int(r.center().y());const QRgb background=image.pixel(int(std::floor(r.left()))-4,y);
      int columns=0;
      for(int x=int(std::floor(r.left()))-3;x<=int(std::ceil(r.right()))+3;++x)if(image.pixel(x,y)!=background)++columns;
      QVERIFY2(columns==1,qPrintable(QStringLiteral("x%1 shift %2: rule %3 device px wide").arg(ratio).arg(shift).arg(columns)));
    }
    // The rule itself wherever its left edge falls in a device pixel (at
    // 150 % a whole logical x puts it on a boundary or half way in; "3
    // replaced" put it on a boundary on Windows and nothing showed): the one
    // column it fills lies wholly inside the device pixels it covers, the
    // only ones a window's clip is sure to keep, in the full border colour.
    for(qreal phase:{0.0,0.25,0.5,0.75})for(qreal ratio:{1.0,1.25,1.5,1.75,2.0}){
      const QSize size=(QSizeF(rule->size()+QSize(4,0))*ratio).toSize()+QSize(2,2);
      QImage image(size,QImage::Format_ARGB32_Premultiplied);image.fill(Qt::white);
      const qreal left=2*ratio+phase;
      {QPainter painter(&image);painter.translate(left,0);painter.scale(ratio,ratio);rule->render(&painter,QPoint(),QRegion(),QWidget::RenderFlags());}
      const qreal right=left+rule->width()*ratio;
      const QString where=QStringLiteral("x%1, left edge at device %2..%3").arg(ratio).arg(left).arg(right);
      const int y=int(rule->height()*ratio/2);
      QList<int> ink;
      for(int x=0;x<image.width();++x)if(image.pixel(x,y)!=qRgb(255,255,255))ink<<x;
      QVERIFY2(ink.size()==1,qPrintable(where+QStringLiteral(": %1 columns inked").arg(ink.size())));
      QVERIFY2(ink.first()>=std::ceil(left-0.01)&&ink.first()+1<=std::floor(right+0.01),qPrintable(where+QStringLiteral(": filled column %1 is not wholly inside").arg(ink.first())));
      QImage full(1,1,QImage::Format_ARGB32_Premultiplied);full.fill(Qt::white);QPainter(&full).fillRect(0,0,1,1,theme::border());
      QCOMPARE(image.pixel(ink.first(),y),full.pixel(0,0));
    }
  }
  void magnifierSitsOverTheDownArrow() {
    qApp->setProperty("velloraTestSurfaceMotion",false);
    QWidget host;host.resize(820,600);host.show();SearchPanel panel(&host);panel.openWith(false,"a");panel.setCounter(1,3);QCoreApplication::processEvents();
    auto* icon=panel.findChild<QLabel*>("searchIcon");
    auto* down=test_helpers::findByAccessibleName<QToolButton>(&panel,QStringLiteral("下一个匹配项"));
    QVERIFY(icon&&down&&down->isVisible());
    for(qreal ratio:{1.0,1.5}){
      const QImage image=renderAt(&host,ratio);
      const QRgb background=image.pixel(int(deviceRect(icon,&host,ratio).left())+1,int(deviceRect(icon,&host,ratio).top())+1);
      const auto lens=inkColumns(image,deviceRect(icon,&host,ratio).toAlignedRect(),background);
      const auto arrow=inkColumns(image,deviceRect(down,&host,ratio).toAlignedRect(),background);
      QVERIFY(lens.first>=0&&arrow.first>=0);
      const double lensCentre=(lens.first+lens.second)/2.0/ratio,arrowCentre=(arrow.first+arrow.second)/2.0/ratio;
      QVERIFY2(qAbs(lensCentre-arrowCentre)<=0.5,qPrintable(QStringLiteral("x%1: magnifier ink centre %2, arrow %3 (logical)").arg(ratio).arg(lensCentre).arg(arrowCentre)));
    }
  }
  void paragraphEndKeepsItsLastPhrase() {
    // "……重新加载或确 / 认覆盖。": the last line keeps the phrase it ends on.
    QWidget host;host.resize(820,600);
    const QString message=QStringLiteral("文件已被其他程序修改，请选择保留草稿、重新加载或确认覆盖。");
    ModalDialog dialog(&host,QStringLiteral("文件已被外部修改"),message,QStringLiteral("覆盖外部版本"),QStringLiteral("继续编辑"));
    dialog.show();dialog.fitToParent();
    auto* label=dialog.findChild<QLabel*>("message");QVERIFY(label);label->ensurePolished();
    QCOMPARE(QString(label->text()).remove(QChar(0x2060)),message);
    for(int width=120;width<=420;++width){
      QTextLayout layout(label->text(),label->font());QTextOption option;option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout.setTextOption(option);
      layout.beginLayout();QTextLine last;for(QTextLine line=layout.createLine();line.isValid();line=layout.createLine()){line.setLineWidth(width);last=line;}layout.endLayout();
      const QString tail=label->text().mid(last.textStart()).remove(QChar(0x2060));
      QVERIFY2(tail.endsWith(QStringLiteral("确认覆盖。")),qPrintable(QStringLiteral("width %1: last line \"%2\"").arg(width).arg(tail)));
    }
  }
  void qtTextFieldMenuMatchesTheAppMenus() {
    // Qt's own menu (a text field's) is as wide as the app's and reads the
    // same: no icon column, no "(&U)" marker, "撤销" not "撤消".
    QMenu app;styleMenu(&app);
    const QList<QPair<QString,QKeySequence::StandardKey>> items{{QStringLiteral("撤销"),QKeySequence::Undo},{QStringLiteral("重做"),QKeySequence::Redo},
      {QStringLiteral("剪切"),QKeySequence::Cut},{QStringLiteral("复制"),QKeySequence::Copy},{QStringLiteral("粘贴"),QKeySequence::Paste},{QStringLiteral("全选"),QKeySequence::SelectAll}};
    for(const auto& [label,key]:items){app.addAction(label)->setShortcut(QKeySequence(key));}
    QPixmap dot(16,16);dot.fill(Qt::red);
    const QStringList mnemonics{QStringLiteral("U"),QStringLiteral("R"),QStringLiteral("T"),QStringLiteral("C"),QStringLiteral("P"),QStringLiteral("A")};
    auto addQtItems=[&](QMenu& menu){int i=0;for(const auto& [label,key]:items){
      QString text=QString(label).replace(QStringLiteral("撤销"),QStringLiteral("撤消"))+QStringLiteral("(&%1)\t").arg(mnemonics.at(i++))+QKeySequence(key).toString(QKeySequence::NativeText);
      menu.addAction(QIcon(dot),text);}};
    QMenu before;addQtItems(before);styleMenu(&before);   // Qt fills its menu, then AppStyle::polish styles it
    QMenu after;styleMenu(&after);addQtItems(after);      // items added to a menu already styled
    for(QMenu* menu:{&before,&after}){
      for(QAction* action:menu->actions()){
        QVERIFY2(!action->text().contains(QStringLiteral("(&"))&&!action->text().contains(QStringLiteral("撤消")),qPrintable(action->text()));
        QVERIFY(action->icon().isNull());
      }
      QCOMPARE(menu->actions().first()->text().section(u'\t',0,0),QStringLiteral("撤销"));
      QCOMPARE(menu->sizeHint().width(),app.sizeHint().width());
    }
    // Qt's real one, in Chinese where this Qt ships its catalogue.
    QTranslator qt;
    if(qt.load(QStringLiteral("qtbase_zh_CN"),QLibraryInfo::path(QLibraryInfo::TranslationsPath))){
      QCoreApplication::installTranslator(&qt);
      QLineEdit field;field.setText(QStringLiteral("abc"));std::unique_ptr<QMenu> menu(field.createStandardContextMenu());styleMenu(menu.get());
      for(QAction* action:menu->actions()){QVERIFY2(!action->text().contains(QStringLiteral("(&"))&&!action->text().contains(QStringLiteral("撤消")),qPrintable(action->text()));QVERIFY(action->icon().isNull());}
      QCOMPARE(menu->actions().first()->text().section(u'\t',0,0),QStringLiteral("撤销"));
      QCoreApplication::removeTranslator(&qt);
    }
  }
  void dialogEntranceDrawsTheWholeCard() {
    // Mid-entrance (scaled to 96 %..100 %) the card is whole: rounded at all
    // four corners, never cut off straight on its right or bottom.
    qApp->setProperty("velloraTestSurfaceMotion",true);
    QWidget host;host.resize(820,600);{QPalette green=host.palette();green.setColor(QPalette::Window,QColor(0,255,0));host.setPalette(green);host.setAutoFillBackground(true);}host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    bool checked=false;
    QTimer::singleShot(0,&host,[&]{
      auto* d=visibleDialog(host);if(!d)return;
      auto* entrance=d->graphicsEffect()->findChild<QVariantAnimation*>("surfaceEnterAnimation");if(!entrance)return;
      entrance->pause();entrance->setCurrentTime(60);QCoreApplication::processEvents();
      const QImage image=host.grab().toImage();const qreal ratio=image.devicePixelRatio();
      const QRect card(d->mapTo(&host,QPoint(0,0))*ratio,d->size()*ratio);
      // The card's own fill: brighter than the dimmed green round it.
      auto isCard=[&](int x,int y){return image.pixelColor(x,y).red()>60;};
      const int midY=card.center().y(),midX=card.center().x();
      int right=card.right()+12;while(right>midX&&!isCard(right,midY))--right;
      int bottom=card.bottom()+12;while(bottom>midY&&!isCard(midX,bottom))--bottom;
      int left=card.left()-12;while(left<midX&&!isCard(left,midY))++left;
      int top=card.top()-12;while(top<midY&&!isCard(midX,top))++top;
      for(const QPoint corner:{QPoint(left+1,top+1),QPoint(right-1,top+1),QPoint(left+1,bottom-1),QPoint(right-1,bottom-1)})
        QVERIFY2(!isCard(corner.x(),corner.y()),qPrintable(QStringLiteral("corner %1,%2 of %3..%4 x %5..%6 is square").arg(corner.x()).arg(corner.y()).arg(left).arg(right).arg(top).arg(bottom)));
      QVERIFY2(right-left<card.width()-2,qPrintable(QStringLiteral("card %1 wide mid-entrance, %2 at rest").arg(right-left).arg(card.width())));
      checked=true;entrance->resume();d->close();
    });
    ModalDialog::ask(&host,QStringLiteral("删除文件"),QStringLiteral("要把“a.md”移到回收站吗？"),QStringLiteral("删除"),QStringLiteral("取消"),true);
    QVERIFY(checked);
  }
  void dimmingCarriesOverFromAConflictToTheNextDialog() {
    // Keep editing in the conflict dialog, then "changed elsewhere" right
    // away: the backdrop stays dim between the two instead of clearing.
    qApp->setProperty("velloraTestSurfaceMotion",true);
    QWidget host;host.resize(820,600);{QPalette green=host.palette();green.setColor(QPalette::Window,QColor(0,255,0));host.setPalette(green);host.setAutoFillBackground(true);}host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    QTimer::singleShot(250,&host,[&]{if(auto* d=visibleDialog(host))QTest::keyClick(d,Qt::Key_Escape);});
    ModalDialog::resolveConflict(&host,{{"message","Changed"},{"conflictToken","one"}},[](bool,const QString&){return QJsonObject();},[]{return true;});
    QVERIFY(!visibleDialog(host));
    QColor first;bool checked=false;
    QTimer::singleShot(0,&host,[&]{first=host.grab().toImage().pixelColor(4,4);checked=true;if(auto* d=visibleDialog(host))d->close();});
    ModalDialog::ask(&host,QStringLiteral("文件已在别处修改"),QStringLiteral("“a.md”已被其他程序修改。要重新加载吗？"),QStringLiteral("重新加载"),QStringLiteral("保留当前内容"));
    QVERIFY(checked);
    QVERIFY2(first.green()<200,qPrintable(QStringLiteral("backdrop %1 on the next dialog's first frame").arg(first.name())));
  }
  void dimmingHoldsForAFollowUpThatComesLater() {
    // The real flow: keep editing in the conflict dialog, and the watcher's
    // "changed elsewhere" comes 300-500 ms later. Held, the backdrop stays
    // dim the whole gap (never clearing and fading back), and the next dialog
    // comes up on it.
    qApp->setProperty("velloraTestSurfaceMotion",true);
    QWidget host;host.resize(820,600);{QPalette green=host.palette();green.setColor(QPalette::Window,QColor(0,255,0));host.setPalette(green);host.setAutoFillBackground(true);}host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    QTimer::singleShot(250,&host,[&]{if(auto* d=visibleDialog(host))QTest::keyClick(d,Qt::Key_Escape);});
    QCOMPARE(ModalDialog::resolveConflict(&host,{{"message","Changed"},{"conflictToken","one"}},[](bool,const QString&){return QJsonObject();},[]{return true;}),1);
    ModalDialog::holdDimmingForNext(&host);
    const int dimmed=host.grab().toImage().pixelColor(4,4).green();
    QVERIFY2(dimmed<200,qPrintable(QStringLiteral("backdrop %1 right after the conflict").arg(dimmed)));
    QElapsedTimer clock;clock.start();int lightest=0;
    while(clock.elapsed()<450){QTest::qWait(25);lightest=qMax(lightest,host.grab().toImage().pixelColor(4,4).green());}
    QVERIFY2(lightest<=dimmed+2,qPrintable(QStringLiteral("backdrop lightened to %1 (from %2) waiting for the next dialog").arg(lightest).arg(dimmed)));
    QList<int> frames;bool closed=false;
    std::function<void()> sample=[&]{frames<<host.grab().toImage().pixelColor(4,4).green();
      if(frames.size()<8){QTimer::singleShot(25,&host,sample);return;}
      if(auto* d=visibleDialog(host)){closed=true;d->close();}};
    QTimer::singleShot(0,&host,sample);
    ModalDialog::ask(&host,QStringLiteral("文件已在别处修改"),QStringLiteral("“a.md”已被其他程序修改。要重新加载吗？"),QStringLiteral("重新加载"),QStringLiteral("保留当前内容"));
    QVERIFY(closed);
    for(int i=0;i<frames.size();++i)QVERIFY2(frames.at(i)<=dimmed+2,qPrintable(QStringLiteral("next dialog frame %1: backdrop %2 (held at %3)").arg(i).arg(frames.at(i)).arg(dimmed)));
    // That one closes on its own: nothing holds it, so it fades as before.
    QTRY_COMPARE_WITH_TIMEOUT(host.grab().toImage().pixelColor(4,4).green(),255,kSurfaceMotionMs+400);
  }
  void aDialogThatClosesAloneStillFades() {
    // No follow-up: a dialog's dimming fades at once; held with none coming,
    // it fades once the grace period is over.
    qApp->setProperty("velloraTestSurfaceMotion",true);
    QWidget host;host.resize(820,600);{QPalette green=host.palette();green.setColor(QPalette::Window,QColor(0,255,0));host.setPalette(green);host.setAutoFillBackground(true);}host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    auto greenAt=[&]{return host.grab().toImage().pixelColor(4,4).green();};
    QTimer::singleShot(120,&host,[&]{if(auto* d=visibleDialog(host))d->close();});
    ModalDialog::ask(&host,QStringLiteral("恢复默认设置"),QStringLiteral("此操作无法撤销。"),QStringLiteral("恢复默认"),QStringLiteral("取消"));
    QElapsedTimer clock;clock.start();
    QTRY_COMPARE_WITH_TIMEOUT(greenAt(),255,kSurfaceMotionMs+400);
    QVERIFY2(clock.elapsed()<kSurfaceMotionMs+300,qPrintable(QStringLiteral("cleared after %1 ms").arg(clock.elapsed())));
    QTimer::singleShot(120,&host,[&]{if(auto* d=visibleDialog(host))d->close();});
    ModalDialog::ask(&host,QStringLiteral("恢复默认设置"),QStringLiteral("此操作无法撤销。"),QStringLiteral("恢复默认"),QStringLiteral("取消"));
    ModalDialog::holdDimmingForNext(&host,300);
    QTest::qWait(200);
    QVERIFY2(greenAt()<200,qPrintable(QStringLiteral("held backdrop %1 inside the grace period").arg(greenAt())));
    QTRY_COMPARE_WITH_TIMEOUT(greenAt(),255,300+kSurfaceMotionMs+400);
  }
  void leavingSurfacesKeepTheirSeeThroughPartsClear() {
    // On its way out a surface is only what it paints: a select's shadow margin
    // and the dimming must not leave as a slab in the window colour.
    struct Card : QWidget { using QWidget::QWidget; void paintEvent(QPaintEvent*) override { QPainter(this).fillRect(rect().adjusted(20,20,-20,-20),Qt::blue); } };
    qApp->setProperty("velloraTestSurfaceMotion",true);QWidget host;host.resize(500,400);
    QPalette palette=host.palette();palette.setColor(QPalette::Window,QColor(255,0,255));host.setPalette(palette);host.setAutoFillBackground(true);
    auto* content=new QWidget(&host);content->setAttribute(Qt::WA_StyledBackground,true);content->setStyleSheet("background:#00ff00;");content->setGeometry(host.rect());
    auto* card=new Card(&host);card->setGeometry(100,100,120,80);host.show();QVERIFY(QTest::qWaitForWindowExposed(&host));
    leaveSurface(card,QPointF(0,0),theme::Elevation::None);card->hide();QVERIFY(host.findChild<QWidget*>("surfaceGhost"));
    QImage image=host.grab().toImage();qreal ratio=image.devicePixelRatio();
    auto at=[&](int x,int y){return image.pixelColor(qRound(x*ratio),qRound(y*ratio));};
    QCOMPARE(at(105,105),QColor(0,255,0));QCOMPARE(at(160,140),QColor(0,0,255));
    for(auto* ghost:host.findChildren<QWidget*>("surfaceGhost")) delete ghost;
    QTimer::singleShot(60,&host,[&]{if(auto* d=visibleDialog(host))d->close();});
    ModalDialog::ask(&host,QStringLiteral("恢复默认设置"),QStringLiteral("此操作无法撤销。"),QStringLiteral("恢复默认"),QStringLiteral("取消"),true);
    QVERIFY(host.findChild<QWidget*>("surfaceGhost"));
    image=host.grab().toImage();ratio=image.devicePixelRatio();
    const QColor dimmed=at(4,4);QVERIFY2(dimmed.red()<60&&dimmed.green()>100,qPrintable(dimmed.name()));
    const QColor shown=at(250,200);  // the dialog fades out with the dimming
    QVERIFY2(qAbs(shown.red()-dimmed.red())+qAbs(shown.green()-dimmed.green())+qAbs(shown.blue()-dimmed.blue())>60,qPrintable(shown.name()));
  }
  void searchPanelClearsFeedbackKeepsShortcutTooltipAndResetsComposition() {
    QWidget host;
    host.resize(820, 600);
    host.show();
    SearchPanel panel(&host);
    panel.openWith(true, QStringLiteral("foo"));
    QToolButton* toggle = nullptr;
    QToolButton* replaceOne = nullptr;
    for (QToolButton* btn : panel.findChildren<QToolButton*>()) {
      if (btn->accessibleName() == QStringLiteral("收起替换")) toggle = btn;
      else if (btn->text() == QStringLiteral("替换")) replaceOne = btn;
    }
    QVERIFY(toggle);
    QVERIFY(replaceOne);
    // Toggle tooltip keeps the Replace shortcut both expanded and collapsed.
    const QString replaceKey = shortcuts::sequence(shortcuts::Action::Replace).toString(QKeySequence::NativeText);
    QVERIFY(!replaceKey.isEmpty());
    QVERIFY2(toggle->toolTip().contains(replaceKey), qPrintable(toggle->toolTip()));
    panel.setFeedback(QStringLiteral("已替换 1 处"));
    auto* feedback = [&]() -> QLabel* {
      for (QLabel* label : panel.findChildren<QLabel*>())
        if (label->text() == QStringLiteral("已替换 1 处")) return label;
      return nullptr;
    }();
    QVERIFY(feedback && feedback->isVisibleTo(&panel));
    // Collapsing Replace clears stale replace feedback and preserves the shortcut hint.
    panel.setReplaceVisible(false);
    QVERIFY(!feedback->isVisibleTo(&panel));
    QVERIFY(feedback->text().isEmpty());
    QCOMPARE(toggle->accessibleName(), QStringLiteral("展开替换"));
    QVERIFY2(toggle->toolTip().contains(replaceKey), qPrintable(toggle->toolTip()));
    // Reopening Find after closing Replace starts with no stale replace feedback.
    panel.setReplaceVisible(true);
    panel.setFeedback(QStringLiteral("已替换 2 处"));
    QVERIFY(feedback->isVisibleTo(&panel));
    // Active IME composition + zero current match: close resets composing_, and
    // committing IME with current == 0 leaves Replace disabled.
    panel.setCounter(0, 3);
    QVERIFY(!replaceOne->isEnabled());
    auto fields = panel.findChildren<QLineEdit*>();
    QCOMPARE(fields.size(), 2);
    QInputMethodEvent startPreedit(QStringLiteral("ni"), {});
    QApplication::sendEvent(fields[1], &startPreedit);
    QVERIFY(panel.isComposing());
    QInputMethodEvent endPreedit;
    QApplication::sendEvent(fields[1], &endPreedit);
    QVERIFY(!panel.isComposing());
    QVERIFY(!replaceOne->isEnabled());
    QApplication::sendEvent(fields[1], &startPreedit);
    QVERIFY(panel.isComposing());
    panel.closePanel();
    QVERIFY(!panel.isComposing());
    QVERIFY(feedback->text().isEmpty());
    panel.openWith(false);
    QVERIFY(!feedback->isVisibleTo(&panel));
  }
};
QTEST_MAIN(ChromeUiRegressions)
#include "chrome_ui_regressions.moc"
