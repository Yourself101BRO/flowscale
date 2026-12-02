// FrameGen pass: anti-aliased 2x downsample for the luma pyramid (dstSize = half of source).
//   t0 R8 source, u0 R8 destination, b0 FgParams
Texture2D<float> texSrc  : register(t0);
RWTexture2D<float> dstY  : register(u0);

cbuffer FgParams : register(b0)
{
    uint2 srcSize;
    uint2 dstSize;
    float tParam;
    float sigmaRes;
    float sigmaRt;
    float flowClamp;
    int   searchR;
    int   refineR;
    int   gridStep;
    float hudLock;
}

// Anti-aliased 2x decimation: separable [1 3 3 1] / 8 kernel over a 4x4
// footprint (a 2x2 box aliases fine texture so badly that a half-pixel shift
// at the coarse level decorrelates it — measured on WARP in CI).
[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 mx = int2(dstSize) * 2 - 1;           // last source texel
    const int2 base = int2(dt.xy) * 2 - 1;
    static const float w[4] = { 1.0, 3.0, 3.0, 1.0 };
    float s = 0.0;
    [unroll] for (int j = 0; j < 4; ++j)
        [unroll] for (int i = 0; i < 4; ++i)
            s += w[i] * w[j] * texSrc.Load(int3(clamp(base + int2(i, j), int2(0, 0), mx), 0));
    dstY[dt.xy] = s * (1.0 / 64.0);
}
