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
