// FrameGen pass: final flow refinement at FULL resolution.
//
// The 1/2-res level cannot resolve odd source-pixel motion on fine texture
// (a 3 px shift is 1.5 half-res px: integer search lands between two weak
// matches). This level searches ±2 px around the half-res result with an
// 8x8 block (one flow cell) and fits a parabola per axis for sub-pixel
// precision, skipped on exact matches. Measured on WARP in CI.
//   t0 prev luma (full), t1 cur luma (full), t2 seed flow (source px), u0 flow out
Texture2D<float>    texPrev : register(t0);
Texture2D<float>    texCur  : register(t1);
Texture2D<float2>   seedF   : register(t2);
RWTexture2D<float2> dstF    : register(u0);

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

static const int kR = 2;

float SadBlock8(int2 curC, int2 prevC)       // 8x8 block centred on the cell centre
{
    const int2 mx = int2(srcSize) - 1;
    float sad = 0;
    [unroll] for (int j = -4; j < 4; ++j)
        [unroll] for (int i = -4; i < 4; ++i)
        {
            const int2 d = int2(i, j);
            sad += abs(texPrev.Load(int3(clamp(prevC + d, int2(0, 0), mx), 0)) -
                       texCur.Load(int3(clamp(curC + d, int2(0, 0), mx), 0)));
        }
    return sad;
}

[numthreads(8, 8, 1)]
void main(uint3 dt : SV_DispatchThreadID)
{
    if (dt.x >= dstSize.x || dt.y >= dstSize.y) return;
    const int2 center = int2(dt.xy) * gridStep + (gridStep >> 1);
    const int2 seed = int2(round(seedF.Load(int3(dt.xy, 0))));

    // Sweep around the seed and around zero motion (cheap insurance for the
    // most common case: static or slow content).
    float best = 1e9;
    int2 bestD = seed;
    [unroll] for (int sweep = 0; sweep < 2; ++sweep)
    {
        const int2 base = sweep == 0 ? seed : int2(0, 0);
        if (sweep == 1 && all(abs(seed) <= kR)) break;            // already covered
        [loop] for (int dy = -kR; dy <= kR; ++dy)
            [loop] for (int dx = -kR; dx <= kR; ++dx)
            {
                const int2 d = base + int2(dx, dy);
                const float sad = SadBlock8(center, center + d);
                if (sad < best || (sad == best && dot(d, d) < dot(bestD, bestD))) { best = sad; bestD = d; }
            }
    }

    float2 sub = 0;
    if (best > 1e-5)
    {
        const float s1 = SadBlock8(center, center + bestD + int2(-1, 0));
        const float s2 = SadBlock8(center, center + bestD + int2( 1, 0));
        const float t1 = SadBlock8(center, center + bestD + int2(0, -1));
        const float t2 = SadBlock8(center, center + bestD + int2(0,  1));
        const float dx = s1 - 2 * best + s2, dy = t1 - 2 * best + t2;
        if (dx > 1e-6) sub.x = clamp(0.5 * (s1 - s2) / dx, -0.5, 0.5);
        if (dy > 1e-6) sub.y = clamp(0.5 * (t1 - t2) / dy, -0.5, 0.5);
    }
    dstF[dt.xy] = float2(bestD) + sub;
}
