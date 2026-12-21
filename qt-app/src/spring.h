// Springs for everything in the app that moves.
//
// The spring maths and the named presets are ported from Rune's rune-motion
// crate (https://github.com/anomalyco/rune, crates/rune-motion/src/spring.rs,
// layer.rs and tokens.rs), MIT licensed:
//
//   Copyright (c) 2026 Anomaly
//   Permission is hereby granted, free of charge, to any person obtaining a
//   copy of this software and associated documentation files (the
//   "Software"), to deal in the Software without restriction, including
//   without limitation the rights to use, copy, modify, merge, publish,
//   distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the
//   following conditions: The above copyright notice and this permission
//   notice shall be included in all copies or substantial portions of the
//   Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND.
//
// (The full text is installer/qt-licenses/Rune-MIT.txt.)
//
// A spring is described the way people tune it, by a perceptual duration and
// a bounce (SwiftUI's Spring(duration:bounce:)), and solved in closed form:
// its position and velocity are exact at any time, so a frame samples it
// rather than stepping it, and a motion given a new target part way through
// carries on from where it is and how fast it is going instead of starting
// over. Every motion runs on Qt's one animation timer, which stops when
// nothing moves, so an idle window costs no CPU.
#pragma once

#include <QAbstractAnimation>
#include <QElapsedTimer>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QVariantAnimation>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utility>

#include <QCoreApplication>
#include <QVariant>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

// Off when the system asks for reduced motion: then everything that would
// move is where it belongs at once.
inline bool surfaceMotionEnabled() {
#ifdef VELLORA_CHROME_UI_TEST_HOOKS
  const QVariant override = qApp->property("velloraTestSurfaceMotion");
  if (override.isValid()) return override.toBool();
#endif
#ifdef Q_OS_WIN
  BOOL enabled = TRUE;
  if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) return enabled;
#endif
  return true;
}

namespace motion {

struct Spring {
  // Seconds: the undamped period, SwiftUI's `duration`.
  double duration = 0.3;
  // -1 < bounce < 1: 0 is critically damped, above 0 overshoots, below 0 is
  // overdamped.
  double bounce = 0.0;
  double omega() const { return 2.0 * M_PI / duration; }
  double zeta() const { return bounce >= 0 ? 1.0 - bounce : 1.0 / (1.0 + bounce); }
};

// Rune's shared motion tokens (rune-motion tokens.rs). Plain names are the
// enter springs, *Exit the shorter ones for leaving and closing.
// Pointer-tied: takes the edge off a jump without lagging the hand.
inline constexpr Spring kInstant{0.1, 0.0};
// Small controls answering a click: indicators, thumbs.
inline constexpr Spring kSnap{0.25, 0.0};
inline constexpr Spring kSnapExit{0.2, 0.0};
// The default state change. Arrives and stops, no drama.
inline constexpr Spring kSettle{0.3, 0.0};
inline constexpr Spring kSettleExit{0.24, 0.0};
// Layout moving out of the way: siblings sliding into a gap, rows resizing.
inline constexpr Spring kReflow{0.4, 0.0};
inline constexpr Spring kReflowExit{0.32, 0.0};
// Big surfaces travelling: drawers, sheets, pages.
inline constexpr Spring kGlide{0.32, 0.0};
inline constexpr Spring kGlideExit{0.26, 0.0};
// One shape becoming another: a menu out of the point that opened it.
inline constexpr Spring kMorph{0.3, 0.16};
inline constexpr Spring kMorphExit{0.27, 0.08};
// A release with a little life in it, for presses and confirmations.
inline constexpr Spring kPop{0.25, 0.15};
inline constexpr Spring kPopExit{0.2, 0.05};
// Slow reveals the eye should follow, never utility UI.
inline constexpr Spring kDrift{0.85, 0.0};

// Below these the rest of a motion is invisible: a fraction (opacity, a 0..1
// progress) and a pixel distance. The speed threshold is ten times either,
// per second, as in Rune.
inline constexpr double kFractionEpsilon = 1.0 / 512;
inline constexpr double kPixelEpsilon = 0.25;

// One spring segment of one scalar: offset(t) from its target, decaying to 0
// (rune-motion layer.rs, the spring kinds).
class Segment {
 public:
  // At rest: contributes nothing.
  Segment() = default;

  // Leaves `offset` (position - target) with velocity `velocity`; `end` is
  // when both stay below `eps` (and 10 * eps per second) for good.
  Segment(const Spring& spring, double offset, double velocity, double eps) {
    if (!std::isfinite(offset) || !std::isfinite(velocity) || (offset == 0 && velocity == 0)) return;
    const double omega = spring.omega();
    const double zeta = spring.zeta();
    if (!(omega > 0) || !(zeta > 0) || !std::isfinite(omega) || !std::isfinite(zeta)) return;
    const double a = offset;
    if (std::abs(zeta - 1.0) < 1e-4) {
      const double b = velocity + omega * a;
      kind_ = Kind::Critical;
      c_ = {a, b, b - omega * a, -omega * b, omega, 0};
    } else if (zeta < 1.0) {
      const double sigma = zeta * omega;
      const double wd = omega * std::sqrt(1.0 - zeta * zeta);
      const double b = (velocity + sigma * a) / wd;
      kind_ = Kind::Under;
      c_ = {a, b, b * wd - sigma * a, -a * wd - sigma * b, sigma, wd};
    } else {
      // Rationalised roots avoid cancellation in zeta - sqrt(zeta^2 - 1).
      const double sum = zeta + std::sqrt(zeta * zeta - 1.0);
      const double r1 = -omega / sum;
      const double r2 = -omega * sum;
      const double inverse = 1.0 / (r1 - r2);
      kind_ = Kind::Over;
      c_ = {(velocity - r2 * a) * inverse, (r1 * a - velocity) * inverse, r1, r2, 0, 0};
    }
    if (!std::all_of(c_.begin(), c_.end(), [](double v) { return std::isfinite(v); })) {
      kind_ = Kind::Rest;
      return;
    }
    end_ = settleAfter(eps, eps * 10.0);
    if (end_ <= 0) kind_ = Kind::Rest;
  }

  bool resting() const { return kind_ == Kind::Rest; }
  // Seconds after its start until it is settled.
  double end() const { return kind_ == Kind::Rest ? 0 : end_; }

  // (offset, velocity) `t` seconds after its start; exactly (0, 0) once settled.
  std::pair<double, double> sample(double t) const {
    if (kind_ == Kind::Rest || t >= end_) return {0, 0};
    t = std::max(0.0, t);
    const auto& c = c_;
    switch (kind_) {
      case Kind::Under: {
        const double e = std::exp(-c[4] * t);
        const double s = std::sin(c[5] * t), co = std::cos(c[5] * t);
        return {e * (c[0] * co + c[1] * s), e * (c[2] * co + c[3] * s)};
      }
      case Kind::Critical: {
        const double e = std::exp(-c[4] * t);
        return {(c[0] + c[1] * t) * e, (c[2] + c[3] * t) * e};
      }
      case Kind::Over: {
        const double e1 = std::exp(c[2] * t), e2 = std::exp(c[3] * t);
        return {c[0] * e1 + c[1] * e2, c[0] * c[2] * e1 + c[1] * c[3] * e2};
      }
      case Kind::Rest:
        break;
    }
    return {0, 0};
  }

 private:
  enum class Kind { Rest, Under, Critical, Over };

  static constexpr double kMaxSettle = 120.0;

  // Smallest t >= 0 with ok(t), for a predicate that stays true once true.
  template <typename Ok>
  static double bisect(Ok ok, double scale) {
    if (ok(0.0)) return 0.0;
    double hi = std::max(scale, 1e-3);
    while (!ok(hi)) {
      hi *= 2;
      if (hi > kMaxSettle) return kMaxSettle;
    }
    double lo = 0;
    for (int i = 0; i < 40; ++i) {
      const double mid = 0.5 * (lo + hi);
      (ok(mid) ? hi : lo) = mid;
    }
    return hi;
  }

  double settleAfter(double ep, double ev) const {
    const auto& c = c_;
    double t = 0;
    switch (kind_) {
      case Kind::Under: {
        // Envelopes: |offset| <= hypot(A, B) e^-st, |v| <= hypot(C, D) e^-st.
        const double tau = std::max(std::log(std::hypot(c[0], c[1]) / ep), std::log(std::hypot(c[2], c[3]) / ev));
        t = tau / c[4];
        break;
      }
      case Kind::Critical: {
        // (a + bt) e^-wt: its remaining maximum is at t or at its one extremum.
        const double omega = c[4];
        auto tail = [omega](double a, double b, double t) {
          auto at = [&](double s) { return std::abs((a + b * s) * std::exp(-omega * s)); };
          const double extremum = b == 0 ? -1.0 : 1.0 / omega - a / b;
          return std::max(at(t), extremum > t ? at(extremum) : 0.0);
        };
        t = bisect([&](double s) { return tail(c[0], c[1], s) <= ep && tail(c[2], c[3], s) <= ev; }, 1.0 / omega);
        break;
      }
      case Kind::Over: {
        const double r1 = c[2], r2 = c[3];
        auto tail = [r1, r2](double a, double b, double t) {
          auto at = [&](double s) { return std::abs(a * std::exp(r1 * s) + b * std::exp(r2 * s)); };
          double peak = at(t);
          if (a != 0 && b != 0 && r1 < 0 && r2 < r1) {
            const double ratio = -(b * r2) / (a * r1);
            if (ratio > 0 && std::isfinite(ratio)) {
              const double extremum = std::log(ratio) / (r1 - r2);
              if (extremum > t) peak = std::max(peak, at(extremum));
            }
          }
          return peak;
        };
        t = bisect([&](double s) { return tail(c[0], c[1], s) <= ep && tail(c[0] * r1, c[1] * r2, s) <= ev; },
                   -1.0 / r1);
        break;
      }
      case Kind::Rest:
        break;
    }
    return std::isnan(t) ? kMaxSettle : std::clamp(t, 0.0, kMaxSettle);
  }

  Kind kind_ = Kind::Rest;
  std::array<double, 6> c_{};
  double end_ = 0;
};

// One value that moves on a spring. Its clock is the caller's: seconds on
// any monotonic scale, the same for every call.
class Lane {
 public:
  Lane() = default;
  explicit Lane(double value) : target_(value) {}

  double target() const { return target_; }
  bool moving(double now) const { return !segment_.resting() && now - start_ < segment_.end(); }
  double value(double now) const { return target_ + segment_.sample(now - start_).first; }
  double velocity(double now) const { return segment_.sample(now - start_).second; }
  // When it settles, on the caller's clock (its start time when resting).
  double settlesAt() const { return start_ + segment_.end(); }

  // Rests at `value` at once.
  void jump(double value) {
    target_ = value;
    segment_ = Segment();
  }

  // Heads for `target` from exactly where it is and how fast it moves at
  // `now`, so a change of target part way never jumps or stops dead.
  void retarget(double now, double target, const Spring& spring, double eps) {
    const double x = value(now);
    const double v = velocity(now);
    start_ = now;
    target_ = target;
    segment_ = Segment(spring, x - target, v, eps);
  }

  // Starts from `offset` away from `target` (FLIP: the value it shows is
  // where it was, the target where it now belongs), keeping `velocity`.
  void settleFrom(double now, double target, double offset, double velocity, const Spring& spring, double eps) {
    start_ = now;
    target_ = target;
    segment_ = Segment(spring, offset, velocity, eps);
  }

 private:
  double target_ = 0;
  double start_ = 0;
  Segment segment_;
};

// Seconds on one monotonic clock shared by every lane in the app.
inline double now() {
  static const QElapsedTimer clock = [] {
    QElapsedTimer timer;
    timer.start();
    return timer;
  }();
  return clock.nsecsElapsed() / 1e9;
}

// A QVariantAnimation whose value follows a spring: animateTo() heads for a
// new target from the current value and velocity, so it may be called again
// at any time. Its valueChanged and finished signals, state(), endValue() and
// stop() behave as a QVariantAnimation's, so code (and tests) watching one
// work with it unchanged. Under reduced motion it jumps, still emitting
// valueChanged and finished.
class SpringAnimation : public QVariantAnimation {
 public:
  explicit SpringAnimation(QObject* parent = nullptr, Spring spring = kSettle, double eps = kFractionEpsilon)
      : QVariantAnimation(parent), spring_(spring), eps_(eps) {
    setEasingCurve(QEasingCurve::Linear);
    setStartValue(0.0);
    setEndValue(0.0);
  }

  void setSpring(const Spring& spring) { spring_ = spring; }
  const Spring& spring() const { return spring_; }
  void setEpsilon(double eps) { eps_ = eps; }

  // Where it is now and how fast it moves (units per second).
  double value() const { return lane_.value(elapsed()); }
  double velocity() const { return lane_.velocity(elapsed()); }
  double target() const { return lane_.target(); }

  // Rests at `value` without a signal (its starting point before a motion).
  void setValueNow(double value) {
    ++runGeneration_;
    stop();
    lane_.jump(value);
  }

  // Heads for `target` with `spring` (the animation's own when none).
  void animateTo(double target, const Spring* spring = nullptr) { run(target, spring ? *spring : spring_, true); }
  void animateTo(double target, const Spring& spring) { run(target, spring, true); }
  // From `from` to `to`: a fresh motion from rest.
  void animate(double from, double to) {
    setValueNow(from);
    run(to, spring_, true);
  }
  // From `from`, already moving at `velocity` (units per second), to `to`:
  // picks up a motion another animation was making.
  void animateFrom(double from, double velocity, double to) {
    stop();
    lane_.jump(from);
    run(to, spring_, true, velocity);
  }
  // Ends at `target` now, emitting valueChanged and finished.
  void jumpTo(double target) { run(target, spring_, false); }

 protected:
  QVariant interpolated(const QVariant&, const QVariant&, qreal) const override {
    return lane_.value(configuring_ ? 0.0 : elapsed());
  }

 private:
  double elapsed() const { return state() == QAbstractAnimation::Stopped ? 1e9 : currentTime() / 1000.0; }

  void run(double target, const Spring& spring, bool motion, double carried = 0) {
    const quint64 generation = ++runGeneration_;
    const double t = elapsed();
    const double x = lane_.value(t);
    const double v = lane_.velocity(t) + carried;
    stop();
    lane_.settleFrom(0, target, x - target, v, spring, eps_);
    const bool moves = motion && surfaceMotionEnabled() && lane_.moving(0);
    if (!moves) lane_.jump(target);
    const QPointer<SpringAnimation> self(this);
    {
      // Configuring start/end/duration on a stopped QVariantAnimation can
      // sample interpolated() with a stale time (or Stopped -> 1e9) and emit
      // valueChanged(target) before start() resets to the start value.
      const QScopedValueRollback<bool> configuring(configuring_, true);
      const QSignalBlocker blocker(this);
      setStartValue(x);
      setEndValue(target);
      // One millisecond past the settling time, so the last frame lands on
      // the target exactly.
      setDuration(moves ? int(std::ceil(lane_.settlesAt() * 1000.0)) + 1 : 0);
      setCurrentTime(0);
    }
    if (!moves && currentValue().isValid() && currentValue() == QVariant(target)) {
      emit valueChanged(QVariant(target));
      if (!self || runGeneration_ != generation) return;
    }
    start();
  }

  Spring spring_;
  double eps_;
  Lane lane_;
  quint64 runGeneration_ = 0;
  bool configuring_ = false;
};

// Drives a set of lanes owned by a widget: each frame of Qt's animation timer
// calls `frame` with the shared clock's time until it returns false (nothing
// moves any more), then stops, so an idle widget wakes nothing.
class SpringClock : public QAbstractAnimation {
 public:
  SpringClock(QObject* parent, std::function<bool(double)> frame)
      : QAbstractAnimation(parent), frame_(std::move(frame)) {}
  int duration() const override { return -1; }
  // Starts the frames if they are not running.
  void wake() {
    if (state() != QAbstractAnimation::Running) start();
  }

 protected:
  void updateCurrentTime(int) override {
    if (!frame_(now())) stop();
  }

 private:
  std::function<bool(double)> frame_;
};

}  // namespace motion
