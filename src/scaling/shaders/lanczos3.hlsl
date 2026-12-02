// FlowScale scaling pass: Lanczos-3 (3-lobe windowed sinc), 6x6 taps.
//
// Negative lobes are preserved but the final result is clamped to the local
// input min/max range to kill ringing halos around hard edges.
#include "register_map.hlsli"

// L(x) = sinc(x) * sinc(x / 3) for |x| < 3. (Earlier versions of this file
// used the 2-lobe kernel while calling it Lanczos-3.)
float Lanczos3(float x)
{
    x = abs(x);
    if (x < 1e-5) return 1.0;
    if (x >= 3.0) return 0.0;
    const float px = 3.14159265358979 * x;
    return 3.0 * sin(px) * sin(px / 3.0) / (px * px);
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;

    const float2 dstPx = float2(dt.x, dt.y) + 0.5;
    const float2 uv    = dstPx / float2(dstSize);
    const float2 srcPx = uv * float2(srcSize) - 0.5;      // source-space position
    const float2 base  = floor(srcPx);

    float4 acc = 0, mn = 1e9, mx = -1e9;
    float wsum = 0;
    [unroll]
    for (int j = -2; j <= 3; ++j)
    {
        const float wy = Lanczos3((srcPx.y - (base.y + j)) );
        [unroll]
        for (int i = -2; i <= 3; ++i)
        {
            const float2 p = clamp(base + float2(i, j) + 0.5, 0.5, float2(srcSize) - 0.5);
            const float  w = wy * Lanczos3(srcPx.x - (base.x + i));
            float4 s = src.SampleLevel(samPoint, p / float2(srcSize), 0);
            acc += s * w;
            wsum += w;
            mn = min(mn, s);
            mx = max(mx, s);
        }
    }

    float4 outC = acc / wsum;
    dst[dt.xy] = clamp(outC, mn, mx);
}
