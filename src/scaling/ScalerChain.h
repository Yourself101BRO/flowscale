// FlowScale — scaling pipeline:
//   [CAS pre-sharpen @ source size] -> [scale pass -> out size] -> [RCAS @ out size]
//
// Every pass follows the standard contract (docs/SHADERS.md): t0 source,
// u0 destination, b0 ShaderParamsCB { srcSize = input size, dstSize = output
// size }. Builtin passes live in <exe>\shaders\scaling, user passes in
// <exe>\shaders\user (reloaded on request with Ctrl+Alt+F5).
//
// Intermediate and output textures are RGBA8: typed UAV stores to BGRA8 are
// optional on D3D11 hardware, RGBA8 is guaranteed. Inputs may be any format
// that has an SRV (BGRA8 from capture, RGBA8 from frame generation).
#pragma once
#include <array>
#include "gfx/CShader.h"
#include "gfx/Device.h"
#include "core/Settings.h"

namespace fs {

class ScalerChain {
public:
    static constexpr DXGI_FORMAT kWorkFormatSdr = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kWorkFormatHdr = DXGI_FORMAT_R16G16B16A16_FLOAT;   // scRGB, values > 1

    // (Re)builds for the given input/output sizes. Returns false on error
    // (StatusText() says why).
    // hdr: FP16 scRGB intermediates/outputs (RCAS runs in a tone-mapped space,
    // since its lobe limiter assumes a [0, 1] range).
    bool Init(Device& dev, const Settings& s, uint32_t srcW, uint32_t srcH,
              uint32_t outW, uint32_t outH, bool hdr = false);
    DXGI_FORMAT WorkFormat() const { return workFmt_; }
    void Shutdown();

    // Applies algorithm/sharpening changes; re-inits if sizes changed.
    bool ApplySettings(Device& dev, const Settings& s, uint32_t srcW, uint32_t srcH,
                       uint32_t outW, uint32_t outH);

    // Recompile the user shader if its file changed (keeps the last good one).
    void ReloadUserShader();

    // Runs the chain on `src` (srcW x srcH). Result: Output() (outW x outH).
    void Process(ID3D11Texture2D* src);
    ID3D11Texture2D* Output() const { return useRcas_ ? rcasTex_.Get() : outTex_.Get(); }

    const std::wstring& StatusText() const { return status_; }

private:
    bool Build(const Settings& s);
    ID3D11ShaderResourceView* SrvFor(ID3D11Texture2D* tex);
    void Pass(CShader& cs, ID3D11ShaderResourceView* in, uint32_t inW, uint32_t inH,
              ID3D11UnorderedAccessView* out, uint32_t outW, uint32_t outH, float sharpen);

    Device* dev_ = nullptr;

    CPtr<ID3D11Texture2D>           casTex_, outTex_, rcasTex_;
    CPtr<ID3D11ShaderResourceView>  casSrv_, outSrv_;
    CPtr<ID3D11UnorderedAccessView> casUav_, outUav_, rcasUav_;
    CPtr<ID3D11Buffer>              cb_;
    CPtr<ID3D11SamplerState>        samPoint_, samLinear_;

    // SRVs of external inputs (capture copy, generated frame), keyed by texture.
    struct SrvEntry { ID3D11Texture2D* tex = nullptr; CPtr<ID3D11ShaderResourceView> srv; };
    std::array<SrvEntry, 4> srvCache_{};
    int srvNext_ = 0;

    CShader cas_, rcas_, scale_;

    ScaleAlgo algo_ = ScaleAlgo::Lanczos3;
    std::wstring userShader_;
    uint32_t sw_ = 0, sh_ = 0, ow_ = 0, oh_ = 0;
    float casAmount_ = 0, rcasAmount_ = 0;
    bool  useCas_ = false, useRcas_ = false, built_ = false, hdr_ = false;
    DXGI_FORMAT workFmt_ = kWorkFormatSdr;

    std::wstring status_ = L"ok";
};

} // namespace fs
