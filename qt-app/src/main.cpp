#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileOpenEvent>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QIcon>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTextStream>
#include <QScreen>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>

#include "app_settings.h"
#include "app_style.h"
#include "chrome.h"
#include "document_view.h"
#include "heap_trim.h"
#include "main_window.h"
#include "single_instance.h"
#include "source_view.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "whats_new.h"

namespace {

#ifdef Q_OS_MACOS
// Finder hands a double-clicked or dropped-on-Dock file to the running app as
// a QFileOpenEvent, never on the command line.
class FileOpenFilter : public QObject {
 public:
  explicit FileOpenFilter(MainWindow* window) : QObject(window), window_(window) {}

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() != QEvent::FileOpen) return QObject::eventFilter(watched, event);
    const QString path = static_cast<QFileOpenEvent*>(event)->file();
    if (!path.isEmpty() &&
        (path.endsWith(".md", Qt::CaseInsensitive) || path.endsWith(".markdown", Qt::CaseInsensitive))) {
      if (window_->isMinimized()) window_->showNormal();
      window_->raise();
      window_->activateWindow();
      window_->openPath(QFileInfo(path).absoluteFilePath(), false);
    }
    return true;
  }

 private:
  MainWindow* window_;
};
#endif

}  // namespace

int main(int argc, char** argv) {
  heap_trim::configure();
  QApplication app(argc, argv);
  app.setApplicationName(QStringLiteral("Vellora"));
  app.setApplicationDisplayName(QStringLiteral("Vellora"));
  app.setApplicationVersion(QStringLiteral("0.5.0"));
  app.setOrganizationName(QStringLiteral("Vellora Contributors"));
  // portable.txt beside vellora.exe keeps settings in Vellora.ini there.
  app_settings::configure(QCoreApplication::applicationDirPath());
  // Before any widget exists: a Chinese system UI language keeps the Chinese UI,
  // any other shows English. The Settings choice pins one, and VELLORA_LANG=zh|en
  // overrides both.
  {
    QString preference;
#ifdef VELLORA_ENABLE_TEST_HOOKS
    // Isolated automated launches must not read the user's settings.
    if (qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty())
#endif
    {
      const auto settings = app_settings::open();
      const auto language = app_settings::loadPreferences(*settings).language;
      if (language == app_settings::LanguageChoice::Chinese) preference = QStringLiteral("zh");
      else if (language == app_settings::LanguageChoice::English) preference = QStringLiteral("en");
    }
    ui_language::apply(app, ui_language::startupChoice(preference));
  }
  app.setFont(theme::uiFont(14));
  app.setStyle(new AppStyle);
  app.setPalette(theme::appPalette(app.style()->standardPalette()));
  QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &app, [&app] {
    app.setPalette(theme::appPalette(app.style()->standardPalette()));
  });
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // Matches vellora.desktop, so Wayland compositors and docks group the window
  // with its launcher, and prefers the installed theme icon. Inside Flatpak the
  // desktop file and icon are named after the app id instead.
  const QString desktopId = qEnvironmentVariable("FLATPAK_ID", QStringLiteral("vellora"));
  QGuiApplication::setDesktopFileName(desktopId);
  app.setWindowIcon(QIcon::fromTheme(desktopId, QIcon(QStringLiteral(":/vellora/icon.ico"))));
#else
  app.setWindowIcon(QIcon(QStringLiteral(":/vellora/icon.ico")));
#endif
  const QStringList args = app.arguments();
  QString initialPath;
  for (int i = 1; i < args.size(); ++i) {
    const QString candidate = args.at(i);
    if (candidate.startsWith('-')) continue;
    const QString lower = candidate.toLower();
    if (lower.endsWith(".md") || lower.endsWith(".markdown")) {
      initialPath = QFileInfo(candidate).absoluteFilePath();
      break;
    }
  }
  const bool initialSource = args.contains(QStringLiteral("--source")) || args.contains(QStringLiteral("--source-mode"));
  // Qt Preview has a per-user endpoint independent from the existing Tauri app.
  QString identity = QDir::homePath();
#ifdef VELLORA_ENABLE_TEST_HOOKS
  identity += qEnvironmentVariable("VELLORA_TEST_INSTANCE");
#endif
  const QString serverName = QStringLiteral("vellora.qt.preview.") +
      QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
  const QByteArray request = QJsonDocument(QJsonObject{{"path", initialPath}, {"source", initialSource}}).toJson(QJsonDocument::Compact) + '\n';
  auto forwardToExisting = [&]() {
    QLocalSocket socket;
    socket.connectToServer(serverName);
    if (!socket.waitForConnected(250)) return false;
    if (socket.write(request) != request.size()) return false;
    if (socket.bytesToWrite() > 0 && !socket.waitForBytesWritten(1000)) return false;
    socket.disconnectFromServer();
    return true;
  };
  if (forwardToExisting()) return 0;
  QLocalServer server;
  server.setSocketOptions(QLocalServer::UserAccessOption);
  // A concurrent launch may win the race, and a crashed instance may leave its
  // socket behind; single_instance::claim() never removes a live endpoint.
  switch (single_instance::claim(server, serverName, forwardToExisting)) {
    case single_instance::Claim::Listening: break;
    case single_instance::Claim::Forwarded: return 0;
    case single_instance::Claim::Failed:
      qCritical("Unable to create the Vellora single-instance endpoint.");
      return 1;
  }

  // "What's new" after an update: decided before anything writes the store,
  // so a fresh install (nothing stored yet) is told apart from an update.
  // Isolated automated launches never read or write the store; they show the
  // card only when asked (VELLORA_WHATS_NEW).
  bool whatsNewAtStartup = false;
#ifdef VELLORA_ENABLE_TEST_HOOKS
  if (!qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty())
    whatsNewAtStartup = qEnvironmentVariableIsSet("VELLORA_WHATS_NEW");
  else
#endif
  {
    const auto settings = app_settings::open();
    whatsNewAtStartup = whats_new::checkAtStartup(*settings, app.applicationVersion());
  }

  MainWindow window;
#ifdef VELLORA_ENABLE_TEST_HOOKS
  // Isolated automated launches must not read or change the user's workspace.
  if (qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty()) window.restoreWorkspace();
#else
  window.restoreWorkspace();
#endif
  QObject::connect(&server, &QLocalServer::newConnection, &window, [&] {
    while (auto* socket = server.nextPendingConnection()) {
      QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
      auto consume = [socket, &window] {
        const QByteArray buffered = socket->property("requestBytes").toByteArray() + socket->readAll();
        if (buffered.size() > 64 * 1024) { socket->abort(); return; }
        const int end = buffered.indexOf('\n');
        if (end < 0) { socket->setProperty("requestBytes", buffered); return; }
        const QJsonDocument message = QJsonDocument::fromJson(buffered.left(end));
        if (!message.isObject()) { socket->abort(); return; }
        const QJsonObject object = message.object();
        const QString path = object.value("path").toString();
        const bool source = object.value("source").toBool();
        socket->disconnectFromServer();
        if (window.isMinimized()) window.showNormal();
        else window.show();
        window.raise();
        window.activateWindow();
        if (!path.isEmpty() && QFileInfo(path).isAbsolute() &&
            (path.endsWith(".md", Qt::CaseInsensitive) || path.endsWith(".markdown", Qt::CaseInsensitive))) {
          window.openPath(path, source);
        }
      };
      QObject::connect(socket, &QLocalSocket::readyRead, &window, consume);
      if (socket->bytesAvailable()) consume();
      QTimer::singleShot(2000, socket, [socket] { socket->disconnectFromServer(); });
    }
  });
#ifdef Q_OS_MACOS
  app.installEventFilter(new FileOpenFilter(&window));
#endif
  window.show();

#ifdef VELLORA_ENABLE_TEST_HOOKS
  // Metadata-only observation for isolated automated performance runs. No
  // document text or state is exported in an ordinary application launch.
  if (!qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty() &&
      !qEnvironmentVariable("VELLORA_TEST_OBSERVE").isEmpty()) {
    auto* observer = new QTimer(&window);
    observer->setInterval(250);
    const QString outputPath = qEnvironmentVariable("VELLORA_TEST_OBSERVE");
    QObject::connect(observer, &QTimer::timeout, &window,
        [&window, outputPath, previous = QByteArray()]() mutable {
      auto* source = window.findChild<SourceView*>();
      auto* document = window.findChild<DocumentView*>();
      auto* search = window.findChild<SearchPanel*>();
      QScreen* screen = window.screen();
      const QJsonObject state{{"title", window.windowTitle()},
                             {"sourceVisible", source && source->isVisible()},
                             {"documentChars", document ? document->document()->characterCount() : 0},
                             {"searchVisible", search && search->isVisible()},
                             {"searchMatches", document ? document->searchMatchCount() : 0},
                             {"qtVersion", QString::fromLatin1(qVersion())},
                             {"platform", QGuiApplication::platformName()},
                             {"dpi", screen ? screen->logicalDotsPerInch() : 0.0},
                             {"devicePixelRatio", window.devicePixelRatioF()}};
      const QByteArray bytes = QJsonDocument(state).toJson();
      if (bytes == previous) return;
      QFile output(outputPath);
      if (output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size()) previous = bytes;
    });
    observer->start();
  }
  // Opt-in capture directly from Qt; it is not a substitute for real-display
  // font/DPI and input-method acceptance.
  qint64 maxEventLoopPauseMs = 0;
  QElapsedTimer eventLoopClock;
  if (!qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty() &&
      !qEnvironmentVariable("VELLORA_TEST_STATE").isEmpty()) {
    eventLoopClock.start();
    auto* heartbeat = new QTimer(&window);
    heartbeat->setTimerType(Qt::PreciseTimer);
    heartbeat->setInterval(10);
    QObject::connect(heartbeat, &QTimer::timeout, &window, [&] {
      maxEventLoopPauseMs = qMax(maxEventLoopPauseMs, eventLoopClock.restart());
    });
    heartbeat->start();
  }
  if (qEnvironmentVariableIsSet("VELLORA_SCREENSHOT")) {
    QTimer::singleShot(2500, [&window, &eventLoopClock, &maxEventLoopPauseMs] {
      window.grab().save(qEnvironmentVariable("VELLORA_SCREENSHOT"));
      // Only isolated process tests opt into this observation. Normal launches
      // never export the open document or read a state file.
      if (!qEnvironmentVariable("VELLORA_TEST_INSTANCE").isEmpty() &&
          !qEnvironmentVariable("VELLORA_TEST_STATE").isEmpty()) {
        if (eventLoopClock.isValid()) {
          maxEventLoopPauseMs = qMax(maxEventLoopPauseMs, eventLoopClock.restart());
        }
        auto* source = window.findChild<SourceView*>();
        auto* document = window.findChild<DocumentView*>();
        const QJsonObject state{{"title", window.windowTitle()},
                               {"sourceVisible", source && source->isVisible()},
                               {"sourceText", source ? source->markdown() : QString()},
                               {"documentText", document ? document->document()->toPlainText() : QString()},
                               {"maxEventLoopPauseMs", maxEventLoopPauseMs}};
        QFile output(qEnvironmentVariable("VELLORA_TEST_STATE"));
        if (output.open(QIODevice::WriteOnly)) output.write(QJsonDocument(state).toJson());
      }
      QApplication::quit();
    });
  }
  if (qEnvironmentVariableIsSet("VELLORA_DIALOG")) {
    QTimer::singleShot(600, [&window] {
      ModalDialog::ask(&window, ui::tr("文件已被外部修改"),
          ui::tr("文件已被其他程序修改。"), ui::tr("覆盖外部版本"),
          ui::tr("继续编辑"), true, ui::tr("重新加载"));
    });
  }
  if (qEnvironmentVariableIsSet("VELLORA_DEBUG_TREE")) {
    QTimer::singleShot(1500, [] {
      QFile file(QDir::temp().filePath(QStringLiteral("vellora-widgets.txt")));
      if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) return;
      QTextStream out(&file);
      for (QWidget* widget : QApplication::allWidgets()) {
        out << QStringLiteral("%1 vis=%2 rect=%3,%4 %5x%6 parent=%7")
                   .arg(QString::fromLatin1(widget->metaObject()->className()))
                   .arg(widget->isVisible() ? 1 : 0).arg(widget->x()).arg(widget->y())
                   .arg(widget->width()).arg(widget->height())
                   .arg(widget->parentWidget() ? QString::fromLatin1(widget->parentWidget()->metaObject()->className()) : QStringLiteral("-")) << '\n';
      }
    });
  }
#endif
  // Once the window is up. Busy with another modal by then: it waits for the
  // next launch (nothing was recorded).
  if (whatsNewAtStartup) QTimer::singleShot(600, &window, [&window] { window.showWhatsNew(); });
  // Settings > Restore last file, when no file was named.
  if (initialPath.isEmpty()) window.openLastFile();
  if (!initialPath.isEmpty()) {
    window.openPath(initialPath, initialSource);
#ifdef VELLORA_ENABLE_TEST_HOOKS
    auto applyStartupHooks = [&window] {
      if (qEnvironmentVariableIsSet("VELLORA_SEARCH")) {
        window.openSearchPanel(qEnvironmentVariable("VELLORA_SEARCH") == QStringLiteral("replace"));
        if (qEnvironmentVariableIsSet("VELLORA_SEARCH_QUERY")) {
          if (auto* edit = window.findChild<QLineEdit*>())
            edit->setText(qEnvironmentVariable("VELLORA_SEARCH_QUERY"));
        }
      }
      if (qEnvironmentVariableIsSet("VELLORA_SCROLL")) {
        if (auto* view = window.findChild<DocumentView*>())
          view->setScrollValue(qEnvironmentVariableIntValue("VELLORA_SCROLL"));
      }
    };
    if (!window.isAsyncBusy()) {
      applyStartupHooks();
    } else {
      QObject::connect(&window, &MainWindow::asyncIdle, &window, applyStartupHooks,
                       Qt::SingleShotConnection);
    }
#endif
  }
  return app.exec();
}
