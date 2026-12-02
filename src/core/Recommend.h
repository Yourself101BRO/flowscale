// FlowScale — recommended settings from hardware and the selected game
// (pure; unit-tested on every OS).
//
// These are reasoned starting points, NOT measurements: each choice comes with
// a short human-readable reason that the UI shows. The user can change
// anything afterwards; Auto quality then keeps GPU cost in check at runtime.
#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include "core/Settings.h"

namespace fs {

struct HardwareInfo {
    std::wstring gpuName;
    uint64_t     vramBytes = 0;          // dedicated video memory
    uint32_t     vendorId = 0;           // 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
    double       refreshHz = 60.0;
    uint32_t     monitorW = 0, monitorH = 0;
    bool         monitorHdr = false;
    uint32_t     sourceW = 0, sourceH = 0;   // selected window (0 = unknown)
    double       sourceFps = 0.0;            // measured while running (0 = unknown)
};

struct Recommendation {
    Settings settings;
    std::vector<std::wstring> reasons;
};

inline bool IsDiscreteGpu(const HardwareInfo& h) {
    // Integrated GPUs report little or no dedicated memory.
    return h.vramBytes >= (2ull << 30) && (h.vendorId == 0x10DE || h.vendorId == 0x1002 || h.vendorId == 0x8086);
}

inline Recommendation RecommendSettings(const HardwareInfo& h, const Settings& base) {
    Recommendation r;
    Settings& s = r.settings;
    s = base;
    s.scaleMode = ScaleMode::Fit;

    // ---- upscaler -----------------------------------------------------------
    double factor = 0.0;
    if (h.sourceW && h.sourceH && h.monitorW && h.monitorH)
        factor = std::min(double(h.monitorW) / h.sourceW, double(h.monitorH) / h.sourceH);
    if (factor >= 2.0 && h.sourceW <= 960 && h.sourceH <= 600) {
        s.algo = ScaleAlgo::Nearest; s.scaleMode = ScaleMode::Integer; s.casAmount = 0; s.rcasAmount = 0;
        r.reasons.push_back(L"Small source scaled \\u2265 2\\u00D7: integer scaling with Nearest keeps pixel art crisp");
    } else if (factor >= 1.25) {
        s.algo = ScaleAlgo::FSR1; s.casAmount = 0; s.rcasAmount = 0.25f;
        r.reasons.push_back(L"Upscaling \\u2265 1.25\\u00D7: AMD FSR 1 with light RCAS sharpening");
    } else if (factor > 0.0) {
        s.algo = ScaleAlgo::Lanczos3; s.casAmount = 0; s.rcasAmount = 0.15f;
        r.reasons.push_back(L"Near-native size: Lanczos 3 with very light sharpening");
    } else {
        s.algo = ScaleAlgo::FSR1; s.rcasAmount = 0.25f;
        r.reasons.push_back(L"Source size unknown: AMD FSR 1 (pick a window for a better choice)");
    }

    // ---- frame generation -----------------------------------------------------
    const double R = std::max(1.0, h.refreshHz);
    if (h.sourceFps > 1.0) {
        const double ratio = R / h.sourceFps;
        const int m = int(std::lround(ratio));
        if (ratio < 1.4) {
            s.fgMode = FgMode::Off;
            r.reasons.push_back(L"Game already near the refresh rate: frame generation off (no gain, only latency)");
        } else if (m >= 2 && m <= 8 && std::fabs(ratio - m) < 0.08 * m) {
            s.fgMode = FgMode::Fixed; s.fgMultiplier = std::min(m, 8);
            r.reasons.push_back(L"Refresh is a clean multiple of the game's fps: fixed x" + std::to_wstring(s.fgMultiplier));
        } else {
            s.fgMode = FgMode::Adaptive;
            r.reasons.push_back(L"Refresh is not a clean multiple of the game's fps: Adaptive fills the refresh rate");
        }
    } else if (R >= 100.0) {
        s.fgMode = FgMode::Adaptive;
        r.reasons.push_back(L"High-refresh display: Adaptive frame generation (fills the refresh rate)");
    } else {
        s.fgMode = FgMode::Off;
        r.reasons.push_back(L"60 Hz-class display: frame generation off by default (turn on x2 for games under ~35 fps)");
    }
    s.fgQuality = IsDiscreteGpu(h) ? (h.vramBytes >= (6ull << 30) ? FgQuality::Quality : FgQuality::Balanced)
                                   : FgQuality::Performance;
    r.reasons.push_back(IsDiscreteGpu(h) ? L"Dedicated GPU: higher flow quality (Auto quality lowers it if needed)"
                                         : L"Integrated GPU: Performance flow quality");
    s.autoQuality = true;
    s.hudProtect = true;
    s.predictive = false;

    // ---- display ----------------------------------------------------------------
    s.hdrPass = h.monitorHdr;
    if (h.monitorHdr) r.reasons.push_back(L"Monitor is in HDR mode: HDR output on");
    s.allowTearing = false;
    r.reasons.push_back(L"VRR/tearing left off: Windows cannot tell whether your display supports VRR");
    return r;
}

} // namespace fs
