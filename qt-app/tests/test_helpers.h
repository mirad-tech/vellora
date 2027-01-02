// Shared regression test helpers. Header-only so each test target only
// compiles what it links against (gated by VELLORA_TEST_HAS_DOCVIEW / _APP).
#pragma once

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QVariantAnimation>
#include <QWidget>

#include <functional>

#ifdef VELLORA_TEST_HAS_DOCVIEW
#include "bridge.h"
#include "document_view.h"
#endif

#ifdef VELLORA_TEST_HAS_APP
#include "app_settings.h"
#include "app_style.h"
#include "chrome.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "source_view.h"
#include "theme.h"
#endif

// Helpers below may fail a QVERIFY/QCOMPARE, which only returns from the helper.
// Wrap such calls so the test function stops there too, as an inline check would.
#define VELLORA_TEST_STEP(...)                     \
  do {                                             \
    __VA_ARGS__;                                   \
    if (QTest::currentTestFailed()) return;        \
  } while (0)

namespace test_helpers {

inline void waitForMotion(const QObject& root, const QString& name) {
  const auto stopped = [&] {
    for (const auto* item : root.findChildren<QVariantAnimation*>(name))
      if (item && item->state() != QAbstractAnimation::Stopped) return false;
    return true;
  };
  QTRY_VERIFY_WITH_TIMEOUT(stopped(), 2500);
}

inline bool writeBytes(const QString& path, const QByteArray& data) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile file(path);
  return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(data) == data.size();
}

inline QByteArray readBytes(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

inline QString readUtf8(const QString& path) { return QString::fromUtf8(readBytes(path)); }

inline bool writeSolidPng(const QString& path, int w, int h, const QColor& color,
                          QImage::Format fmt = QImage::Format_RGB32) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QImage image(w, h, fmt);
  image.fill(color);
  return image.save(path, "PNG");
}

inline int countColor(const QImage& image, const QColor& target) {
  const QRgb wanted = target.rgba();
  int count = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (image.pixel(x, y) == wanted) ++count;
    }
  }
  return count;
}

inline int countNearColor(const QImage& image, const QColor& target, int tolerance = 40) {
  int count = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QColor px = image.pixelColor(x, y);
      if (qAbs(px.red() - target.red()) <= tolerance &&
          qAbs(px.green() - target.green()) <= tolerance &&
          qAbs(px.blue() - target.blue()) <= tolerance) {
        ++count;
      }
    }
  }
  return count;
}

template <typename T = QToolButton>
inline T* findByAccessibleName(QWidget* root, const QString& name) {
  for (T* w : root->findChildren<T*>()) {
    if (w->accessibleName() == name) return w;
  }
  return nullptr;
}

template <typename Button = QPushButton>
inline Button* findButtonByText(QWidget* root, const QString& text) {
  for (Button* b : root->findChildren<Button*>()) {
    if (b->text() == text) return b;
  }
  return nullptr;
}

inline void commitIme(QObject* target, const QString& text, int replaceStart = 0,
                      int replaceLength = 0, bool process = false) {
  QInputMethodEvent event;
  event.setCommitString(text, replaceStart, replaceLength);
  QCoreApplication::sendEvent(target, &event);
  if (process) QCoreApplication::processEvents();
}

inline void sendPreedit(QObject* target, const QString& text,
                        const QList<QInputMethodEvent::Attribute>& attrs = {},
                        bool process = false) {
  QInputMethodEvent event(text, attrs);
  QCoreApplication::sendEvent(target, &event);
  if (process) QCoreApplication::processEvents();
}

inline void cancelIme(QObject* target, bool process = false) { sendPreedit(target, QString(), {}, process); }

inline void sendUndo(QWidget* target, bool process = false) {
  QTest::keyClick(target, Qt::Key_Z, Qt::ControlModifier);
  if (process) QCoreApplication::processEvents();
}

inline void sendRedo(QWidget* target, bool process = false) {
  QTest::keyClick(target, Qt::Key_Y, Qt::ControlModifier);
  if (process) QCoreApplication::processEvents();
}

inline void verifyScrollBarHasNoArrows(QScrollBar* bar) {
  QStyleOptionSlider opt;
  opt.initFrom(bar);
  opt.orientation = Qt::Vertical;
  opt.subControls = QStyle::SC_All;
  QCOMPARE(bar->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarAddLine, bar).height(), 0);
  QCOMPARE(bar->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSubLine, bar).height(), 0);
}

inline void saveEnvScreenshot(const char* envVar, QWidget* widget, const QString& fileName) {
  const QString dir = qEnvironmentVariable(envVar);
  if (dir.isEmpty()) return;
  QDir().mkpath(dir);
  QCoreApplication::processEvents();
  widget->grab().save(QDir(dir).filePath(fileName));
}

class ScopedIsolatedSettings {
 public:
  ScopedIsolatedSettings() : previous_(QSettings::defaultFormat()) {
    if (!dir_.isValid()) return;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());
    clear();
  }
  ~ScopedIsolatedSettings() { QSettings::setDefaultFormat(previous_); }
  bool isValid() const { return dir_.isValid(); }
  QString path() const { return dir_.path(); }
  void clear() {
    QSettings settings;
    settings.clear();
    settings.sync();
  }

 private:
  QTemporaryDir dir_;
  QSettings::Format previous_;
};

inline void setTestColorScheme(Qt::ColorScheme scheme) {
  qApp->setProperty("velloraTestDark", scheme == Qt::ColorScheme::Dark);
  if (auto* hints = QGuiApplication::styleHints()) {
    hints->setColorScheme(scheme);
    QMetaObject::invokeMethod(hints, "colorSchemeChanged", Qt::DirectConnection, Q_ARG(Qt::ColorScheme, scheme));
  }
  QCoreApplication::processEvents();
}

inline void resetTestColorScheme() {
  qApp->setProperty("velloraTestDark", QVariant());
  if (auto* hints = QGuiApplication::styleHints()) {
    hints->unsetColorScheme();
    QMetaObject::invokeMethod(hints, "colorSchemeChanged", Qt::DirectConnection,
                              Q_ARG(Qt::ColorScheme, hints->colorScheme()));
  }
  QCoreApplication::processEvents();
}

#ifdef VELLORA_TEST_HAS_DOCVIEW
inline QJsonArray planBlocks(const QString& source) {
  return bridge::planFor(source).value(QStringLiteral("plan")).toObject().value(QStringLiteral("blocks")).toArray();
}

inline QString openSessionPath(const QString& path) {
  const QJsonObject opened = bridge::openDocument(path);
  return opened.value(QStringLiteral("ok")).toBool()
             ? opened.value(QStringLiteral("document")).toObject().value(QStringLiteral("path")).toString()
             : QString();
}

inline QString spliceDraft(const DocumentView& view, const QString& source) {
  QJsonArray edits;
  for (const auto& edit : view.pendingEdits()) {
    edits.append(QJsonObject{{QStringLiteral("index"), edit.first}, {QStringLiteral("markdown"), edit.second}});
  }
  return edits.isEmpty()
             ? source
             : bridge::spliceSegments(source, edits).value(QStringLiteral("content")).toString();
}

inline void loadDocument(DocumentView& view, const QString& markdown, const QString& path = QString(),
                         QSize size = QSize(820, 900), bool show = true, bool focus = true) {
  if (size.isValid()) view.resize(size);
  if (show) view.show();
  view.setPlan(bridge::planFor(markdown).value(QStringLiteral("plan")).toObject(), path);
  view.setPreviewContext(markdown);
  if (focus) view.setFocus();
  QCoreApplication::processEvents();
}
#endif

#ifdef VELLORA_TEST_HAS_APP
inline void waitIdle(MainWindow& w, int settleMs = 0, int timeoutMs = 10000) {
  QVERIFY(QTest::qWaitFor([&] { return !w.isAsyncBusy(); }, timeoutMs));
  if (settleMs > 0) QTest::qWait(settleMs);
  else QCoreApplication::processEvents();
}

inline QString windowDraft(MainWindow& w) {
  QString text;
  w.splicePendingEdits(&text);
  return text;
}

inline void installAppUiStyle(bool connectSchemeRefresh = false) {
  qApp->setFont(theme::uiFont(14));
  qApp->setStyle(new AppStyle);
  qApp->setPalette(theme::appPalette(qApp->style()->standardPalette()));
  if (connectSchemeRefresh) {
    theme::onColorSchemeChanged(qApp, [] {
      qApp->setPalette(theme::appPalette(qApp->style()->standardPalette()));
    });
  }
}

inline void openWindowDoc(MainWindow& w, const QString& path, QSize size = {},
                          bool sourceMode = false, int settleMs = 0, bool waitExposed = false) {
  if (size.isValid()) w.resize(size);
  w.show();
  if (waitExposed) QVERIFY(QTest::qWaitForWindowExposed(&w));
  else QTest::qWait(20);
  w.openPath(path, sourceMode);
  waitIdle(w, settleMs);
}
#endif

}  // namespace test_helpers
