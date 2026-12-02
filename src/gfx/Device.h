// FlowScale — D3D11 device wrapper (single device shared by capture/present/passes).
#pragma once
#include "util/Common.h"
#include <array>
#include <string>
#include <vector>

namespace fs {

struct AdapterInfo {
    std::wstring key;        // stable identity: description (+ " #n" for identical GPUs)
    std::wstring name;       // description as reported by the driver
    uint64_t     vramBytes = 0;
    uint32_t     vendorId = 0;
};

class Device {
public:
    // Hardware adapters, in high-performance-first order when available.
    static std::vector<AdapterInfo> EnumerateAdapters();
    // Creates the device on the high-performance adapter (dGPU on hybrid
    // laptops) unless `preferMinimumPower` is set. `warp` selects the WARP
    // software rasterizer (used by the GPU test suite in CI).
    // `adapterKey` (from EnumerateAdapters) selects a specific GPU — e.g. a second
    // GPU so FlowScale's work does not compete with the game; empty = automatic.
    bool Init(bool debugLayer, bool preferMinimumPower = false, bool warp = false,
              const std::wstring& adapterKey = {});
    const std::wstring& RequestedAdapter() const { return requested_; }
    bool IsValid() const { return dev_ != nullptr; }

    ID3D11Device*        Dev()  const { return dev_.Get(); }
    ID3D11DeviceContext* Ctx()  const { return ctx_.Get(); }
    IDXGIFactory2*       Factory() const { return factory_.Get(); }
    IDXGIAdapter1*       Adapter() const { return adapter_.Get(); }

    CPtr<ID3D11Texture2D> CreateTexture(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                        UINT bind, D3D11_USAGE usage = D3D11_USAGE_DEFAULT);
    CPtr<ID3D11Buffer>    CreateConstantBuffer(size_t bytes);
    CPtr<ID3D11SamplerState> CreateSampler(bool linear, bool clamp = true);

    // True when `fmt` supports typed UAV stores on this device.
    bool SupportsTypedUavStore(DXGI_FORMAT fmt) const;
    // Device removed / reset (driver crash, TDR, GPU unplugged).
    bool Lost() const;
    // Present with DXGI_PRESENT_ALLOW_TEARING is possible (VRR / tearing).
    bool TearingSupported() const { return tearing_; }

    LUID AdapterLuid() const {
        DXGI_ADAPTER_DESC1 d{};
        if (adapter_ && SUCCEEDED(adapter_->GetDesc1(&d))) return d.AdapterLuid;
        return LUID{};
    }
    // Adapter description for the UI / HUD.
    std::wstring AdapterName() const;

private:
    CPtr<ID3D11Device>        dev_;
    CPtr<ID3D11DeviceContext> ctx_;
    CPtr<IDXGIAdapter1>       adapter_;
    CPtr<IDXGIFactory2>       factory_;
    bool                      tearing_ = false;
    std::wstring              requested_;
};

// GPU timestamp timer: measures the GPU time between Begin() and End() on the
// immediate context. Results are read back a few frames later (never stalls).
class GpuTimer {
public:
    bool Init(ID3D11Device* dev);
    void Begin(ID3D11DeviceContext* ctx);
    void End(ID3D11DeviceContext* ctx);
    // Returns true and the elapsed milliseconds of the oldest finished
    // measurement, if one is ready.
    bool Collect(ID3D11DeviceContext* ctx, double* ms);

private:
    static constexpr int kSlots = 6;
    struct Slot { CPtr<ID3D11Query> disjoint, t0, t1; bool pending = false; };
    std::array<Slot, kSlots> slots_{};
    int write_ = 0, read_ = 0;
    bool open_ = false;
};

} // namespace fs
