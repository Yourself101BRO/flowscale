// FrameGen pass: bidirectional, occlusion-aware warp + blend.
//
// Executable specification: fs::flow::InterpolateBidirectional (src/core/FlowMath.h),
// unit-tested against a moving-square scene with exact ground truth.
//
//   flowBwd : on CUR flow cells,  points cur -> prev   (source px)
//   flowFwd : on PREV flow cells, points prev -> cur
//
// For output pixel x at time t in (0, 1):
//   cur side : solve p + (1-t)·Fb(p) = x   (fixed-point iteration from x)
//   prev side: solve q + t·Ff(q)     = x
// Each side is trusted when its iteration converged (small residual) and its
// motion round-trips through the other field (content visible in both
// frames); converged-but-inconsistent content (visible in one frame only)
// keeps a small floor weight; unconverged solutions get ~none. This picks the
// covering object over the background it covers, and the revealed background
// over a smeared copy of the object that left — the main sources of ghosting.
//
// t > 1 ("predictive motion"): extrapolate the current frame along Fb.
Texture2D<float4> texPrev : register(t0);
Texture2D<float4> texCur  : register(t1);
Texture2D<float2> flowBwd : register(t2);
Texture2D<float2> flowFwd : register(t3);
SamplerState samPoint     : register(s0);
SamplerState samLinear    : register(s1);
RWTexture2D<float4> dst   : register(u0);

cbuffer FgParams : register(b0)
{
    uint2 srcSize;      // frame size in px
    uint2 dstSize;      // output size in px (== srcSize for this pass)
    float tParam;       // sub-frame position 0..1 (interpolate), 1..2 (extrapolate)
    float sigmaRes;     // residual tolerance of the fixed-point solve (px)
    float sigmaRt;      // forward/backward round-trip tolerance (px)
    float flowClamp;    // max |flow| in px (artifact suppression)
    int   searchR;      // unused here
    int   refineR;      // unused here
    int   gridStep;     // flow cell size in source px (cell centres at (i + 0.5) * step)
    float hudLock;      // 0 or 1: static-detail (HUD / text) lock
}

static const float kInconsistentFloor = 1e-3;   // == fs::flow::kInconsistentFloor
static const int   kIters = 4;
// Static-detail lock constants == fs::flow::kHud* (src/core/FlowMath.h).
static const float kHudDiffMax  = 2.0 / 255.0;
static const float kHudDetailLo = 0.04;
static const float kHudDetailHi = 0.10;

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// HUD elements, text and crosshairs do not move with the scene; a flow cell
// straddling them and moving background would drag them along. Lock pixels
// whose centre and most of whose 3x3 neighbourhood are identical in both real
// frames AND that carry strong local detail. Mirrors fs::flow::StaticDetailLock.
float StaticDetailLock(int2 px)
{
    const int2 mx = int2(srcSize) - 1;
    // "Same" compares all three channels (max abs difference): a luma-only
    // test matched moving textured content by coincidence (GPU-tested).
    const float3 cc = texCur.Load(int3(px, 0)).rgb;
    const float3 cp = texPrev.Load(int3(px, 0)).rgb;
    const float3 dc = abs(cp - cc);
    const float c = Luma(cc);
    const float centreSame = 1.0 - smoothstep(0.5 * kHudDiffMax, kHudDiffMax, max(dc.r, max(dc.g, dc.b)));
    float same = 0.0, detail = 0.0;
    [unroll] for (int j = -1; j <= 1; ++j)
        [unroll] for (int i = -1; i <= 1; ++i)
        {
            const int3 q = int3(clamp(px + int2(i, j), 0, mx), 0);
            const float3 a = texPrev.Load(q).rgb, b = texCur.Load(q).rgb;
            const float3 d = abs(a - b);
            same   += max(d.r, max(d.g, d.b)) < kHudDiffMax ? 1.0 : 0.0;
            detail += abs(Luma(b) - c);
        }
    detail *= 1.0 / 8.0;
    return centreSame * smoothstep(2.5, 4.0, same) * smoothstep(kHudDetailLo, kHudDetailHi, detail);
}

// Flow at a source-pixel position. Texel i of the field is the cell centred at
// (i + 0.5) * gridStep, which is exactly where the estimator measured it.
float2 FlowAt(Texture2D<float2> f, float2 px)
{
    const float2 gridPx = float2((srcSize + uint(gridStep) - 1) / uint(gridStep)) * float(gridStep);
    return clamp(f.SampleLevel(samLinear, px / gridPx, 0), -flowClamp, flowClamp);
}

struct Side { float2 pos; float residual; float roundTrip; };

// Solves pos + k·F(pos) = x; Fo is the field on the other frame.
Side Solve(Texture2D<float2> F, Texture2D<float2> Fo, float2 x, float k)
{
    float2 pos = x;
    [unroll] for (int i = 0; i < kIters; ++i)
        pos = x - k * FlowAt(F, pos);
    const float2 f = FlowAt(F, pos);
    Side s;
    s.pos = pos;
    s.residual = length(pos + k * f - x);
    s.roundTrip = length(f + FlowAt(Fo, pos + f));
    return s;
}

float Trust(Side s)
{
    const float conv = exp(-(s.residual * s.residual) / max(sigmaRes * sigmaRes, 1e-4));
    const float vis  = exp(-(s.roundTrip * s.roundTrip) / max(sigmaRt * sigmaRt, 1e-4));
    return conv * (vis + kInconsistentFloor);
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;

    const float2 x   = float2(dt.xy) + 0.5;          // pixel centre, source px
    const float2 inv = 1.0 / float2(srcSize);
    const float  t   = clamp(tParam, 0.0, 2.0);

    float3 outC;
    if (t > 1.0)
    {
        // Extrapolation: continue the newest frame's motion. Content at x
        // after (t-1) of an interval came from cur at x + (t-1)·Fb (Fb points
        // backwards in time). Inconsistent motion falls back to the real frame.
        const float2 fb   = FlowAt(flowBwd, x);
        const float2 src  = x + (t - 1.0) * fb;
        const float2 fbs  = FlowAt(flowBwd, src);
        const float  conf = exp(-dot(fb - fbs, fb - fbs) / max(sigmaRt * sigmaRt, 1e-4));
        const float3 here  = texCur.SampleLevel(samLinear, x * inv, 0).rgb;
        const float3 ahead = texCur.SampleLevel(samLinear, src * inv, 0).rgb;
        outC = lerp(here, ahead, conf);
    }
    else
    {
        const Side c = Solve(flowBwd, flowFwd, x, 1.0 - t);   // cur side
        const Side p = Solve(flowFwd, flowBwd, x, t);         // prev side

        float wPrev = (1.0 - t) * Trust(p);
        float wCur  = t * Trust(c);
        float sum   = wPrev + wCur;
        if (sum < 1e-4) { wPrev = 1.0 - t; wCur = t; sum = 1.0; }   // nothing trusted: time blend

        const float3 cPrev = texPrev.SampleLevel(samLinear, p.pos * inv, 0).rgb;
        const float3 cCur  = texCur.SampleLevel(samLinear, c.pos * inv, 0).rgb;
        outC = (cPrev * wPrev + cCur * wCur) / sum;
    }

    if (hudLock > 0.5)
    {
        const float lock = StaticDetailLock(int2(dt.xy));
        if (lock > 0.0) outC = lerp(outC, texCur.Load(int3(dt.xy, 0)).rgb, lock);
    }

    dst[dt.xy] = float4(max(outC, 0.0), 1.0);     // UNORM targets clamp; FP16 (HDR) keeps > 1
}
