// FlowScale sharpening pass: contrast-adaptive pre-sharpen (source resolution).
// Original implementation of the public CAS idea: a negative-lobe 5-tap
// unsharp kernel whose strength shrinks where local contrast is already high,
// clamped to the local min/max so it cannot ring or blow out flat regions.
//   srcSize == dstSize (runs before the scale pass)
#include "register_map.hlsli"

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 p  = int2(dt.xy);
    const int2 mx = int2(srcSize) - 1;

    const float4 c = src.Load(int3(p, 0));
    const float4 a = src.Load(int3(clamp(p + int2(0, -1), 0, mx), 0));
    const float4 b = src.Load(int3(clamp(p + int2(-1, 0), 0, mx), 0));
    const float4 d = src.Load(int3(clamp(p + int2( 1, 0), 0, mx), 0));
    const float4 e = src.Load(int3(clamp(p + int2(0,  1), 0, mx), 0));

    const float4 mn = min(c, min(min(a, b), min(d, e)));
    const float4 mxv = max(c, max(max(a, b), max(d, e)));

    // Adaptive amount: full strength at low local contrast, fading to 0 as the
    // neighbourhood approaches full range (edges are already sharp).
    const float contrast = saturate(Luma(mxv.rgb) - Luma(mn.rgb));
    const float amp = saturate(sharpen) * 0.6 * (1.0 - contrast);

    const float4 lap = c - (a + b + d + e) * 0.25;       // high-pass
    const float4 outC = c + amp * lap;                    // + = sharpen
    dst[dt.xy] = float4(clamp(outC, mn, mxv).rgb, 1.0);
}
