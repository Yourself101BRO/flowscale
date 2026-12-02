#include "framegen/FrameGen.h"
#include "util/Common.h"
#include "util/Log.h"
#include <algorithm>
#include <cmath>

namespace fs {

static std::wstring FgShaderDir() { return ShaderDir() + L"\\framegen"; }

void FrameGen::BuildYChain(YChain& y) {
    auto makeTex = [&](uint32_t w, uint32_t h, DXGI_FORMAT fmt, UINT bind, CPtr<ID3D11Texture2D>& tex) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = std::max(1u, w); td.Height = std::max(1u, h);
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = fmt; td.SampleDesc.Count = 1;
        td.BindFlags = bind;
        ThrowIfFailed(dev_->Dev()->CreateTexture2D(&td, nullptr, tex.GetAddressOf()), "fg tex");
    };
    auto makeSrv = [&](ID3D11Texture2D* tex, DXGI_FORMAT fmt, CPtr<ID3D11ShaderResourceView>& srv) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = fmt; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
        ThrowIfFailed(dev_->Dev()->CreateShaderResourceView(tex, &sd, srv.GetAddressOf()), "fg srv");
    };
    auto makeUav = [&](ID3D11Texture2D* tex, DXGI_FORMAT fmt, CPtr<ID3D11UnorderedAccessView>& uav) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = fmt; ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ThrowIfFailed(dev_->Dev()->CreateUnorderedAccessView(tex, &ud, uav.GetAddressOf()), "fg uav");
    };

    makeTex(w_, h_, fmt_, D3D11_BIND_SHADER_RESOURCE, y.rgba);
    makeSrv(y.rgba.Get(), fmt_, y.rgbaSrv);

    const UINT lumaBind = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    makeTex(w_, h_, DXGI_FORMAT_R8_UNORM, lumaBind, y.full);
    makeTex(w_ / 2, h_ / 2, DXGI_FORMAT_R8_UNORM, lumaBind, y.half);
    makeTex(w_ / 4, h_ / 4, DXGI_FORMAT_R8_UNORM, lumaBind, y.quart);
    makeSrv(y.full.Get(), DXGI_FORMAT_R8_UNORM, y.fullSrv);
    makeSrv(y.half.Get(), DXGI_FORMAT_R8_UNORM, y.halfSrv);
    makeSrv(y.quart.Get(), DXGI_FORMAT_R8_UNORM, y.quartSrv);
    makeUav(y.full.Get(), DXGI_FORMAT_R8_UNORM, y.fullUav);
    makeUav(y.half.Get(), DXGI_FORMAT_R8_UNORM, y.halfUav);
    makeUav(y.quart.Get(), DXGI_FORMAT_R8_UNORM, y.quartUav);
}

void FrameGen::ComputeYChain(YChain& y) {
    ID3D11DeviceContext* ctx = dev_->Ctx();
    ID3D11UnorderedAccessView* nullUav = nullptr;
    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };

    auto dispatchLuma = [&](CShader& cs, ID3D11ShaderResourceView* srv,
                            CPtr<ID3D11UnorderedAccessView>& uav, uint32_t w, uint32_t h) {
        FgCb p{};
        p.srcSize[0] = w_; p.srcSize[1] = h_;
        p.dstSize[0] = w;  p.dstSize[1] = h;
        p.tParam = (hdr_ && &cs == &toY_) ? 1.0f : 0.0f;    // rgba_to_y: perceptual luma for scRGB
        UploadCb(ctx, cb_.Get(), p);
        ctx->CSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        ctx->CSSetShaderResources(0, 1, &srv);
        ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        ctx->CSSetShader(cs.Get(), nullptr, 0);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
        ctx->CSSetShaderResources(0, 1, nullSrv);
        ctx->CSSetShader(nullptr, nullptr, 0);
    };

    dispatchLuma(toY_,   y.rgbaSrv.Get(), y.fullUav,  w_,     h_);
    dispatchLuma(down2x_, y.fullSrv.Get(), y.halfUav, w_ / 2, h_ / 2);
    dispatchLuma(down2x_, y.halfSrv.Get(), y.quartUav, w_ / 4, h_ / 4);
}

void FrameGen::EstimateFlow(YChain& from, YChain& to, Flow& out) {
    ID3D11DeviceContext* ctx = dev_->Ctx();
    ID3D11UnorderedAccessView* nullUav = nullptr;
    ID3D11ShaderResourceView* nullSrv[4] = {};

    FgCb p{};
    p.srcSize[0] = w_; p.srcSize[1] = h_;
    p.dstSize[0] = gw_; p.dstSize[1] = gh_;
    p.searchR = coarseR_; p.refineR = refineR_; p.gridStep = gridStep_;
    p.flowClamp = FlowClampPx();
    UploadCb(ctx, cb_.Get(), p);
    ctx->CSSetConstantBuffers(0, 1, cb_.GetAddressOf());

    auto pass = [&](CShader& cs, ID3D11ShaderResourceView* s0, ID3D11ShaderResourceView* s1,
                    ID3D11ShaderResourceView* s2, ID3D11ShaderResourceView* s3,
                    ID3D11UnorderedAccessView* dst) {
        ID3D11ShaderResourceView* srvs[4] = { s0, s1, s2, s3 };
        ctx->CSSetShaderResources(0, 4, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &dst, nullptr);
        ctx->CSSetShader(cs.Get(), nullptr, 0);
        ctx->Dispatch((gw_ + 7) / 8, (gh_ + 7) / 8, 1);
        ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
        ctx->CSSetShaderResources(0, 4, nullSrv);
    };

    // The shaders' "prev" input is where content comes FROM; the field lives on
    // the cells of their "cur" input.
    pass(coarse_, from.quartSrv.Get(), to.quartSrv.Get(), nullptr, nullptr, flowA_.uav.Get());
    // `out` still holds the previous frame's field of this direction: it is the
    // temporal seed candidate, then gets overwritten by the median pass.
    if (useRefine_) {
        pass(refine_, from.halfSrv.Get(), to.halfSrv.Get(), flowA_.srv.Get(), out.srv.Get(), flowB_.uav.Get());
        pass(full_,   from.fullSrv.Get(), to.fullSrv.Get(), flowB_.srv.Get(), nullptr, flowM_.uav.Get());
    } else {
        ctx->CopyResource(flowM_.tex.Get(), flowA_.tex.Get());
    }
    // Median (outliers) into scratch B, then edge-aware smoothing (jitter) into
    // the final field, guided by the luma of the frame the field lives on.
    pass(median_, flowM_.srv.Get(), nullptr, nullptr, nullptr, flowB_.uav.Get());
    pass(smooth_, flowB_.srv.Get(), to.quartSrv.Get(), nullptr, nullptr, out.uav.Get());
}

void FrameGen::RecomputeFlow() {
    EstimateFlow(a_, b_, bwd_);     // on cur cells, cur -> prev
    EstimateFlow(b_, a_, fwd_);     // on prev cells, prev -> cur
    dev_->Ctx()->CSSetShader(nullptr, nullptr, 0);
}

bool FrameGen::AllocFlow() {
    gw_ = std::max(1u, (w_ + gridStep_ - 1) / gridStep_);
    gh_ = std::max(1u, (h_ + gridStep_ - 1) / gridStep_);
    auto mkFlow = [&](Flow& f) {
        CPtr<ID3D11Texture2D>& tex = f.tex;
        CPtr<ID3D11ShaderResourceView>& srv = f.srv;
        CPtr<ID3D11UnorderedAccessView>& uav = f.uav;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = gw_; td.Height = gh_; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16_FLOAT; td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev_->Dev()->CreateTexture2D(&td, nullptr, tex.ReleaseAndGetAddressOf()))) return false;
        if (FAILED(dev_->Dev()->CreateShaderResourceView(tex.Get(), nullptr, srv.ReleaseAndGetAddressOf()))) return false;
        return SUCCEEDED(dev_->Dev()->CreateUnorderedAccessView(tex.Get(), nullptr, uav.ReleaseAndGetAddressOf()));
    };
    if (!mkFlow(flowA_) || !mkFlow(flowB_) || !mkFlow(flowM_) || !mkFlow(bwd_) || !mkFlow(fwd_)) {
        LOGE("FrameGen: flow texture allocation failed (%ux%u)", gw_, gh_);
        return false;
    }
    // Fresh fields are zero motion (they seed the next estimate temporally).
    const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
    for (Flow* f : { &flowA_, &flowB_, &flowM_, &bwd_, &fwd_ })
        dev_->Ctx()->ClearUnorderedAccessViewFloat(f->uav.Get(), zero);
    allocStep_ = gridStep_;
    hasPrev_ = false;                        // the flow field must be recomputed
    ++generation_;
    return true;
}

bool FrameGen::Init(Device& dev, uint32_t srcW, uint32_t srcH, DXGI_FORMAT srcFmt,
                    FgQuality q, float artifactSup, bool hudProtect, bool hdr) {
    Shutdown();
    dev_ = &dev;
    hdr_ = hdr;
    outFmt_ = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
    w_ = srcW; h_ = srcH; fmt_ = srcFmt;
    try {
        const std::wstring dir = FgShaderDir();
        if (!toY_.Compile(dev.Dev(), dir + L"\\rgba_to_y.hlsl"))     return false;
        if (!down2x_.Compile(dev.Dev(), dir + L"\\downsample2x.hlsl")) return false;
        if (!coarse_.Compile(dev.Dev(), dir + L"\\flow_coarse.hlsl")) return false;
        if (!refine_.Compile(dev.Dev(), dir + L"\\flow_refine.hlsl")) return false;
        if (!full_.Compile(dev.Dev(), dir + L"\\flow_full.hlsl"))     return false;
        if (!median_.Compile(dev.Dev(), dir + L"\\flow_median.hlsl")) return false;
        if (!smooth_.Compile(dev.Dev(), dir + L"\\flow_smooth.hlsl")) return false;
        if (!blend_.Compile(dev.Dev(), dir + L"\\warp_blend.hlsl"))   return false;

        cb_        = dev.CreateConstantBuffer(sizeof(FgCb));
        samPoint_  = dev.CreateSampler(false);
        samLinear_ = dev.CreateSampler(true);

        BuildYChain(a_);
        BuildYChain(b_);

        // Generated output at source resolution (the scaler chain scales it after).
        out_ = dev.CreateTexture(w_, h_, outFmt_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        ThrowIfFailed(dev.Dev()->CreateUnorderedAccessView(out_.Get(), nullptr, outUav_.GetAddressOf()), "fg out uav");
    } catch (const std::exception& e) {
        LOGE("FrameGen init failed: %s", e.what());
        Shutdown();
        return false;
    }

    hasPrev_ = hasCur_ = false;
    allocStep_ = 0;
    if (!ApplySettings(q, artifactSup, hudProtect)) { Shutdown(); return false; }
    LOGI("FrameGen ready (%ux%u, flow grid %ux%u, step %d)", w_, h_, gw_, gh_, gridStep_);
    return true;
}

bool FrameGen::ApplySettings(FgQuality q, float artifactSup, bool hudProtect) {
    hudProtect_ = hudProtect;
    switch (q) {
    case FgQuality::Performance:
        coarseR_ = 10; refineR_ = 0; useRefine_ = false; gridStep_ = 16; break;
    case FgQuality::Balanced:
        coarseR_ = 12; refineR_ = 5; useRefine_ = true; gridStep_ = 8; break;
    case FgQuality::Quality:
        coarseR_ = 16; refineR_ = 6; useRefine_ = true; gridStep_ = 8; break;
    }
    // Artifact suppression slider: stronger = smaller flow clamp + harder occlusion falloff.
    const float sup = std::clamp(artifactSup, 0.0f, 1.0f);
    clampFrac_ = 0.04f + 0.16f * (1.0f - sup);
    // Stronger suppression = stricter round-trip test (more pixels fall back to
    // the side that is visible in both frames, or to the nearer real frame).
    sigmaRt_ = 4.0f - 3.0f * sup;
    // Grid flows are bilinear between cell centres: allow residuals that scale
    // with the cell size (the CPU reference uses 0.5 px for exact dense flow).
    sigmaRes_ = 0.5f + 0.05f * float(gridStep_);
    // Grid step changes the flow-field size: re-allocate (history must re-arm).
    if (dev_ && gridStep_ != allocStep_) return AllocFlow();
    return true;
}

void FrameGen::OnNewRealFrame(ID3D11Texture2D* rgba) {
    // Rotate: prev <- cur, cur <- new frame; recompute flow for the new segment.
    if (hasCur_) { std::swap(a_, b_); hasPrev_ = true; }
    dev_->Ctx()->CopyResource(b_.rgba.Get(), rgba);
    ComputeYChain(b_);
    hasCur_ = true;
    RecomputeFlow();
}

ID3D11Texture2D* FrameGen::Generate(double t) {
    if (!Ready()) return b_.rgba.Get();

    ID3D11DeviceContext* ctx = dev_->Ctx();
    FgCb p{};
    p.srcSize[0] = w_; p.srcSize[1] = h_;
    p.dstSize[0] = w_; p.dstSize[1] = h_;
    p.tParam = static_cast<float>(t);
    p.sigmaRes = sigmaRes_;
    p.sigmaRt = sigmaRt_;
    p.gridStep = gridStep_;
    p.flowClamp = FlowClampPx();
    p.hudLock = hudProtect_ ? 1.0f : 0.0f;
    UploadCb(ctx, cb_.Get(), p);

    ID3D11ShaderResourceView* srvs[4] = {
        a_.rgbaSrv.Get(), b_.rgbaSrv.Get(), bwd_.srv.Get(), fwd_.srv.Get()
    };
    ID3D11UnorderedAccessView* nullUav = nullptr;
    ID3D11SamplerState* sams[2] = { samPoint_.Get(), samLinear_.Get() };

    ctx->CSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->CSSetShaderResources(0, 4, srvs);
    ctx->CSSetSamplers(0, 2, sams);
    ctx->CSSetUnorderedAccessViews(0, 1, outUav_.GetAddressOf(), nullptr);
    ctx->CSSetShader(blend_.Get(), nullptr, 0);
    ctx->Dispatch((w_ + 7) / 8, (h_ + 7) / 8, 1);
    ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
    ID3D11ShaderResourceView* nullSrv[4] = {};
    ctx->CSSetShaderResources(0, 4, nullSrv);
    ctx->CSSetShader(nullptr, nullptr, 0);
    return out_.Get();
}

void FrameGen::Shutdown() {
    a_ = {}; b_ = {};
    flowA_ = {}; flowB_ = {}; flowM_ = {}; bwd_ = {}; fwd_ = {};
    out_.Reset(); outUav_.Reset(); cb_.Reset(); samPoint_.Reset(); samLinear_.Reset();
    dev_ = nullptr;
    w_ = h_ = gw_ = gh_ = 0;
    allocStep_ = 0;
    hasPrev_ = hasCur_ = false;
}

} // namespace fs
