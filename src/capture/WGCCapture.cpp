// FlowScale — Windows.Graphics.Capture backend (per-window capture, Win10 1903+).
//
// FRAME-OWNERSHIP NOTE: the frame pool is free-threaded, so FrameArrived fires on
// an OS threadpool thread. The app is initialized as an MTA (see main.cpp), which
// makes the projected WinRT objects free-threaded too, so the pending frame is
// simply stored as a refcounted copy and consumed on the present thread.
#include "capture/WGCCapture.h"
#include "util/Log.h"
#include "util/Timer.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
// The native interop headers declare classic COM interfaces inside the GLOBAL
// ::Windows namespace. Include them AFTER the C++/WinRT headers and NEVER add
// "using namespace winrt;" in this file: it would make the name 'Windows'
// ambiguous between ::Windows and winrt::Windows (MSVC C2872). Projected types
// below are reached through the namespace aliases + using-declarations instead.
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <dxgi1_2.h>
#include <roapi.h>                      // RoGetActivationFactory
#include <wrl/wrappers/corewrappers.h>  // Microsoft::WRL::Wrappers::HStringReference

namespace fs {

namespace wgc  = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgdd = winrt::Windows::Graphics::DirectX::Direct3D11;

// Using-declarations (NOT directives): import individual names without dragging
// the whole winrt::Windows namespace next to the native ::Windows namespace.
using wgc::Direct3D11CaptureFrame;
using wgc::Direct3D11CaptureFramePool;
using wgc::GraphicsCaptureItem;
using wgdx::DirectXPixelFormat;

// ---- WinRT <-> D3D interop helpers (documented COM interfaces, header-only) ----
// NOTE: windows.graphics.capture.interop.h is WIDL-generated and declares the
// interface at GLOBAL scope (no Windows::Graphics::Capture namespace), while
// windows.graphics.directx.direct3d11.interop.h uses the namespace form.
using CaptureItemInterop = ::IGraphicsCaptureItemInterop;

static CaptureItemInterop* CaptureInterop() {
    static CPtr<CaptureItemInterop> interop = [] {
        CPtr<CaptureItemInterop> p;
        // No HRESULT check on purpose: if this fails (no COM apartment, ancient OS)
        // p stays null and WgcAvailable() reports false, falling back to DDA.
        RoGetActivationFactory(
            Microsoft::WRL::Wrappers::HStringReference(
                L"Windows.Graphics.Capture.GraphicsCaptureItem").Get(),
            IID_PPV_ARGS(p.GetAddressOf()));
        return p;
    }();
    return interop.Get();
}

static wgdd::IDirect3DDevice MakeDirect3DDevice(ID3D11Device* dev) {
    // Not cached: a device re-created after loss must get a fresh wrapper.
    CPtr<IDXGIDevice> dxgi;
    ThrowIfFailed(dev->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf())), "QI dxgidevice");
    // CreateDirect3D11DeviceFromDXGIDevice hands out an IInspectable that IS the
    // IDirect3DDevice interface; wrap it into the projected winrt type.
    winrt::com_ptr<::IInspectable> inspectable;
    ThrowIfFailed(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()),
                  "CreateDirect3D11DeviceFromDXGIDevice");
    return inspectable.as<wgdd::IDirect3DDevice>();
}

bool WgcAvailable() {
    try {
        return CaptureInterop() != nullptr;
    } catch (...) { return false; }
}

// QPC-based frame timestamp (SystemRelativeTime is in 100 ns units of the
// QPC clock); falls back to "now" if it looks implausible.
static double FrameTime(const Direct3D11CaptureFrame& f) {
    const double now = Timer::Now();
    try {
        const double t = double(f.SystemRelativeTime().count()) * 1e-7;
        if (t > 0.0 && t <= now + 0.001 && now - t < 0.25) return t;
    } catch (...) {}
    return now;
}

DirectXPixelFormat WGCCapture::PoolFormat() const {
    return hdr_ ? DirectXPixelFormat::R16G16B16A16Float : DirectXPixelFormat::B8G8R8A8UIntNormalized;
}

bool WGCCapture::Start(Device& dev, HWND hwnd) {
    try {
        dev_ = &dev;
        closed_ = false;
        stopping_ = false;
        item_ = nullptr;
        auto* interop = CaptureInterop();
        if (!interop) { LOGE("WGC: interop factory unavailable"); return false; }
        // REFIID overload: winrt::put_abi returns void**, which IID_PPV_ARGS rejects.
        if (monitorMode_) {
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            winrt::check_hresult(interop->CreateForMonitor(mon, winrt::guid_of<GraphicsCaptureItem>(),
                                                           winrt::put_abi(item_)));
        } else {
            winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<GraphicsCaptureItem>(),
                                                          winrt::put_abi(item_)));
        }
        if (!item_) { LOGE("WGC: CreateFor%s failed", monitorMode_ ? "Monitor" : "Window"); return false; }

        poolSize_ = item_.Size();
        width_  = uint32_t(poolSize_.Width);
        height_ = uint32_t(poolSize_.Height);
        if (!event_) event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        // Free-threaded pool: FrameArrived fires on a threadpool thread.
        // 2 buffers: one being composed by DWM, one held for the present thread.
        pool_ = Direct3D11CaptureFramePool::CreateFreeThreaded(MakeDirect3DDevice(dev.Dev()),
                                                               PoolFormat(),
                                                               2, poolSize_);
        arrived_ = pool_.FrameArrived(winrt::auto_revoke, [this](auto&& sender, auto&&) {
            OnFrameArrived(sender);
        });
        closedRevoker_ = item_.Closed(winrt::auto_revoke, [this](auto&&, auto&&) {
            CallbackScope scope(*this);
            if (!scope.ok) return;
            closed_.store(true, std::memory_order_relaxed);
            if (event_) SetEvent(event_);
        });

        // The session (pool.CreateCaptureSession(item)) owns capture start/stop.
        session_ = pool_.CreateCaptureSession(item_);
        // The OS draws the real cursor above FlowScale's window; capturing it
        // too would show two cursors. (Win10 2004+; older builds keep the default.)
        try { session_.IsCursorCaptureEnabled(false); } catch (...) {}
        // Remove the yellow capture border (Win11; needs no consent for own use).
        try { session_.IsBorderRequired(false); } catch (...) {}

        session_.StartCapture();
        LOGI("WGC capturing %s %ls (%ux%u)", monitorMode_ ? "monitor" : "window",
             item_.DisplayName().c_str(), Width(), Height());
        return true;
    } catch (const winrt::hresult_error& e) {
        LOGE("WGC start failed: %ls", e.message().c_str());
        return false;
    }
}

void WGCCapture::OnFrameArrived(Direct3D11CaptureFramePool const& sender) {
    CallbackScope scope(*this);
    if (!scope.ok) return;
    try {
        Direct3D11CaptureFrame newest{ nullptr };
        // Drain: keep only the newest frame so latency stays at one capture frame.
        while (auto f = sender.TryGetNextFrame()) newest = f;
        if (!newest) return;

        const auto cs = newest.ContentSize();
        if (cs.Width != poolSize_.Width || cs.Height != poolSize_.Height) {
            // Window resized: recreate the pool at the new size (allowed from the
            // handler thread for free-threaded pools). This frame still has the
            // old size, so it is dropped.
            if (cs.Width > 0 && cs.Height > 0) {
                poolSize_ = cs;
                sender.Recreate(MakeDirect3DDevice(dev_->Dev()),
                                PoolFormat(), 2, cs);
                width_.store(uint32_t(cs.Width), std::memory_order_release);
                height_.store(uint32_t(cs.Height), std::memory_order_release);
                LOGI("WGC frame pool recreated at %dx%d", cs.Width, cs.Height);
            }
            std::lock_guard<std::mutex> g(pendingMtx_);
            pending_ = nullptr;
            return;
        }
        {
            std::lock_guard<std::mutex> g(pendingMtx_);
            pending_ = newest;                       // previous unconsumed frame returns to the pool
            pendingTime_ = FrameTime(newest);
        }
        SetEvent(event_);
    } catch (const winrt::hresult_error& e) {
        LOGW("WGC frame handler: %ls", e.message().c_str());
    }
}

bool WGCCapture::AcquireLatest(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, double* arrival) {
    Direct3D11CaptureFrame frame{ nullptr };
    {
        std::lock_guard<std::mutex> g(pendingMtx_);
        frame = pending_;
        *arrival = pendingTime_;
        pending_ = nullptr;                          // consumed
    }
    if (!frame || !dst) return false;
    try {
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        CPtr<ID3D11Texture2D> src;
        ThrowIfFailed(access->GetInterface(IID_PPV_ARGS(src.GetAddressOf())), "GetInterface(capture surface)");
        D3D11_TEXTURE2D_DESC sd{}, dd{};
        src->GetDesc(&sd);
        dst->GetDesc(&dd);
        if (sd.Width != dd.Width || sd.Height != dd.Height || sd.Format != dd.Format) {
            // The engine has not re-allocated for a resize yet. Put the frame back
            // (unless a newer one arrived) so it is not lost: a static window may
            // never send another frame.
            std::lock_guard<std::mutex> g(pendingMtx_);
            if (!pending_) { pending_ = frame; pendingTime_ = *arrival; }
            if (event_) SetEvent(event_);
            return false;
        }
        ctx->CopyResource(dst, src.Get());
        // `frame` goes out of scope after the copy was recorded; D3D11 keeps the
        // source alive until the GPU copy executes.
        return true;
    } catch (const std::exception& e) {
        LOGW("WGC acquire: %s", e.what());
        return false;
    } catch (const winrt::hresult_error& e) {
        LOGW("WGC acquire: %ls", e.message().c_str());
        return false;
    }
}

void WGCCapture::Stop() {
    stopping_.store(true);                               // seq_cst: pairs with CallbackScope
    if (arrived_) arrived_.revoke();
    if (closedRevoker_) closedRevoker_.revoke();
    // Closing the session stops frame delivery; then drop the pool and item.
    if (session_) { try { session_.Close(); } catch (...) {} session_ = nullptr; }
    if (pool_) { try { pool_.Close(); } catch (...) {} pool_ = nullptr; }
    item_ = nullptr;
    // Wait for handlers that were already running when we revoked (bounded).
    for (int i = 0; inflight_.load() != 0 && i < 2000; ++i) Sleep(1);
    if (inflight_.load() != 0) LOGW("WGC: capture callback still running after 2 s");
    {
        std::lock_guard<std::mutex> g(pendingMtx_);
        pending_ = nullptr;
    }
    if (event_ && inflight_.load() == 0) { CloseHandle(event_); event_ = nullptr; }
}

} // namespace fs
