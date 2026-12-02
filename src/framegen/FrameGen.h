// FlowScale — frame generation: flow-based interpolation engine.
//
// Pipeline on every new real frame:
//   rgba_to_y  -> yA (full)  -> downsample2x -> yB (1/2) -> downsample2x -> yC (1/4)
//   for both directions (backward: cur -> prev on cur cells; forward: prev -> cur
//   on prev cells):
//     flow_coarse (1/4-res SAD search) -> flowA
//     flow_refine (1/2-res, multi-candidate seeded) -> flowB
//     flow_full   (full-res ±2 px, 8x8 block, parabola sub-pixel) -> flowM
//     flow_median (3x3 outlier removal) -> flowB
//     flow_smooth (edge-aware joint bilateral, guided by luma) -> bwd_ / fwd_
// On generated ticks:
//   warp_blend(prev, cur, bwd, fwd, t) -> generated RGBA (source resolution):
//   per output pixel, solves both sides' source positions by fixed-point
//   iteration and weights them by convergence and forward/backward
//   consistency (occlusion reasoning; CPU reference fs::flow::InterpolateBidirectional).
// The scaler chain treats generated frames exactly like real ones afterwards.
#pragma once
#include <cmath>
#include "gfx/CShader.h"
#include "gfx/Device.h"
#include "core/Settings.h"

namespace fs {

// Shared HLSL cbuffer layout (src/framegen/shaders/register_map.hlsli).
struct FgCb {
    uint32_t srcSize[2];
    uint32_t dstSize[2];
    float    tParam;
    float    sigmaRes;    // warp: residual tolerance of the fixed-point solve (px)
    float    sigmaRt;     // warp: forward/backward round-trip tolerance (px)
    float    flowClamp;
    int32_t  searchR;
    int32_t  refineR;
    int32_t  gridStep;
    float    hudLock;     // warp: 1 = static-detail (HUD / text) lock on
};
static_assert(sizeof(FgCb) == 48, "cbuffer layout drift");

inline void UploadCb(ID3D11DeviceContext* ctx, ID3D11Buffer* cb, const FgCb& v) {
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &v, sizeof(v));
        ctx->Unmap(cb, 0);
    }
}

class FrameGen {
public:
    // Compiles shaders and allocates textures for a source size/format.
    // `srcFmt` is the format of the frames passed to OnNewRealFrame().
    // hdr: frames are FP16 scRGB; the generated output is FP16 and motion is
    // estimated on a perceptual (highlight-compressed) luma.
    bool Init(Device& dev, uint32_t srcW, uint32_t srcH, DXGI_FORMAT srcFmt,
              FgQuality q, float artifactSup, bool hudProtect = true, bool hdr = false);
    void Shutdown();
    // Forget history (e.g. after a discontinuity); the next two frames re-arm.
    void ResetHistory() { hasPrev_ = hasCur_ = false; }

    // Feed a new real frame (engine-owned texture); internally rotates prev<-cur.
    // Runs on the present thread with the shared context.
    void OnNewRealFrame(ID3D11Texture2D* rgba);

    // True once two real frames are in history (generation becomes possible).
    bool Ready() const { return hasPrev_ && hasCur_; }

    // Generate the interpolated frame at sub-frame position t; the returned
    // texture stays valid until the next Generate()/OnNewRealFrame() call.
    ID3D11Texture2D* Generate(double t);

    // Applies quality/artifact-suppression changes live; re-allocates the flow
    // field when the preset changes its grid step. Returns false on failure.
    bool ApplySettings(FgQuality q, float artifactSup, bool hudProtect = true);

    // Increments whenever history is invalidated (init, flow re-allocation);
    // the engine resets its pacer when it changes.
    uint32_t    Generation() const { return generation_; }
    // Read-only views for tests/diagnostics: final (median-filtered) fields,
    // R16G16_FLOAT, one texel per flow cell, values in source px.
    ID3D11Texture2D* BackwardFlow() const { return bwd_.tex.Get(); }
    // Diagnostics: luma pyramid level (0 full, 1 half, 2 quarter) of the
    // previous (cur=false) or latest (cur=true) frame; raw coarse / refined
    // scratch fields of the LAST direction estimated (the forward one).
    ID3D11Texture2D* Luma(bool cur, int level) const {
        const YChain& y = cur ? b_ : a_;
        return level == 0 ? y.full.Get() : level == 1 ? y.half.Get() : y.quart.Get();
    }
    ID3D11Texture2D* CoarseScratch()  const { return flowA_.tex.Get(); }
    ID3D11Texture2D* RefinedScratch() const { return flowM_.tex.Get(); }   // full-res refined (pre-median)
    ID3D11Texture2D* ForwardFlow()  const { return fwd_.tex.Get(); }
    int              GridStep()     const { return gridStep_; }
    uint32_t    Width()  const { return w_; }
    uint32_t    Height() const { return h_; }
    DXGI_FORMAT Format() const { return fmt_; }
    DXGI_FORMAT OutFormat() const { return outFmt_; }

private:
    struct YChain {  // rgba + luma pyramid (full / 1/2 / 1/4)
        CPtr<ID3D11Texture2D> rgba;
        CPtr<ID3D11Texture2D> full, half, quart;
        CPtr<ID3D11ShaderResourceView> rgbaSrv, fullSrv, halfSrv, quartSrv;
        CPtr<ID3D11UnorderedAccessView> fullUav, halfUav, quartUav;
    };
    void BuildYChain(YChain& y);
    void ComputeYChain(YChain& y);          // rgba -> full -> half -> quart
    void RecomputeFlow();                   // coarse (+ refine) after each real frame
    bool AllocFlow();                       // flow textures for the current grid step
    float FlowClampPx() const { return clampFrac_ * sqrtf(float(w_ * w_ + h_ * h_)); }

    Device* dev_ = nullptr;
    uint32_t w_ = 0, h_ = 0, gw_ = 0, gh_ = 0;
    DXGI_FORMAT fmt_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    DXGI_FORMAT outFmt_ = DXGI_FORMAT_R8G8B8A8_UNORM;   // RGBA8 (typed-UAV safe) or RGBA16F (HDR)
    bool        hdr_ = false;

    YChain a_, b_;                          // a = previous real frame, b = latest
    bool hasPrev_ = false, hasCur_ = false;

    // A/B: coarse/refined scratch; bwd_/fwd_: final (median-filtered) fields.
    struct Flow { CPtr<ID3D11Texture2D> tex; CPtr<ID3D11ShaderResourceView> srv; CPtr<ID3D11UnorderedAccessView> uav; };
    Flow flowA_, flowB_, flowM_, bwd_, fwd_;   // A coarse, B half-res then median, M full-res
    void EstimateFlow(YChain& from, YChain& to, Flow& out);   // field on `to` cells, pointing to -> from
    CPtr<ID3D11Texture2D> out_;             // RGBA8 (typed-UAV safe on all D3D11 HW)
    CPtr<ID3D11UnorderedAccessView> outUav_;
    CPtr<ID3D11Buffer> cb_;
    CPtr<ID3D11SamplerState> samPoint_, samLinear_;

    CShader toY_, down2x_, coarse_, refine_, full_, median_, smooth_, blend_;

    // Tunables (quality preset + artifact suppression slider).
    int   coarseR_ = 12, refineR_ = 5;
    int   gridStep_ = 8;
    int   allocStep_ = 0;
    uint32_t generation_ = 0;                   // grid step the flow textures were sized for
    bool  useRefine_ = true;
    float sigmaRes_ = 0.9f, sigmaRt_ = 2.5f, clampFrac_ = 0.12f;
    bool  hudProtect_ = true;
};

} // namespace fs
