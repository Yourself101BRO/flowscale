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
#include "core/Stats.h"
#include "util/Common.h"

namespace fs {

class Presenter {
public:
    ~Presenter();

    // Creates the window + swapchain on `monitor` at desktop resolution.
    // Must be called on a thread that pumps messages (the UI thread).
    bool Init(Device& dev, HMONITOR monitor);
    void Shutdown();

    // Blocks until the swapchain can accept another frame (<= timeoutMs).
    void WaitSwapchain(DWORD timeoutMs = 100);

    enum class Result { Ok, Occluded, DeviceLost };
    // Clears the back buffer, copies `content` into `dst`, draws the HUD (if
    // `hud` is non-null) and presents. `tearing` presents immediately (VRR /
    // tearing) when the system supports it; otherwise presents on vsync.
    Result Present(ID3D11Texture2D* content, const OutRect& dst, bool tearing, const HudState* hud);

    void SetHud(Hud* hud) { hud_ = hud; }

    HWND      Hwnd()     const { return hwnd_; }
    uint32_t  Width()    const { return width_; }
    uint32_t  Height()   const { return height_; }
    double    RefreshHz() const { return refreshHz_; }
    static constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

private:
    bool CreateSwapchain();
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

    Device*  dev_ = nullptr;
    HWND     hwnd_ = nullptr;
    uint32_t width_ = 0, height_ = 0;
    double   refreshHz_ = 60.0;
    Hud*     hud_ = nullptr;
    bool     tearingCap_ = false;

    CPtr<IDXGISwapChain1>        swap_;
    HANDLE                       waitable_ = nullptr;
    CPtr<ID3D11Texture2D>        backbuf_;
    CPtr<ID3D11RenderTargetView> rtv_;
};

} // namespace fs
