// FlowScale GPU test suite — runs the real HLSL passes on a D3D11 device and
// checks them against exact expectations and the CPU reference.
//
// Uses WARP (the Windows software rasterizer) by default so it runs on CI
// machines without a GPU; pass --hardware to run on the default GPU.
// Shaders are loaded from <exe>\shaders exactly like the app.
//
// Every check prints its measured value, so CI logs double as a record.
#include "core/Settings.h"
#include "framegen/FrameGen.h"
#include "gfx/Device.h"
#include "scaling/ScalerChain.h"
#include "util/Common.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace fs;

static int g_failed = 0, g_checks = 0;
#define CHECK_MSG(cond, ...) do { ++g_checks; if (!(cond)) { ++g_failed; printf("  FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------- images ----
struct Img {                       // RGB float image, values 0..1
    int w = 0, h = 0;
    std::vector<float> px;         // 3 floats per pixel
    Img() = default;
    Img(int W, int H, float v = 0.f) : w(W), h(H), px(size_t(W) * H * 3, v) {}
    float* at(int x, int y) { return &px[(size_t(y) * w + x) * 3]; }
    const float* at(int x, int y) const { return &px[(size_t(y) * w + x) * 3]; }
};

static Img Noise(int w, int h, uint32_t seed, float lo = 0.f, float hi = 1.f) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(lo, hi);
    Img im(w, h);
    for (auto& v : im.px) v = d(rng);
    return im;
}

// Quantize like an 8-bit texture so expectations match what the GPU sees.
static float Q8(float v) { return std::round(std::clamp(v, 0.f, 1.f) * 255.f) / 255.f; }

static CPtr<ID3D11Texture2D> UploadBGRA(Device& dev, const Img& im) {
    std::vector<uint8_t> data(size_t(im.w) * im.h * 4);
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w; ++x) {
            const float* p = im.at(x, y);
            uint8_t* d = &data[(size_t(y) * im.w + x) * 4];
            d[0] = uint8_t(std::lround(std::clamp(p[2], 0.f, 1.f) * 255.f));   // B
            d[1] = uint8_t(std::lround(std::clamp(p[1], 0.f, 1.f) * 255.f));   // G
            d[2] = uint8_t(std::lround(std::clamp(p[0], 0.f, 1.f) * 255.f));   // R
            d[3] = 255;
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = UINT(im.w); td.Height = UINT(im.h); td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{ data.data(), UINT(im.w * 4), 0 };
    CPtr<ID3D11Texture2D> tex;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&td, &sd, tex.GetAddressOf()), "upload");
    return tex;
}

static uint16_t FloatToHalf(float f) {             // round-to-nearest, no denormal care needed here
    uint32_t x; std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000;
    int32_t e = int32_t((x >> 23) & 0xFF) - 127 + 15;
    uint32_t m = x & 0x7FFFFF;
    if (e <= 0) return uint16_t(sign);
    if (e >= 31) return uint16_t(sign | 0x7C00);
    uint32_t h = sign | uint32_t(e) << 10 | (m >> 13);
    if (m & 0x1000) ++h;                              // round
    return uint16_t(h);
}

static CPtr<ID3D11Texture2D> UploadFP16(Device& dev, const Img& im) {
    std::vector<uint16_t> data(size_t(im.w) * im.h * 4);
    for (int y = 0; y < im.h; ++y) for (int x = 0; x < im.w; ++x) {
        const float* p = im.at(x, y);
        uint16_t* d = &data[(size_t(y) * im.w + x) * 4];
        d[0] = FloatToHalf(p[0]); d[1] = FloatToHalf(p[1]); d[2] = FloatToHalf(p[2]); d[3] = FloatToHalf(1.f);
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = UINT(im.w); td.Height = UINT(im.h); td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{ data.data(), UINT(im.w * 8), 0 };
    CPtr<ID3D11Texture2D> tex;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&td, &sd, tex.GetAddressOf()), "upload fp16");
    return tex;
}

static CPtr<ID3D11Texture2D> Staging(Device& dev, ID3D11Texture2D* src) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    CPtr<ID3D11Texture2D> st;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&d, nullptr, st.GetAddressOf()), "staging");
    dev.Ctx()->CopyResource(st.Get(), src);
    return st;
}

static float HalfToFloat(uint16_t h);
// Reads back an RGBA8, BGRA8 or RGBA16F texture as RGB floats.
static Img ReadColor(Device& dev, ID3D11Texture2D* src) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    auto st = Staging(dev, src);
    D3D11_MAPPED_SUBRESOURCE m{};
    ThrowIfFailed(dev.Ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m), "map");
    Img im(int(d.Width), int(d.Height));
    const bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        for (int y = 0; y < im.h; ++y) {
            const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
            for (int x = 0; x < im.w; ++x)
                for (int c = 0; c < 3; ++c) im.at(x, y)[c] = HalfToFloat(row[x * 4 + c]);
        }
        dev.Ctx()->Unmap(st.Get(), 0);
        return im;
    }
    for (int y = 0; y < im.h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
        for (int x = 0; x < im.w; ++x) {
            const uint8_t* s = row + size_t(x) * 4;
            float* p = im.at(x, y);
            p[0] = (bgra ? s[2] : s[0]) / 255.f;
            p[1] = s[1] / 255.f;
            p[2] = (bgra ? s[0] : s[2]) / 255.f;
        }
    }
    dev.Ctx()->Unmap(st.Get(), 0);
    return im;
}

static float HalfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h >> 15) << 31, exp = (h >> 10) & 0x1F, man = h & 0x3FF;
    uint32_t bits;
    if (exp == 0) {
        if (man == 0) bits = sign;
        else {                                       // subnormal
            int e = -1; uint32_t m = man;
            do { m <<= 1; ++e; } while (!(m & 0x400));
            bits = sign | uint32_t(127 - 15 - e) << 23 | (m & 0x3FF) << 13;
        }
    } else if (exp == 31) bits = sign | 0x7F800000u | man << 13;
    else bits = sign | (exp + 127 - 15) << 23 | man << 13;
    float f; std::memcpy(&f, &bits, 4); return f;
}

struct Field { int w = 0, h = 0; std::vector<float> u, v; };
static Field ReadFlow(Device& dev, ID3D11Texture2D* src) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    auto st = Staging(dev, src);
    D3D11_MAPPED_SUBRESOURCE m{};
    ThrowIfFailed(dev.Ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m), "map flow");
    Field f; f.w = int(d.Width); f.h = int(d.Height);
    f.u.resize(size_t(f.w) * f.h); f.v.resize(size_t(f.w) * f.h);
    for (int y = 0; y < f.h; ++y) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
        for (int x = 0; x < f.w; ++x) {
            f.u[size_t(y) * f.w + x] = HalfToFloat(row[x * 2 + 0]);
            f.v[size_t(y) * f.w + x] = HalfToFloat(row[x * 2 + 1]);
        }
    }
    dev.Ctx()->Unmap(st.Get(), 0);
    return f;
}

struct Gray { int w = 0, h = 0; std::vector<float> v; };
static Gray ReadR8(Device& dev, ID3D11Texture2D* src) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    auto st = Staging(dev, src);
    D3D11_MAPPED_SUBRESOURCE m{};
    ThrowIfFailed(dev.Ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m), "map r8");
    Gray g; g.w = int(d.Width); g.h = int(d.Height); g.v.resize(size_t(g.w) * g.h);
    for (int y = 0; y < g.h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
        for (int x = 0; x < g.w; ++x) g.v[size_t(y) * g.w + x] = row[x] / 255.f;
    }
    dev.Ctx()->Unmap(st.Get(), 0);
    return g;
}

// CPU emulation of flow_coarse.hlsl on read-back quarter lumas: field on `to`
// cells pointing to -> from, in source px.
static Field CoarseOnCpu(const Gray& from, const Gray& to, int gw, int gh, int step, int R) {
    Field f; f.w = gw; f.h = gh; f.u.assign(size_t(gw) * gh, 0); f.v.assign(size_t(gw) * gh, 0);
    auto at = [](const Gray& g, int x, int y) {
        x = std::clamp(x, 0, g.w - 1); y = std::clamp(y, 0, g.h - 1);
        return g.v[size_t(y) * g.w + x];
    };
    for (int gy = 0; gy < gh; ++gy) for (int gx = 0; gx < gw; ++gx) {
        const int cx = (gx * step + step / 2) >> 2, cy = (gy * step + step / 2) >> 2;
        float best = 1e9f; int bx = 0, by = 0;
        for (int dy = -R; dy <= R; ++dy) for (int dx = -R; dx <= R; ++dx) {
            float sad = 0;
            for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i)
                sad += std::fabs(at(from, cx + dx + i, cy + dy + j) - at(to, cx + i, cy + j));
            if (sad < best) { best = sad; bx = dx; by = dy; }
        }
        f.u[size_t(gy) * gw + gx] = float(bx * 4); f.v[size_t(gy) * gw + gx] = float(by * 4);
    }
    return f;
}

static void PrintField(const char* name, const Field& f) {
    double su = 0, sv = 0; float mnU = 1e9f, mxU = -1e9f, mnV = 1e9f, mxV = -1e9f;
    for (size_t i = 0; i < f.u.size(); ++i) {
        su += f.u[i]; sv += f.v[i];
        mnU = std::min(mnU, f.u[i]); mxU = std::max(mxU, f.u[i]);
        mnV = std::min(mnV, f.v[i]); mxV = std::max(mxV, f.v[i]);
    }
    printf("    %-18s mean (%.2f, %.2f)  u[%.1f, %.1f]  v[%.1f, %.1f]\n", name,
           su / double(f.u.size()), sv / double(f.u.size()), mnU, mxU, mnV, mxV);
}

// Mean / max absolute difference over pixels where mask(x, y) is true.
template <typename Mask>
static void Diff(const Img& a, const Img& b, Mask mask, double* mae, double* maxe) {
    double acc = 0, mx = 0; size_t n = 0;
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x) {
            if (!mask(x, y)) continue;
            for (int c = 0; c < 3; ++c) {
                const double e = std::fabs(double(a.at(x, y)[c]) - double(b.at(x, y)[c]));
                acc += e; mx = std::max(mx, e); ++n;
            }
        }
    *mae = n ? acc / double(n) : 0.0;
    *maxe = mx;
}
static bool All(int, int) { return true; }

// ---------------------------------------------------------------- scaler ----
static Img RunScaler(Device& dev, const Img& src, ScaleAlgo algo, int outW, int outH,
                     float cas = 0.f, float rcas = 0.f) {
    Settings s;
    s.algo = algo; s.casAmount = cas; s.rcasAmount = rcas;
    ScalerChain sc;
    if (!sc.Init(dev, s, uint32_t(src.w), uint32_t(src.h), uint32_t(outW), uint32_t(outH))) {
        printf("  scaler init failed: %ls\n", sc.StatusText().c_str());
        ++g_failed;
        return Img(outW, outH);
    }
    auto tex = UploadBGRA(dev, src);
    sc.Process(tex.Get());
    return ReadColor(dev, sc.Output());
}

static void TestScalers(Device& dev) {
    printf("[scaler]\n");
    const Img noise = Noise(64, 48, 1);
    Img q = noise; for (auto& v : q.px) v = Q8(v);

    {   // Nearest at 1:1 must be a bit-exact copy.
        double mae, mx; Diff(RunScaler(dev, noise, ScaleAlgo::Nearest, 64, 48), q, All, &mae, &mx);
        printf("  nearest 1:1           max %.5f\n", mx);
        CHECK_MSG(mx < 0.5 / 255.0, "max %.5f", mx);
    }
    {   // Nearest 2x = every source pixel replicated into a 2x2 block.
        const Img out = RunScaler(dev, noise, ScaleAlgo::Nearest, 128, 96);
        Img ref(128, 96);
        for (int y = 0; y < 96; ++y) for (int x = 0; x < 128; ++x)
            for (int c = 0; c < 3; ++c) ref.at(x, y)[c] = q.at(x / 2, y / 2)[c];
        double mae, mx; Diff(out, ref, All, &mae, &mx);
        printf("  nearest integer 2x    max %.5f\n", mx);
        CHECK_MSG(mx < 0.5 / 255.0, "max %.5f", mx);
    }
    // Every algorithm (with both sharpeners on) must preserve a constant image.
    const Img flat(40, 30, 0.5f);
    const ScaleAlgo algos[] = { ScaleAlgo::Nearest, ScaleAlgo::Bilinear, ScaleAlgo::SharpBilinear,
                                ScaleAlgo::Lanczos3, ScaleAlgo::FS1, ScaleAlgo::FSR1 };
    for (ScaleAlgo a : algos) {
        const Img out = RunScaler(dev, flat, a, 100, 75, 0.8f, 0.8f);
        double mae, mx; Diff(out, Img(100, 75, Q8(0.5f)), All, &mae, &mx);
        printf("  constant preserved    %-20ls max %.5f\n", Settings::AlgoName(a), mx);
        CHECK_MSG(mx <= 1.5 / 255.0, "%ls max %.5f", Settings::AlgoName(a), mx);
    }
    {   // Every upscaler must stay close to the exact continuous result on a smooth
        // gradient (catches broken coordinate conventions: shifts, flips, scale errors).
        Img grad(48, 32);
        for (int y = 0; y < 32; ++y) for (int x = 0; x < 48; ++x) {
            grad.at(x, y)[0] = (x + 0.5f) / 48.f; grad.at(x, y)[1] = (y + 0.5f) / 32.f; grad.at(x, y)[2] = 0.5f;
        }
        Img truth(144, 96);
        for (int y = 0; y < 96; ++y) for (int x = 0; x < 144; ++x) {
            truth.at(x, y)[0] = Q8((x + 0.5f) / 144.f); truth.at(x, y)[1] = Q8((y + 0.5f) / 96.f); truth.at(x, y)[2] = Q8(0.5f);
        }
        auto interior = [](int x, int y) { return x >= 6 && y >= 6 && x < 138 && y < 90; };
        for (ScaleAlgo a : { ScaleAlgo::Bilinear, ScaleAlgo::Lanczos3, ScaleAlgo::FS1, ScaleAlgo::FSR1 }) {
            double mae, mx; Diff(RunScaler(dev, grad, a, 144, 96), truth, interior, &mae, &mx);
            printf("  gradient 3x           %-20ls MAE %.4f max %.4f\n", Settings::AlgoName(a), mae, mx);
            CHECK_MSG(mx < 6.0 / 255.0, "%ls max %.4f", Settings::AlgoName(a), mx);
        }
    }
    {   // RCAS on a hard (upscaled) edge: changes the image, never clips, and
        // keeps its edge overshoot (acutance) small.
        Img edge(32, 16);
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 32; ++x)
            for (int c = 0; c < 3; ++c) edge.at(x, y)[c] = x < 16 ? 0.2f : 0.8f;
        const Img soft  = RunScaler(dev, edge, ScaleAlgo::Bilinear, 96, 48, 0.f, 0.f);
        const Img sharp = RunScaler(dev, edge, ScaleAlgo::Bilinear, 96, 48, 0.f, 1.0f);
        float lo = 1.f, hi = 0.f;
        for (float v : sharp.px) { lo = std::min(lo, v); hi = std::max(hi, v); }
        float maxDelta = 0.f;
        for (size_t i = 0; i < sharp.px.size(); ++i) maxDelta = std::max(maxDelta, std::fabs(sharp.px[i] - soft.px[i]));
        const float over = std::max(0.2f - lo, hi - 0.8f);
        printf("  RCAS edge range [%.3f, %.3f]  overshoot %.3f (%.0f%% of edge)  max change vs unsharpened %.3f\n",
               lo, hi, over, 100.f * over / 0.6f, maxDelta);
        CHECK_MSG(lo >= 0.f && hi <= 1.f, "clipped [%.3f, %.3f]", lo, hi);
        CHECK_MSG(over <= 0.15f * 0.6f, "overshoot %.3f > 15%% of edge", over);     // bounded acutance
        CHECK_MSG(maxDelta > 0.02f, "RCAS had no effect (max change %.3f)", maxDelta);
    }
}

// -------------------------------------------------------------- framegen ----
struct Scene {                       // textured square moving over a textured background
    int W, H, X0, Y0, S;
    Img bg, fg;
    Scene(int w, int h, int x0, int y0, int s) : W(w), H(h), X0(x0), Y0(y0), S(s),
        bg(Noise(w, h, 21, 0.0f, 0.45f)), fg(Noise(s, s, 22, 0.55f, 1.0f)) {}
    Img Frame(int dx) const {
        Img f = bg;
        for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x)
            for (int c = 0; c < 3; ++c) f.at(X0 + dx + x, Y0 + y)[c] = fg.at(x, y)[c];
        return f;
    }
};

static bool FeedPair(Device& dev, FrameGen& fg, const Img& a, const Img& b) {
    auto ta = UploadBGRA(dev, a), tb = UploadBGRA(dev, b);
    fg.OnNewRealFrame(ta.Get());
    fg.OnNewRealFrame(tb.Get());
    return fg.Ready();
}

static void TestFrameGen(Device& dev) {
    printf("[framegen]\n");
    const int W = 256, H = 160;

    {   // Static content: every t reproduces the frame.
        FrameGen fg;
        CHECK_MSG(fg.Init(dev, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, FgQuality::Balanced, 0.5f), "init");
        const Img im = Noise(W, H, 7);
        Img q = im; for (auto& v : q.px) v = Q8(v);
        FeedPair(dev, fg, im, im);
        {
            const Gray a = ReadR8(dev, fg.Luma(false, 2)), c = ReadR8(dev, fg.Luma(true, 2));
            double d = 0; for (size_t i = 0; i < a.v.size(); ++i) d = std::max(d, double(std::fabs(a.v[i] - c.v[i])));
            printf("  static: quarter-luma prev vs cur max diff %.4f\n", d);
            PrintField("static final bwd", ReadFlow(dev, fg.BackwardFlow()));
        }
        for (double t : { 0.25, 0.5, 0.75 }) {
            double mae, mx; Diff(ReadColor(dev, fg.Generate(t)), q, All, &mae, &mx);
            printf("  static t=%.2f          max %.5f\n", t, mx);
            CHECK_MSG(mx <= 1.5 / 255.0, "t=%.2f max %.5f", t, mx);
        }
    }

    {   // Global translation: recovered flow vectors.
        FrameGen fg;
        fg.Init(dev, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, FgQuality::Balanced, 0.5f);
        const Img big = Noise(W + 32, H + 32, 9);
        const int dx = 6, dy = 3;              // content moves right/down by (dx, dy)
        Img prev(W, H), cur(W, H);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c) {
                prev.at(x, y)[c] = big.at(x + 16, y + 16)[c];
                cur.at(x, y)[c]  = big.at(x + 16 - dx, y + 16 - dy)[c];
            }
        FeedPair(dev, fg, prev, cur);
        const Field b = ReadFlow(dev, fg.BackwardFlow()), f = ReadFlow(dev, fg.ForwardFlow());
        int okB = 0, okF = 0, n = 0;
        for (int y = 2; y < b.h - 2; ++y) for (int x = 2; x < b.w - 2; ++x) {
            const size_t i = size_t(y) * b.w + x;
            ++n;
            okB += std::fabs(b.u[i] + dx) <= 0.75f && std::fabs(b.v[i] + dy) <= 0.75f;
            okF += std::fabs(f.u[i] - dx) <= 0.75f && std::fabs(f.v[i] - dy) <= 0.75f;
        }
        printf("  translation (%d,%d): backward %d/%d cells, forward %d/%d cells within 0.75 px\n",
               dx, dy, okB, n, okF, n);
        // ---- stage-by-stage diagnostics (printed always; they localize failures)
        for (int lvl = 0; lvl < 3; ++lvl) {
            const Gray a = ReadR8(dev, fg.Luma(false, lvl)), c = ReadR8(dev, fg.Luma(true, lvl));
            float mn = 1, mx = 0; double mean = 0;
            for (float v : c.v) { mn = std::min(mn, v); mx = std::max(mx, v); mean += v; }
            printf("    luma L%d %dx%d  cur range [%.3f, %.3f] mean %.3f\n", lvl, c.w, c.h, mn, mx, mean / double(c.v.size()));
            CHECK_MSG(mx - mn > 0.05f, "luma level %d is flat", lvl);
            (void)a;
        }
        {
            const Gray qa = ReadR8(dev, fg.Luma(false, 2)), qc = ReadR8(dev, fg.Luma(true, 2));
            // Last estimated direction is forward: from = cur (b_), to = prev (a_).
            const Field cpu = CoarseOnCpu(qc, qa, b.w, b.h, fg.GridStep(), 12);
            const Field gpu = ReadFlow(dev, fg.CoarseScratch());
            int same = 0;
            for (size_t i = 0; i < cpu.u.size(); ++i) same += cpu.u[i] == gpu.u[i] && cpu.v[i] == gpu.v[i];
            printf("    coarse fwd: GPU == CPU emulation in %d/%zu cells\n", same, cpu.u.size());
            PrintField("coarse fwd (CPU)", cpu);
            PrintField("coarse fwd (GPU)", gpu);
            PrintField("refined fwd (GPU)", ReadFlow(dev, fg.RefinedScratch()));
            PrintField("final fwd (GPU)", f);
            PrintField("final bwd (GPU)", b);
            CHECK_MSG(same >= int(cpu.u.size()) * 95 / 100, "coarse GPU/CPU agree %d/%zu", same, cpu.u.size());
        }
        CHECK_MSG(okB >= n * 95 / 100 && okF >= n * 95 / 100, "bwd %d fwd %d of %d", okB, okF, n);
    }

    {   // Moving square: exact real frames at t = 0 / 1, and clearly better
        // than a cross-fade in between (MAE vs the true intermediate frame).
        const Scene sc(W, H, 80, 48, 64);
        const int D = 16;
        FrameGen fg;
        fg.Init(dev, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, FgQuality::Quality, 0.5f);
        const Img prev = sc.Frame(0), cur = sc.Frame(D);
        FeedPair(dev, fg, prev, cur);
        Img qp = prev, qc = cur;
        for (auto& v : qp.px) v = Q8(v);
        for (auto& v : qc.px) v = Q8(v);
        {
            double mae, mx;
            Diff(ReadColor(dev, fg.Generate(1.0)), qc, All, &mae, &mx);
            printf("  t=1 vs cur            max %.5f\n", mx);
            CHECK_MSG(mx <= 1.5 / 255.0, "max %.5f", mx);
            Diff(ReadColor(dev, fg.Generate(0.0)), qp, All, &mae, &mx);
            printf("  t=0 vs prev           max %.5f\n", mx);
            CHECK_MSG(mx <= 1.5 / 255.0, "max %.5f", mx);
        }
        const int band = fg.GridStep() + 2;     // grid flow cannot be sharper than a cell
        for (double t : { 0.25, 0.5, 0.75 }) {
            const int x0 = sc.X0 + int(D * t);
            Img truth = sc.Frame(int(D * t));
            for (auto& v : truth.px) v = Q8(v);
            Img fade(W, H);
            for (size_t i = 0; i < fade.px.size(); ++i) fade.px[i] = float((1 - t) * qp.px[i] + t * qc.px[i]);
            auto mask = [&](int x, int y) {
                const bool nearX = std::abs(x - x0) < band || std::abs(x - (x0 + sc.S)) < band;
                const bool nearY = std::abs(y - sc.Y0) < band || std::abs(y - (sc.Y0 + sc.S)) < band;
                const bool insideY = y > sc.Y0 - band && y < sc.Y0 + sc.S + band;
                const bool insideX = x > x0 - band && x < x0 + sc.S + band;
                return !((nearX && insideY) || (nearY && insideX)) && x > band && y > band &&
                       x < W - band && y < H - band;
            };
            const Img out = ReadColor(dev, fg.Generate(t));
            double eOurs, mOurs, eFade, mFade;
            Diff(out, truth, mask, &eOurs, &mOurs);
            Diff(fade, truth, mask, &eFade, &mFade);
            // Whole-frame numbers too (edges included), for the record.
            double eAll, mAll; Diff(out, truth, All, &eAll, &mAll);
            printf("  square t=%.2f  MAE ours %.4f vs cross-fade %.4f (away from edges)  |  ours all-pixels %.4f\n",
                   t, eOurs, eFade, eAll);
            CHECK_MSG(eOurs < 0.5 * eFade, "ours %.4f fade %.4f", eOurs, eFade);
            CHECK_MSG(eOurs < 0.02, "ours %.4f", eOurs);
        }
    }
}

static void TestHudLockGpu(Device& dev) {
    printf("[hud lock]\n");
    const int W = 256, H = 160, D = 8;
    const Img wide = Noise(W + D, H, 31, 0.0f, 0.5f);
    auto inHud = [](int x, int y) { return x >= 160 && x < 224 && y >= 16 && y < 40; };
    auto frame = [&](int shift) {
        Img f(W, H);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c)
                f.at(x, y)[c] = inHud(x, y) ? (((x / 2 + y / 2) & 1) ? 0.95f : 0.55f)   // crisp "text"
                                            : wide.at(x + D - shift, y)[c];             // panning scene
        return f;
    };
    const Img prev = frame(0), cur = frame(D);
    Img truth = frame(D / 2);
    for (auto& v : truth.px) v = Q8(v);
    auto hudMask = [&](int x, int y) { return inHud(x, y); };
    double eOff = 0, eOn = 0, m;
    for (bool lock : { false, true }) {
        FrameGen fg;
        fg.Init(dev, W, H, DXGI_FORMAT_B8G8R8A8_UNORM, FgQuality::Balanced, 0.5f, lock);
        FeedPair(dev, fg, prev, cur);
        Diff(ReadColor(dev, fg.Generate(0.5)), truth, hudMask, lock ? &eOn : &eOff, &m);
    }
    printf("  HUD region MAE at t=0.5: lock off %.4f, lock on %.4f\n", eOff, eOn);
    CHECK_MSG(eOn <= 1.5 / 255.0, "lock on %.4f", eOn);
    CHECK_MSG(eOn <= eOff, "on %.4f off %.4f", eOn, eOff);
}

// HDR: FP16 scRGB values well above SDR white (1.0) must survive scaling and
// frame generation unclipped.
static void TestHdrPath(Device& dev) {
    printf("[hdr fp16]\n");
    {   // Scalers in FP16: a constant 3.5 (280 nits) and a 0..6 gradient.
        Img flat(40, 30, 3.5f);
        Settings s; s.casAmount = 0.8f; s.rcasAmount = 0.8f;
        for (ScaleAlgo a : { ScaleAlgo::Bilinear, ScaleAlgo::Lanczos3, ScaleAlgo::FS1, ScaleAlgo::FSR1 }) {
            s.algo = a;
            ScalerChain sc;
            CHECK_MSG(sc.Init(dev, s, 40, 30, 100, 75, /*hdr*/ true), "hdr scaler init");
            CHECK_MSG(sc.WorkFormat() == DXGI_FORMAT_R16G16B16A16_FLOAT, "fp16 work format");
            auto tex = UploadFP16(dev, flat);
            sc.Process(tex.Get());
            double mae, mx; Diff(ReadColor(dev, sc.Output()), Img(100, 75, 3.5f), All, &mae, &mx);
            printf("  fp16 constant 3.5     %-20ls max err %.4f\n", Settings::AlgoName(a), mx);
            CHECK_MSG(mx < 0.01, "%ls fp16 max %.4f", Settings::AlgoName(a), mx);
        }
    }
    {   // RCAS in HDR (tone-mapped space): a 1.0 -> 4.0 edge gets sharpened, stays
        // finite and positive, and its overshoot stays bounded.
        Img edge(32, 16);
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 32; ++x)
            for (int c = 0; c < 3; ++c) edge.at(x, y)[c] = x < 16 ? 1.0f : 4.0f;
        Settings s; s.algo = ScaleAlgo::Bilinear; s.casAmount = 0.f;
        auto run = [&](float rcas) {
            s.rcasAmount = rcas;
            ScalerChain sc; sc.Init(dev, s, 32, 16, 96, 48, true);
            auto tex = UploadFP16(dev, edge); sc.Process(tex.Get());
            return ReadColor(dev, sc.Output());
        };
        const Img soft = run(0.f), sharp = run(1.f);
        float lo = 1e9f, hi = -1e9f, maxDelta = 0.f; bool finite = true;
        for (size_t i = 0; i < sharp.px.size(); ++i) {
            const float v = sharp.px[i];
            finite = finite && std::isfinite(v);
            lo = std::min(lo, v); hi = std::max(hi, v);
            maxDelta = std::max(maxDelta, std::fabs(v - soft.px[i]));
        }
        printf("  fp16 RCAS edge 1->4: range [%.3f, %.3f], max change %.3f\n", lo, hi, maxDelta);
        CHECK_MSG(finite && lo > 0.5f && hi < 6.0f, "range [%.3f, %.3f]", lo, hi);
        CHECK_MSG(maxDelta > 0.02f, "RCAS had no effect in HDR (%.3f)", maxDelta);
        // Constant 3.5 must survive RCAS exactly (no tone-map round-trip drift).
        Img flat(32, 16, 3.5f);
        ScalerChain sc; s.rcasAmount = 1.f; sc.Init(dev, s, 32, 16, 96, 48, true);
        auto tf = UploadFP16(dev, flat); sc.Process(tf.Get());
        double mae, mx; Diff(ReadColor(dev, sc.Output()), Img(96, 48, 3.5f), All, &mae, &mx);
        printf("  fp16 RCAS constant 3.5: max err %.4f\n", mx);
        CHECK_MSG(mx < 0.01, "fp16 RCAS constant max %.4f", mx);
    }
    {   // Frame generation in FP16: static content above 1.0 reproduced; a moving
        // bright square keeps its brightness in the generated frame.
        const int W = 128, H = 96;
        Img bg = Noise(W, H, 41, 0.0f, 0.4f);
        Img prev = bg, cur = bg;
        for (int y = 32; y < 64; ++y) for (int x = 0; x < 32; ++x) for (int c = 0; c < 3; ++c) {
            prev.at(40 + x, y)[c] = 4.0f + 0.5f * float((x ^ y) & 1);   // bright textured block
            cur.at(48 + x, y)[c]  = 4.0f + 0.5f * float((x ^ y) & 1);
        }
        FrameGen fg;
        CHECK_MSG(fg.Init(dev, W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, FgQuality::Balanced, 0.5f, true, /*hdr*/ true), "hdr fg init");
        auto tp = UploadFP16(dev, prev), tc = UploadFP16(dev, cur);
        fg.OnNewRealFrame(tp.Get()); fg.OnNewRealFrame(tc.Get());
        const Img out = ReadColor(dev, fg.Generate(0.5));
        float peak = 0.f;
        for (float v : out.px) peak = std::max(peak, v);
        double mae, mx; Diff(ReadColor(dev, fg.Generate(1.0)), cur, All, &mae, &mx);
        printf("  fp16 framegen: t=0.5 peak %.3f (expect 4.5), t=1 vs cur max err %.4f\n", peak, mx);
        CHECK_MSG(peak > 4.4f, "highlights clipped: peak %.3f", peak);
        CHECK_MSG(mx < 0.01, "t=1 max %.4f", mx);
    }
}

int main(int argc, char** argv) {
    bool hardware = false;
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--hardware") hardware = true;

    Device dev;
    if (!dev.Init(false, false, /*warp*/ !hardware)) {
        printf("could not create a %s D3D11 device\n", hardware ? "hardware" : "WARP");
        return 2;
    }
    printf("FlowScale GPU tests on %ls (%s)\n", dev.AdapterName().c_str(), hardware ? "hardware" : "WARP");
    try {
        TestScalers(dev);
        TestFrameGen(dev);
        TestHudLockGpu(dev);
        TestHdrPath(dev);
    } catch (const std::exception& e) {
        printf("EXCEPTION: %s\n", e.what());
        return 3;
    }
    printf("%d/%d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
