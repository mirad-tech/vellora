#include "display_animation_driver.h"

#include <QAbstractAnimation>
#include <QChronoTimer>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QVector>
#include <QWindow>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#include <QDeadlineTimer>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>
#include <atomic>
#include <qt_windows.h>
#include <dwmapi.h>
#include <dxgi.h>
#endif

namespace {

// At or below this a screen is served by Qt's stock 16 ms step, and the app
// keeps it exactly.
constexpr double kStockRefreshRate = 61.0;
constexpr std::chrono::milliseconds kStockInterval{16};

// The window the user is looking at: the focused one, else the first shown.
QWindow* activeWindow() {
  if (QWindow* window = QGuiApplication::focusWindow(); window && window->handle()) return window;
  for (QWindow* window : QGuiApplication::topLevelWindows())
    if (window->isVisible() && window->handle()) return window;
  return nullptr;
}

// That window's screen's rate, or the fastest screen's with no window yet.
double activeRefreshRate() {
  if (QWindow* window = activeWindow(); window && window->screen()) return window->screen()->refreshRate();
  double rate = 0;
  for (QScreen* screen : QGuiApplication::screens()) rate = std::max(rate, double(screen->refreshRate()));
  return rate;
}

#ifdef Q_OS_WIN
// Waits for the vertical blank of one monitor and reports each one, parked
// while nothing moves. One report at a time is in flight: a GUI thread that
// misses a frame skips it rather than catching up on a queue of them.
class VBlankWaiter final : public QThread {
 public:
  VBlankWaiter(QObject* receiver, std::function<void()> onVBlank, std::function<void()> onFailure)
      : receiver_(receiver), onVBlank_(std::move(onVBlank)), onFailure_(std::move(onFailure)) {}

  // Asks the thread to end and waits a little for it. False when it is still
  // inside a wait the driver did not answer (a monitor asleep): it then
  // reports nothing more, and the process is left to end it.
  bool shutDown() {
    {
      QMutexLocker lock(&mutex_);
      quitting_ = true;
      active_ = false;
      wake_.wakeOne();
    }
    return wait(QDeadlineTimer(250));
  }

  void resume(HMONITOR monitor) {
    QMutexLocker lock(&mutex_);
    if (quitting_) return;
    monitor_ = monitor;
    active_ = true;
    wake_.wakeOne();
    if (!isRunning()) start(QThread::TimeCriticalPriority);
  }

  void pause() {
    QMutexLocker lock(&mutex_);
    active_ = false;
  }

  // The GUI thread took the last report.
  void delivered() { pending_.store(false); }

 protected:
  void run() override {
    IDXGIFactory1* factory = nullptr;
    IDXGIOutput* output = nullptr;
    HMONITOR current = nullptr;
    bool resolved = false;
    for (;;) {
      HMONITOR wanted = nullptr;
      {
        QMutexLocker lock(&mutex_);
        while (!active_ && !quitting_) wake_.wait(&mutex_);
        if (quitting_) break;
        wanted = monitor_;
      }
      if (wanted != current || (!output && (!resolved || (factory && !factory->IsCurrent())))) {
        if (output) output->Release();
        output = outputFor(factory, wanted);
        current = wanted;
        resolved = true;
      }
      bool waited = output && SUCCEEDED(output->WaitForVBlank());
      if (!waited && output) {
        // The monitor went away or moved to another adapter: look again
        // next frame, and let the compositor pace this one.
        output->Release();
        output = nullptr;
        resolved = false;
      }
      if (!waited) waited = SUCCEEDED(DwmFlush());
      // Reports go out under the lock, so none can follow shutDown().
      QMutexLocker lock(&mutex_);
      if (quitting_) break;
      if (!waited) {
        active_ = false;
        QMetaObject::invokeMethod(receiver_, onFailure_, Qt::QueuedConnection);
      } else if (active_ && !pending_.exchange(true)) {
        QMetaObject::invokeMethod(receiver_, onVBlank_, Qt::QueuedConnection);
      }
    }
    if (output) output->Release();
    if (factory) factory->Release();
  }

 private:
  static IDXGIOutput* outputFor(IDXGIFactory1*& factory, HMONITOR monitor) {
    if (!monitor) return nullptr;
    if (factory && !factory->IsCurrent()) {
      factory->Release();
      factory = nullptr;
    }
    if (!factory && FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
      return nullptr;
    for (UINT a = 0;; ++a) {
      IDXGIAdapter1* adapter = nullptr;
      if (FAILED(factory->EnumAdapters1(a, &adapter)) || !adapter) break;
      for (UINT o = 0;; ++o) {
        IDXGIOutput* output = nullptr;
        if (FAILED(adapter->EnumOutputs(o, &output)) || !output) break;
        DXGI_OUTPUT_DESC desc{};
        if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
          adapter->Release();
          return output;
        }
        output->Release();
      }
      adapter->Release();
    }
    return nullptr;
  }

  QObject* receiver_;
  std::function<void()> onVBlank_;
  std::function<void()> onFailure_;
  QMutex mutex_;
  QWaitCondition wake_;
  HMONITOR monitor_ = nullptr;
  bool active_ = false;
  bool quitting_ = false;
  std::atomic<bool> pending_{false};
};

HMONITOR activeMonitor() {
  QWindow* window = activeWindow();
  if (!window) return nullptr;
  return MonitorFromWindow(reinterpret_cast<HWND>(window->winId()), MONITOR_DEFAULTTONEAREST);
}

// Longer than any frame: a vertical blank this late is not coming.
constexpr std::chrono::milliseconds kVBlankPatience{100};
#endif

class DisplayAnimationDriver final : public QAnimationDriver {
 public:
  DisplayAnimationDriver() {
    timer_.setTimerType(Qt::PreciseTimer);
    trackConnection(QObject::connect(&timer_, &QChronoTimer::timeout, this, [this] {
      if (shuttingDown_) return;
      advance();
    }));
#ifdef Q_OS_WIN
    patience_.setSingleShot(true);
    patience_.setTimerType(Qt::PreciseTimer);
    patience_.setInterval(kVBlankPatience);
    // No vertical blank came: this motion finishes on the timer.
    trackConnection(QObject::connect(&patience_, &QTimer::timeout, this, [this] {
      if (shuttingDown_) return;
      vblankThisRun_ = false;
      if (isRunning()) begin();
    }));
    waiter_ = new VBlankWaiter(
        this,
        [this] {
          if (shuttingDown_ || !waiter_) return;
          waiter_->delivered();
          if (!isRunning() || !vblankThisRun_) return;
          patience_.start();
          advance();
        },
        [this] {
          if (shuttingDown_) return;
          // Nothing to wait for (a remote session, a driver without vertical
          // blanks): the timer takes over for good.
          vblankAvailable_ = false;
          if (isRunning()) begin();
        });
#endif
    for (QScreen* screen : QGuiApplication::screens()) watch(screen);
    trackConnection(QObject::connect(qApp, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
      if (shuttingDown_) return;
      watch(screen);
      restartIfRunning();
    }));
    trackConnection(QObject::connect(
        qApp, &QGuiApplication::screenRemoved, this,
        [this] {
          if (shuttingDown_) return;
          restartIfRunning();
        },
        Qt::QueuedConnection));
    trackConnection(QObject::connect(qApp, &QGuiApplication::focusWindowChanged, this, [this] {
      if (shuttingDown_) return;
      watchActiveWindow();
      if (!isRunning()) return;
      QWindow* window = activeWindow();
      QScreen* screen = window ? window->screen() : nullptr;
      bool changed = screen != pacedScreen_;
#ifdef Q_OS_WIN
      changed = changed || activeMonitor() != pacedMonitor_;
#endif
      if (changed) {
#ifdef Q_OS_WIN
        vblankThisRun_ = true;
#endif
        begin();
      }
    }));
    watchActiveWindow();
  }

  ~DisplayAnimationDriver() override { shutdown(true); }

  void trackConnection(const QMetaObject::Connection& connection) {
    if (connection) connections_.append(connection);
  }

  void installDriver() {
    if (installed_ || shuttingDown_) return;
    installed_ = true;
    install();
  }

  // Stops timers, disconnects signals, stops the vblank thread, and uninstalls
  // the driver. Idempotent, and safe from aboutToQuit, qAddPostRoutine, or the
  // destructor (where Qt must not dispatch back into derived virtuals).
  void shutdown(bool fromDestructor) {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    for (const auto& connection : std::as_const(connections_)) QObject::disconnect(connection);
    connections_.clear();
    QObject::disconnect(windowScreenConnection_);
    if (!fromDestructor && installed_) {
      installed_ = false;
      uninstall();
    }
    end();
#ifdef Q_OS_WIN
    if (waiter_) {
      VBlankWaiter* waiter = std::exchange(waiter_, nullptr);
      // A thread still parked in a driver wait is left for process exit.
      if (waiter->shutDown()) delete waiter;
    }
#endif
    if (fromDestructor && installed_) {
      installed_ = false;
      uninstall();
    }
  }

 protected:
  void start() override {
    if (shuttingDown_) return;
    QAnimationDriver::start();
#ifdef Q_OS_WIN
    vblankThisRun_ = true;
#endif
    begin();
  }

  void stop() override {
    end();
    QAnimationDriver::stop();
  }

 private:
  void watch(QScreen* screen) {
    if (shuttingDown_) return;
    trackConnection(QObject::connect(screen, &QScreen::refreshRateChanged, this, [this] {
      if (shuttingDown_) return;
      restartIfRunning();
    }));
  }

  void watchActiveWindow() {
    if (shuttingDown_) return;
    QWindow* window = activeWindow();
    if (window == watchedWindow_) return;
    QObject::disconnect(windowScreenConnection_);
    watchedWindow_ = window;
    if (!window) return;
    windowScreenConnection_ = QObject::connect(window, &QWindow::screenChanged, this, [this](QScreen*) {
      if (shuttingDown_) return;
#ifdef Q_OS_WIN
      vblankThisRun_ = true;
#endif
      restartIfRunning();
    });
  }

  void restartIfRunning() {
    if (!shuttingDown_ && isRunning()) begin();
  }

  // Paces the motion that is starting by the screen it will be seen on.
  void begin() {
    end();
    if (shuttingDown_) return;
    watchActiveWindow();
    QWindow* window = activeWindow();
    pacedScreen_ = window ? window->screen() : nullptr;
#ifdef Q_OS_WIN
    pacedMonitor_ = activeMonitor();
#endif
    const double rate = activeRefreshRate();
    const bool fast = rate > kStockRefreshRate;
#ifdef Q_OS_WIN
    if (fast && vblankAvailable_ && vblankThisRun_ && waiter_) {
      waiter_->resume(pacedMonitor_);
      patience_.start();
      return;
    }
#endif
    timer_.setInterval(fast ? std::chrono::nanoseconds(std::llround(1e9 / rate))
                            : std::chrono::nanoseconds(kStockInterval));
    timer_.start();
  }

  void end() {
    timer_.stop();
#ifdef Q_OS_WIN
    patience_.stop();
    if (waiter_) waiter_->pause();
#endif
  }

  QChronoTimer timer_;
  QPointer<QWindow> watchedWindow_;
  QPointer<QScreen> pacedScreen_;
  QMetaObject::Connection windowScreenConnection_;
  QVector<QMetaObject::Connection> connections_;
  bool installed_ = false;
  bool shuttingDown_ = false;
#ifdef Q_OS_WIN
  QTimer patience_;
  VBlankWaiter* waiter_ = nullptr;
  HMONITOR pacedMonitor_ = nullptr;
  bool vblankAvailable_ = true;
  bool vblankThisRun_ = true;
#endif
};

QPointer<DisplayAnimationDriver> gDriver;
bool gPostRoutineRegistered = false;

void uninstallFromPostRoutine() {
  gPostRoutineRegistered = false;
  display_animation_driver::uninstall();
}

}  // namespace

namespace display_animation_driver {

void install() {
  if (!qApp || QCoreApplication::closingDown() || gDriver) return;
  auto* created = new DisplayAnimationDriver;
  created->setParent(qApp);
  gDriver = created;
  created->trackConnection(QObject::connect(qApp, &QCoreApplication::aboutToQuit, created, [] { uninstall(); }));
  if (!gPostRoutineRegistered) {
    gPostRoutineRegistered = true;
    qAddPostRoutine(&uninstallFromPostRoutine);
  }
  created->installDriver();
}

void uninstall() {
  DisplayAnimationDriver* driver = gDriver.data();
  if (!driver) return;
  gDriver.clear();
  driver->shutdown(false);
  if (!QCoreApplication::closingDown()) driver->deleteLater();
}

}  // namespace display_animation_driver
