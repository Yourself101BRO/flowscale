// FlowScale — optical-flow reference math (pure C++, no OS/GPU dependencies).
//
// The HLSL compute shaders in src/framegen/shaders implement exactly these
// operations on the GPU; this header is the executable specification used by
// tests/math_tests.cpp to validate constants, kernels and sub-pixel logic.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>
#include <algorithm>

namespace fs::flow {

// ---------------------------------------------------------------- sampling --
// Bilinear sample of a single-channel float image with clamped addressing.
inline float BilinearSample(const std::vector<float>& img, int w, int h, float x, float y) {
    x = std::clamp(x, 0.0f, static_cast<float>(w - 1));
    y = std::clamp(y, 0.0f, static_cast<float>(h - 1));
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    const float v00 = img[y0 * w + x0], v10 = img[y0 * w + x1];
    const float v01 = img[y1 * w + x0], v11 = img[y1 * w + x1];
    return v00 * (1 - fx) * (1 - fy) + v10 * fx * (1 - fy)
         + v01 * (1 - fx) * fy       + v11 * fx * fy;
}

// SAD between the 8x8 block at (ax,ay) in image a and the block at (bx,by) in b.
inline float Sad8x8(const std::vector<float>& a, const std::vector<float>& b,
                    int w, int h, int ax, int ay, int bx, int by) {
    float sum = 0.0f;
    for (int dy = -4; dy < 4; ++dy) {
        const int ya = std::clamp(ay + dy, 0, h - 1), yb = std::clamp(by + dy, 0, h - 1);
        for (int dx = -4; dx < 4; ++dx) {
            const int xa = std::clamp(ax + dx, 0, w - 1), xb = std::clamp(bx + dx, 0, w - 1);
            sum += std::fabs(a[ya * w + xa] - b[yb * w + xb]);
        }
    }
    return sum / 64.0f;
}

// ------------------------------------------------------------ sub-pixel fit --
// Vertex of the parabola through (-1,s1),(0,s0),(+1,s2): in [-0.5, +0.5] when the
// center sample is the minimum. This is the exact formula used by flow_refine.hlsl.
inline float ParabolaSubPixel(float s1, float s0, float s2) {
    const float denom = s1 - 2.0f * s0 + s2;
    if (denom <= 1e-6f) return 0.0f;
    return std::clamp(0.5f * (s1 - s2) / denom, -0.5f, 0.5f);
}

// --------------------------------------------------------------- lanczos-3 --
// Lanczos-3 kernel (matches lanczos3.hlsl): sinc(x) * sinc(x/3), |x| < 3.
// The shader normalizes by the sum of the 6 tap weights.
inline float Lanczos3(float x) {
    x = std::fabs(x);
    constexpr float PI = 3.14159265358979f;
    if (x < 1e-5f) return 1.0f;
    if (x >= 3.0f) return 0.0f;
    const float px = PI * x;
    return 3.0f * std::sin(px) * std::sin(px / 3.0f) / (px * px);
}

// -------------------------------------------------------------- occlusion ----
// Exponential disagreement weight: 1 when luma values agree, decays to 0 past tau.
// Matches the occlusion weighting in warp_blend.hlsl.
inline float OcclusionWeight(float ya, float yb, float tau, float k) {
    return std::exp(-std::fabs(ya - yb) / std::max(tau, 1e-4f) * k);
}

// ------------------------------------------------- flow field, CPU reference --
// Minimal multi-level block-matching used by tests to validate shader behavior.
// Returns per-grid-cell flow (in *source pixels*, pointing cur -> prev, i.e. the
// offset to add to a current position to find the same content in prev).
struct FlowField {
    int gw = 0, gh = 0;                 // grid size
    int step = 8;                       // source pixels per grid cell
    std::vector<float> u, v;            // flow components
};

inline FlowField EstimateFlow(const std::vector<float>& prevY, const std::vector<float>& curY,
                              int w, int h, int step, int searchRadius) {
    FlowField f;
    f.gw = (w + step - 1) / step;
    f.gh = (h + step - 1) / step;
    f.step = step;
    f.u.assign(static_cast<size_t>(f.gw) * f.gh, 0.0f);
    f.v.assign(static_cast<size_t>(f.gw) * f.gh, 0.0f);

    for (int gy = 0; gy < f.gh; ++gy) {
        for (int gx = 0; gx < f.gw; ++gx) {
            const int cx = gx * step, cy = gy * step;
            float best = 1e30f; float bu = 0.0f, bv = 0.0f;
            for (int dy = -searchRadius; dy <= searchRadius; ++dy) {
                for (int dx = -searchRadius; dx <= searchRadius; ++dx) {
                    const float sad = Sad8x8(curY, prevY, w, h, cx, cy, cx + dx, cy + dy);
                    if (sad < best) { best = sad; bu = static_cast<float>(dx); bv = static_cast<float>(dy); }
                }
            }
            f.u[gy * f.gw + gx] = bu;
            f.v[gy * f.gw + gx] = bv;
        }
    }
    return f;
}

// ------------------------------------------- edge-aware flow smoothing --
// Joint bilateral filter on the flow GRID, guided by image luma sampled at
// the cell centres: neighbours are averaged only where the image looks the
// same, so motion boundaries that coincide with image edges stay sharp while
// noisy vectors inside an object are regularised; a flow-similarity term keeps
// surviving outliers from spreading. Same math as flow_smooth.hlsl (radius 2).
struct GridField { int w = 0, h = 0; std::vector<float> u, v; };

inline GridField JointBilateralFlow(const GridField& f, const std::vector<float>& guide,
                                    float sigmaSpatial = 1.5f, float sigmaLuma = 0.06f, int radius = 2,
                                    float sigmaFlow = 2.0f) {
    GridField o = f;
    for (int y = 0; y < f.h; ++y)
        for (int x = 0; x < f.w; ++x) {
            const float g0 = guide[size_t(y) * f.w + x];
            const float u0 = f.u[size_t(y) * f.w + x], v0 = f.v[size_t(y) * f.w + x];
            float su = 0, sv = 0, sw = 0;
            for (int j = -radius; j <= radius; ++j)
                for (int i = -radius; i <= radius; ++i) {
                    const int xx = std::clamp(x + i, 0, f.w - 1), yy = std::clamp(y + j, 0, f.h - 1);
                    const size_t k = size_t(yy) * f.w + xx;
                    const float dl = guide[k] - g0;
                    const float du = f.u[k] - u0, dv = f.v[k] - v0;
                    // Third term: only average vectors that are similar to this
                    // cell's, so a wrong vector that survived the median cannot
                    // spread into its correct neighbours.
                    const float w = std::exp(-float(i * i + j * j) / (2.0f * sigmaSpatial * sigmaSpatial))
                                  * std::exp(-(dl * dl) / (2.0f * sigmaLuma * sigmaLuma))
                                  * std::exp(-(du * du + dv * dv) / (2.0f * sigmaFlow * sigmaFlow));
                    su += w * f.u[k]; sv += w * f.v[k]; sw += w;
                }
            o.u[size_t(y) * f.w + x] = su / sw;
            o.v[size_t(y) * f.w + x] = sv / sw;
        }
    return o;
}

// ----------------------------------------------------------- median of 9 --
// Same 19-compare sorting network as flow_median.hlsl (Paeth/Devillard).
inline float Median9(float p[9]) {
    auto s2 = [&](int a, int b) { const float lo = std::min(p[a], p[b]); p[b] = std::max(p[a], p[b]); p[a] = lo; };
    s2(1, 2); s2(4, 5); s2(7, 8); s2(0, 1); s2(3, 4); s2(6, 7);
    s2(1, 2); s2(4, 5); s2(7, 8); s2(0, 3); s2(5, 8); s2(4, 7);
    s2(3, 6); s2(1, 4); s2(2, 5); s2(4, 7); s2(4, 2); s2(6, 4);
    s2(4, 2);
    return p[4];
}

// ------------------------------------------------ static-detail (HUD) lock --
// HUD elements, text and crosshairs do not move with the scene, but a flow
// cell straddling them and moving background drags them along. A pixel whose
// 3x3 neighbourhood is identical in both real frames AND carries strong local
// detail is shown unwarped. Flat areas never lock (nothing to protect) and
// moving content never matches between frames.
// Returns the lock strength in [0, 1]. Same constants as warp_blend.hlsl.
constexpr float kHudDiffMax  = 2.0f / 255.0f;   // mean |prev - cur| over 3x3 for "identical"
constexpr float kHudDetailLo = 0.04f;           // mean |center - neighbour| where locking starts
constexpr float kHudDetailHi = 0.10f;           // ... and reaches full strength
inline float SmoothStep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float StaticDetailLock(const std::vector<float>& prev, const std::vector<float>& cur,
                              int w, int h, int x, int y) {
    // "Identical": the centre pixel matches AND most of the 3x3 matches. Edge
    // pixels of a HUD element have moving background in part of their
    // neighbourhood, so requiring all nine would leave a 1-px halo unprotected.
    const size_t ci = size_t(y) * w + x;
    const float c = cur[ci];
    const float centreSame = 1.0f - SmoothStep(0.5f * kHudDiffMax, kHudDiffMax, std::fabs(prev[ci] - c));
    int same = 0;
    float detail = 0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            const int xx = std::clamp(x + i, 0, w - 1), yy = std::clamp(y + j, 0, h - 1);
            const size_t k = size_t(yy) * w + xx;
            same += std::fabs(prev[k] - cur[k]) < kHudDiffMax ? 1 : 0;
            detail += std::fabs(cur[k] - c);
        }
    detail /= 8.0f;
    // >= 4 of 9 (a HUD corner pixel: centre + 3 inside) -> full strength. Moving
    // textured content essentially never has 4 coincidentally equal pixels.
    const float mostSame = SmoothStep(2.5f, 4.0f, float(same));
    return centreSame * mostSame * SmoothStep(kHudDetailLo, kHudDetailHi, detail);
}

// ------------------------------------------ bidirectional, occlusion-aware --
// Executable specification of warp_blend.hlsl (Phase 2). Flows are given as
// dense fields here; the GPU samples the same math from a coarse grid.
//
//   Fb : defined on CUR pixels, points cur -> prev   (backward flow)
//   Ff : defined on PREV pixels, points prev -> cur  (forward flow)
//
// For an output pixel x at time t in (0,1), content seen at x came either
//   from the cur frame at p with  p + (1-t)·Fb(p) = x   (cur side), or
//   from the prev frame at q with q + t·Ff(q)     = x   (prev side).
// Both equations are solved by fixed-point iteration starting at x. A side is
// trusted when (a) the iteration converged (small residual) and (b) its
// motion round-trips (content visible in both frames). This separates
// content being covered (only the prev side is consistent) from background
// being revealed (only the cur side has a valid solution).
struct DenseFlow {
    int w = 0, h = 0;
    std::vector<float> u, v;
    void Sample(float x, float y, float& ou, float& ov) const {
        ou = BilinearSample(u, w, h, x, y);
        ov = BilinearSample(v, w, h, x, y);
    }
};

struct SideSolution {
    float x = 0, y = 0;        // source position in that side's frame (px)
    float residual = 0;        // |pos + k·F(pos) - target| after iteration (px)
    float roundTrip = 0;       // |F(pos) + Fother(pos + F(pos))| (px)
};

// F: field on the side's own frame, Fother: field on the other frame,
// k: (1-t) for the cur side, t for the prev side.
inline SideSolution SolveSide(const DenseFlow& F, const DenseFlow& Fother,
                              float tx, float ty, float k, int iters = 4) {
    float px = tx, py = ty, u = 0, v = 0;
    for (int i = 0; i < iters; ++i) {
        F.Sample(px, py, u, v);
        px = tx - k * u;
        py = ty - k * v;
    }
    F.Sample(px, py, u, v);
    SideSolution s;
    s.x = px; s.y = py;
    s.residual = std::hypot(px + k * u - tx, py + k * v - ty);
    float u2 = 0, v2 = 0;
    Fother.Sample(px + u, py + v, u2, v2);
    s.roundTrip = std::hypot(u + u2, v + v2);
    return s;
}

// Trust of one side. Strict ordering with wide gaps (tested):
//   converged & round-trip consistent  (~1)
//   >> converged but inconsistent       (kInconsistentFloor: content visible in
//      this frame only — still the right answer where nothing better exists)
//   >> not converged                    (no solution: e.g. prev side in revealed areas)
constexpr float kInconsistentFloor = 1e-3f;
inline float SideTrust(const SideSolution& s, float sigmaResidual, float sigmaRoundTrip) {
    const float conv = std::exp(-(s.residual * s.residual) / (sigmaResidual * sigmaResidual));
    const float vis  = std::exp(-(s.roundTrip * s.roundTrip) / (sigmaRoundTrip * sigmaRoundTrip));
    return conv * (vis + kInconsistentFloor);
}

// Normalized blend weights (wPrev + wCur = 1).
inline void OcclusionAwareWeights(const SideSolution& prev, const SideSolution& cur, float t,
                                  float sigmaResidual, float sigmaRoundTrip,
                                  float& wPrev, float& wCur) {
    wPrev = (1.0f - t) * SideTrust(prev, sigmaResidual, sigmaRoundTrip);
    wCur  = t * SideTrust(cur, sigmaResidual, sigmaRoundTrip);
    float sum = wPrev + wCur;
    if (sum < 1e-4f) { wPrev = 1.0f - t; wCur = t; sum = 1.0f; }   // nothing trusted: time blend
    wPrev /= sum; wCur /= sum;
}

// Interpolates a single-channel image at time t (reference for warp_blend.hlsl).
inline std::vector<float> InterpolateBidirectional(const std::vector<float>& prev, const std::vector<float>& cur,
                                                   const DenseFlow& Fb, const DenseFlow& Ff,
                                                   int w, int h, float t,
                                                   float sigmaResidual = 0.5f, float sigmaRoundTrip = 2.0f,
                                                   bool hudLock = false) {
    std::vector<float> out(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const SideSolution c = SolveSide(Fb, Ff, float(x), float(y), 1.0f - t);
            const SideSolution p = SolveSide(Ff, Fb, float(x), float(y), t);
            float wp = 0, wc = 0;
            OcclusionAwareWeights(p, c, t, sigmaResidual, sigmaRoundTrip, wp, wc);
            const float warped = wp * BilinearSample(prev, w, h, p.x, p.y)
                               + wc * BilinearSample(cur, w, h, c.x, c.y);
            const float lock = hudLock ? StaticDetailLock(prev, cur, w, h, x, y) : 0.0f;
            out[size_t(y) * w + x] = warped + lock * (cur[size_t(y) * w + x] - warped);
        }
    return out;
}

// The pre-Phase-2 scheme (single cur-anchored flow sampled at x, time weights
// only) — kept as a baseline the tests must beat.
inline std::vector<float> InterpolateNaive(const std::vector<float>& prev, const std::vector<float>& cur,
                                           const DenseFlow& Fb, int w, int h, float t) {
    std::vector<float> out(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float u = 0, v = 0;
            Fb.Sample(float(x), float(y), u, v);
            const float a = BilinearSample(prev, w, h, x + u * t, y + v * t);
            const float b = BilinearSample(cur, w, h, x - u * (1 - t), y - v * (1 - t));
            out[size_t(y) * w + x] = (1 - t) * a + t * b;
        }
    return out;
}

} // namespace fs::flow
