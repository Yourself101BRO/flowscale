#include "gfx/Device.h"
#include "util/Log.h"
#include <d3d11_4.h>
#include <dxgi1_6.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

namespace fs {

// Picks the adapter by GPU preference (IDXGIFactory6, Win10 1803+). Falls back
// to the default adapter (null) when the API is unavailable.
static CPtr<IDXGIAdapter1> PickAdapter(bool minimumPower) {
    CPtr<IDXGIFactory1> f1;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(f1.GetAddressOf())))) return {};
    CPtr<IDXGIFactory6> f6;
    if (FAILED(f1.As(&f6))) return {};
    const DXGI_GPU_PREFERENCE pref = minimumPower ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
                                                  : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
    for (UINT i = 0; ; ++i) {
        CPtr<IDXGIAdapter1> a;
        if (FAILED(f6->EnumAdapterByGpuPreference(i, pref, IID_PPV_ARGS(a.GetAddressOf())))) break;
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return a;
    }
    return {};
}

// Enumerates hardware adapters (high-performance first when Factory6 exists)
// and gives identical names a " #n" suffix so the key stays unique.
static std::vector<std::pair<AdapterInfo, CPtr<IDXGIAdapter1>>> ListAdapters() {
    std::vector<std::pair<AdapterInfo, CPtr<IDXGIAdapter1>>> out;
    CPtr<IDXGIFactory1> f1;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(f1.GetAddressOf())))) return out;
    CPtr<IDXGIFactory6> f6;
    const bool byPref = SUCCEEDED(f1.As(&f6));
    for (UINT i = 0; ; ++i) {
        CPtr<IDXGIAdapter1> a;
        const HRESULT hr = byPref
            ? f6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(a.GetAddressOf()))
            : f1->EnumAdapters1(i, a.GetAddressOf());
        if (FAILED(hr)) break;
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        AdapterInfo info;
        info.name = d.Description;
        info.vramBytes = uint64_t(d.DedicatedVideoMemory);
        info.vendorId = d.VendorId;
        int same = 0;
        for (const auto& e : out) same += e.first.name == info.name;
        info.key = same ? info.name + L" #" + std::to_wstring(same + 1) : info.name;
        out.push_back({ info, a });
    }
    return out;
}

std::vector<AdapterInfo> Device::EnumerateAdapters() {
    std::vector<AdapterInfo> out;
    for (auto& e : ListAdapters()) out.push_back(e.first);
    return out;
}

bool Device::Init(bool debugLayer, bool preferMinimumPower, bool warp, const std::wstring& adapterKey) {
    requested_ = adapterKey;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (debugLayer) flags |= D3D11_CREATE_DEVICE_DEBUG;

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    CPtr<ID3D11Device> dev; CPtr<ID3D11DeviceContext> ctx; D3D_FEATURE_LEVEL got{};

    CPtr<IDXGIAdapter1> chosen;
    if (!warp && !adapterKey.empty()) {
        for (auto& e : ListAdapters()) if (e.first.key == adapterKey) { chosen = e.second; break; }
        if (!chosen) LOGW("GPU '%ls' not found; using the automatic choice", adapterKey.c_str());
    }
    if (!warp && !chosen) chosen = PickAdapter(preferMinimumPower);
    const D3D_DRIVER_TYPE type = warp ? D3D_DRIVER_TYPE_WARP
                               : chosen ? D3D_DRIVER_TYPE_UNKNOWN      // explicit adapter => UNKNOWN
                                        : D3D_DRIVER_TYPE_HARDWARE;
    auto create = [&](UINT fl) {
        return D3D11CreateDevice(chosen.Get(), type,
                                 nullptr, fl, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                                 dev.ReleaseAndGetAddressOf(), &got, ctx.ReleaseAndGetAddressOf());
    };
    HRESULT hr = create(flags);
    if (FAILED(hr) && debugLayer) {          // D3D SDK layers absent: retry without
        flags &= ~UINT(D3D11_CREATE_DEVICE_DEBUG);
        hr = create(flags);
    }
    if (FAILED(hr)) { LOGE("D3D11CreateDevice failed 0x%08lX", (unsigned long)hr); return false; }

    dev_ = std::move(dev);
    ctx_ = std::move(ctx);

    // Windows.Graphics.Capture uses this device from its own threadpool threads
    // (frame-pool surface management) while the present thread drives the
    // immediate context. Serialize context access to make that safe.
    CPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    else LOGW("ID3D11Multithread unavailable; WGC + present thread may race");

    CPtr<IDXGIDevice> dxgiDev;
    if (SUCCEEDED(dev_.As(&dxgiDev))) {
        CPtr<IDXGIAdapter> a;
        if (SUCCEEDED(dxgiDev->GetAdapter(a.GetAddressOf()))) a.As(&adapter_);
        if (adapter_) {
            CPtr<IDXGIFactory2> f;
            adapter_->GetParent(IID_PPV_ARGS(f.GetAddressOf()));
            factory_ = std::move(f);
        }
    }
    if (!factory_) { LOGE("DXGI factory unavailable"); dev_.Reset(); ctx_.Reset(); return false; }

    CPtr<IDXGIFactory5> f5;
    BOOL allow = FALSE;
    if (SUCCEEDED(factory_.As(&f5)) &&
        SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
        tearing_ = allow == TRUE;

    LOGI("D3D11 device ready (FL 0x%04X, adapter %ls, tearing=%d, typedUAV BGRA8=%d RGBA8=%d)",
         unsigned(got), AdapterName().c_str(), int(tearing_),
         int(SupportsTypedUavStore(DXGI_FORMAT_B8G8R8A8_UNORM)),
         int(SupportsTypedUavStore(DXGI_FORMAT_R8G8B8A8_UNORM)));
    return true;
}

bool Device::SupportsTypedUavStore(DXGI_FORMAT fmt) const {
    if (!dev_) return false;
    UINT support = 0;
    if (FAILED(dev_->CheckFormatSupport(fmt, &support))) return false;
    return (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0;
}

bool Device::Lost() const {
    return dev_ && FAILED(dev_->GetDeviceRemovedReason());
}

CPtr<ID3D11Texture2D> Device::CreateTexture(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                            UINT bind, D3D11_USAGE usage) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = usage;
    d.BindFlags = bind;
    if (usage == D3D11_USAGE_STAGING) { d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.BindFlags = 0; }

    CPtr<ID3D11Texture2D> tex;
    ThrowIfFailed(dev_->CreateTexture2D(&d, nullptr, tex.GetAddressOf()), "CreateTexture2D");
    return tex;
}

CPtr<ID3D11Buffer> Device::CreateConstantBuffer(size_t bytes) {
    bytes = (bytes + 15) & ~size_t(15);       // 16-byte alignment
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = static_cast<UINT>(bytes);
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    CPtr<ID3D11Buffer> buf;
    ThrowIfFailed(dev_->CreateBuffer(&d, nullptr, buf.GetAddressOf()), "CreateBuffer(cbuf)");
    return buf;
}

CPtr<ID3D11SamplerState> Device::CreateSampler(bool linear, bool clamp) {
    D3D11_SAMPLER_DESC s{};
    s.Filter = linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
    s.AddressU = s.AddressV = s.AddressW = clamp ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
    s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    CPtr<ID3D11SamplerState> st;
    ThrowIfFailed(dev_->CreateSamplerState(&s, st.GetAddressOf()), "CreateSamplerState");
    return st;
}

std::wstring Device::AdapterName() const {
    if (!adapter_) return L"<unknown>";
    DXGI_ADAPTER_DESC1 d{};
    if (FAILED(adapter_->GetDesc1(&d))) return L"<unknown>";
    return d.Description;
}

// ----------------------------------------------------------------- GpuTimer --
bool GpuTimer::Init(ID3D11Device* dev) {
    D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    D3D11_QUERY_DESC ts{ D3D11_QUERY_TIMESTAMP, 0 };
    for (auto& s : slots_) {
        if (FAILED(dev->CreateQuery(&dj, s.disjoint.ReleaseAndGetAddressOf())) ||
            FAILED(dev->CreateQuery(&ts, s.t0.ReleaseAndGetAddressOf())) ||
            FAILED(dev->CreateQuery(&ts, s.t1.ReleaseAndGetAddressOf())))
            return false;
        s.pending = false;
    }
    write_ = read_ = 0;
    open_ = false;
    return true;
}

void GpuTimer::Begin(ID3D11DeviceContext* ctx) {
    Slot& s = slots_[write_];
    if (s.pending || !s.disjoint) return;           // ring full: skip this measurement
    ctx->Begin(s.disjoint.Get());
    ctx->End(s.t0.Get());
    open_ = true;
}

void GpuTimer::End(ID3D11DeviceContext* ctx) {
    if (!open_) return;
    Slot& s = slots_[write_];
    ctx->End(s.t1.Get());
    ctx->End(s.disjoint.Get());
    s.pending = true;
    open_ = false;
    write_ = (write_ + 1) % kSlots;
}

bool GpuTimer::Collect(ID3D11DeviceContext* ctx, double* ms) {
    Slot& s = slots_[read_];
    if (!s.pending) return false;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    if (ctx->GetData(s.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return false;                               // not finished yet
    UINT64 a = 0, b = 0;
    const bool okA = ctx->GetData(s.t0.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    const bool okB = ctx->GetData(s.t1.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    s.pending = false;
    read_ = (read_ + 1) % kSlots;
    if (!okA || !okB || dj.Disjoint || dj.Frequency == 0 || b < a) return false;
    *ms = double(b - a) * 1000.0 / double(dj.Frequency);
    return true;
}

} // namespace fs
