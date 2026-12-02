// FlowScale — output geometry (pure math; unit-tested on every OS).
//
// Given the captured source size and the monitor size, computes the
// destination rectangle the scaler renders into. The rest of the monitor is
// cleared to black (letter/pillar-boxing).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fs {

struct OutRect { uint32_t x = 0, y = 0, w = 0, h = 0; };

// mode: 0 = Fit (keep aspect), 1 = Stretch, 2 = Integer, 3 = Custom factor.
inline OutRect ComputeOutputRect(uint32_t srcW, uint32_t srcH, uint32_t monW, uint32_t monH,
                                 int mode, float customFactor) {
    OutRect r;
    if (!srcW || !srcH || !monW || !monH) return r;
    double w = monW, h = monH;
    switch (mode) {
    case 1:                       // Stretch
        break;
    case 2: {                     // Integer: largest whole multiple that fits (min 1)
        const uint32_t k = std::max<uint32_t>(1, std::min(monW / srcW, monH / srcH));
        w = double(srcW) * k; h = double(srcH) * k;
        break;
    }
    case 3: {                     // Custom factor, clamped to what fits (aspect kept)
        const double fit = std::min(double(monW) / srcW, double(monH) / srcH);
        const double f = std::clamp(double(customFactor), 0.1, fit);
        w = std::floor(srcW * f + 0.5); h = std::floor(srcH * f + 0.5);
        break;
    }
    default: {                    // Fit
        const double f = std::min(double(monW) / srcW, double(monH) / srcH);
        w = std::floor(srcW * f + 0.5); h = std::floor(srcH * f + 0.5);
        break;
    }
    }
    r.w = std::clamp<uint32_t>(uint32_t(w), 1, monW);
    r.h = std::clamp<uint32_t>(uint32_t(h), 1, monH);
    r.x = (monW - r.w) / 2;
    r.y = (monH - r.h) / 2;
    return r;
}

} // namespace fs
