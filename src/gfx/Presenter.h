// FlowScale — borderless fullscreen presenter with waitable-swapchain pacing.
//
// The presenter owns a WS_POPUP topmost window covering the monitor that
// contains the target window, and a flip-model swapchain with max frame
// latency 1. The window is click-through (mouse input reaches the game below)
// and excluded from screen capture, so Desktop Duplication / WGC never see
// FlowScale's own output (no feedback loop).
#pragma once
#include "gfx/Device.h"
#include "gfx/Hud.h"
#include "core/ScaleMath.h"
#include "core/ScanoutTracker.h"
#include "core/Stats.h"
#include "util/Common.h"

namespace fs {

class Presenter {
public:
    ~Presenter();

    // Creates the window + swapchain on `monitor` at desktop resolution.
    // Must be called on a thread that pumps messages (the UI thread).
    // wantHdr: use an FP16 scRGB swap chain when the monitor is in HDR mode.
    bool Init(Device& dev, HMONITOR monitor, bool wantHdr = false);
    bool HdrActive() const { return hdr_; }
    DXGI_FORMAT Format() const { return fmt_; }
    void Shutdown();

    // Blocks until the swapchain can accept another frame (<= timeoutMs).
    void WaitSwapchain(DWORD timeoutMs = 100);

    enum class Result { Ok, Occluded, DeviceLost };
    // Clears the back buffer, copies `content` into `dst`, draws the HUD (if
    // `hud` is non-null) and presents. `tearing` presents immediately (VRR /
    // tearing) when the system supports it; otherwise presents on vsync.
    // `arrivalTime`: capture time of the newest real frame in this image
    // (Timer::Now() epoch), used for capture -> scanout latency.
    Result Present(ID3D11Texture2D* content, const OutRect& dst, bool tearing, const HudState* hud,
                   double arrivalTime = 0.0, const CursorDraw* cursor = nullptr);
    int OriginX() const { return originX_; }      // output monitor's top-left in screen px
    int OriginY() const { return originY_; }

    // Scanout feedback (DXGI frame statistics); values are 0 / <0 until the OS
    // reports statistics for this swap chain.
    const ScanoutTracker& Scanout() const { return scanout_; }
    // True once per newly displayed frame; latencies via Scanout().
    bool TakeScanoutSample() { const bool b = scanoutNew_; scanoutNew_ = false; return b; }

    void SetHud(Hud* hud) { hud_ = hud; }

    HWND      Hwnd()     const { return hwnd_; }
    uint32_t  Width()    const { return width_; }
    uint32_t  Height()   const { return height_; }
    // Measured refresh rate when DXGI reports it, else the display-mode value.
    double    RefreshHz() const { return scanout_.RefreshHz() > 1.0 ? scanout_.RefreshHz() : refreshHz_; }
    // Does the output on `monitor` currently run in HDR (BT.2100 PQ) mode?
    static bool MonitorIsHdr(IDXGIFactory2* factory, HMONITOR monitor);

private:
    bool CreateSwapchain();
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

    Device*  dev_ = nullptr;
    HWND     hwnd_ = nullptr;
    uint32_t width_ = 0, height_ = 0;
    int      originX_ = 0, originY_ = 0;
    double   refreshHz_ = 60.0;
    ScanoutTracker scanout_;
    bool     scanoutNew_ = false;
    Hud*     hud_ = nullptr;
    bool     tearingCap_ = false;
    bool     hdr_ = false;
    DXGI_FORMAT fmt_ = DXGI_FORMAT_R8G8B8A8_UNORM;

    CPtr<IDXGISwapChain1>        swap_;
    HANDLE                       waitable_ = nullptr;
    CPtr<ID3D11Texture2D>        backbuf_;
    CPtr<ID3D11RenderTargetView> rtv_;
};

} // namespace fs
