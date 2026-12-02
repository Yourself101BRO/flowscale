// FlowScale sharpening pass: robust contrast-adaptive sharpening (RCAS-style),
// at output resolution after scaling.
// Original implementation following the public description of RCAS in AMD's
// FidelityFX Super Resolution 1 documentation (MIT): a 4-tap cross whose
// negative lobe is limited per channel so the result can never leave the
// neighbourhood's [min, max] range (no halos).
//   srcSize == dstSize (runs after the scale pass)
#include "register_map.hlsli"

static const float kLobeLimit = 0.25 - (1.0 / 16.0);

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 p  = int2(dt.xy);
    const int2 mx = int2(srcSize) - 1;

    //    b
    //  d e f
    //    h
    const float3 b = src.Load(int3(clamp(p + int2(0, -1), 0, mx), 0)).rgb;
    const float3 d = src.Load(int3(clamp(p + int2(-1, 0), 0, mx), 0)).rgb;
    const float3 e = src.Load(int3(p, 0)).rgb;
    const float3 f = src.Load(int3(clamp(p + int2( 1, 0), 0, mx), 0)).rgb;
    const float3 h = src.Load(int3(clamp(p + int2(0,  1), 0, mx), 0)).rgb;

    const float3 mn4 = min(min(b, d), min(f, h));
    const float3 mx4 = max(max(b, d), max(f, h));

    // Largest negative lobe that keeps the output inside [0,1] for every channel.
    const float3 hitMin = mn4 / max(4.0 * mx4, 1e-5);
    const float3 hitMax = (1.0 - mx4) / min(4.0 * mn4 - 4.0, -1e-5);
    const float3 lobe3 = max(-hitMin, hitMax);
    const float lobe = max(-kLobeLimit, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * saturate(sharpen);

    const float3 outC = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    // The lobe limit above only keeps the result inside [0, 1]; clamp to the
    // local range as well so a hard edge never gains a halo (GPU-tested).
    dst[dt.xy] = float4(clamp(outC, min(mn4, e), max(mx4, e)), 1.0);
}
