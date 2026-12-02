#include "gfx/Presenter.h"
#include "util/Log.h"
#include "util/Timer.h"
#include <dxgi1_5.h>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace fs {

static const wchar_t* kPresenterClass = L"FlowScalePresenterWnd";

Presenter::~Presenter() { Shutdown(); }

LRESULT CALLBACK Presenter::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST:      return HTTRANSPARENT;     // input falls through to the game
    case WM_MOUSEACTIVATE:  return MA_NOACTIVATE;
    case WM_DESTROY:        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static double QueryRefreshHz(HMONITOR monitor) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(monitor, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            return double(dm.dmDisplayFrequency);
    }
    return 60.0;
}

bool Presenter::Init(Device& dev, HMONITOR monitor) {
    dev_ = &dev;
    tearingCap_ = dev.TearingSupported();

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kPresenterClass;
        if (!RegisterClassExW(&wc)) { LOGE("RegisterClassEx failed"); return false; }
        classRegistered = true;
    }

    MONITORINFO mi{ sizeof(mi) };
    if (!GetMonitorInfoW(monitor, &mi)) { LOGE("GetMonitorInfo failed"); return false; }
    const LONG mx = mi.rcMonitor.left,  my = mi.rcMonitor.top;
    originX_ = int(mx); originY_ = int(my);
    width_  = static_cast<uint32_t>(mi.rcMonitor.right - mx);
    height_ = static_cast<uint32_t>(mi.rcMonitor.bottom - my);
    refreshHz_ = QueryRefreshHz(monitor);

    // LAYERED + TRANSPARENT = click-through for a top-level window. Fully opaque
    // (alpha 255), so DWM composes it like a normal window.
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                            WS_EX_LAYERED | WS_EX_TRANSPARENT,
                            kPresenterClass, L"FlowScale", WS_POPUP,
                            mx, my, static_cast<int>(width_), static_cast<int>(height_),
                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd_) { LOGE("Create presenter window failed"); return false; }
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);

    // Never capture our own output (Desktop Duplication on the same monitor
    // would otherwise feed FlowScale's frames back into itself).
    if (!SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE))
        LOGW("SetWindowDisplayAffinity(EXCLUDEFROMCAPTURE) failed (needs Win10 2004+)");

    if (!CreateSwapchain()) { Shutdown(); return false; }

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    LOGI("Presenter %ux%u @ %.0f Hz on monitor %p (tearing=%d)",
         width_, height_, refreshHz_, (void*)monitor, int(tearingCap_));
    return true;
}

bool Presenter::CreateSwapchain() {
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = width_; d.Height = height_;
    d.Format = kFormat;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;                                  // minimum latency
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (tearingCap_) d.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    HRESULT hr = dev_->Factory()->CreateSwapChainForHwnd(dev_->Dev(), hwnd_, &d, nullptr, nullptr,
                                                         swap_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) { LOGE("CreateSwapChainForHwnd failed 0x%08lX", (unsigned long)hr); return false; }
    dev_->Factory()->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    CPtr<IDXGISwapChain2> s2;
    if (SUCCEEDED(swap_.As(&s2))) {
        s2->SetMaximumFrameLatency(1);
        waitable_ = s2->GetFrameLatencyWaitableObject();
    } else {
        LOGW("Waitable swapchain unavailable; pacing falls back to vsync only");
    }

    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(backbuf_.ReleaseAndGetAddressOf())))) return false;
    if (FAILED(dev_->Dev()->CreateRenderTargetView(backbuf_.Get(), nullptr, rtv_.ReleaseAndGetAddressOf())))
        return false;
    return true;
}

void Presenter::WaitSwapchain(DWORD timeoutMs) {
    if (waitable_) WaitForSingleObjectEx(waitable_, timeoutMs, FALSE);
}

Presenter::Result Presenter::Present(ID3D11Texture2D* content, const OutRect& dst,
                                     bool tearing, const HudState* hud, double arrivalTime,
                                     const CursorDraw* cursor) {
    if (!swap_ || !content) return Result::Ok;
    ID3D11DeviceContext* ctx = dev_->Ctx();

    // Flip-discard back buffers have undefined contents: clear borders every frame.
    const float black[4] = { 0.f, 0.f, 0.f, 1.f };
    ctx->ClearRenderTargetView(rtv_.Get(), black);
    const D3D11_BOX box{ 0, 0, 0, dst.w, dst.h, 1 };
    ctx->CopySubresourceRegion(backbuf_.Get(), 0, dst.x, dst.y, 0, content, 0, &box);
    if (hud_ && (hud || (cursor && cursor->visible))) hud_->Draw(backbuf_.Get(), hud, cursor);

    const bool tear = tearing && tearingCap_;
    const double submit = Timer::Now();
    const HRESULT hr = swap_->Present(tear ? 0 : 1, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (SUCCEEDED(hr)) {
        UINT id = 0;
        if (SUCCEEDED(swap_->GetLastPresentCount(&id))) scanout_.OnPresent(id, submit, arrivalTime);
        DXGI_FRAME_STATISTICS st{};
        if (swap_->GetFrameStatistics(&st) == S_OK) {
            LARGE_INTEGER f; QueryPerformanceFrequency(&f);
            const double sync = double(st.SyncQPCTime.QuadPart) / double(f.QuadPart);
            if (scanout_.OnFrameStatistics(st.PresentCount, st.SyncRefreshCount, sync)) scanoutNew_ = true;
        }
    }
    if (hr == DXGI_STATUS_OCCLUDED) return Result::Occluded;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        LOGE("Present: device lost (0x%08lX, reason 0x%08lX)", (unsigned long)hr,
             (unsigned long)dev_->Dev()->GetDeviceRemovedReason());
        return Result::DeviceLost;
    }
    if (FAILED(hr)) LOGW("Present failed 0x%08lX", (unsigned long)hr);
    return Result::Ok;
}

void Presenter::Shutdown() {
    scanout_ = ScanoutTracker{};
    scanoutNew_ = false;
    rtv_.Reset();
    backbuf_.Reset();
    swap_.Reset();
    if (waitable_) { CloseHandle(waitable_); waitable_ = nullptr; }
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    dev_ = nullptr;
}

} // namespace fs
