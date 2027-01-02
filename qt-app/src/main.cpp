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
#include "app_update.h"
#include "app_style.h"
#include "chrome.h"
#include "display_animation_driver.h"
#include "document_view.h"
#include "heap_trim.h"
#include "main_window.h"
#include "single_instance.h"
#include "source_view.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "whats_new.h"
#include "wiki_index.h"

namespace {

void bringToForeground(MainWindow& window) {
  if (window.isMinimized()) window.showNormal();
  else window.show();
  window.raise();
  window.activateWindow();
}

#ifdef VELLORA_ENABLE_TEST_HOOKS
bool writeJsonFile(const QString& path, const QByteArray& bytes) {
  QFile output(path);
  return output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size();
}
#endif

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
    if (WikiIndex::isMarkdownPath(path)) {
      bringToForeground(*window_);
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
  app.setApplicationVersion(QStringLiteral("0.6.7"));
  app.setOrganizationName(QStringLiteral("Vellora Contributors"));
  display_animation_driver::install();
  // portable.txt beside vellora.exe keeps settings in Vellora.ini there.
  app_settings::configure(QCoreApplication::applicationDirPath());
#ifdef VELLORA_ENABLE_TEST_HOOKS
  const QString testInstance = qEnvironmentVariable("VELLORA_TEST_INSTANCE");
  const bool isolated = !testInstance.isEmpty();
#else
  constexpr bool isolated = false;
#endif
  // Before any widget exists: a Chinese system UI language keeps the Chinese UI,
  // any other shows English. The Settings choice pins one, and VELLORA_LANG=zh|en
  // overrides both. Isolated automated launches must not read the user's settings.
  {
    QString preference;
    if (!isolated) {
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
  const single_instance::LaunchRequest launch =
      single_instance::parseLaunchArguments(app.arguments(), &WikiIndex::isMarkdownPath);
  const QString initialPath = launch.path;
  const bool initialSource = launch.source;
  // Qt Preview has a per-user endpoint independent from the existing Tauri app.
  QString identity = QDir::homePath();
#ifdef VELLORA_ENABLE_TEST_HOOKS
  identity += testInstance;
#endif
  // On Unix the socket lives in a private per-user directory, never the shared
  // temp directory where another user could squat the name or listen on it.
  const QString serverName = single_instance::endpointName(QStringLiteral("vellora.qt.preview.") +
      QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex().left(24)));
  const QByteArray request = QJsonDocument(QJsonObject{{"path", initialPath}, {"source", initialSource}}).toJson(QJsonDocument::Compact) + '\n';
  auto forwardToExisting = [&]() {
    if (!single_instance::mayForwardTo(serverName)) return false;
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
  // Without an endpoint this launch still opens; it just cannot receive later
  // launches' files.
  switch (serverName.isEmpty() ? single_instance::Claim::Failed
                               : single_instance::claim(server, serverName, forwardToExisting)) {
    case single_instance::Claim::Listening:
      // The only running copy: nothing else can be downloading an update now.
      if (!isolated) app_update::removeLeftovers(app_update::currentKind());
      break;
    case single_instance::Claim::Forwarded: return 0;
    case single_instance::Claim::Failed:
      qWarning("Unable to create the Vellora single-instance endpoint; continuing without it.");
      break;
  }

  // "What's new" after an update: decided before anything writes the store,
  // so a fresh install (nothing stored yet) is told apart from an update.
  // Isolated automated launches never read or write the store; they show the
  // card only when asked (VELLORA_WHATS_NEW).
  bool whatsNewAtStartup = false;
  if (!isolated) {
    const auto settings = app_settings::open();
    whatsNewAtStartup = whats_new::checkAtStartup(*settings, app.applicationVersion());
  }
#ifdef VELLORA_ENABLE_TEST_HOOKS
  else {
    whatsNewAtStartup = qEnvironmentVariableIsSet("VELLORA_WHATS_NEW");
  }
#endif

  MainWindow window;
  // Isolated automated launches must not read or change the user's workspace.
  if (!isolated) window.restoreWorkspace();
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
        bringToForeground(window);
        if (WikiIndex::isMarkdownPath(path) && QFileInfo(path).isAbsolute()) {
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
  const QString observePath = isolated ? qEnvironmentVariable("VELLORA_TEST_OBSERVE") : QString();
  if (!observePath.isEmpty()) {
    auto* observer = new QTimer(&window);
    observer->setInterval(250);
    QObject::connect(observer, &QTimer::timeout, &window,
        [&window, observePath, previous = QByteArray()]() mutable {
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
      if (bytes != previous && writeJsonFile(observePath, bytes)) previous = bytes;
    });
    observer->start();
  }
  // Opt-in capture directly from Qt; it is not a substitute for real-display
  // font/DPI and input-method acceptance.
  qint64 maxEventLoopPauseMs = 0;
  QElapsedTimer eventLoopClock;
  const QString testStatePath = isolated ? qEnvironmentVariable("VELLORA_TEST_STATE") : QString();
  if (!testStatePath.isEmpty()) {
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
    QTimer::singleShot(2500, [&window, &eventLoopClock, &maxEventLoopPauseMs, testStatePath] {
      window.grab().save(qEnvironmentVariable("VELLORA_SCREENSHOT"));
      // Only isolated process tests opt into this observation. Normal launches
      // never export the open document or read a state file.
      if (!testStatePath.isEmpty()) {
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
        writeJsonFile(testStatePath, QJsonDocument(state).toJson());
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
