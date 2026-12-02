#include "capture/DDACapture.h"
#include "util/Log.h"
#include "util/Timer.h"
#include <dxgi1_5.h>

namespace fs {

bool DDACapture::Start(Device& dev, HWND hwnd) {
    dev_ = &dev;
    failed_ = false;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) { LOGE("DDA: no monitor for target"); return false; }

    // Desktop Duplication only works for outputs of the adapter that owns the
    // device. On hybrid laptops the panel may hang off the iGPU: the factory
    // then falls back to WGC monitor capture.
    CPtr<IDXGIAdapter1> adapter(dev.Adapter());
    for (UINT i = 0; ; ++i) {
        CPtr<IDXGIOutput> out;
        if (adapter->EnumOutputs(i, out.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_OUTPUT_DESC d{};
        if (SUCCEEDED(out->GetDesc(&d)) && d.Monitor == mon) { out.As(&output_); break; }
    }
    if (!output_) { LOGW("DDA: target monitor is not on the FlowScale adapter"); return false; }
    return Duplicate();
}

bool DDACapture::Duplicate() {
    dup_.Reset();
    // DuplicateOutput1 (Win10 1703+) lets us request BGRA8 even on HDR/FP16
    // desktops; the OS converts. Plain DuplicateOutput fails on FP16 desktops.
    CPtr<IDXGIOutput5> out5;
    HRESULT hr = E_NOINTERFACE;
    if (SUCCEEDED(output_.As(&out5))) {
        // HDR: request FP16 scRGB; SDR: BGRA8 (the OS converts either way).
        const DXGI_FORMAT fmts[] = { hdr_ ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM };
        hr = out5->DuplicateOutput1(dev_->Dev(), 0, 1, fmts, dup_.GetAddressOf());
    }
    if (FAILED(hr)) hr = output_->DuplicateOutput(dev_->Dev(), dup_.GetAddressOf());
    if (FAILED(hr)) {
        LOGW("DDA: DuplicateOutput failed 0x%08lX", (unsigned long)hr);
        return false;
    }
    DXGI_OUTDUPL_DESC dd{};
    dup_->GetDesc(&dd);
    width_ = dd.ModeDesc.Width; height_ = dd.ModeDesc.Height;
    format_ = dd.ModeDesc.Format == DXGI_FORMAT_UNKNOWN ? DXGI_FORMAT_B8G8R8A8_UNORM : dd.ModeDesc.Format;
    if (dd.Rotation != DXGI_MODE_ROTATION_IDENTITY && dd.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
        LOGW("DDA: rotated output (%d) is captured unrotated", int(dd.Rotation));
    lostSince_ = 0.0;
    LOGI("DDA capturing monitor %ux%u fmt %d", width_, height_, int(format_));
    return true;
}

bool DDACapture::AcquireLatest(ID3D11DeviceContext* ctx, ID3D11Texture2D* dst, double* arrival) {
    if (failed_) return false;
    if (!dup_) {
        // Access lost (mode change, UAC desktop, fullscreen switch): retry ~every 250 ms,
        // give up after 10 s.
        const double now = Timer::Now();
        if (lostSince_ == 0.0) lostSince_ = now;
        static thread_local double lastTry = 0.0;
        if (now - lastTry < 0.25) return false;
        lastTry = now;
        if (!Duplicate()) {
            if (now - lostSince_ > 10.0) { LOGE("DDA: could not recover duplication"); failed_ = true; }
            return false;
        }
    }

    DXGI_OUTDUPL_FRAME_INFO info{};
    CPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(0, &info, res.GetAddressOf());
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;           // nothing new
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        LOGW("DDA access lost (0x%08lX); re-duplicating", (unsigned long)hr);
        dup_.Reset();
        return false;
    }
    if (FAILED(hr)) { LOGW("AcquireNextFrame 0x%08lX", (unsigned long)hr); return false; }

    bool got = false;
    // LastPresentTime == 0 means only the pointer moved: no new image.
    if (info.LastPresentTime.QuadPart != 0) {
        CPtr<ID3D11Texture2D> desktop;
        if (SUCCEEDED(res.As(&desktop)) && dst) {
            D3D11_TEXTURE2D_DESC sd{}, dd{};
            desktop->GetDesc(&sd);
            dst->GetDesc(&dd);
            if (sd.Width == dd.Width && sd.Height == dd.Height && sd.Format == dd.Format) {
                ctx->CopyResource(dst, desktop.Get());
                got = true;
            } else {
                width_ = sd.Width; height_ = sd.Height; format_ = sd.Format;   // engine re-allocates
            }
        }
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        const double t = double(info.LastPresentTime.QuadPart) / double(f.QuadPart);
        const double now = Timer::Now();
        *arrival = (t > 0.0 && t <= now && now - t < 0.25) ? t : now;
    }
    dup_->ReleaseFrame();
    return got;
}

void DDACapture::Stop() {
    if (dup_) dup_.Reset();
    output_.Reset();
    dev_ = nullptr;
}

} // namespace fs
