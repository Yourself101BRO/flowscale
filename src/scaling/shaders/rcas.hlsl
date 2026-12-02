// FlowScale sharpening pass: robust contrast-adaptive sharpening (RCAS-style),
// at output resolution after scaling.
// Original implementation following the public description of RCAS in AMD's
// FidelityFX Super Resolution 1 documentation (MIT): a 4-tap cross whose
// negative lobe is limited per channel so the result never clips; edges get a
// small, bounded overshoot (acutance) — bounded in tests/gpu_tests.cpp.
//   srcSize == dstSize (runs after the scale pass)
#include "register_map.hlsli"

static const float kLobeLimit = 0.25 - (1.0 / 16.0);

// HDR: RCAS's limiter assumes [0, 1]. Sharpen in a reversible tone-mapped
// space x / (1 + x) (scRGB 1.0 -> 0.5, highlights -> < 1), then map back.
float3 ToWork(float3 c)   { return hdr > 0.5 ? max(c, 0.0) / (1.0 + max(c, 0.0)) : c; }
float3 FromWork(float3 c) { return hdr > 0.5 ? c / max(1.0 - c, 1e-4) : c; }

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 p  = int2(dt.xy);
    const int2 mx = int2(srcSize) - 1;

    //    b
    //  d e f
    //    h
    const float3 b = ToWork(src.Load(int3(clamp(p + int2(0, -1), 0, mx), 0)).rgb);
    const float3 d = ToWork(src.Load(int3(clamp(p + int2(-1, 0), 0, mx), 0)).rgb);
    const float3 e = ToWork(src.Load(int3(p, 0)).rgb);
    const float3 f = ToWork(src.Load(int3(clamp(p + int2( 1, 0), 0, mx), 0)).rgb);
    const float3 h = ToWork(src.Load(int3(clamp(p + int2(0,  1), 0, mx), 0)).rgb);

    const float3 mn4 = min(min(b, d), min(f, h));
    const float3 mx4 = max(max(b, d), max(f, h));

    // Largest negative lobe that keeps the output inside [0,1] for every channel.
    const float3 hitMin = mn4 / max(4.0 * mx4, 1e-5);
    const float3 hitMax = (1.0 - mx4) / min(4.0 * mn4 - 4.0, -1e-5);
    const float3 lobe3 = max(-hitMin, hitMax);
    const float lobe = max(-kLobeLimit, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * saturate(sharpen);

    const float3 outC = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    // The lobe limit keeps the result inside [0, 1] (no clipping). A mild,
    // bounded overshoot at edges is how a 4-tap sharpener adds acutance: a
    // local-range clamp made it a no-op on upscaled (linear-ramp) edges, as
    // measured by the GPU test. Overshoot is bounded by the test as well.
    dst[dt.xy] = float4(FromWork(saturate(outC)), 1.0);
}
