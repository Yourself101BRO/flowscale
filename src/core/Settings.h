// FlowScale — user settings model + JSON persistence.
#pragma once
#include <cstdint>
#include <string>
// Platform-neutral on purpose: the portable unit tests include this header.

namespace fs {

enum class ScaleAlgo { Nearest, Bilinear, SharpBilinear, Lanczos3, FS1, FSR1, UserShader };
// How the captured image is fitted to the monitor.
enum class ScaleMode { Fit, Stretch, Integer, Custom };
// Off; Fixed = `fgMultiplier` outputs per real frame; Adaptive = fill the display
// refresh (or fpsCap when set) whatever the source rate is.
enum class FgMode    { Off, Fixed, Adaptive };
enum class FgQuality { Performance, Balanced, Quality };

struct Settings {
    ScaleAlgo  algo       = ScaleAlgo::Lanczos3;
    ScaleMode  scaleMode  = ScaleMode::Fit;
    float      scaleFactor = 1.5f;        // ScaleMode::Custom: output = source * factor (centered)
    FgMode     fgMode     = FgMode::Off;
    int        fgMultiplier = 2;          // FgMode::Fixed: 2..8 outputs per real frame
    FgQuality  fgQuality  = FgQuality::Balanced;
    bool       predictive = false;        // extrapolate past the newest frame (lowest latency)
    float      casAmount  = 0.30f;        // pre-sharpen 0..1
    float      rcasAmount = 0.40f;        // post-sharpen after scaling 0..1
    float      artifactSuppression = 0.50f; // 0..1: clamps flow + occlusion strength
    bool       showHud    = true;
    bool       allowTearing = false;      // VRR / tearing present (Present(0, ALLOW_TEARING))
    bool       hudProtect = true;         // FG: keep static HUD / text unwarped
    bool       virtualCursor = false;     // EXPERIMENTAL: map the cursor for windowed games (hides the system cursor)
    bool       autoQuality = true;        // FG: lower flow quality when FlowScale's GPU time exceeds its budget
    bool       hdrPass    = false;        // HDR: FP16 scRGB pipeline when the output monitor is in HDR mode
    int        fpsCap     = 0;            // 0 = none; Adaptive FG: output target (0 = refresh)
    std::wstring gpuAdapter;              // processing GPU (Device::EnumerateAdapters key); empty = automatic
    std::wstring outputMonitor;           // display device name (e.g. \\.\DISPLAY2); empty = follow the game window
    std::wstring userShaderName;          // file in shaders/user (when algo == UserShader)

    // Target descriptor (what we capture).
    void*      targetHwnd = nullptr;      // HWND (opaque here to keep the header portable)
    std::wstring targetTitle;
    std::wstring targetExe;

    // ---- serialization (nlohmann-based, implemented in Settings.cpp) ----
    std::string ToJson() const;
    void        FromJson(const std::string& text);

    // ---- conversions for the UI layer ----
    static const wchar_t* AlgoName(ScaleAlgo a);
    static const wchar_t* ScaleModeName(ScaleMode m);
    static const wchar_t* FgQualityName(FgQuality q);
    // Short label for the HUD / status ("Off", "x3", "Adaptive").
    std::wstring FgLabel() const;

    // The frame-generation combo is one flat list: Off, x2..x6, x8, Adaptive.
    static int            FgChoiceCount();
    static const wchar_t* FgChoiceName(int i);
    void                  SetFgChoice(int i);
    int                   FgChoice() const;
};

} // namespace fs
