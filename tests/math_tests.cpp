// FlowScale pure-math test suite.
//
// Deliberately dependency-free (no Windows/D3D headers): it validates the
// pacing state machine and the optical-flow reference math that the HLSL
// shaders implement, and it builds on any OS (CI runs it on Linux).
//
//   cmake -B build-tests -DFLOWSCALE_BUILD_TESTS=ON && cmake --build build-tests && ctest
#include "../src/core/PacerMath.h"
#include "../src/core/FlowMath.h"
#include "../src/core/ScaleMath.h"
#include "../src/core/QualityGovernor.h"
#include "../src/core/ScanoutTracker.h"
#include "../src/core/CursorMap.h"
#include "../src/core/HotkeyText.h"
#include "../src/core/GpuEngineStats.h"
#include "../src/core/Recommend.h"
#include "../src/core/GameDetect.h"
#include "../src/core/PngWriter.h"
#include "../src/core/SessionLog.h"
#include "../src/core/ImageMetrics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using namespace fs;

static int g_failed = 0;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failed; } \
} while (0)

static bool Near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

// ------------------------------------------------------------------ pacing --
using Kind = TickDecision::Kind;

static PacerConfig Fixed(int m) { PacerConfig c; c.mode = PacerConfig::Mode::Fixed; c.multiplier = m; return c; }
static PacerConfig Adaptive(double hz) { PacerConfig c; c.mode = PacerConfig::Mode::Adaptive; c.targetHz = hz; return c; }

// Off: each arrival is shown exactly once, as Real, and nothing in between.
static void TestPacerOffShowsEachFrameOnce() {
    FramePacer p;                                // default: Off
    CHECK(p.Tick(0.0).kind == Kind::Skip);       // nothing arrived yet
    p.OnSourceFrame(0.0);
    CHECK(p.Tick(0.001).kind == Kind::Real);
    CHECK(p.Tick(0.002).kind == Kind::Skip);     // never re-presented
    p.OnSourceFrame(1.0 / 60);
    CHECK(p.Tick(1.0 / 60).kind == Kind::Real);
    CHECK(p.NextDeadline() == FramePacer::kInf);
}

// Regression for the original bug: generated t must lie strictly inside (0,1).
// (The old pacer computed t from the PREVIOUS arrival and clamped it to 1, so
// every "generated" frame was a copy of the newest real frame.)
static void TestPacerFixedX2Schedule() {
    const double S = 1.0 / 60;
    FramePacer p(Fixed(2));
    p.OnSourceFrame(0.0);
    CHECK(p.Tick(0.0).kind == Kind::Real);       // first frame: nothing to interpolate
    p.OnSourceFrame(S);
    auto g = p.Tick(S);                          // on arrival: midpoint
    CHECK(g.kind == Kind::Generated);
    CHECK(Near(g.t, 0.5));
    CHECK(p.Tick(S + 0.001).kind == Kind::Skip); // step 2 not yet due
    CHECK(Near(p.NextDeadline(), S + S / 2, 1e-12));
    auto r = p.Tick(S + S / 2);                  // second step: the real frame
    CHECK(r.kind == Kind::Real);
    CHECK(p.Tick(S + 0.9 * S).kind == Kind::Skip);   // done until the next arrival
}

static void TestPacerFixedX4Sequence() {
    const double S = 1.0 / 30;
    FramePacer p(Fixed(4));
    p.OnSourceFrame(0.0); p.Tick(0.0);
    p.OnSourceFrame(S);
    const double expect[4] = { 0.25, 0.5, 0.75, 1.0 };
    for (int i = 0; i < 4; ++i) {
        const auto d = p.Tick(S + i * S / 4);
        CHECK(Near(d.t, expect[i]));
        CHECK(d.kind == (i == 3 ? Kind::Real : Kind::Generated));
    }
}

// Late present opportunities skip steps instead of building a backlog.
static void TestPacerFixedSkipsWhenLate() {
    const double S = 1.0 / 30;
    FramePacer p(Fixed(4));
    p.OnSourceFrame(0.0); p.Tick(0.0);
    p.OnSourceFrame(S);
    auto d = p.Tick(S + 0.6 * S);                // steps 1..3 were all due; jump to 3
    CHECK(d.kind == Kind::Generated && Near(d.t, 0.75));
    CHECK(p.Tick(S + 0.6 * S).kind == Kind::Skip);
}

// Steady 60 fps source + jitter, x3: exactly 3 outputs per source frame and an
// output cadence of ~S/3 (frame pacing), with t strictly increasing per segment.
static void TestPacerFixedCadenceUnderJitter() {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(-0.0005, 0.0005);
    const double S = 1.0 / 60;
    FramePacer p(Fixed(3));
    double nextArrival = 0.0, now = 0.0, lastOut = -1.0, lastT = 0.0;
    int outputs = 0, arrivals = 0, badGap = 0;
    const double tick = 0.0001;                  // 10 kHz polling = "present ASAP" model
    for (; now < 5.0; now += tick) {
        if (now >= nextArrival) { p.OnSourceFrame(now); ++arrivals; lastT = 0.0; nextArrival += S + jitter(rng); }
        const auto d = p.Tick(now);
        if (d.kind == Kind::Skip) continue;
        ++outputs;
        if (arrivals > 3 && lastOut >= 0 && std::fabs((now - lastOut) - S / 3) > 0.0015) ++badGap;
        CHECK(d.t > lastT);                      // monotonic inside the segment
        lastT = d.t;
        lastOut = now;
    }
    CHECK(std::abs(outputs - 3 * (arrivals - 1) - 1) <= 3);
    CHECK(badGap <= arrivals / 50);              // >98% of gaps within 1.5 ms of S/3
}

// Adaptive: 40 fps source on a 144 Hz display. Real shown once per segment,
// t monotonic and inside (0,1) for generated ticks, average output ~ display Hz.
static void TestPacerAdaptiveFillsDisplay() {
    const double S = 1.0 / 40, V = 1.0 / 144;
    FramePacer p(Adaptive(144));
    double nextArrival = 0.0;
    int reals = 0, gens = 0, arrivals = 0;
    double lastT = 0.0;
    for (double now = 0.0; now < 4.0; now += V) {
        while (now >= nextArrival) { p.OnSourceFrame(nextArrival); ++arrivals; lastT = 0.0; nextArrival += S; }
        const auto d = p.Tick(now);
        if (d.kind == Kind::Real) ++reals;
        if (d.kind == Kind::Generated) {
            ++gens;
            CHECK(d.t > 0.0 && d.t < 1.0);
            CHECK(d.t > lastT);
            lastT = d.t;
        }
    }
    CHECK(std::abs(reals - arrivals) <= 1);
    const double outHz = (reals + gens) / 4.0;
    CHECK(outHz > 135.0 && outHz <= 145.0);
}

// A pause (static window, loading screen) must not be interpolated across.
static void TestPacerDiscontinuityShowsRealImmediately() {
    const double S = 1.0 / 60;
    FramePacer p(Fixed(2));
    for (int i = 0; i < 10; ++i) { p.OnSourceFrame(i * S); while (p.Tick(i * S + S).kind != Kind::Skip) {} }
    p.OnSourceFrame(9 * S + 2.0);                // 2 s gap
    CHECK(!p.CanInterpolate());
    CHECK(p.Tick(9 * S + 2.0).kind == Kind::Real);
    CHECK(Near(p.IntervalEstimate(), S, 1e-3)); // the estimate survived the gap
}

// A genuine rate change (60 -> 30 fps) is adopted after two consistent intervals.
static void TestPacerAdoptsNewRate() {
    FramePacer p(Fixed(2));
    double t = 0.0;
    for (int i = 0; i < 20; ++i) { p.OnSourceFrame(t); t += 1.0 / 60; }
    for (int i = 0; i < 6; ++i)  { p.OnSourceFrame(t); t += 1.0 / 20; }
    CHECK(Near(p.IntervalEstimate(), 1.0 / 20, 0.004));
    CHECK(p.CanInterpolate());
}

static void TestPacerExtrapolateShowsRealOnArrival() {
    const double S = 0.1;
    PacerConfig c = Fixed(2); c.extrapolate = true; c.maxExtrapolation = 0.5;
    FramePacer p(c);
    p.OnSourceFrame(0.0); p.Tick(0.0);
    p.OnSourceFrame(S);
    CHECK(p.Tick(S).kind == Kind::Real);         // zero added latency
    const auto d = p.Tick(S + S / 2);
    CHECK(d.kind == Kind::Generated && Near(d.t, 1.5));
}

// Due() must agree with Tick() exactly (the engine blocks on the swap chain only
// when Due() is true; a Skip after that wait would stall the next frame).
static void TestPacerDueMatchesTick() {
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    const PacerConfig cfgs[] = { Fixed(2), Fixed(3), Fixed(8), Adaptive(144),
                                 [] { PacerConfig c = Fixed(3); c.extrapolate = true; return c; }(),
                                 [] { PacerConfig c = Adaptive(60); c.extrapolate = true; return c; }() };
    for (const auto& c : cfgs) {
        FramePacer p(c);
        double t = 0.0, next = 0.0;
        for (int i = 0; i < 20000; ++i) {
            t += 0.0002 + 0.002 * u(rng);
            if (t >= next) { p.OnSourceFrame(t); next = t + 1.0 / 60 + 0.002 * (u(rng) - 0.5); }
            const bool due = p.Due(t);
            const auto d = p.Tick(t);
            CHECK(due == (d.kind != Kind::Skip));
        }
    }
}

// Predictive + Adaptive with a source as fast as the display: one output per
// frame and the segment closes (no endless "due now" loop).
static void TestPacerExtrapolateSingleStepCloses() {
    PacerConfig c = Adaptive(60); c.extrapolate = true;
    FramePacer p(c);
    p.OnSourceFrame(0.0); p.Tick(0.0);
    p.OnSourceFrame(1.0 / 60);
    CHECK(p.Tick(1.0 / 60).kind == Kind::Real);
    CHECK(!p.Due(1.0 / 60 + 0.001));
    CHECK(p.NextDeadline() == FramePacer::kInf);
}

static void TestPacerDuplicateTimestamps() {
    FramePacer p(Fixed(2));
    p.OnSourceFrame(1.0);
    p.OnSourceFrame(1.0);                        // degenerate: zero interval
    CHECK(!p.CanInterpolate());
    CHECK(p.Tick(1.0).kind == Kind::Real);
}

// --------------------------------------------------------------- flow math --
static void TestParabolaSubPixel() {
    CHECK(Near(fs::flow::ParabolaSubPixel(2.0f, 1.0f, 2.0f), 0.0f));
    // Parabola through (-1,3),(0,1),(1,2): vertex at x = 1/6 (slightly right).
    CHECK(Near(fs::flow::ParabolaSubPixel(3.0f, 1.0f, 2.0f), 1.0f / 6.0f, 1e-6f));
    // Symmetric is 0; flat is 0.
    CHECK(Near(fs::flow::ParabolaSubPixel(1.0f, 1.0f, 1.0f), 0.0f));
    // Clamped to +/-0.5.
    CHECK(std::fabs(fs::flow::ParabolaSubPixel(4.0f, 0.0f, 2.0f)) <= 0.5f + 1e-6f);
}

static void TestBilinearSample() {
    std::vector<float> img = {
        0, 10,
        20, 30,
    };
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, 0, 0), 0.0f));
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, 1, 0), 10.0f));
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, 0.5, 0), 5.0f));
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, 0.5, 0.5), 15.0f));
    // Clamped addressing outside the image.
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, -3, 0), 0.0f));
    CHECK(Near(fs::flow::BilinearSample(img, 2, 2, 5, 5), 30.0f));
}

static void TestSad() {
    std::vector<float> a(16 * 16, 0.5f), b(16 * 16, 0.5f);
    CHECK(Near(fs::flow::Sad8x8(a, b, 16, 16, 8, 8, 8, 8), 0.0f));
    for (auto& v : b) v = 0.75f;
    CHECK(Near(fs::flow::Sad8x8(a, b, 16, 16, 8, 8, 8, 8), 0.25f));
}

static void TestFlowEstimateRecover() {
    // Translate a random-noise pattern by (2, 1) px; the estimator must recover it.
    // (Noise has a unique SAD minimum, unlike e.g. periodic gradients which are
    // ambiguous by construction — a real lesson from running this test.)
    const int W = 64, H = 64;
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> val(0.0f, 16.0f);
    std::vector<float> prev(size_t(W * H)), cur(size_t(W * H));
    for (auto& v : prev) v = val(rng);

    const int dx = 2, dy = 1;                    // content moved by (dx, dy)
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const int sx = std::clamp(x - dx, 0, W - 1), sy = std::clamp(y - dy, 0, H - 1);
            cur[size_t(y) * W + x] = prev[size_t(sy) * W + sx];
        }

    const auto f = fs::flow::EstimateFlow(prev, cur, W, H, /*step*/8, /*radius*/4);
    // Check the cells far from borders.
    int ok = 0, total = 0;
    for (int gy = 1; gy < f.gh - 1; ++gy)
        for (int gx = 1; gx < f.gw - 1; ++gx) {
            ++total;
            if (Near(f.u[size_t(gy) * f.gw + gx], float(-dx), 1e-3f) &&
                Near(f.v[size_t(gy) * f.gw + gx], float(-dy), 1e-3f))
                ++ok;
        }
    CHECK(total > 0);
    // Flow points cur -> prev (hence negative); interior cells must all agree.
    CHECK(ok == total);
}

static void TestLanczosNormalization() {
    // Interpolating kernel: 1 at 0, 0 at every other integer.
    CHECK(Near(fs::flow::Lanczos3(0.0f), 1.0f, 1e-6));
    for (int i = 1; i <= 3; ++i) CHECK(std::fabs(fs::flow::Lanczos3(float(i))) < 1e-5f);
    CHECK(fs::flow::Lanczos3(3.5f) == 0.0f);
    // Three lobes: negative between 1 and 2, positive between 2 and 3.
    CHECK(fs::flow::Lanczos3(1.5f) < 0.0f);
    CHECK(fs::flow::Lanczos3(2.5f) > 0.0f);
    // Raw 6-tap weight sum at any phase stays close to 1 (the shader normalizes).
    for (float ph = 0.0f; ph < 1.0f; ph += 0.125f) {
        float sum = 0;
        for (int i = -2; i <= 3; ++i) sum += fs::flow::Lanczos3(float(i) - ph);
        CHECK(std::fabs(sum - 1.0f) < 0.03f);
    }
}

static void TestOcclusionWeight() {
    CHECK(Near(fs::flow::OcclusionWeight(0.5f, 0.5f, 0.1f, 10.0f), 1.0f));
    CHECK(fs::flow::OcclusionWeight(0.0f, 1.0f, 0.1f, 10.0f) < 1e-3f);
}

static void TestMedian9Network() {
    std::mt19937 rng(5);
    std::uniform_int_distribution<int> d(-4, 4);           // many ties on purpose
    for (int it = 0; it < 20000; ++it) {
        float a[9], b[9];
        for (int i = 0; i < 9; ++i) a[i] = b[i] = float(d(rng));
        std::nth_element(b, b + 4, b + 9);
        CHECK(fs::flow::Median9(a) == b[4]);
    }
}

// Edge-aware smoothing, as used in the pipeline (3x3 median first, then the
// bilateral filter): a dark object moving +6 px over a bright static
// background; every vector has ~1 px block-matching jitter and 5% are wild
// outliers. The median removes outliers; the bilateral filter must then cut
// the remaining jitter clearly further, without motion leaking across the
// object boundary (which coincides with a luma edge).
static fs::flow::GridField MedianField(const fs::flow::GridField& f) {
    fs::flow::GridField o = f;
    for (int y = 0; y < f.h; ++y) for (int x = 0; x < f.w; ++x) {
        float pu[9], pv[9]; int n = 0;
        for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i, ++n) {
            const size_t k = size_t(std::clamp(y + j, 0, f.h - 1)) * f.w + size_t(std::clamp(x + i, 0, f.w - 1));
            pu[n] = f.u[k]; pv[n] = f.v[k];
        }
        o.u[size_t(y) * f.w + x] = fs::flow::Median9(pu);
        o.v[size_t(y) * f.w + x] = fs::flow::Median9(pv);
    }
    return o;
}

static void TestJointBilateralFlow() {
    const int W = 40, H = 30;
    fs::flow::GridField f; f.w = W; f.h = H;
    f.u.assign(size_t(W) * H, 0.f); f.v.assign(size_t(W) * H, 0.f);
    std::vector<float> guide(size_t(W) * H, 0.8f);
    auto inObj = [](int x, int y) { return x >= 10 && x < 26 && y >= 8 && y < 22; };
    std::mt19937 rng(17);
    std::uniform_real_distribution<float> u01(0.f, 1.f), wild(-20.f, 20.f);
    std::normal_distribution<float> jitter(0.f, 1.0f);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const size_t i = size_t(y) * W + x;
        const bool obj = inObj(x, y);
        guide[i] = (obj ? 0.2f : 0.8f) + (u01(rng) - 0.5f) * 0.02f;     // mild texture
        f.u[i] = (obj ? 6.f : 0.f) + jitter(rng);
        f.v[i] = jitter(rng);
        if (u01(rng) < 0.05f) { f.u[i] = wild(rng); f.v[i] = wild(rng); }
    }
    const auto med = MedianField(f);
    const auto smo = fs::flow::JointBilateralFlow(med, guide);
    auto epe = [&](const fs::flow::GridField& g, bool object) {
        double e = 0; int n = 0;
        for (int y = 1; y < H - 1; ++y) for (int x = 1; x < W - 1; ++x) {
            if (inObj(x, y) != object) continue;
            const size_t i = size_t(y) * W + x;
            e += std::hypot(g.u[i] - (object ? 6.f : 0.f), g.v[i]); ++n;
        }
        return e / n;
    };
    // Boundary: the cells on both sides of the object edge must get closer to
    // THEIR true motion (0 outside, 6 inside), not pick up the other side's.
    auto boundaryEpe = [&](const fs::flow::GridField& g) {
        double e = 0; int n = 0;
        for (int y = 9; y < 21; ++y) for (int x : { 9, 10, 25, 26 }) {
            const size_t i = size_t(y) * W + x;
            e += std::hypot(g.u[i] - (inObj(x, y) ? 6.f : 0.f), g.v[i]); ++n;
        }
        return e / n;
    };
    printf("  flow EPE object: raw %.3f, median %.3f, median+bilateral %.3f px | background: %.3f, %.3f, %.3f | boundary cells: median %.3f -> bilateral %.3f\n",
           epe(f, true), epe(med, true), epe(smo, true), epe(f, false), epe(med, false), epe(smo, false),
           boundaryEpe(med), boundaryEpe(smo));
    // Jitter reduction. (0.65: the flow-similarity term below trades a little
    // of it — measured 0.404 -> 0.428 px — for not spreading outliers.)
    CHECK(epe(smo, true)  < 0.65 * epe(med, true));
    CHECK(epe(smo, false) < 0.65 * epe(med, false));
    CHECK(boundaryEpe(smo) < boundaryEpe(med));     // no bleeding across the edge

    // A 3x3 cluster of wrong vectors survives the 3x3 median (5+ of 9). The
    // bilateral filter must not spread it into the correct cells around it.
    fs::flow::GridField c = med;
    for (int y = 2; y <= 4; ++y) for (int x = 31; x <= 33; ++x) { c.u[size_t(y) * W + x] = 20.f; c.v[size_t(y) * W + x] = 20.f; }
    const auto cs = fs::flow::JointBilateralFlow(c, guide);
    const auto csNoTerm = fs::flow::JointBilateralFlow(c, guide, 1.5f, 0.06f, 2, 1e6f);   // previous filter
    double ringBefore = 0, ringAfter = 0, ringNoTerm = 0; int nr = 0;
    for (int y = 1; y <= 5; ++y) for (int x = 30; x <= 34; ++x) {
        if (y >= 2 && y <= 4 && x >= 31 && x <= 33) continue;          // the cluster itself
        const size_t i = size_t(y) * W + x;
        ringBefore += std::hypot(c.u[i], c.v[i]); ringAfter += std::hypot(cs.u[i], cs.v[i]);
        ringNoTerm += std::hypot(csNoTerm.u[i], csNoTerm.v[i]); ++nr;
    }
    ringBefore /= nr; ringAfter /= nr; ringNoTerm /= nr;
    printf("  outlier cluster: ring EPE before %.3f, bilateral %.3f px (without similarity term: %.3f px)\n",
           ringBefore, ringAfter, ringNoTerm);
    CHECK(ringAfter < ringBefore + 0.05);             // no spreading
}

// --------------------------------------------- occlusion-aware interpolation --
// A textured square moves 8 px right over a textured static background. With
// exact flows, the bidirectional scheme must reproduce the true intermediate
// frame (incl. the strips being covered and revealed), and must clearly beat
// the previous single-flow scheme.
struct SquareScene {
    static constexpr int W = 96, H = 32, X0 = 24, Y0 = 8, S = 16, D = 8;
    std::vector<float> bg, fg;
    SquareScene() {
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> lo(0.0f, 0.4f), hi(0.6f, 1.0f);
        bg.resize(size_t(W) * H); fg.resize(size_t(S) * S);
        for (auto& v : bg) v = lo(rng);
        for (auto& v : fg) v = hi(rng);
    }
    // Frame with the square's left edge at x0 (integer).
    std::vector<float> Frame(int x0) const {
        auto f = bg;
        for (int y = 0; y < S; ++y)
            for (int x = 0; x < S; ++x)
                if (x0 + x >= 0 && x0 + x < W) f[size_t(Y0 + y) * W + x0 + x] = fg[size_t(y) * S + x];
        return f;
    }
    fs::flow::DenseFlow Field(int x0, float du) const {    // du inside the square, 0 outside
        fs::flow::DenseFlow F; F.w = W; F.h = H;
        F.u.assign(size_t(W) * H, 0.0f); F.v.assign(size_t(W) * H, 0.0f);
        for (int y = Y0; y < Y0 + S; ++y)
            for (int x = x0; x < x0 + S; ++x) F.u[size_t(y) * W + x] = du;
        return F;
    }
};

static double MaeAwayFromEdges(const std::vector<float>& a, const std::vector<float>& b, int sqX0) {
    const int W = SquareScene::W, H = SquareScene::H;
    double acc = 0; int n = 0;
    for (int y = 1; y < H - 1; ++y)
        for (int x = 1; x < W - 1; ++x) {
            const bool nearX = std::abs(x - sqX0) <= 1 || std::abs(x - (sqX0 + SquareScene::S)) <= 1;
            const bool nearY = std::abs(y - SquareScene::Y0) <= 1 || std::abs(y - (SquareScene::Y0 + SquareScene::S)) <= 1;
            if (nearX || nearY) continue;                 // exclude the 1-px band around true edges
            acc += std::fabs(a[size_t(y) * W + x] - b[size_t(y) * W + x]);
            ++n;
        }
    return acc / n;
}

static void TestOcclusionAwareInterpolation() {
    const SquareScene sc;
    const auto prev = sc.Frame(SquareScene::X0);
    const auto cur  = sc.Frame(SquareScene::X0 + SquareScene::D);
    const auto Fb = sc.Field(SquareScene::X0 + SquareScene::D, -float(SquareScene::D)); // on cur
    const auto Ff = sc.Field(SquareScene::X0, float(SquareScene::D));                   // on prev
    for (float t : { 0.25f, 0.5f, 0.75f }) {
        const int x0t = SquareScene::X0 + int(SquareScene::D * t);      // integer for these t
        const auto truth = sc.Frame(x0t);
        const auto ours  = fs::flow::InterpolateBidirectional(prev, cur, Fb, Ff, SquareScene::W, SquareScene::H, t);
        const auto naive = fs::flow::InterpolateNaive(prev, cur, Fb, SquareScene::W, SquareScene::H, t);
        const double eOurs = MaeAwayFromEdges(ours, truth, x0t);
        const double eNaive = MaeAwayFromEdges(naive, truth, x0t);
        printf("  interp t=%.2f  MAE bidirectional %.4f  naive %.4f\n", double(t), eOurs, eNaive);
        CHECK(eOurs < 0.001);                    // essentially exact away from edges
        CHECK(eOurs * 10.0 < eNaive);            // and an order of magnitude better than the old scheme
    }
}

// Round-trip / residual classification on the four interesting regions.
static void TestSideClassification() {
    const SquareScene sc;
    const auto Fb = sc.Field(SquareScene::X0 + SquareScene::D, -float(SquareScene::D));
    const auto Ff = sc.Field(SquareScene::X0, float(SquareScene::D));
    const float t = 0.5f, y = float(SquareScene::Y0 + 8);
    using fs::flow::SolveSide;
    // Revealed background (left strip, x in [24, 28)): only cur has a valid, used solution.
    {
        const auto c = SolveSide(Fb, Ff, 25.0f, y, 1.0f - t), p = SolveSide(Ff, Fb, 25.0f, y, t);
        float wp, wc; fs::flow::OcclusionAwareWeights(p, c, t, 0.5f, 2.0f, wp, wc);
        CHECK(wc > 0.95f);
    }
    // Covered-at-t but still square (x in [28, 32)): prev side (the square) wins.
    {
        const auto c = SolveSide(Fb, Ff, 30.0f, y, 1.0f - t), p = SolveSide(Ff, Fb, 30.0f, y, t);
        float wp, wc; fs::flow::OcclusionAwareWeights(p, c, t, 0.5f, 2.0f, wp, wc);
        CHECK(p.roundTrip < 0.01f);
        CHECK(wp > 0.95f);
    }
    // Inside the square, interior: both sides consistent -> plain time blend.
    {
        const auto c = SolveSide(Fb, Ff, 36.0f, y, 1.0f - t), p = SolveSide(Ff, Fb, 36.0f, y, t);
        float wp, wc; fs::flow::OcclusionAwareWeights(p, c, t, 0.5f, 2.0f, wp, wc);
        CHECK(Near(wp, 0.5, 1e-3) && Near(wc, 0.5, 1e-3));
    }
    // Background about to be covered (x in [44, 48)): cur iteration does not
    // converge, prev background is used.
    {
        const auto c = SolveSide(Fb, Ff, 45.0f, y, 1.0f - t), p = SolveSide(Ff, Fb, 45.0f, y, t);
        CHECK(c.residual > 1.0f);
        float wp, wc; fs::flow::OcclusionAwareWeights(p, c, t, 0.5f, 2.0f, wp, wc);
        CHECK(wp > 0.95f);
    }
}

// HUD over a panning background: the flow field (correctly) says "everything
// moves 6 px", which drags the HUD text along. The static-detail lock must
// keep the HUD pixels exact, leave the moving background alone, and never
// lock a flat static area (nothing to protect there).
static void TestHudLock() {
    const int W = 80, H = 40, D = 6;
    std::mt19937 rng(13);
    std::uniform_real_distribution<float> bgv(0.0f, 0.5f);
    std::vector<float> wide(size_t(W + D) * H);
    for (auto& v : wide) v = bgv(rng);
    auto bgAt = [&](int x, int y) { return wide[size_t(y) * (W + D) + x]; };
    // HUD: a 20x8 block of crisp "text" (checker of 0.95 / 0.55) at (50, 4).
    auto hud = [&](int x, int y) -> float { return ((x + y) & 1) ? 0.95f : 0.55f; };
    auto inHud = [&](int x, int y) { return x >= 50 && x < 70 && y >= 4 && y < 12; };
    // A flat static strip (sky / letterbox) at rows 30..39.
    auto flat = [&](int y) { return y >= 30; };
    auto frame = [&](int shift) {
        std::vector<float> f(size_t(W) * H);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
            f[size_t(y) * W + x] = inHud(x, y) ? hud(x, y) : flat(y) ? 0.3f : bgAt(x + D - shift, y);
        return f;
    };
    const auto prev = frame(0), cur = frame(D);               // background pans right by D
    fs::flow::DenseFlow Fb, Ff; Fb.w = Ff.w = W; Fb.h = Ff.h = H;
    Fb.u.assign(size_t(W) * H, -float(D)); Fb.v.assign(size_t(W) * H, 0.0f);   // flow says: everything moves
    Ff.u.assign(size_t(W) * H, float(D));  Ff.v.assign(size_t(W) * H, 0.0f);
    const auto truth = frame(D / 2);
    const auto off = fs::flow::InterpolateBidirectional(prev, cur, Fb, Ff, W, H, 0.5f, 0.5f, 2.0f, false);
    const auto on  = fs::flow::InterpolateBidirectional(prev, cur, Fb, Ff, W, H, 0.5f, 0.5f, 2.0f, true);
    double hudOff = 0, hudOn = 0, bgOff = 0, bgOn = 0; int nh = 0, nb = 0;
    for (int y = 1; y < H - 1; ++y) for (int x = 8; x < W - 8; ++x) {
        const size_t i = size_t(y) * W + x;
        if (inHud(x, y)) { hudOff += std::fabs(off[i] - truth[i]); hudOn += std::fabs(on[i] - truth[i]); ++nh; }
        else if (!flat(y) && y < 28 && !(x >= 47 && x < 73 && y < 15)) {
            bgOff += std::fabs(off[i] - truth[i]); bgOn += std::fabs(on[i] - truth[i]); ++nb;
        }
    }
    hudOff /= nh; hudOn /= nh; bgOff /= nb; bgOn /= nb;
    printf("  HUD lock: HUD MAE %.4f -> %.4f, moving background MAE %.4f -> %.4f\n", hudOff, hudOn, bgOff, bgOn);
    CHECK(hudOff > 0.1);                 // without the lock, the HUD is dragged along
    CHECK(hudOn < 0.005);                // with it, HUD pixels are exact
    CHECK(std::fabs(bgOn - bgOff) < 1e-4);   // moving content untouched
    // Flat static area: no detail -> no lock.
    CHECK(fs::flow::StaticDetailLock(prev, cur, W, H, 40, 35) == 0.0f);
}

// ------------------------------------------------------- quality governor --
static void TestQualityGovernor() {
    fs::QualityGovernor g;              // budget 25 %, drop after 2, rise after 8
    g.Reset(2);
    // 1.5 ms/output at 165 fps + 3 ms/flow at 60 fps = 0.4275 load: over budget.
    CHECK(!g.Update(1.5, 165, 3.0, 60));         // 1st window over: no change yet (hysteresis)
    CHECK(g.Update(1.5, 165, 3.0, 60));          // 2nd: drop to Balanced
    CHECK(g.Level() == 1);
    CHECK(Near(g.Load(), 0.4275, 1e-9));
    // Comfort band (between 45 % and 100 % of budget): stays put forever.
    for (int i = 0; i < 50; ++i) CHECK(!g.Update(0.6, 165, 1.0, 60));   // 0.159 load
    CHECK(g.Level() == 1);
    // Clear headroom: rises after 8 consecutive windows, never above the user's max.
    for (int i = 0; i < 7; ++i) CHECK(!g.Update(0.2, 165, 0.5, 60));    // 0.063 load
    CHECK(g.Update(0.2, 165, 0.5, 60));
    CHECK(g.Level() == 2);
    for (int i = 0; i < 20; ++i) g.Update(0.2, 165, 0.5, 60);
    CHECK(g.Level() == 2);
    // A single spike does not drop quality; never below Performance.
    CHECK(!g.Update(5.0, 165, 5.0, 60));
    CHECK(!g.Update(0.6, 165, 1.0, 60));
    CHECK(g.Level() == 2);
    for (int i = 0; i < 20; ++i) g.Update(5.0, 165, 5.0, 60);
    CHECK(g.Level() == 0);
    // User max = Performance: nothing to govern upward.
    g.Reset(0);
    for (int i = 0; i < 20; ++i) g.Update(0.1, 60, 0.1, 30);
    CHECK(g.Level() == 0);
    // Idle (no presents): no information, no change.
    g.Reset(2);
    CHECK(!g.Update(0, 0, 0, 0));
}

// -------------------------------------------------------- scanout tracker --
// Simulated 143.98 Hz display; every present is shown on the 2nd vblank after
// submit; statistics are polled irregularly (sometimes skipping frames).
static void TestScanoutTracker() {
    fs::ScanoutTracker tr;
    const double V = 1.0 / 143.98, t0 = 100.0;
    double lastS2S = 0, lastC2S = 0;
    int samples = 0;
    for (uint32_t k = 1; k <= 400; ++k) {
        const double vblankSubmit = std::floor((t0 + k * V) / V);  // vblank index at submit
        const double submit = (vblankSubmit + 0.3) * V;           // 30 % into the interval
        const double arrival = submit - 0.004;                    // captured 4 ms earlier
        tr.OnPresent(k, submit, arrival);
        if (k % 3 == 0) continue;                                 // poll skipped sometimes
        const uint32_t shownAt = uint32_t(vblankSubmit) + 2;
        if (tr.OnFrameStatistics(k, shownAt, shownAt * V)) {
            ++samples; lastS2S = tr.LastSubmitToScanout(); lastC2S = tr.LastCaptureToScanout();
        }
    }
    printf("  scanout: measured %.3f Hz, submit->scanout %.2f ms, capture->scanout %.2f ms\n",
           tr.RefreshHz(), lastS2S * 1000, lastC2S * 1000);
    CHECK(samples > 200);
    CHECK(std::fabs(tr.RefreshHz() - 143.98) < 0.01);
    CHECK(Near(lastS2S, 1.7 * V, 1e-9));                          // 2 vblanks minus 0.3
    CHECK(Near(lastC2S, 1.7 * V + 0.004, 1e-9));
    // A repeated statistic (same present still on screen) yields no new sample.
    CHECK(!tr.OnFrameStatistics(400, 999999, 999999 * V));
    // Unknown present id (ring overwritten / never recorded): no sample.
    fs::ScanoutTracker t2;
    CHECK(!t2.OnFrameStatistics(7, 10, 1.0));
}

// ------------------------------------------------------------- cursor map --
static void TestCursorMap() {
    // 1280x720 game client at screen (300, 200); output 2560x1440 at (0, 80) on a
    // 2560x1600 monitor whose origin is (-2560, 0) (monitor left of primary).
    const fs::ScreenRect src{ 300, 200, 1280, 720 }, out{ -2560, 80, 2560, 1440 };
    const fs::CursorMap m(src, out);
    CHECK(m.Valid());
    int ox, oy, sx, sy;
    m.SourceToOverlay(300, 200, &ox, &oy);                // top-left pixel -> top-left 2x2 block
    CHECK(ox == -2560 + 1 && oy == 81);
    m.SourceToOverlay(300 + 1279, 200 + 719, &ox, &oy);   // bottom-right
    CHECK(ox == -2560 + 2559 && oy == 80 + 1439);
    m.SourceToOverlay(-5000, 99999, &ox, &oy);            // outside: clamped into the output
    CHECK(out.Contains(ox, oy));
    // Round trip at every 7th pixel: overlay(source(p)) -> source == p.
    int bad = 0;
    for (int y = 0; y < 720; y += 7) for (int x = 0; x < 1280; x += 7) {
        m.SourceToOverlay(300 + x, 200 + y, &ox, &oy);
        m.OverlayToSource(ox, oy, &sx, &sy);
        bad += (sx != 300 + x || sy != 200 + y);
    }
    CHECK(bad == 0);
    // Non-integer scale (1600x900 -> 2560x1440 = 1.6x) keeps the round trip exact too.
    const fs::CursorMap m2({ 0, 0, 1600, 900 }, { 0, 0, 2560, 1440 });
    bad = 0;
    for (int y = 0; y < 900; y += 3) for (int x = 0; x < 1600; x += 3) {
        m2.SourceToOverlay(x, y, &ox, &oy); m2.OverlayToSource(ox, oy, &sx, &sy);
        bad += (sx != x || sy != y);
    }
    CHECK(bad == 0);
    CHECK(Near(m2.ScaleX(), 1.6, 1e-12));
    CHECK(!fs::CursorMap({ 0, 0, 0, 10 }, out).Valid());
}

// --------------------------------------------------------------- hotkeys --
static void TestHotkeyText() {
    fs::Hotkey h;
    CHECK(fs::HotkeyFromText(L"Ctrl+Alt+S", &h) && h.mods == (fs::Hotkey::kCtrl | fs::Hotkey::kAlt) && h.vk == 'S');
    CHECK(fs::HotkeyToText(h) == L"Ctrl+Alt+S");
    CHECK(fs::HotkeyFromText(L" shift + ctrl + f9 ", &h) && h.vk == 0x78 && h.mods == (fs::Hotkey::kCtrl | fs::Hotkey::kShift));
    CHECK(fs::HotkeyToText(h) == L"Ctrl+Shift+F9");           // canonical modifier order
    CHECK(fs::HotkeyFromText(L"Alt+Num5", &h) && h.vk == 0x65);
    CHECK(fs::HotkeyFromText(L"Win+PageDown", &h) && h.vk == 0x22 && h.mods == fs::Hotkey::kWin);
    CHECK(fs::HotkeyFromText(L"Ctrl+Alt+F24", &h) && h.vk == 0x87);
    // Rejected: unknown names, out-of-range F keys, dangling '+', empty.
    CHECK(!fs::HotkeyFromText(L"Ctrl+Alt+F25", &h));
    CHECK(!fs::HotkeyFromText(L"Ctrl+Hyper+S", &h));
    CHECK(!fs::HotkeyFromText(L"Ctrl+", &h));
    CHECK(!fs::HotkeyFromText(L"", &h));
    // Round trip for every key the formatter can name.
    int bad = 0;
    for (uint32_t vk = 1; vk < 256; ++vk) {
        const fs::Hotkey k{ fs::Hotkey::kCtrl | fs::Hotkey::kAlt, vk };
        const std::wstring t = fs::HotkeyToText(k);
        if (t.find(L"VK") != std::wstring::npos) continue;     // unnamed keys are not round-tripped
        fs::Hotkey back;
        bad += !(fs::HotkeyFromText(t, &back) && back == k);
    }
    CHECK(bad == 0);
    // Global shortcuts must use Ctrl / Alt / Win.
    CHECK(!fs::IsSafeGlobalHotkey({ fs::Hotkey::kShift, 'S' }));
    CHECK(!fs::IsSafeGlobalHotkey({ 0, 0x70 }));
    CHECK(fs::IsSafeGlobalHotkey({ fs::Hotkey::kAlt, 0x70 }));
}

// ----------------------------------------------------- GPU engine counters --
static void TestGpuEngineStats() {
    fs::GpuEngineInstance g;
    CHECK(fs::ParseGpuEngineInstance(L"pid_1234_luid_0x00000000_0x0000C3F2_phys_0_eng_3_engtype_3D", &g));
    CHECK(g.pid == 1234 && g.luidHigh == 0 && g.luidLow == 0xC3F2 && g.eng == 3 && g.engType == L"3D");
    CHECK(fs::ParseGpuEngineInstance(L"pid_7_luid_0x00000001_0x00012345_phys_0_eng_9_engtype_Compute_0", &g));
    CHECK(g.luidHigh == 1 && g.luidLow == 0x12345 && g.engType == L"Compute_0");
    CHECK(!fs::ParseGpuEngineInstance(L"_Total", &g));
    CHECK(!fs::ParseGpuEngineInstance(L"pid_7_luid_garbage", &g));

    const uint32_t me = 500, lo = 0xC3F2;
    const std::vector<std::pair<std::wstring, double>> samples = {
        { L"pid_100_luid_0x00000000_0x0000C3F2_phys_0_eng_0_engtype_3D", 55.0 },   // the game
        { L"pid_500_luid_0x00000000_0x0000C3F2_phys_0_eng_0_engtype_3D", 12.0 },   // FlowScale
        { L"pid_500_luid_0x00000000_0x0000C3F2_phys_0_eng_1_engtype_Compute_0", 20.0 },
        { L"pid_100_luid_0x00000000_0x0000C3F2_phys_0_eng_5_engtype_Copy", 3.0 },
        { L"pid_100_luid_0x00000000_0x00009999_phys_0_eng_0_engtype_3D", 90.0 },   // other GPU: ignored
        { L"_Total", 99.0 },                                                          // aggregate row: ignored
    };
    const auto u = fs::AggregateGpuUtilization(samples, me, lo, 0);
    CHECK(u.valid);
    CHECK(Near(u.total, 67.0, 1e-9));      // busiest engine = 3D: 55 + 12
    CHECK(Near(u.ours, 12.0, 1e-9));       // our share of that engine
    // Over-subscribed counters are clamped; unknown adapter -> invalid.
    const auto v = fs::AggregateGpuUtilization({ { L"pid_1_luid_0x00000000_0x0000C3F2_phys_0_eng_0_engtype_3D", 140.0 } }, me, lo, 0);
    CHECK(Near(v.total, 100.0, 1e-9));
    CHECK(!fs::AggregateGpuUtilization(samples, me, 0x1, 0).valid);
}

// ------------------------------------------------------- recommendations --
static void TestRecommend() {
    fs::HardwareInfo rtx; rtx.gpuName = L"RTX 4070 Laptop"; rtx.vramBytes = 8ull << 30; rtx.vendorId = 0x10DE;
    rtx.refreshHz = 165; rtx.monitorW = 2560; rtx.monitorH = 1600;
    // 1280x720 game on a 2560x1600 165 Hz panel, running at 55 fps: 3x clean multiple.
    rtx.sourceW = 1280; rtx.sourceH = 720; rtx.sourceFps = 55;
    auto r = fs::RecommendSettings(rtx, fs::Settings{});
    CHECK(r.settings.algo == fs::ScaleAlgo::FSR1);
    CHECK(r.settings.fgMode == fs::FgMode::Fixed && r.settings.fgMultiplier == 3);
    CHECK(r.settings.fgQuality == fs::FgQuality::Quality && r.settings.autoQuality);
    CHECK(!r.settings.allowTearing && !r.reasons.empty());
    // 48 fps on 165 Hz (3.44x): not a clean multiple -> Adaptive.
    rtx.sourceFps = 48;
    CHECK(fs::RecommendSettings(rtx, {}).settings.fgMode == fs::FgMode::Adaptive);
    // Game at 150 fps on 165 Hz: FG off.
    rtx.sourceFps = 150;
    CHECK(fs::RecommendSettings(rtx, {}).settings.fgMode == fs::FgMode::Off);
    // Retro 320x240 window: integer + nearest.
    rtx.sourceW = 320; rtx.sourceH = 240; rtx.sourceFps = 0;
    r = fs::RecommendSettings(rtx, {});
    CHECK(r.settings.algo == fs::ScaleAlgo::Nearest && r.settings.scaleMode == fs::ScaleMode::Integer);
    CHECK(r.settings.fgMode == fs::FgMode::Adaptive);            // unknown fps, 165 Hz
    // Near-native 2400x1500 on 2560x1600: Lanczos.
    rtx.sourceW = 2400; rtx.sourceH = 1500;
    CHECK(fs::RecommendSettings(rtx, {}).settings.algo == fs::ScaleAlgo::Lanczos3);
    // Integrated GPU on a 60 Hz panel with HDR on.
    fs::HardwareInfo igpu; igpu.vramBytes = 128ull << 20; igpu.vendorId = 0x8086; igpu.refreshHz = 60;
    igpu.monitorW = 1920; igpu.monitorH = 1080; igpu.monitorHdr = true;
    r = fs::RecommendSettings(igpu, {});
    CHECK(r.settings.fgQuality == fs::FgQuality::Performance);
    CHECK(r.settings.fgMode == fs::FgMode::Off && r.settings.hdrPass);
    // User fields not covered by recommendations are preserved.
    fs::Settings base; base.showHud = false; base.fpsCap = 120;
    r = fs::RecommendSettings(rtx, base);
    CHECK(!r.settings.showHud && r.settings.fpsCap == 120);
}

// ---------------------------------------------------------- game detection --
static void TestGameDetect() {
    using fs::GameKind;
    fs::WindowFacts w;
    w.id = 42; w.exe = L"Game.exe"; w.title = L"My Game";
    w.monL = 0; w.monT = 0; w.monR = 2560; w.monB = 1600;
    w.winL = 0; w.winT = 0; w.winR = 2560; w.winB = 1600; w.hasCaption = false;
    CHECK(fs::ClassifyWindow(w) == GameKind::Fullscreen);          // borderless fullscreen
    w.hasCaption = true;
    CHECK(fs::ClassifyWindow(w) == GameKind::NotAGame);            // maximized normal window
    w.hasProfile = true;
    CHECK(fs::ClassifyWindow(w) == GameKind::Profiled);            // profile wins
    w.exe = L"CHROME.EXE"; w.hasCaption = false; w.hasProfile = false;
    CHECK(fs::ClassifyWindow(w) == GameKind::NotAGame);            // deny list, case-insensitive
    w.exe = L"game.exe"; w.minimized = true;
    CHECK(fs::ClassifyWindow(w) == GameKind::NotAGame);
    w.minimized = false; w.ownProcess = true;
    CHECK(fs::ClassifyWindow(w) == GameKind::NotAGame);
    w.ownProcess = false; w.winR = 1920; w.winB = 1080;            // windowed, not covering
    CHECK(fs::ClassifyWindow(w) == GameKind::NotAGame);
    // Second monitor at negative coordinates.
    w.monL = -1920; w.monR = 0; w.monT = 0; w.monB = 1080; w.winL = -1920; w.winR = 0; w.winT = 0; w.winB = 1080;
    CHECK(fs::ClassifyWindow(w) == GameKind::Fullscreen);

    fs::AutoStarter a;
    a.Configure({ /*profiled*/ false, /*fullscreen*/ true, /*delay*/ 3.0 });
    CHECK(!a.Update(0.0, 42, GameKind::Fullscreen, false));        // just came to front
    CHECK(!a.Update(2.0, 42, GameKind::Fullscreen, false));
    CHECK(a.Update(3.0, 42, GameKind::Fullscreen, false));         // grace period over
    a.OnStarted(42);
    CHECK(!a.Update(3.5, 42, GameKind::Fullscreen, true));         // running: nothing
    a.OnUserStopped();                                              // user stopped while in front
    CHECK(!a.Update(10.0, 42, GameKind::Fullscreen, false));       // suppressed
    CHECK(!a.Update(10.5, 7, GameKind::NotAGame, false));          // switched away
    CHECK(!a.Update(11.0, 42, GameKind::Fullscreen, false));       // back: timer restarts
    CHECK(a.Update(14.0, 42, GameKind::Fullscreen, false));        // ... and fires again
    // Focus flicker shorter than the delay never starts.
    fs::AutoStarter b; b.Configure({ false, true, 3.0 });
    bool fired = false;
    for (int i = 0; i < 20; ++i) fired |= b.Update(i * 1.0, (i % 2) ? 5 : 6, GameKind::Fullscreen, false);
    CHECK(!fired);
    // Profiled-only mode ignores unprofiled fullscreen windows.
    fs::AutoStarter c; c.Configure({ true, false, 0.0 });
    CHECK(!c.Update(0.0, 9, GameKind::Fullscreen, false));
    CHECK(c.Update(0.0, 10, GameKind::Profiled, false));
}

// ---------------------------------------------------------------- PNG writer --
// Writes a 300x200 gradient (multiple stored-deflate blocks); the test runner
// script decodes it with a standard decoder (Python zlib) when available.
static void TestPngWriter() {
    const uint32_t W = 300, H = 200;
    std::vector<uint8_t> px(size_t(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
        uint8_t* p = &px[(size_t(y) * W + x) * 4];
        p[0] = uint8_t(x); p[1] = uint8_t(y); p[2] = uint8_t(x ^ y); p[3] = 255;
    }
    const auto png = fs::png::EncodeRgba(px.data(), W, H);
    CHECK(png.size() > size_t(W) * H * 4);                       // stored: larger than raw
    CHECK(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
    // Known CRC-32 of "IEND" = 0xAE426082 (PNG spec).
    const uint8_t iend[4] = { 'I', 'E', 'N', 'D' };
    CHECK(fs::png::Crc32(iend, 4) == 0xAE426082u);
    CHECK(fs::png::WriteFile("fs_png_test.png", png));
}

// ----------------------------------------------------------- session log --
static void TestSessionLog() {
    fs::SessionSample a; a.t = 1; a.realFps = 60; a.outFps = 120; a.genFps = 60; a.latencyP50 = 12.5; a.gpuUtil = 71;
    a.fg = "x2 \xC2\xB7 Balanced (auto)"; a.algo = "AMD FSR 1, \"EASU\"";
    const std::string row = fs::SessionCsvRow(a);
    // Same number of columns as the header; labels with commas/quotes are quoted.
    auto cols = [](const std::string& line) {
        int n = 1; bool q = false;
        for (char c : line) { if (c == '"') q = !q; else if (c == ',' && !q) ++n; }
        return n;
    };
    CHECK(cols(row) == cols(fs::SessionCsvHeader()));
    CHECK(row.find("\"AMD FSR 1, \"\"EASU\"\"\"") != std::string::npos);
    CHECK(row.find(",,") != std::string::npos);        // n/a scanout and display Hz are empty, not 0
    // Summary: 200 one-second samples, 2 of them stutters at 20 fps.
    std::vector<fs::SessionSample> v;
    for (int i = 0; i < 200; ++i) {
        fs::SessionSample s; s.t = i; s.realFps = (i == 50 || i == 150) ? 20 : 60; s.outFps = 2 * s.realFps;
        s.genFps = s.realFps; s.latencyP50 = 10; s.gpuMs = 1.5; s.gpuUtil = 50;
        v.push_back(s);
    }
    fs::SessionSample idle; idle.t = 200; v.push_back(idle);   // stopped presenting: ignored
    const auto sum = fs::Summarize(v);
    CHECK(sum.samples == 200);
    CHECK(Near(sum.realFpsMean, (198 * 60 + 2 * 20) / 200.0, 1e-9));
    CHECK(Near(sum.realFpsLow1, 20.0, 1e-9));           // worst 1 % = 2 samples, both 20 fps
    CHECK(Near(sum.seconds, 200.0, 1e-9));
    CHECK(Near(sum.gpuUtilMean, 50.0, 1e-9));
    CHECK(fs::Summarize({}).samples == 0);
}

// --------------------------------------------------------- image metrics --
static void TestImageMetrics() {
    using namespace fs::metrics;
    const int W = 96, H = 64;
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    std::normal_distribution<float> noise(0.f, 0.05f);
    Luma a; a.w = W; a.h = H; a.v.resize(size_t(W) * H);
    for (auto& v : a.v) v = u(rng);
    CHECK(std::isinf(Psnr(a, a)));
    CHECK(Near(Ssim(a, a), 1.0, 1e-9));
    CHECK(Near(WorstTileMae(a, a), 0.0, 1e-12));
    // Additive noise sigma 0.05 -> MSE ~0.0025 -> PSNR ~26 dB.
    Luma b = a;
    for (auto& v : b.v) v += noise(rng);
    const double p = Psnr(a, b);
    CHECK(p > 25.0 && p < 27.0);
    // Blur lowers SSIM more than its effect on PSNR suggests; SSIM stays in (0, 1).
    Luma c = a;
    for (int y = 1; y < H - 1; ++y) for (int x = 1; x < W - 1; ++x) {
        float s2 = 0; for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) s2 += a.v[size_t(y + j) * W + x + i];
        c.v[size_t(y) * W + x] = s2 / 9.f;
    }
    const double ss = Ssim(a, c);
    CHECK(ss > 0.0 && ss < 0.8);
    // A local artefact (one 16x16 tile wrong) barely moves PSNR but dominates WorstTileMae.
    Luma d = a;
    for (int y = 16; y < 32; ++y) for (int x = 32; x < 48; ++x) d.v[size_t(y) * W + x] = 1.f - d.v[size_t(y) * W + x];
    CHECK(WorstTileMae(a, d) > 0.2);
    // Channel order: BGRA vs RGBA read the same image.
    const uint8_t px[8] = { 10, 20, 200, 255, 200, 20, 10, 255 };   // BGRA red-ish, then RGBA red-ish
    const Luma l1 = FromBytes(px, 1, 1, 4, true), l2 = FromBytes(px + 4, 1, 1, 4, false);
    CHECK(Near(l1.v[0], l2.v[0], 1e-6));
}

// ---------------------------------------------------------- output geometry --
static void TestOutputRect() {
    // Fit: 1280x720 on 2560x1600 -> 2560x1440, letterboxed by 80 px.
    auto r = ComputeOutputRect(1280, 720, 2560, 1600, 0, 1.f);
    CHECK(r.w == 2560 && r.h == 1440 && r.x == 0 && r.y == 80);
    // Stretch fills the monitor.
    r = ComputeOutputRect(1280, 720, 2560, 1600, 1, 1.f);
    CHECK(r.w == 2560 && r.h == 1600 && r.x == 0 && r.y == 0);
    // Integer: 640x360 on 1920x1080 -> exactly 3x.
    r = ComputeOutputRect(640, 360, 1920, 1080, 2, 1.f);
    CHECK(r.w == 1920 && r.h == 1080);
    // Integer never upscales past the screen and never goes below 1x.
    r = ComputeOutputRect(1000, 700, 1920, 1080, 2, 1.f);
    CHECK(r.w == 1000 && r.h == 700 && r.x == 460 && r.y == 190);
    r = ComputeOutputRect(4000, 3000, 1920, 1080, 2, 1.f);
    CHECK(r.w == 1920 && r.h == 1080);
    // Custom 1.5x, centered; clamped to the fit factor.
    r = ComputeOutputRect(800, 600, 1920, 1080, 3, 1.5f);
    CHECK(r.w == 1200 && r.h == 900 && r.x == 360 && r.y == 90);
    r = ComputeOutputRect(800, 600, 1920, 1080, 3, 4.0f);
    CHECK(r.w == 1440 && r.h == 1080);
    // Degenerate sizes are safe.
    r = ComputeOutputRect(0, 600, 1920, 1080, 0, 1.f);
    CHECK(r.w == 0 && r.h == 0);
}

int main() {
    TestOutputRect();
    TestQualityGovernor();
    TestScanoutTracker();
    TestCursorMap();
    TestHotkeyText();
    TestGpuEngineStats();
    TestRecommend();
    TestGameDetect();
    TestPngWriter();
    TestSessionLog();
    TestImageMetrics();
    TestMedian9Network();
    TestJointBilateralFlow();
    TestOcclusionAwareInterpolation();
    TestSideClassification();
    TestHudLock();
    TestPacerOffShowsEachFrameOnce();
    TestPacerFixedX2Schedule();
    TestPacerFixedX4Sequence();
    TestPacerFixedSkipsWhenLate();
    TestPacerFixedCadenceUnderJitter();
    TestPacerAdaptiveFillsDisplay();
    TestPacerDiscontinuityShowsRealImmediately();
    TestPacerAdoptsNewRate();
    TestPacerExtrapolateShowsRealOnArrival();
    TestPacerDuplicateTimestamps();
    TestPacerDueMatchesTick();
    TestPacerExtrapolateSingleStepCloses();
    TestParabolaSubPixel();
    TestBilinearSample();
    TestSad();
    TestFlowEstimateRecover();
    TestLanczosNormalization();
    TestOcclusionWeight();

    if (g_failed == 0) { printf("all math tests passed\n"); return 0; }
    printf("%d test(s) FAILED\n", g_failed);
    return 1;
}
