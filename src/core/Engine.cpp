#include "core/Engine.h"
#include "util/Common.h"
#include "util/Log.h"
#include "util/Timer.h"
#include <algorithm>
#include <cmath>
#include <dwmapi.h>
#include <psapi.h>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "dwmapi.lib")

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace fs {

Engine& Engine::I() {
    static Engine e;
    return e;
}

// ---------------------------------------------------------------- targets ----
std::wstring Engine::ExeOfWindow(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t path[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::wstring full;
    if (QueryFullProcessImageNameW(proc, 0, path, &len)) full = path;
    CloseHandle(proc);
    const size_t slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? full : full.substr(slash + 1);
}

std::vector<TargetWindow> Engine::EnumerateTargets() {
    std::vector<TargetWindow> out;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<TargetWindow>*>(lp);
        if (!IsWindowVisible(h)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) return TRUE;   // never offer our own windows
        if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        BOOL cloaked = FALSE;                            // skip cloaked UWP ghosts
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
            return TRUE;
        wchar_t title[256]{};
        if (!GetWindowTextW(h, title, 256)) return TRUE;
        if (wcslen(title) < 2) return TRUE;
        list->push_back({ h, title, ExeOfWindow(h) });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));

    std::sort(out.begin(), out.end(), [](const TargetWindow& a, const TargetWindow& b) {
        return a.title < b.title;
    });
    // Whole-desktop target (Desktop Duplication / WGC monitor capture).
    out.push_back({ GetShellWindow(), L"Entire monitor (desktop)", L"" });
    return out;
}

std::vector<MonitorInfo> Engine::EnumerateMonitors() {
    std::vector<MonitorInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<MonitorInfo>*>(lp);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(m, &mi)) {
            MonitorInfo info;
            info.handle = m;
            info.device = mi.szDevice;
            info.width = uint32_t(mi.rcMonitor.right - mi.rcMonitor.left);
            info.height = uint32_t(mi.rcMonitor.bottom - mi.rcMonitor.top);
            info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            list->push_back(info);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

static HMONITOR ResolveOutputMonitor(HWND target, const std::wstring& device) {
    if (!device.empty())
        for (const auto& m : Engine::EnumerateMonitors())
            if (_wcsicmp(m.device.c_str(), device.c_str()) == 0) return m.handle;
    return MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);   // follow / chosen monitor gone
}

// --------------------------------------------------------------- lifecycle ----
bool Engine::Start(HWND target, const Settings& s, HWND notify) {
    if (running_) return true;
    startError_.clear();
    { std::lock_guard<std::mutex> g(exitMtx_); exitReason_.clear(); }
    notify_ = notify;
    if (!IsWindow(target)) { startError_ = L"target window no longer exists"; return false; }

    try {
        if (!dev_.IsValid() || dev_.Lost() || dev_.RequestedAdapter() != s.gpuAdapter) {
            dev_ = Device{};
            if (!dev_.Init(false, false, false, s.gpuAdapter)) { startError_ = L"no Direct3D 11 GPU device"; return false; }
        }
        { std::lock_guard<std::mutex> g(settingsMtx_); settings_ = s; }
        governor_.Reset(int(s.fgQuality));

        // Output first: it decides whether HDR is possible (monitor in HDR mode),
        // and the capture format follows that decision.
        target_ = target;
        followTarget_ = s.outputMonitor.empty();
        outMonitor_ = ResolveOutputMonitor(target, s.outputMonitor);
        if (!presenter_.Init(dev_, outMonitor_, s.hdrPass)) { startError_ = L"could not create the output window"; Stop(); return false; }
        hdr_ = presenter_.HdrActive();
        if (s.hdrPass && !hdr_) LOGW("HDR requested but the output monitor is not in HDR mode: SDR pipeline");
        presenter_.SetHud(&hud_);
        if (!hud_.Init(dev_, presenter_.Width(), presenter_.Height(), presenter_.Format()))
            LOGW("HUD init failed; continuing without overlay");

        capture_ = CreateCapture(dev_, target, hdr_);
        if (!capture_) { startError_ = L"could not capture this window"; Stop(); return false; }

        if (!AllocateForSource(s)) { startError_ = L"scaler: " + scaler_.StatusText(); Stop(); return false; }
        // Experimental virtual cursor (windowed games only; full-monitor capture
        // already shows the real cursor in the right place).
        if (s.virtualCursor && !capture_->IsMonitor()) {
            const ScreenRect overlay{ presenter_.OriginX() + int(outRect_.x), presenter_.OriginY() + int(outRect_.y),
                                      int(outRect_.w), int(outRect_.h) };
            if (!vcursor_.Start(target, overlay, capW_, capH_)) LOGW("virtual cursor could not start");
        }
        if (!gpuFrame_.Init(dev_.Dev()) || !gpuFlow_.Init(dev_.Dev()))
            LOGW("GPU timestamp queries unavailable; GPU time not reported");
    } catch (const std::exception& e) {
        LOGE("Engine start failed: %s", e.what());
        startError_ = L"start failed: " + Utf8ToWide(e.what());
        Stop();
        return false;
    }

    pacer_ = FramePacer{};
    governor_.Reset(int(s.fgQuality));
    fgGeneration_ = fgReady_ ? frameGen_.Generation() : 0;
    ConfigurePacer(s);
    stats.Reset();
    running_ = true;
    presentThread_ = std::jthread([this](std::stop_token st) { PresentLoop(st); });

    LOGI("Engine started on %ls: %ux%u -> %ux%u at (%u,%u), FG=%ls",
         dev_.AdapterName().c_str(), capW_, capH_, outRect_.w, outRect_.h, outRect_.x, outRect_.y,
         s.FgLabel().c_str());
    return true;
}

void Engine::Stop() {
    if (presentThread_.joinable()) {
        presentThread_.request_stop();
        presentThread_.join();
    }
    running_ = false;
    vcursor_.Stop();                    // UI thread, after the present thread has exited
    frameGen_.Shutdown();
    fgReady_ = false;
    scaler_.Shutdown();
    hud_.Shutdown();
    presenter_.Shutdown();              // UI thread: destroys the presenter window
    if (capture_) { capture_->Stop(); capture_.reset(); }
    realTex_.Reset();
    capW_ = capH_ = 0;
    LOGI("Engine stopped");
}

std::wstring Engine::ExitReason() const {
    std::lock_guard<std::mutex> g(exitMtx_);
    return exitReason_;
}

void Engine::ExitLoop(const std::wstring& why) {
    { std::lock_guard<std::mutex> g(exitMtx_); exitReason_ = why; }
    LOGI("present loop exits: %ls", why.c_str());
    if (notify_) PostMessageW(notify_, kMsgEngineExited, 0, 0);
}

void Engine::ApplySettings(const Settings& s) {
    std::lock_guard<std::mutex> g(settingsMtx_);
    settings_ = s;
    settingsVersion_.fetch_add(1, std::memory_order_release);
}

Settings Engine::CurrentSettings() const {
    std::lock_guard<std::mutex> g(settingsMtx_);
    return settings_;
}

// ------------------------------------------------------- source allocation ----
bool Engine::AllocateForSource(const Settings& s) {
    capW_ = capture_->Width(); capH_ = capture_->Height(); capFmt_ = capture_->Format();
    if (!capW_ || !capH_) return false;
    realTex_ = dev_.CreateTexture(capW_, capH_, capFmt_, D3D11_BIND_SHADER_RESOURCE);
    outRect_ = ComputeOutputRect(capW_, capH_, presenter_.Width(), presenter_.Height(),
                                 int(s.scaleMode), s.scaleFactor);
    if (!scaler_.Init(dev_, s, capW_, capH_, outRect_.w, outRect_.h, hdr_)) {
        LOGE("scaler init failed: %ls", scaler_.StatusText().c_str());
        return false;
    }
    fgReady_ = false;
    frameGen_.Shutdown();
    if (s.fgMode != FgMode::Off) {
        fgReady_ = frameGen_.Init(dev_, capW_, capH_, capFmt_, EffectiveQuality(s), s.artifactSuppression, s.hudProtect, hdr_);
        if (!fgReady_) LOGE("frame generation init failed; running without FG");
    }
    LOGI("source %ux%u fmt %d -> output %ux%u", capW_, capH_, int(capFmt_), outRect_.w, outRect_.h);
    return true;
}

void Engine::ConfigurePacer(const Settings& s) {
    PacerConfig c;
    const bool fg = s.fgMode != FgMode::Off && fgReady_;
    c.mode = !fg ? PacerConfig::Mode::Off
           : s.fgMode == FgMode::Adaptive ? PacerConfig::Mode::Adaptive : PacerConfig::Mode::Fixed;
    c.multiplier = s.fgMultiplier;
    c.targetHz = s.fpsCap > 0 ? double(s.fpsCap) : presenter_.RefreshHz();
    c.extrapolate = s.predictive;
    c.maxExtrapolation = 0.5;
    pacer_.Configure(c);
}

// FrameGen lost its history (enabled, re-initialised, flow re-allocated): the
// pacer must not schedule interpolated outputs until two new frames arrived,
// otherwise "generated" slots would show duplicates of the real frame.
void Engine::SyncPacerWithFrameGen(const Settings& s) {
    const uint32_t g = fgReady_ ? frameGen_.Generation() : 0;
    if (g != fgGeneration_) {
        fgGeneration_ = g;
        pacer_.Reset();
    }
    ConfigurePacer(s);
}

// Present thread: keeps scaler/FG/pacer in sync with the settings snapshot.
void Engine::ApplyLive(const Settings& s) {
    // The user's preset is the governor's ceiling; only a change of that
    // ceiling resets it (other settings changes keep the learned level).
    if (governor_.MaxLevel() != int(s.fgQuality)) governor_.Reset(int(s.fgQuality));
    const OutRect r = ComputeOutputRect(capW_, capH_, presenter_.Width(), presenter_.Height(),
                                        int(s.scaleMode), s.scaleFactor);
    outRect_ = r;
    if (!scaler_.ApplySettings(dev_, s, capW_, capH_, r.w, r.h))
        LOGW("scaler settings rejected: %ls", scaler_.StatusText().c_str());

    if (s.fgMode == FgMode::Off) {
        if (fgReady_) { frameGen_.Shutdown(); fgReady_ = false; }
    } else if (!fgReady_) {
        fgReady_ = frameGen_.Init(dev_, capW_, capH_, capFmt_, EffectiveQuality(s), s.artifactSuppression, s.hudProtect, hdr_);
    } else if (!frameGen_.ApplySettings(EffectiveQuality(s), s.artifactSuppression, s.hudProtect)) {
        frameGen_.Shutdown(); fgReady_ = false;
    }
    SyncPacerWithFrameGen(s);
}

// ------------------------------------------------------------- present loop ----
// Sleeps until `deadline` (Timer::Now() seconds; +inf = none), a new capture
// frame is signaled, or a short safety timeout. Polled backends (DDA) wake
// every ~1 ms to poll.
void Engine::WaitForWork(double deadline, bool polled) {
    HANDLE hs[2]; DWORD n = 0;
    if (HANDLE ev = capture_->FrameEvent()) hs[n++] = ev;
    const double now = Timer::Now();
    double wait = std::isfinite(deadline) ? deadline - now : (polled ? 0.001 : 0.050);
    if (polled) wait = std::min(wait, 0.001);
    if (wait <= 0.0) return;
    wait = std::min(wait, 0.100);
    if (timer_) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);   // relative, 100 ns units
        if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) {
            hs[n++] = timer_;
            WaitForMultipleObjects(n, hs, FALSE, 200);
            return;
        }
    }
    if (n) WaitForMultipleObjects(n, hs, FALSE, DWORD(std::ceil(wait * 1000.0)));
    else   Sleep(DWORD(std::max(1.0, wait * 1000.0)));
}

void Engine::PresentLoop(std::stop_token st) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);

    Settings s = CurrentSettings();
    uint64_t seenVersion = settingsVersion_.load(std::memory_order_acquire);
    ID3D11DeviceContext* ctx = dev_.Ctx();
    const bool polled = capture_->FrameEvent() == nullptr;
    double lastPresent = 0.0, lastRealArrival = 0.0;
    std::wstring exitWhy;

    try {
        while (!st.stop_requested()) {
            // --- settings / shader reload ------------------------------------
            const uint64_t v = settingsVersion_.load(std::memory_order_acquire);
            if (v != seenVersion) { seenVersion = v; s = CurrentSettings(); ApplyLive(s); }
            if (shaderReload_.exchange(false)) scaler_.ReloadUserShader();

            if (capture_->Closed()) { exitWhy = L"target closed"; break; }

            // --- source size/format change (window resized) ---------------------
            if (capture_->Width() != capW_ || capture_->Height() != capH_ || capture_->Format() != capFmt_) {
                if (!capture_->Width() || !capture_->Height()) { WaitForWork(FramePacer::kInf, polled); continue; }
                if (!AllocateForSource(s)) { exitWhy = L"could not re-allocate for new source size"; break; }
                pacer_.Reset();
                SyncPacerWithFrameGen(s);
            }

            // --- wait for the next thing to do ---------------------------------
            const bool fgOn = fgReady_ && s.fgMode != FgMode::Off;
            const bool tearing = s.allowTearing && dev_.TearingSupported();
            double deadline = pacer_.NextDeadline();
            if (std::isfinite(deadline)) {
                if (fgOn && s.fgMode == FgMode::Adaptive) {
                    // Display-driven: one output per refresh (vsync throttles below),
                    // or per 1/target with tearing/VRR.
                    const double period = 1.0 / std::max(1.0, s.fpsCap > 0 ? double(s.fpsCap) : presenter_.RefreshHz());
                    deadline = std::max(deadline, lastPresent + (tearing ? period : 0.5 * period));
                } else if (s.fpsCap > 0) {
                    deadline = std::max(deadline, lastPresent + 1.0 / double(s.fpsCap));
                }
            }
            WaitForWork(deadline, polled);

            // --- newest capture frame ----------------------------------------------
            double arrival = 0.0;
            if (capture_->AcquireLatest(ctx, realTex_.Get(), &arrival)) {
                lastRealArrival = arrival;
                pacer_.OnSourceFrame(arrival);
                stats.OnSourceFrame(arrival);
                if (fgOn) {
                    gpuFlow_.Begin(ctx);
                    frameGen_.OnNewRealFrame(realTex_.Get());
                    gpuFlow_.End(ctx);
                }
            }

            // Only block on the swap chain when a present will follow: every wait
            // consumes one frame-latency slot that only Present() gives back.
            if (!pacer_.Due(Timer::Now())) continue;                 // woke early, nothing due
            presenter_.WaitSwapchain(tearing ? 4 : 50);
            const double now = Timer::Now();

            const TickDecision d = pacer_.Tick(now);                  // Due(now) still holds: time only grew
            if (d.kind == TickDecision::Kind::Skip) continue;

            ID3D11Texture2D* frame = realTex_.Get();
            const bool generated = d.kind == TickDecision::Kind::Generated && fgOn && frameGen_.Ready();
            if (generated) frame = frameGen_.Generate(d.t);

            gpuFrame_.Begin(ctx);
            scaler_.Process(frame);
            HudState hud;
            if (s.showHud) hud = stats.Snapshot();
            const CursorDraw cursor = vcursor_.Update(presenter_.OriginX(), presenter_.OriginY(), capW_, capH_);
            const auto res = presenter_.Present(scaler_.Output(), outRect_, tearing,
                                                s.showHud ? &hud : nullptr, lastRealArrival, &cursor);
            if (presenter_.TakeScanoutSample())
                stats.OnScanout(presenter_.Scanout().LastCaptureToScanout(), presenter_.Scanout().RefreshHz());
            gpuFrame_.End(ctx);
            if (res == Presenter::Result::DeviceLost) { exitWhy = L"GPU device lost (driver reset)"; break; }

            const double submit = Timer::Now();
            lastPresent = submit;
            if (lastRealArrival > 0.0) stats.OnFrameLatency(submit - lastRealArrival);
            stats.OnPresent(submit, generated);

            double ms = 0.0;
            while (gpuFrame_.Collect(ctx, &ms)) stats.OnGpuTime(ms);
            while (gpuFlow_.Collect(ctx, &ms))  stats.OnGpuFlowTime(ms);
            const FgQuality eq = EffectiveQuality(s);
            std::wstring fgLabel = s.FgLabel();
            if (fgOn) fgLabel += std::wstring(L" \x00B7 ") + Settings::FgQualityName(eq) + (s.autoQuality ? L" (auto)" : L"");
            const bool published = stats.MaybePublish(submit, fgLabel, Settings::AlgoName(s.algo));
            // Follow mode: the game window moved to another monitor -> ask the
            // UI thread to restart (the output window must be created there).
            if (published && followTarget_ && !capture_->IsMonitor() && IsWindow(target_) &&
                MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST) != outMonitor_) {
                LOGI("target moved to another monitor; restarting output there");
                if (notify_) PostMessageW(notify_, kMsgEngineRestart, 0, 0);
                break;
            }
            // Adaptive FG targets the MEASURED refresh rate once DXGI reports it.
            if (published && fgOn && s.fgMode == FgMode::Adaptive && s.fpsCap == 0) ConfigurePacer(s);
            if (published && fgOn && s.autoQuality) {
                // Keep FlowScale inside its GPU budget (measured by timestamp queries).
                const HudState h = stats.Snapshot();
                if (governor_.Update(h.gpuMs, h.outFps, h.gpuFlowMs, h.srcFps)) {
                    LOGI("auto quality: GPU load %.1f%% -> %ls", governor_.Load() * 100.0,
                         Settings::FgQualityName(EffectiveQuality(s)));
                    if (!frameGen_.ApplySettings(EffectiveQuality(s), s.artifactSuppression, s.hudProtect)) {
                        frameGen_.Shutdown(); fgReady_ = false;
                    }
                    SyncPacerWithFrameGen(s);
                }
            }
        }
    } catch (const std::exception& e) {
        LOGE("present loop exception: %s", e.what());
        exitWhy = L"engine error: " + Utf8ToWide(e.what());
    }

    if (timer_) { CloseHandle(timer_); timer_ = nullptr; }
    if (!exitWhy.empty()) ExitLoop(exitWhy);
}

} // namespace fs
