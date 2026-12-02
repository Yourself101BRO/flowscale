// FlowScale scaling pass: AMD FidelityFX Super Resolution 1 — EASU upscaling.
//
// Uses AMD's unmodified headers (ffx/ffx_a.h, ffx/ffx_fsr1.h, MIT, see
// ffx/README.md) in their FP32 path (Shader Model 5). EASU's constants are
// derived in-shader from the standard contract's srcSize/dstSize with AMD's
// own FsrEasuCon() (documented to work on CPU or GPU), so this pass plugs
// into the scaler chain like every other algorithm. Pair with the RCAS
// slider ("Sharpen after scaling"), as AMD recommends.
#include "register_map.hlsli"

#define A_GPU 1
#define A_HLSL 1
#include "ffx/ffx_a.h"

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return src.GatherRed(samLinear, p, int2(0, 0)); }
AF4 FsrEasuGF(AF2 p) { return src.GatherGreen(samLinear, p, int2(0, 0)); }
AF4 FsrEasuBF(AF2 p) { return src.GatherBlue(samLinear, p, int2(0, 0)); }
#include "ffx/ffx_fsr1.h"

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    AU4 con0, con1, con2, con3;
    FsrEasuCon(con0, con1, con2, con3,
               AF1(srcSize.x), AF1(srcSize.y),     // viewport = whole input
               AF1(srcSize.x), AF1(srcSize.y),     // input resource size
               AF1(dstSize.x), AF1(dstSize.y));    // output size
    AF3 c;
    FsrEasuF(c, AU2(dt.xy), con0, con1, con2, con3);
    dst[dt.xy] = float4(max(c, 0.0), 1.0);        // UNORM targets clamp; FP16 (HDR) keeps > 1
}
