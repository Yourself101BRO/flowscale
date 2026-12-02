// FrameGen pass: 3x3 component-wise median of a flow field (outlier removal).
// Block matching produces isolated wrong vectors on flat or repetitive
// texture; a median keeps motion edges sharp while removing them.
//   t0 flow in (R16G16F), u0 flow out, b0 FgParams (dstSize = flow grid size)
Texture2D<float2>   flowIn  : register(t0);
RWTexture2D<float2> flowOut : register(u0);

cbuffer FgParams : register(b0)
{
    uint2 srcSize;
    uint2 dstSize;      // flow grid size
    float tParam;
    float sigmaRes;
    float sigmaRt;
    float flowClamp;
    int   searchR;
    int   refineR;
    int   gridStep;
    float sharpen;
}

// Median of 9 via a fixed sorting network (Paeth / Devillard, 19 compare-swaps).
#define S2(a, b) { const float lo = min(a, b); b = max(a, b); a = lo; }
float Median9(float p0, float p1, float p2, float p3, float p4, float p5, float p6, float p7, float p8)
{
    S2(p1, p2); S2(p4, p5); S2(p7, p8); S2(p0, p1); S2(p3, p4); S2(p6, p7);
    S2(p1, p2); S2(p4, p5); S2(p7, p8); S2(p0, p3); S2(p5, p8); S2(p4, p7);
    S2(p3, p6); S2(p1, p4); S2(p2, p5); S2(p4, p7); S2(p4, p2); S2(p6, p4);
    S2(p4, p2);
    return p4;
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 mx = int2(dstSize) - 1;
    float2 v[9];
    [unroll] for (int j = 0; j < 3; ++j)
        [unroll] for (int i = 0; i < 3; ++i)
            v[j * 3 + i] = flowIn.Load(int3(clamp(int2(dt.xy) + int2(i - 1, j - 1), 0, mx), 0));
    flowOut[dt.xy] = float2(Median9(v[0].x, v[1].x, v[2].x, v[3].x, v[4].x, v[5].x, v[6].x, v[7].x, v[8].x),
                            Median9(v[0].y, v[1].y, v[2].y, v[3].y, v[4].y, v[5].y, v[6].y, v[7].y, v[8].y));
}
