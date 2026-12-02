// FlowScale — GPU-budget quality governor (pure logic; unit-tested on every OS).
//
// FlowScale shares the GPU with the game it is scaling. The governor keeps
// FlowScale's own GPU time under a budget (a fraction of every second of GPU
// time) by stepping the frame-generation quality preset down, and back up
// toward the user's chosen maximum when there is clear headroom.
//
// Inputs come from D3D11 timestamp queries, once per stats window:
//   load = (gpuMsPerOutput * outputFps + gpuMsPerFlow * realFps) / 1000
// = fraction of wall-clock time the GPU spends on FlowScale work.
//
// Hysteresis: drop after `dropWindows` consecutive windows over budget; rise
// after `riseWindows` consecutive windows under `riseFraction` of the budget
// (the estimate for the higher preset is unknown, so rising is cautious).
#pragma once
#include <algorithm>

namespace fs {

class QualityGovernor {
public:
    struct Config {
        double budget = 0.25;          // FlowScale may use up to 25 % of GPU time
        double riseFraction = 0.45;    // rise only below 45 % of the budget
        int    dropWindows = 2;        // ~1 s at a 0.5 s stats window
        int    riseWindows = 8;        // ~4 s
    };

    QualityGovernor() = default;
    explicit QualityGovernor(const Config& c) : cfg_(c) {}

    // maxLevel: the user's preset (0 = Performance, 1 = Balanced, 2 = Quality).
    // Resets the effective level to it.
    void Reset(int maxLevel) {
        max_ = std::clamp(maxLevel, 0, 2);
        level_ = max_;
        over_ = under_ = 0;
    }

    // Feed one stats window. Returns true when the effective level changed.
    bool Update(double gpuMsPerOutput, double outputFps, double gpuMsPerFlow, double realFps) {
        if (outputFps <= 0.0 && realFps <= 0.0) return false;       // idle: no information
        load_ = (std::max(0.0, gpuMsPerOutput) * std::max(0.0, outputFps) +
                 std::max(0.0, gpuMsPerFlow) * std::max(0.0, realFps)) / 1000.0;
        if (load_ > cfg_.budget) {
            under_ = 0;
            if (++over_ >= cfg_.dropWindows && level_ > 0) { --level_; over_ = 0; return true; }
        } else if (load_ < cfg_.budget * cfg_.riseFraction) {
            over_ = 0;
            if (++under_ >= cfg_.riseWindows && level_ < max_) { ++level_; under_ = 0; return true; }
        } else {
            over_ = under_ = 0;                                       // in the comfort band
        }
        return false;
    }

    int    Level() const { return level_; }
    int    MaxLevel() const { return max_; }
    double Load() const { return load_; }

private:
    Config cfg_{};
    int    max_ = 2, level_ = 2;
    int    over_ = 0, under_ = 0;
    double load_ = 0.0;
};

} // namespace fs
