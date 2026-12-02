// FlowScale — Windows.Graphics.Capture backend (per-window or per-monitor).
//
// Frame lifecycle: the OS threadpool delivers frames from a free-threaded pool
// created on OUR D3D11 device. The handler only stores the newest frame and
// signals FrameEvent(); the present thread copies it (AcquireLatest) and only
// then releases the frame back to the pool.
#pragma once
#include "capture/ICapture.h"
#include <atomic>
#include <mutex>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

namespace fs {

class WGCCapture final : public ICapture {
public:
    explicit WGCCapture(bool monitorMode = false, bool hdr = false) : monitorMode_(monitorMode), hdr_(hdr) {}
    ~WGCCapture() override { Stop(); }

    bool Start(Device& dev, HWND hwnd) override;
    void Stop() override;
    bool IsMonitor() const override { return monitorMode_; }
    uint32_t    Width()  const override { return width_.load(std::memory_order_acquire); }
    uint32_t    Height() const override { return height_.load(std::memory_order_acquire); }
    DXGI_FORMAT Format() const override { return hdr_ ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM; }
    HANDLE      FrameEvent() const override { return event_; }
    bool AcquireLatest(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, double* arrival) override;
    bool Closed() const override { return closed_.load(std::memory_order_relaxed); }

private:
    void OnFrameArrived(winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& sender);
    winrt::Windows::Graphics::DirectX::DirectXPixelFormat PoolFormat() const;

    const bool monitorMode_;
    const bool hdr_;
    Device* dev_ = nullptr;
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem        item_{ nullptr };
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool_{ nullptr };
    // { nullptr } required: default-init of a projected class is ambiguous
    // in this SDK, which would delete WGCCapture's implicit default ctor.
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession     session_{ nullptr };
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker arrived_;
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem::Closed_revoker closedRevoker_;

    // Newest unconsumed frame. Refcounted; MTA process-wide (see main.cpp).
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame pending_{ nullptr };
    std::mutex pendingMtx_;
    double     pendingTime_ = 0.0;
    winrt::Windows::Graphics::SizeInt32 poolSize_{ 0, 0 };   // handler thread only

    std::atomic<uint32_t> width_{ 0 }, height_{ 0 };
    std::atomic<bool> closed_{ false };
    // Callback guard: revoking an event does not wait for a handler already
    // running on a threadpool thread. Handlers count themselves in; Stop()
    // raises `stopping_` and waits for the count to drain before freeing state.
    std::atomic<bool> stopping_{ false };
    std::atomic<int>  inflight_{ 0 };
    struct CallbackScope {
        WGCCapture& c; bool ok;
        explicit CallbackScope(WGCCapture& w) : c(w) {
            c.inflight_.fetch_add(1);                    // seq_cst: pairs with Stop()
            ok = !c.stopping_.load();
        }
        ~CallbackScope() { c.inflight_.fetch_sub(1); }
    };
    HANDLE event_ = nullptr;
};

} // namespace fs
