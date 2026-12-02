// FlowScale scaling pass: sharp bilinear (pixel art).
// Equivalent to an integer nearest-neighbour prescale followed by bilinear
// filtering to the final size: pixels stay crisp squares, and only the seams
// between source pixels (the non-integer remainder) are smoothed.
#include "register_map.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;

    const float2 srcF  = float2(srcSize);
    const float2 uv    = (float2(dt.xy) + 0.5) / float2(dstSize);
    const float2 texel = uv * srcF;                              // source-pixel coordinates
    const float2 scale = max(floor(float2(dstSize) / srcF), 1.0); // integer prescale

    const float2 base   = floor(texel);
    const float2 center = frac(texel) - 0.5;
    const float2 region = 0.5 - 0.5 / scale;                     // flat part of each pixel
    const float2 f = (center - clamp(center, -region, region)) * scale + 0.5;

    dst[dt.xy] = src.SampleLevel(samLinear, (base + f) / srcF, 0);
}
