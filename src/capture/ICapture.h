// FlowScale — capture backend interface.
//
// Every backend hands frames to the present thread the same way:
//   * FrameEvent() (optional) is signaled when a new frame may be available, so
//     the present thread can sleep instead of polling;
//   * AcquireLatest() copies the newest unseen frame into an engine-owned
//     texture of exactly Width() x Height() x Format() on the present thread's
//     context, and reports its capture timestamp (Timer::Now() epoch, seconds).
// When the source size changes, Width()/Height() change first; the engine
// re-allocates its textures and frames of the old size are dropped.
#pragma once
#include <memory>
#include "gfx/Device.h"
#include "util/Common.h"

namespace fs {

class ICapture {
public:
    virtual ~ICapture() = default;

    virtual bool Start(Device& dev, HWND hwnd) = 0;
    virtual void Stop() = 0;

    // True when this backend captures a whole monitor rather than one window.
    virtual bool IsMonitor() const = 0;

    virtual uint32_t    Width()  const = 0;
    virtual uint32_t    Height() const = 0;
    virtual DXGI_FORMAT Format() const = 0;

    // Auto-reset event signaled on frame arrival; null for polled backends.
    virtual HANDLE FrameEvent() const { return nullptr; }

    // Present thread only. Returns true when a new frame was copied into `dst`.
    virtual bool AcquireLatest(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, double* arrival) = 0;

    // The capture target is gone (window closed) or the backend failed for good.
    virtual bool Closed() const { return false; }
};

bool WgcAvailable();
// Picks the best backend for hwnd: WGC per-window capture for windows; for
// desktop targets Desktop Duplication, falling back to WGC monitor capture when
// the monitor is driven by a different GPU than FlowScale's (hybrid laptops).
// hdr: capture FP16 scRGB (R16G16B16A16_FLOAT) instead of BGRA8.
std::unique_ptr<ICapture> CreateCapture(Device& dev, HWND hwnd, bool hdr = false);

} // namespace fs
