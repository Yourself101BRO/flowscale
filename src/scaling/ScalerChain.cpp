#include "scaling/ScalerChain.h"
#include "util/Common.h"
#include "util/Log.h"
#include <algorithm>

namespace fs {

static std::wstring ShaderRoot() { return ShaderDir() + L"\\scaling"; }

static bool MakeRw(ID3D11Device* dev, DXGI_FORMAT fmt, uint32_t w, uint32_t h, CPtr<ID3D11Texture2D>& tex,
                   CPtr<ID3D11ShaderResourceView>* srv, CPtr<ID3D11UnorderedAccessView>& uav) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = std::max(1u, w); td.Height = std::max(1u, h); td.MipLevels = 1; td.ArraySize = 1;
    td.Format = fmt; td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, tex.ReleaseAndGetAddressOf()))) return false;
    if (srv && FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, srv->ReleaseAndGetAddressOf()))) return false;
    return SUCCEEDED(dev->CreateUnorderedAccessView(tex.Get(), nullptr, uav.ReleaseAndGetAddressOf()));
}

bool ScalerChain::Init(Device& dev, const Settings& s, uint32_t srcW, uint32_t srcH,
                       uint32_t outW, uint32_t outH, bool hdr) {
    Shutdown();
    dev_ = &dev;
    hdr_ = hdr;
    workFmt_ = hdr ? kWorkFormatHdr : kWorkFormatSdr;
    sw_ = srcW; sh_ = srcH; ow_ = outW; oh_ = outH;

    cb_        = dev.CreateConstantBuffer(sizeof(ShaderParamsCB));
    samPoint_  = dev.CreateSampler(false);
    samLinear_ = dev.CreateSampler(true);

    ID3D11Device* d = dev.Dev();
    if (!MakeRw(d, workFmt_, sw_, sh_, casTex_, &casSrv_, casUav_) ||
        !MakeRw(d, workFmt_, ow_, oh_, outTex_, &outSrv_, outUav_) ||
        !MakeRw(d, workFmt_, ow_, oh_, rcasTex_, nullptr, rcasUav_)) {
        status_ = L"failed to create scaler textures";
        return false;
    }

    const std::wstring root = ShaderRoot();
    if (!cas_.Compile(d, root + L"\\cas.hlsl"))   { status_ = L"CAS compile failed: "  + Utf8ToWide(cas_.LastError());  return false; }
    if (!rcas_.Compile(d, root + L"\\rcas.hlsl")) { status_ = L"RCAS compile failed: " + Utf8ToWide(rcas_.LastError()); return false; }
    return Build(s);
}

bool ScalerChain::Build(const Settings& s) {
    const std::wstring root = ShaderRoot();
    ID3D11Device* d = dev_->Dev();
    bool ok = true;
    switch (s.algo) {
    case ScaleAlgo::Nearest:       ok = scale_.Compile(d, root + L"\\nearest.hlsl"); break;
    case ScaleAlgo::Bilinear:      ok = scale_.Compile(d, root + L"\\bilinear.hlsl"); break;
    case ScaleAlgo::SharpBilinear: ok = scale_.Compile(d, root + L"\\sharp_bilinear.hlsl"); break;
    case ScaleAlgo::Lanczos3:      ok = scale_.Compile(d, root + L"\\lanczos3.hlsl"); break;
    case ScaleAlgo::FS1:           ok = scale_.Compile(d, root + L"\\fs1.hlsl"); break;
    case ScaleAlgo::FSR1:          ok = scale_.Compile(d, root + L"\\fsr_easu.hlsl"); break;
    case ScaleAlgo::UserShader: {
        // Only plain file names inside shaders\user are accepted.
        const std::wstring& n = s.userShaderName;
        if (n.empty() || n.find_first_of(L"\\/:") != std::wstring::npos || n.find(L"..") != std::wstring::npos) {
            status_ = L"no valid user shader selected";
            built_ = false;
            return false;
        }
        ok = scale_.Compile(d, ShaderDir() + L"\\user\\" + n);
        break;
    }
    }
    if (!ok) { status_ = L"shader compile failed: " + Utf8ToWide(scale_.LastError()); built_ = false; return false; }

    algo_ = s.algo;
    userShader_ = s.userShaderName;
    casAmount_ = s.casAmount;
    rcasAmount_ = s.rcasAmount;
    useCas_  = casAmount_  > 0.001f;
    useRcas_ = rcasAmount_ > 0.001f && s.algo != ScaleAlgo::Nearest;
    status_ = L"ok";
    built_ = true;
    return true;
}

bool ScalerChain::ApplySettings(Device& dev, const Settings& s, uint32_t srcW, uint32_t srcH,
                                uint32_t outW, uint32_t outH) {
    if (!dev_ || srcW != sw_ || srcH != sh_ || outW != ow_ || outH != oh_)
        return Init(dev, s, srcW, srcH, outW, outH, hdr_);
    if (s.algo != algo_ || s.userShaderName != userShader_)
        return Build(s);
    casAmount_ = s.casAmount;
    rcasAmount_ = s.rcasAmount;
    useCas_  = casAmount_  > 0.001f;
    useRcas_ = rcasAmount_ > 0.001f && algo_ != ScaleAlgo::Nearest;
    return built_;
}

void ScalerChain::ReloadUserShader() {
    if (!dev_ || algo_ != ScaleAlgo::UserShader || userShader_.empty()) return;
    const int r = scale_.RecompileIfChanged(dev_->Dev());
    if (r == 0) LOGI("User shader reloaded: %ls", userShader_.c_str());
    else if (r < -1) LOGW("User shader reload failed, keeping previous: %s", scale_.LastError().c_str());
}

ID3D11ShaderResourceView* ScalerChain::SrvFor(ID3D11Texture2D* tex) {
    for (auto& e : srvCache_) if (e.tex == tex && e.srv) return e.srv.Get();
    SrvEntry& e = srvCache_[srvNext_];
    srvNext_ = (srvNext_ + 1) % int(srvCache_.size());
    e.tex = tex;
    // nullptr desc = full-resource view in the texture's own format.
    if (FAILED(dev_->Dev()->CreateShaderResourceView(tex, nullptr, e.srv.ReleaseAndGetAddressOf()))) {
        e.tex = nullptr;
        return nullptr;
    }
    return e.srv.Get();
}

void ScalerChain::Pass(CShader& cs, ID3D11ShaderResourceView* in, uint32_t inW, uint32_t inH,
                       ID3D11UnorderedAccessView* out, uint32_t outW, uint32_t outH, float sharpen) {
    ShaderParamsCB p{};
    p.srcSize[0] = inW;  p.srcSize[1] = inH;
    p.dstSize[0] = outW; p.dstSize[1] = outH;
    p.factor = float(outW) / float(std::max(1u, inW));
    p.sharpen = sharpen;
    p.hdr = hdr_ ? 1.0f : 0.0f;
    ID3D11SamplerState* sams[2] = { samPoint_.Get(), samLinear_.Get() };
    dev_->Ctx()->CSSetSamplers(0, 2, sams);
    cs.Dispatch(dev_->Ctx(), &in, 1, out, p, cb_.Get());
}

void ScalerChain::Process(ID3D11Texture2D* src) {
    if (!dev_ || !built_ || !scale_.Get() || !src) return;
    ID3D11ShaderResourceView* in = SrvFor(src);
    if (!in) return;

    if (useCas_) {
        Pass(cas_, in, sw_, sh_, casUav_.Get(), sw_, sh_, casAmount_);
        in = casSrv_.Get();
    }
    // FS1 uses `sharpen` as its edge-boost strength.
    Pass(scale_, in, sw_, sh_, outUav_.Get(), ow_, oh_, algo_ == ScaleAlgo::FS1 ? rcasAmount_ : 0.f);
    if (useRcas_)
        Pass(rcas_, outSrv_.Get(), ow_, oh_, rcasUav_.Get(), ow_, oh_, rcasAmount_);
}

void ScalerChain::Shutdown() {
    casTex_.Reset(); outTex_.Reset(); rcasTex_.Reset();
    casSrv_.Reset(); outSrv_.Reset();
    casUav_.Reset(); outUav_.Reset(); rcasUav_.Reset();
    cb_.Reset(); samPoint_.Reset(); samLinear_.Reset();
    for (auto& e : srvCache_) { e.tex = nullptr; e.srv.Reset(); }
    srvNext_ = 0;
    built_ = false;
    dev_ = nullptr;
}

} // namespace fs
