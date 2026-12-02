// FlowScale frame-generation quality harness.
//
// Method (no reference implementation needed): capture consecutive REAL frames
// from a game running at a high frame rate, generate frame i+1 from frames i and
// i+2 (= 2x frame generation from half the frame rate), and compare it with the
// real frame i+1 that was held out. Baselines on the same triples: duplicating
// frame i (no frame generation) and a cross-fade (naive blending).
//
//   fs_quality.exe --window "<title substring>" [--frames 61] [--quality Balanced|Quality|Performance]
//                  [--out quality] [--warp]
//   fs_quality.exe --synthetic [--out quality] [--warp]     (self-test, used by CI)
//
// The interpolation position t of each triple comes from the capture
// timestamps. Triples with a dropped capture frame (gap > 1.5x the median
// interval) are excluded and counted. Writes <out>.md and the worst triple as
// PNGs (<out>-worst-generated.png / -truth.png / -diff.png).
#include "capture/WGCCapture.h"
#include "core/ImageMetrics.h"
#include "core/PngWriter.h"
#include "core/Settings.h"
#include "framegen/FrameGen.h"
#include "gfx/Device.h"
#include "util/Common.h"
#include "util/Timer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <random>
#include <string>
#include <vector>
#include <winrt/base.h>

using namespace fs;

namespace {

struct Frame { uint32_t w = 0, h = 0; std::vector<uint8_t> bgra; double t = 0; };

CPtr<ID3D11Texture2D> Upload(Device& dev, const Frame& f) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = f.w; td.Height = f.h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{ f.bgra.data(), f.w * 4, 0 };
    CPtr<ID3D11Texture2D> t;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&td, &sd, t.GetAddressOf()), "upload");
    return t;
}

// Reads an RGBA8 (generated) texture back as tightly packed RGBA.
std::vector<uint8_t> ReadRgba(Device& dev, ID3D11Texture2D* src, uint32_t w, uint32_t h) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    CPtr<ID3D11Texture2D> st;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&d, nullptr, st.GetAddressOf()), "staging");
    dev.Ctx()->CopyResource(st.Get(), src);
    D3D11_MAPPED_SUBRESOURCE m{};
    ThrowIfFailed(dev.Ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m), "map");
    std::vector<uint8_t> out(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(&out[size_t(y) * w * 4], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
    dev.Ctx()->Unmap(st.Get(), 0);
    return out;
}

// ------------------------------------------------------------ capture ----
HWND FindWindowBySubstring(const std::wstring& needle) {
    struct Ctx { std::wstring n; HWND found = nullptr; } c{ needle, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* ctx = reinterpret_cast<Ctx*>(lp);
        if (!IsWindowVisible(h)) return TRUE;
        wchar_t t[256]{};
        GetWindowTextW(h, t, 256);
        std::wstring a = t, b = ctx->n;
        for (auto& ch : a) ch = wchar_t(towlower(ch));
        for (auto& ch : b) ch = wchar_t(towlower(ch));
        if (!b.empty() && a.find(b) != std::wstring::npos) { ctx->found = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&c));
    return c.found;
}

bool CaptureFrames(Device& dev, HWND hwnd, int count, std::vector<Frame>& out) {
    WGCCapture cap(false, false);
    if (!cap.Start(dev, hwnd)) return false;
    const uint32_t w = cap.Width(), h = cap.Height();
    auto tex = dev.CreateTexture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE);
    D3D11_TEXTURE2D_DESC sd{};
    tex->GetDesc(&sd);
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CPtr<ID3D11Texture2D> staging;
    ThrowIfFailed(dev.Dev()->CreateTexture2D(&sd, nullptr, staging.GetAddressOf()), "staging");
    const double deadline = Timer::Now() + 30.0;
    while (int(out.size()) < count && Timer::Now() < deadline) {
        WaitForSingleObject(cap.FrameEvent(), 100);
        double arrival = 0;
        if (cap.Width() != w || cap.Height() != h) { printf("window resized during capture\n"); break; }
        if (!cap.AcquireLatest(dev.Ctx(), tex.Get(), &arrival)) continue;
        dev.Ctx()->CopyResource(staging.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(dev.Ctx()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) continue;
        Frame f; f.w = w; f.h = h; f.t = arrival; f.bgra.resize(size_t(w) * h * 4);
        for (uint32_t y = 0; y < h; ++y)
            std::memcpy(&f.bgra[size_t(y) * w * 4], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
        dev.Ctx()->Unmap(staging.Get(), 0);
        out.push_back(std::move(f));
    }
    cap.Stop();
    return int(out.size()) >= 3;
}

// ---------------------------------------------------------- synthetic ----
// Panning textured background + a fast object that occludes it + a static
// HUD strip; frames 1/120 s apart (exact timing).
std::vector<Frame> Synthetic(int count) {
    const uint32_t W = 640, H = 360;
    std::mt19937 rng(5);
    std::uniform_int_distribution<int> d(0, 255);
    std::vector<uint8_t> bg(size_t(W + 400) * H), obj(64 * 64);
    for (auto& v : bg) v = uint8_t(d(rng) / 2 + 40);
    for (auto& v : obj) v = uint8_t(d(rng) / 3 + 170);
    std::vector<Frame> out;
    for (int k = 0; k < count; ++k) {
        Frame f; f.w = W; f.h = H; f.t = k / 120.0; f.bgra.resize(size_t(W) * H * 4);
        const int pan = k * 3, ox = 100 + k * 10, oy = 150;
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            uint8_t v = bg[size_t(y) * (W + 400) + x + uint32_t(pan)];
            if (int(x) >= ox && int(x) < ox + 64 && int(y) >= oy && int(y) < oy + 64) v = obj[size_t(int(y) - oy) * 64 + size_t(int(x) - ox)];
            if (y < 24 && x < 200) v = ((x / 4 + y / 4) & 1) ? 240 : 30;          // HUD text-like strip
            uint8_t* p = &f.bgra[(size_t(y) * W + x) * 4];
            p[0] = v; p[1] = uint8_t(v * 0.9f); p[2] = uint8_t(std::min(255, v + 10)); p[3] = 255;
        }
        out.push_back(std::move(f));
    }
    return out;
}

struct Score { double psnr = 0, ssim = 0, worst = 0; };
Score Measure(const metrics::Luma& a, const metrics::Luma& b) {
    Score s;
    s.psnr = std::min(99.0, metrics::Psnr(a, b));
    s.ssim = metrics::Ssim(a, b);
    s.worst = metrics::WorstTileMae(a, b);
    return s;
}

FILE* OpenW(const std::string& p) {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    return fopen_s(&f, p.c_str(), "wb") == 0 ? f : nullptr;
#else
    return std::fopen(p.c_str(), "wb");
#endif
}

} // namespace

int main(int argc, char** argv) {
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
    std::wstring window;
    bool synthetic = false, warp = false;
    int frames = 61;
    std::string out = "quality";
    FgQuality quality = FgQuality::Balanced;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--window" && i + 1 < argc) window = Utf8ToWide(argv[++i]);
        else if (a == "--frames" && i + 1 < argc) frames = std::clamp(std::atoi(argv[++i]), 3, 301);
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--synthetic") synthetic = true;
        else if (a == "--warp") warp = true;
        else if (a == "--quality" && i + 1 < argc) {
            const std::string q = argv[++i];
            quality = q == "Quality" ? FgQuality::Quality : q == "Performance" ? FgQuality::Performance : FgQuality::Balanced;
        }
    }
    if (!synthetic && window.empty()) {
        printf("usage: fs_quality --window \"<title substring>\" [--frames 61] [--quality Balanced] [--out quality]\n"
               "       fs_quality --synthetic\n");
        return 1;
    }

    Device dev;
    if (!dev.Init(false, false, warp)) { printf("no D3D11 device\n"); return 2; }
    printf("FlowScale quality harness on %s\n", WideToUtf8(dev.AdapterName()).c_str());

    std::vector<Frame> seq;
    std::string source = "synthetic (pan + occluding object + HUD, 120 fps)";
    if (synthetic) {
        seq = Synthetic(std::max(frames, 9) | 1);
    } else {
        HWND h = FindWindowBySubstring(window);
        if (!h) { printf("no visible window matches \"%s\"\n", WideToUtf8(window).c_str()); return 2; }
        wchar_t t[256]{}; GetWindowTextW(h, t, 256);
        source = "window \"" + WideToUtf8(t) + "\"";
        printf("capturing %d frames from %s ...\n", frames, source.c_str());
        if (!CaptureFrames(dev, h, frames, seq)) { printf("capture failed (need >= 3 frames)\n"); return 2; }
    }

    // Median capture interval (for gap detection and the report).
    std::vector<double> dts;
    for (size_t i = 1; i < seq.size(); ++i) dts.push_back(seq[i].t - seq[i - 1].t);
    std::vector<double> sorted = dts; std::sort(sorted.begin(), sorted.end());
    const double medDt = sorted.empty() ? 0 : sorted[sorted.size() / 2];

    FrameGen fg;
    if (!fg.Init(dev, seq[0].w, seq[0].h, DXGI_FORMAT_B8G8R8A8_UNORM, quality, 0.5f, true)) {
        printf("frame generation init failed\n"); return 3;
    }
    Score sumFg, sumDup, sumFade;
    int used = 0, skipped = 0;
    double worstTile = -1; size_t worstIdx = 0; std::vector<uint8_t> worstGen;
    for (size_t i = 0; i + 2 < seq.size(); i += 2) {
        const Frame &a = seq[i], &b = seq[i + 1], &c = seq[i + 2];
        const double d1 = b.t - a.t, d2 = c.t - b.t;
        if (medDt > 0 && (d1 > 1.5 * medDt || d2 > 1.5 * medDt || d1 <= 0 || d2 <= 0)) { ++skipped; continue; }
        const double t = d1 / (d1 + d2);
        auto ta = Upload(dev, a), tc = Upload(dev, c);
        fg.ResetHistory();
        fg.OnNewRealFrame(ta.Get());
        fg.OnNewRealFrame(tc.Get());
        const std::vector<uint8_t> gen = ReadRgba(dev, fg.Generate(t), a.w, a.h);

        const auto lt = metrics::FromBytes(b.bgra.data(), int(b.w), int(b.h), int(b.w) * 4, true);
        const auto lg = metrics::FromBytes(gen.data(), int(a.w), int(a.h), int(a.w) * 4, false);
        const auto la = metrics::FromBytes(a.bgra.data(), int(a.w), int(a.h), int(a.w) * 4, true);
        const auto lc = metrics::FromBytes(c.bgra.data(), int(c.w), int(c.h), int(c.w) * 4, true);
        metrics::Luma fade = la;
        for (size_t k = 0; k < fade.v.size(); ++k) fade.v[k] = float((1 - t) * la.v[k] + t * lc.v[k]);
        const Score sf = Measure(lg, lt), sd = Measure(la, lt), sx = Measure(fade, lt);
        sumFg.psnr += sf.psnr; sumFg.ssim += sf.ssim; sumFg.worst += sf.worst;
        sumDup.psnr += sd.psnr; sumDup.ssim += sd.ssim; sumDup.worst += sd.worst;
        sumFade.psnr += sx.psnr; sumFade.ssim += sx.ssim; sumFade.worst += sx.worst;
        ++used;
        printf("  triple %3zu  t=%.3f  FlowScale PSNR %6.2f SSIM %.4f worst-tile %.4f | duplicate %6.2f %.4f %.4f | cross-fade %6.2f %.4f %.4f\n",
               i, t, sf.psnr, sf.ssim, sf.worst, sd.psnr, sd.ssim, sd.worst, sx.psnr, sx.ssim, sx.worst);
        if (sf.worst > worstTile) { worstTile = sf.worst; worstIdx = i; worstGen = gen; }
    }
    if (used == 0) { printf("no usable triples (%d skipped for dropped frames)\n", skipped); return 4; }
    auto avg = [&](const Score& s) { return Score{ s.psnr / used, s.ssim / used, s.worst / used }; };
    const Score mf = avg(sumFg), md = avg(sumDup), mx = avg(sumFade);
    printf("MEAN over %d triples (%d skipped): FlowScale PSNR %.2f SSIM %.4f worst-tile %.4f | duplicate %.2f %.4f %.4f | cross-fade %.2f %.4f %.4f\n",
           used, skipped, mf.psnr, mf.ssim, mf.worst, md.psnr, md.ssim, md.worst, mx.psnr, mx.ssim, mx.worst);

    // Worst triple as images: generated, real (truth) and an amplified difference.
    {
        const Frame& truth = seq[worstIdx + 1];
        std::vector<uint8_t> truthRgba(truth.bgra.size()), diff(truth.bgra.size());
        for (size_t k = 0; k < truth.bgra.size(); k += 4) {
            truthRgba[k] = truth.bgra[k + 2]; truthRgba[k + 1] = truth.bgra[k + 1]; truthRgba[k + 2] = truth.bgra[k]; truthRgba[k + 3] = 255;
            for (int ch = 0; ch < 3; ++ch) diff[k + ch] = uint8_t(std::min(255, 4 * std::abs(int(worstGen[k + ch]) - int(truthRgba[k + ch]))));
            diff[k + 3] = 255;
        }
        png::WriteFile(out + "-worst-generated.png", png::EncodeRgba(worstGen.data(), truth.w, truth.h));
        png::WriteFile(out + "-worst-truth.png", png::EncodeRgba(truthRgba.data(), truth.w, truth.h));
        png::WriteFile(out + "-worst-diff.png", png::EncodeRgba(diff.data(), truth.w, truth.h));
    }
    if (FILE* f = OpenW(out + ".md")) {
        fprintf(f, "# FlowScale frame-generation quality\n\n- GPU: %s%s\n- Source: %s, %zu frames, median interval %.2f ms (%.1f fps)\n"
                   "- Method: generate frame i+1 from i and i+2 (t from capture timestamps), compare with the real frame i+1\n"
                   "- Flow quality preset: %ls; triples used: %d, skipped for dropped capture frames: %d\n\n",
                WideToUtf8(dev.AdapterName()).c_str(), warp ? " (WARP)" : "", source.c_str(), seq.size(),
                medDt * 1000.0, medDt > 0 ? 1.0 / medDt : 0.0, Settings::FgQualityName(quality), used, skipped);
        fprintf(f, "| Method | PSNR (dB) ↑ | SSIM ↑ | Worst 5%% tiles MAE ↓ |\n|---|---|---|---|\n");
        fprintf(f, "| FlowScale frame generation | %.2f | %.4f | %.4f |\n", mf.psnr, mf.ssim, mf.worst);
        fprintf(f, "| Duplicate previous frame (no FG) | %.2f | %.4f | %.4f |\n", md.psnr, md.ssim, md.worst);
        fprintf(f, "| Cross-fade | %.2f | %.4f | %.4f |\n", mx.psnr, mx.ssim, mx.worst);
        fprintf(f, "\nWorst triple (by worst-tile error): frame %zu — see %s-worst-*.png\n", worstIdx + 1, out.c_str());
        fclose(f);
    }
    // Synthetic self-test: FlowScale must beat both baselines on every metric.
    if (synthetic) {
        const bool ok = mf.psnr > md.psnr && mf.psnr > mx.psnr && mf.ssim > md.ssim && mf.ssim > mx.ssim &&
                        mf.worst < md.worst && mf.worst < mx.worst;
        printf("synthetic self-test: %s\n", ok ? "PASS (beats duplicate and cross-fade on all metrics)" : "FAIL");
        return ok ? 0 : 5;
    }
    return 0;
}
