// FrameGen pass: edge-aware (joint bilateral) smoothing of a flow field.
// Executable specification: fs::flow::JointBilateralFlow (src/core/FlowMath.h).
//
// Runs after the 3x3 median: the median removes outliers, this pass removes
// the remaining block-matching jitter. Neighbour cells are averaged only where
// the guide image (luma of the frame the field lives on, sampled at the cell
// centres) looks the same, so motion boundaries on image edges stay sharp.
//   t0 flow in, t1 guide luma (1/4 res), u0 flow out, b0 FgParams (dstSize = grid)
Texture2D<float2>   flowIn  : register(t0);
Texture2D<float>    guideQ  : register(t1);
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
    float hudLock;
}

static const int   kRadius = 2;          // == fs::flow::JointBilateralFlow defaults
static const float kSigmaSpatial = 1.5;
static const float kSigmaLuma = 0.06;
static const float kSigmaFlow = 2.0;     // px: only similar vectors are averaged

float GuideAt(int2 cell)
{
    const int2 q = (cell * gridStep + (gridStep >> 1)) >> 2;        // cell centre at 1/4 res
    return guideQ.Load(int3(clamp(q, int2(0, 0), int2(srcSize >> 2) - 1), 0));
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 c  = int2(dt.xy);
    const int2 mx = int2(dstSize) - 1;
    const float g0 = GuideAt(c);
    const float2 f0 = flowIn.Load(int3(c, 0));
    float2 acc = 0;
    float  wsum = 0;
    [unroll] for (int j = -kRadius; j <= kRadius; ++j)
        [unroll] for (int i = -kRadius; i <= kRadius; ++i)
        {
            const int2 n = clamp(c + int2(i, j), int2(0, 0), mx);
            const float dl = GuideAt(n) - g0;
            const float2 fn = flowIn.Load(int3(n, 0));
            const float2 df = fn - f0;
            const float w = exp(-float(i * i + j * j) / (2.0 * kSigmaSpatial * kSigmaSpatial))
                          * exp(-(dl * dl) / (2.0 * kSigmaLuma * kSigmaLuma))
                          * exp(-dot(df, df) / (2.0 * kSigmaFlow * kSigmaFlow));
            acc  += w * fn;
            wsum += w;
        }
    flowOut[dt.xy] = acc / wsum;
}
