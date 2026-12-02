// FlowScale GPU benchmark — GPU time of every pass at real resolutions.
//
//   fs_bench.exe                 hardware GPU (default), full run, writes fs_bench.md + fs_bench.json
//   fs_bench.exe --warp --quick  software rasterizer, small sizes (CI smoke test only)
//   fs_bench.exe --out <name>    report base name
//
// Timing: D3D11 timestamp queries around each operation (GPU time only, no
// CPU overhead), 5 warm-up runs then N measured runs; median and p95 reported.
// Inputs are textured frames with real motion so the flow search does real
// work. WARP numbers measure a CPU emulation and are NOT representative.
#include "core/Settings.h"
#include "framegen/FrameGen.h"
#include "gfx/Device.h"
#include "scaling/ScalerChain.h"
#include "util/Common.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <random>
#include <string>
#include <vector>

using namespace fs;

namespace {

struct Size { uint32_t w, h; const char* name; };

CPtr<ID3D11Texture2D> MakeFrame(Device& dev, uint32_t w, uint32_t h, int shift, uint32_t seed) {
    // Low-frequency + fine texture (a realistic mix) with a horizontally
    // shifted "camera": frame k = pattern shifted by `shift` px.
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> d(0, 255);
    std::vector<uint8_t> fine(size_t(w + 64) * h);
    for (auto& v : fine) v = uint8_t(d(rng));
    std::vector<uint8_t> px(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t sx = x + 32 - uint32_t(shift);
            const float lf = 0.5f + 0.25f * std::sin(float(sx) * 0.02f) * std::cos(float(y) * 0.015f);
            const float v = std::clamp(lf + (float(fine[size_t(y) * (w + 64) + sx]) / 255.f - 0.5f) * 0.3f, 0.f, 1.f);
            uint8_t* p = &px[(size_t(y) * w + x) * 4];
            p[0] = uint8_t(v * 255.f); p[1] = uint8_t(v * 230.f); p[2] = uint8_t(v * 200.f); p[3] = 255;
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{ px.data(), w * 4, 0 };
    CPtr<ID3D11Texture2D> tex;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&td, &sd, tex.GetAddressOf()), "bench frame");
    return tex;
}

// GPU milliseconds of `op`, measured `runs` times after `warm` warm-ups.
template <typename Op>
std::vector<double> TimeGpu(Device& dev, int warm, int runs, Op op) {
    ID3D11DeviceContext* ctx = dev.Ctx();
    for (int i = 0; i < warm; ++i) op();
    std::vector<double> ms;
    for (int i = 0; i < runs; ++i) {
        D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, ts{ D3D11_QUERY_TIMESTAMP, 0 };
        CPtr<ID3D11Query> qd, q0, q1;
        dev.Dev()->CreateQuery(&dj, qd.GetAddressOf());
        dev.Dev()->CreateQuery(&ts, q0.GetAddressOf());
        dev.Dev()->CreateQuery(&ts, q1.GetAddressOf());
        ctx->Begin(qd.Get());
        ctx->End(q0.Get());
        op();
        ctx->End(q1.Get());
        ctx->End(qd.Get());
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
        while (ctx->GetData(qd.Get(), &d, sizeof(d), 0) == S_FALSE) {}
        UINT64 a = 0, b = 0;
        while (ctx->GetData(q0.Get(), &a, sizeof(a), 0) == S_FALSE) {}
        while (ctx->GetData(q1.Get(), &b, sizeof(b), 0) == S_FALSE) {}
        if (!d.Disjoint && d.Frequency) ms.push_back(double(b - a) * 1000.0 / double(d.Frequency));
    }
    std::sort(ms.begin(), ms.end());
    return ms;
}

struct Row { std::string test, source, output, detail; double median = 0, p95 = 0; int n = 0; };

Row MakeRow(std::string test, const Size& src, const Size& out, std::string detail, const std::vector<double>& ms) {
    Row r{ std::move(test), src.name, out.name, std::move(detail) };
    r.n = int(ms.size());
    if (!ms.empty()) {
        r.median = ms[ms.size() / 2];
        r.p95 = ms[std::min(ms.size() - 1, size_t(double(ms.size() - 1) * 0.95 + 0.5))];
    }
    printf("  %-26s %-10s -> %-10s %-22s median %7.3f ms  p95 %7.3f ms  (n=%d)\n",
           r.test.c_str(), r.source.c_str(), r.output.c_str(), r.detail.c_str(), r.median, r.p95, r.n);
    fflush(stdout);
    return r;
}

std::string Narrow(const std::wstring& w) { return WideToUtf8(w); }

FILE* OpenWrite(const std::string& path) {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    return fopen_s(&f, path.c_str(), "wb") == 0 ? f : nullptr;
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

std::string UtcNow() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_MSC_VER)
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M UTC", &tm);
    return buf;
}

} // namespace

int main(int argc, char** argv) {
    bool warp = false, quick = false;
    std::string out = "fs_bench";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--warp") warp = true;
        else if (a == "--quick") quick = true;
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
    }

    Device dev;
    if (!dev.Init(false, false, warp)) { printf("no D3D11 device\n"); return 2; }
    const std::string gpu = Narrow(dev.AdapterName());
    printf("FlowScale benchmark on %s%s\n", gpu.c_str(), warp ? " (WARP software rasterizer: NOT representative)" : "");

    const std::vector<Size> sources = quick ? std::vector<Size>{ { 640, 360, "640x360" } }
        : std::vector<Size>{ { 1280, 720, "1280x720" }, { 1920, 1080, "1920x1080" }, { 2560, 1440, "2560x1440" } };
    const std::vector<Size> outputs = quick ? std::vector<Size>{ { 1280, 720, "1280x720" } }
        : std::vector<Size>{ { 2560, 1440, "2560x1440" }, { 2560, 1600, "2560x1600" }, { 3840, 2160, "3840x2160" } };
    const int warm = quick ? 1 : 5, runs = quick ? 3 : 40;

    std::vector<Row> rows;
    try {
        // ---- scalers: one Process() (CAS off, RCAS on where the algorithm uses it)
        printf("[scaling]\n");
        const ScaleAlgo algos[] = { ScaleAlgo::Bilinear, ScaleAlgo::Lanczos3, ScaleAlgo::FS1, ScaleAlgo::FSR1 };
        for (const Size& s : sources)
            for (const Size& o : outputs) {
                if (o.w < s.w) continue;
                auto frame = MakeFrame(dev, s.w, s.h, 0, 1);
                for (ScaleAlgo a : algos) {
                    Settings st; st.algo = a; st.casAmount = 0.f; st.rcasAmount = 0.25f;
                    ScalerChain sc;
                    if (!sc.Init(dev, st, s.w, s.h, o.w, o.h)) { printf("  scaler init failed\n"); continue; }
                    rows.push_back(MakeRow("scale + RCAS", s, o, Narrow(Settings::AlgoName(a)),
                                           TimeGpu(dev, warm, runs, [&] { sc.Process(frame.Get()); })));
                }
            }

        // ---- frame generation: flow per real frame (both directions) and one generated frame
        printf("[frame generation]\n");
        const FgQuality presets[] = { FgQuality::Performance, FgQuality::Balanced, FgQuality::Quality };
        const char* presetNames[] = { "Performance", "Balanced", "Quality" };
        for (const Size& s : sources) {
            auto f0 = MakeFrame(dev, s.w, s.h, 0, 2), f1 = MakeFrame(dev, s.w, s.h, 7, 2);
            for (int q = 0; q < 3; ++q) {
                FrameGen fg;
                if (!fg.Init(dev, s.w, s.h, DXGI_FORMAT_B8G8R8A8_UNORM, presets[q], 0.5f, true)) {
                    printf("  framegen init failed\n"); continue;
                }
                fg.OnNewRealFrame(f0.Get());
                bool flip = false;
                rows.push_back(MakeRow("flow per real frame", s, s, presetNames[q],
                    TimeGpu(dev, warm, runs, [&] { fg.OnNewRealFrame((flip = !flip) ? f1.Get() : f0.Get()); })));
                rows.push_back(MakeRow("generate one frame", s, s, presetNames[q],
                    TimeGpu(dev, warm, runs, [&] { fg.Generate(0.5); })));
            }
        }
    } catch (const std::exception& e) {
        printf("EXCEPTION: %s\n", e.what());
        return 3;
    }

    // ---- reports
    const std::string whenS = UtcNow();
    const char* when = whenS.c_str();
    if (FILE* f = OpenWrite(out + ".md")) {
        fprintf(f, "# FlowScale GPU benchmark\n\n- GPU: %s%s\n- Date: %s\n- Runs: %d measured after %d warm-up (GPU timestamp queries)\n\n",
                gpu.c_str(), warp ? " — **WARP software rasterizer, not representative**" : "", when, runs, warm);
        fprintf(f, "| Test | Source | Output | Variant | Median ms | p95 ms |\n|---|---|---|---|---|---|\n");
        for (const Row& r : rows)
            fprintf(f, "| %s | %s | %s | %s | %.3f | %.3f |\n", r.test.c_str(), r.source.c_str(), r.output.c_str(),
                    r.detail.c_str(), r.median, r.p95);
        fclose(f);
    }
    if (FILE* f = OpenWrite(out + ".json")) {
        fprintf(f, "{\n  \"gpu\": \"%s\",\n  \"warp\": %s,\n  \"date\": \"%s\",\n  \"results\": [\n",
                gpu.c_str(), warp ? "true" : "false", when);
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            fprintf(f, "    {\"test\": \"%s\", \"source\": \"%s\", \"output\": \"%s\", \"variant\": \"%s\", \"median_ms\": %.4f, \"p95_ms\": %.4f, \"n\": %d}%s\n",
                    r.test.c_str(), r.source.c_str(), r.output.c_str(), r.detail.c_str(), r.median, r.p95, r.n,
                    i + 1 < rows.size() ? "," : "");
        }
        fprintf(f, "  ]\n}\n");
        fclose(f);
    }
    printf("wrote %s.md and %s.json\n", out.c_str(), out.c_str());
    return 0;
}
