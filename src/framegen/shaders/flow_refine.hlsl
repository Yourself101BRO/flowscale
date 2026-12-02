// FrameGen pass: flow refinement on the 1/2 luma pyramid.
//
// Multi-candidate seeding (as in video encoders): the coarse vector of this
// cell, zero motion, the coarse vectors of the 4 neighbouring cells and the
// previous frame's final vector for this cell are each scored by SAD; the
// best one seeds a ±refineR search. A single coarse seed fails on content
// with little low-frequency structure (fine texture moving a non-multiple of
// 4 px: the 1/4-res blocks no longer correlate) — measured on WARP in CI.
// Then a parabola fit through the SAD neighbourhood gives sub-pixel precision
// (fs::flow::ParabolaSubPixel), skipped on exact matches (it is pure bias there).
//   t0 prev luma (1/2), t1 cur luma (1/2), t2 coarse flow, t3 previous final
//   field of the same direction, u0 R16G16 flow
Texture2D<float>  texPrev : register(t0);
Texture2D<float>  texCur  : register(t1);
Texture2D<float2> texFlowA: register(t2);
Texture2D<float2> texTemporal : register(t3);
RWTexture2D<float2> dstF  : register(u0);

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

float SadBlockHalf(int2 curC, int2 prevC)   // 4x4 block SAD at half res (~8x8 source px)
{
    float sad = 0;
    [unroll]
    for (int j = -2; j < 2; ++j)
        [unroll]
        for (int i = -2; i < 2; ++i)
        {
            const int2 d = int2(i, j);
            const int2 pc = clamp(prevC + d, int2(0, 0), int2(srcSize >> 1) - 1);
            const int2 cc = clamp(curC + d, int2(0, 0), int2(srcSize >> 1) - 1);
            sad += abs(texPrev.Load(int3(pc, 0)) - texCur.Load(int3(cc, 0)));
        }
    return sad;
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;

    // Cell CENTRE (dt*step + step/2 in source px), at 1/2 resolution. The
    // warp pass samples the field with texel centres = cell centres.
    const int2 center = int2((int2(dt.xy) * gridStep + (gridStep >> 1)) >> 1);   // cell center at half res

    // Seed candidates in half-res px (fields are stored in source px).
    const int2 gmax = int2(dstSize) - 1;
    float2 cand[7];
    cand[0] = texFlowA.Load(int3(dt.xy, 0));                                   // coarse, this cell
    cand[1] = texTemporal.Load(int3(dt.xy, 0));                                // previous frame
    cand[2] = float2(0, 0);                                                    // no motion
    cand[3] = texFlowA.Load(int3(clamp(int2(dt.xy) + int2(-1, 0), 0, gmax), 0));
    cand[4] = texFlowA.Load(int3(clamp(int2(dt.xy) + int2( 1, 0), 0, gmax), 0));
    cand[5] = texFlowA.Load(int3(clamp(int2(dt.xy) + int2(0, -1), 0, gmax), 0));
    cand[6] = texFlowA.Load(int3(clamp(int2(dt.xy) + int2(0,  1), 0, gmax), 0));
    int2 seed = int2(0, 0);
    float seedSad = 1e9;
    [unroll] for (int c = 0; c < 7; ++c)
    {
        const int2 d = int2(round(cand[c] * 0.5));
        const float sad = SadBlockHalf(center, center + d);
        if (sad < seedSad) { seedSad = sad; seed = d; }
    }

    // Local search around the best seed AND around zero motion. A seed's own
    // SAD only identifies the right basin when the texture has low-frequency
    // structure; on fine texture a seed 3 px off scores like a random one
    // (measured: WARP, white noise, (6,3) shift). Small/no motion is the most
    // common case in games, so its neighbourhood is always searched.
    float best = 1e9;
    int2 bestD = seed;
    [unroll] for (int sweep = 0; sweep < 2; ++sweep)
    {
        const int2 base = sweep == 0 ? seed : int2(0, 0);
        if (sweep == 1 && all(seed == int2(0, 0))) break;
        [loop]
        for (int dy = -refineR; dy <= refineR; ++dy)
            [loop]
            for (int dx = -refineR; dx <= refineR; ++dx)
            {
                const int2 d = base + int2(dx, dy);
                const float sad = SadBlockHalf(center, center + d);
                // Prefer the smaller vector on ties (stable static content).
                if (sad < best || (sad == best && dot(d, d) < dot(bestD, bestD))) { best = sad; bestD = d; }
            }
    }

    // Sub-pixel parabola through the SAD neighborhood.
    const float s1 = SadBlockHalf(center, center + bestD + int2(-1, 0));
    const float s0 = best;
    const float s2 = SadBlockHalf(center, center + bestD + int2( 1, 0));
    float subX = 0;
    {
        const float den = s1 - 2 * s0 + s2;
        if (den > 1e-6 && s0 > 1e-5) subX = clamp(0.5 * (s1 - s2) / den, -0.5, 0.5);
    }
    const float t1 = SadBlockHalf(center, center + bestD + int2(0, -1));
    const float t2 = SadBlockHalf(center, center + bestD + int2(0,  1));
    float subY = 0;
    {
        const float den = t1 - 2 * s0 + t2;
        if (den > 1e-6 && s0 > 1e-5) subY = clamp(0.5 * (t1 - t2) / den, -0.5, 0.5);
    }

    dstF[dt.xy] = (float2(bestD) + float2(subX, subY)) * 2.0;   // back to source px
}
