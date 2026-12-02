// FlowScale — DXGI Desktop Duplication backend (full-monitor capture).
// Used for desktop targets when the monitor is driven by FlowScale's GPU.
#pragma once
#include "capture/ICapture.h"
#include <atomic>
#include <dxgi1_2.h>

namespace fs {

class DDACapture final : public ICapture {
public:
    explicit DDACapture(bool hdr = false) : hdr_(hdr) {}
    ~DDACapture() override { Stop(); }

    bool Start(Device& dev, HWND hwnd) override;   // hwnd = any window; its monitor is used
    void Stop() override;
    bool IsMonitor() const override { return true; }
    uint32_t    Width()  const override { return width_; }
    uint32_t    Height() const override { return height_; }
    DXGI_FORMAT Format() const override { return format_; }
    bool AcquireLatest(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, double* arrival) override;
    bool Closed() const override { return failed_; }

private:
    bool Duplicate();                               // (re)creates dup_ for output_

    Device*                      dev_ = nullptr;
    CPtr<IDXGIOutput1>           output_;
    CPtr<IDXGIOutputDuplication> dup_;
    uint32_t    width_ = 0, height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    double      lostSince_ = 0.0;
    bool        failed_ = false;
    bool        hdr_ = false;
};

} // namespace fs
