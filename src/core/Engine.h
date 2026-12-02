// FlowScale — engine orchestration: capture -> pace -> framegen -> scale -> present.
//
// Thread rules (docs/ARCHITECTURE.md):
//   * the present thread owns the D3D11 immediate context and every pass;
//   * the UI thread calls Start/Stop/ApplySettings only; Start/Stop also create
//     and destroy the presenter window (it must live on the UI thread);
//   * WGC delivers frames on threadpool threads — they only store a reference
//     and signal an event.
// When the present loop ends on its own (target closed, device lost, capture
// failed) it posts `kMsgEngineExited` to the notify window; the UI then calls
// Stop() — the present thread never joins itself.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>
#include "capture/ICapture.h"
#include "core/PacerMath.h"
#include "core/QualityGovernor.h"
#include "core/ScaleMath.h"
#include "core/Settings.h"
#include "core/Stats.h"
#include "framegen/FrameGen.h"
#include "gfx/Device.h"
#include "gfx/Hud.h"
#include "gfx/Presenter.h"
#include "gfx/VirtualCursor.h"
#include "scaling/ScalerChain.h"

namespace fs {

struct TargetWindow {
    HWND        hwnd = nullptr;
    std::wstring title;
    std::wstring exe;
};

struct MonitorInfo {
    HMONITOR     handle = nullptr;
    std::wstring device;          // \\.\DISPLAYn — stable across runs
    uint32_t     width = 0, height = 0;
    bool         primary = false;
};

class Engine {
public:
    static constexpr UINT kMsgEngineExited = WM_APP + 0x31;
    // Posted when the followed game window moved to another monitor; the UI
    // restarts the engine so the output window is recreated there.
    static constexpr UINT kMsgEngineRestart = WM_APP + 0x32;

    static Engine& I();

    bool Start(HWND target, const Settings& s, HWND notify);
    void Stop();
    bool Running() const { return running_.load(std::memory_order_relaxed); }
    // Why the last session ended by itself (empty when stopped by the user).
    std::wstring ExitReason() const;
    // Why the last Start() failed.
    const std::wstring& StartError() const { return startError_; }

    // UI thread: publish a new settings snapshot; applied on the next tick.
    void ApplySettings(const Settings& s);
    Settings CurrentSettings() const;
    void RequestShaderReload() { shaderReload_.store(true, std::memory_order_relaxed); }

    std::wstring AdapterName() const { return dev_.AdapterName(); }
    LUID         AdapterLuid() const { return dev_.AdapterLuid(); }

    static std::vector<TargetWindow> EnumerateTargets();
    static std::vector<MonitorInfo>  EnumerateMonitors();
    static std::wstring              ExeOfWindow(HWND hwnd);   // process image name, e.g. "game.exe"

    Stats stats;

private:
    Engine() = default;
    void PresentLoop(std::stop_token st);
    bool AllocateForSource(const Settings& s);   // realTex_ + scaler (+ FG) at capture size
    void ApplyLive(const Settings& s);
    void ConfigurePacer(const Settings& s);
    void SyncPacerWithFrameGen(const Settings& s);   // reset pacer when FG history was lost
    FgQuality EffectiveQuality(const Settings& s) const {
        return s.autoQuality ? FgQuality(governor_.Level()) : s.fgQuality;
    }
    void WaitForWork(double deadline, bool polled);
    void ExitLoop(const std::wstring& why);

    Device            dev_;
    std::unique_ptr<ICapture> capture_;
    Presenter         presenter_;
    Hud               hud_;
    ScalerChain       scaler_;
    FrameGen          frameGen_;
    FramePacer        pacer_;
    QualityGovernor   governor_;
    GpuTimer          gpuFrame_, gpuFlow_;
    VirtualCursor     vcursor_;

    CPtr<ID3D11Texture2D> realTex_;   // latest real frame at capture size/format
    uint32_t    capW_ = 0, capH_ = 0;
    DXGI_FORMAT capFmt_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    OutRect     outRect_{};
    bool        fgReady_ = false;     // frameGen_ allocated for the current source
    bool        hdr_ = false;         // FP16 scRGB pipeline (HDR output monitor + setting)
    uint32_t    fgGeneration_ = 0;    // last FrameGen::Generation() the pacer was synced to

    HANDLE      timer_ = nullptr;     // high-resolution waitable timer (present thread)
    HWND        notify_ = nullptr;
    HWND        target_ = nullptr;
    HMONITOR    outMonitor_ = nullptr;
    bool        followTarget_ = true;

    std::jthread      presentThread_;
    std::atomic<bool> running_{ false };
    std::atomic<bool> shaderReload_{ false };
    std::atomic<uint64_t> settingsVersion_{ 0 };
    mutable std::mutex settingsMtx_;
    Settings          settings_;
    mutable std::mutex exitMtx_;
    std::wstring      exitReason_;
    std::wstring      startError_;
};

} // namespace fs
