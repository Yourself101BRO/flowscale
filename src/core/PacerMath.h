// FlowScale — frame pacing scheduler (pure math, no OS dependencies).
//
// Display-side frame generation model
// -----------------------------------
// Source frames k arrive asynchronously at times a_k. When frame k arrives we
// know both ends of the segment (k-1 -> k), so we can interpolate inside it.
// Each segment is presented as M outputs:
//
//     output i (i = 1..M) at time  a_k + (i-1) * S / M     with  t_i = i / M
//
// where S is the smoothed source interval and t is the interpolation position
// between frame k-1 (t = 0) and frame k (t = 1). Output M (t = 1) IS the real
// frame k. The first generated output is shown on arrival, so the added
// latency is (M-1)/M of a source interval — the minimum possible for
// interpolation — and the output cadence is uniform (S / M) across segment
// boundaries when the source is steady.
//
//   * Fixed mode    : M = multiplier (2..8), outputs at the scheduled times.
//   * Adaptive mode : the display drives the clock (every vblank / target Hz
//                     tick). t = (now - a_k) / S + 1 / M_eff with
//                     M_eff = targetHz * S, so any source rate fills any
//                     refresh rate. The real frame is shown once t >= 1.
//   * Extrapolate   : "predictive" lowest-latency mode. The real frame k is
//                     shown on arrival (t = 1), then outputs extrapolate past
//                     it (t in (1, 1 + maxExtrapolation]).
//   * Off (M = 1)   : the real frame is shown once, on arrival.
//
// Discontinuities (a pause, a loading screen, a static window that delivered
// no frames) are detected from the arrival gap; such a segment is not
// interpolated — the new frame is shown immediately as Real.
//
// The scheduler never emits two outputs for one step, and never emits
// anything after the segment's real frame until the next arrival (the swap
// chain keeps scanning out the last image), so it cannot create duplicate
// presents that would look like stutter.
//
// Dependency-free on purpose: unit-tested on every OS (tests/math_tests.cpp)
// and used verbatim by the present thread.
#pragma once
#include <algorithm>
#include <cmath>
#include <limits>

namespace fs {

struct TickDecision {
    enum class Kind { Skip, Real, Generated };
    Kind   kind = Kind::Skip;
    double t = 0.0;      // Generated: position between prev (0) and cur (1); >1 extrapolates
};

struct PacerConfig {
    enum class Mode { Off, Fixed, Adaptive };
    Mode   mode = Mode::Off;
    int    multiplier = 2;           // Fixed: outputs per source frame (2..8)
    double targetHz = 0.0;           // Adaptive: output rate the display delivers
    bool   extrapolate = false;      // "predictive": show real on arrival, then extrapolate
    double maxExtrapolation = 0.5;   // cap for t - 1 in extrapolate mode
};

class FramePacer {
public:
    static constexpr double kInf = std::numeric_limits<double>::infinity();

    FramePacer() = default;
    explicit FramePacer(const PacerConfig& c) { Configure(c); }

    // Safe to call at any time; keeps the interval estimate and arrival history.
    void Configure(const PacerConfig& c) {
        cfg_ = c;
        cfg_.multiplier = std::clamp(cfg_.multiplier, 2, 8);
        cfg_.maxExtrapolation = std::clamp(cfg_.maxExtrapolation, 0.0, 1.0);
        // A mode change mid-segment simply finishes the segment under the new
        // rules: steps already emitted are never re-emitted.
    }
    const PacerConfig& Config() const { return cfg_; }

    void Reset() { *this = FramePacer(cfg_); }

    // A new source frame was observed at monotonic time `arrival` (seconds).
    void OnSourceFrame(double arrival) {
        if (count_ > 0) {
            const double dt = arrival - last_;
            if (dt <= 0.0) {                     // duplicate/out-of-order timestamp
                discontinuity_ = true;
            } else if (interval_ <= 0.0) {       // first interval: seed the estimate
                interval_ = dt;
                discontinuity_ = false;
            } else if (dt > kGapFactor * interval_ || dt < interval_ / kGapFactor) {
                // Stall / pause / burst: don't interpolate across it. Re-seed the
                // estimate only after a real rate change (two consistent intervals).
                discontinuity_ = true;
                if (pendingRate_ > 0.0 && std::fabs(dt - pendingRate_) < 0.25 * pendingRate_) {
                    interval_ = dt;
                    pendingRate_ = 0.0;
                } else {
                    pendingRate_ = dt;
                }
            } else {
                interval_ += kAlpha * (dt - interval_);
                pendingRate_ = 0.0;
                discontinuity_ = false;
            }
        }
        last_ = arrival;
        ++count_;
        step_ = 0;
        segmentDone_ = false;
    }

    // Smoothed source frame interval (seconds), 0 until two frames arrived.
    double IntervalEstimate() const { return interval_; }
    double SourceFps() const { return interval_ > 0.0 ? 1.0 / interval_ : 0.0; }
    double LatestArrival() const { return count_ ? last_ : 0.0; }
    bool   CanInterpolate() const { return count_ >= 2 && interval_ > 0.0 && !discontinuity_; }

    // Fixed/Off modes: the time the next output is due (kInf if nothing is
    // pending until the next source frame). Adaptive mode is display-driven:
    // it returns the current-segment due time of the next tick it would emit.
    double NextDeadline() const {
        if (count_ == 0 || segmentDone_) return kInf;
        if (!Interpolating()) return last_;                       // show real ASAP
        if (cfg_.mode == PacerConfig::Mode::Fixed || cfg_.extrapolate)
            return last_ + double(step_) * interval_ / double(Steps());
        return last_;                                              // adaptive: every tick
    }

    // True when Tick(now) would emit an output (Real or Generated). Uses exactly
    // the same arithmetic as Tick, so a caller can decide whether to block on
    // the swap chain before committing to a present.
    bool Due(double now) const {
        if (count_ == 0 || segmentDone_) return false;
        if (!Interpolating()) return true;
        if (cfg_.mode == PacerConfig::Mode::Fixed || cfg_.extrapolate)
            return DueStep(now) > step_;
        return true;                                               // adaptive: every tick
    }

    // Decide what to show at display time `now`. Advances internal state:
    // call exactly once per presented (or skipped) opportunity.
    TickDecision Tick(double now) {
        if (count_ == 0 || segmentDone_) return {};

        if (!Interpolating()) {                  // Off, first frame, or discontinuity
            segmentDone_ = true;
            return { TickDecision::Kind::Real, 1.0 };
        }

        if (cfg_.extrapolate) {
            // Step 1 shows the real frame immediately; later steps extrapolate.
            const int steps = Steps();
            const int due = DueStep(now);
            if (step_ >= due) return {};
            step_ = due;
            if (step_ >= steps) segmentDone_ = true;              // includes steps == 1
            if (step_ == 1) return { TickDecision::Kind::Real, 1.0 };
            const double t = 1.0 + std::min(cfg_.maxExtrapolation, double(step_ - 1) / steps);
            return { TickDecision::Kind::Generated, t };
        }

        if (cfg_.mode == PacerConfig::Mode::Fixed) {
            const int steps = Steps();
            // Output i (1-based) is due at last_ + (i-1) * S / M.
            const int due = DueStep(now);
            if (step_ >= due) return {};
            // Late? Skip intermediate steps rather than queue a backlog.
            step_ = due;
            if (step_ >= steps) { segmentDone_ = true; return { TickDecision::Kind::Real, 1.0 }; }
            return { TickDecision::Kind::Generated, double(step_) / steps };
        }

        // Adaptive: continuous t driven by the display clock.
        const double mEff = std::max(1.0, cfg_.targetHz * interval_);
        const double t = (now - last_) / interval_ + 1.0 / mEff;
        ++step_;
        if (t >= 1.0 - 1e-6) { segmentDone_ = true; return { TickDecision::Kind::Real, 1.0 }; }
        return { TickDecision::Kind::Generated, std::max(t, 1e-3) };
    }

    // Outputs per segment in the current mode (1 when not interpolating).
    int Steps() const {
        if (!Interpolating()) return 1;
        if (cfg_.mode == PacerConfig::Mode::Fixed) return cfg_.multiplier;
        const double mEff = std::max(1.0, cfg_.targetHz * interval_);
        return std::max(1, int(std::ceil(mEff - 1e-6)));
    }

private:
    // Highest step index (1-based) whose due time is <= now.
    int DueStep(double now) const {
        const int steps = Steps();
        const double phase = (now - last_) / interval_;
        return std::min(steps, 1 + int(std::floor(phase * steps + 1e-9)));
    }
    bool Interpolating() const { return cfg_.mode != PacerConfig::Mode::Off && CanInterpolate(); }

    static constexpr double kAlpha = 0.125;    // interval EMA weight
    static constexpr double kGapFactor = 2.5;  // > 2.5x or < 1/2.5x the estimate = discontinuity

    PacerConfig cfg_{};
    double last_ = 0.0;          // latest arrival
    double interval_ = 0.0;      // smoothed source interval
    double pendingRate_ = 0.0;   // candidate new interval after a rate change
    long long count_ = 0;        // arrivals so far
    int    step_ = 0;            // outputs emitted in the current segment
    bool   segmentDone_ = false; // real frame of this segment already shown
    bool   discontinuity_ = true;
};

} // namespace fs
