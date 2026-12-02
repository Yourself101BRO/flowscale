// FlowScale — image-quality metrics for frame-generation evaluation
// (pure; unit-tested on every OS).
//
// All metrics work on luma in [0, 1] (Rec.709 weights).
//   PSNR      : 10 log10(1 / MSE)                      (higher is better; inf if identical)
//   SSIM      : mean structural similarity over 8x8 windows, stride 4
//               (Wang et al. 2004 constants for a [0,1] signal)
//   WorstTile : mean absolute error of the worst 5 % of 16x16 tiles — ghosting and
//               tearing artefacts are local and vanish in whole-image averages.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace fs::metrics {

struct Luma { int w = 0, h = 0; std::vector<float> v; };

// From BGRA8 or RGBA8 bytes (top-down). `bgra` selects channel order.
inline Luma FromBytes(const uint8_t* px, int w, int h, int rowPitch, bool bgra) {
    Luma l; l.w = w; l.h = h; l.v.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t* r = px + size_t(y) * rowPitch;
        for (int x = 0; x < w; ++x) {
            const float R = r[x * 4 + (bgra ? 2 : 0)] / 255.f, G = r[x * 4 + 1] / 255.f, B = r[x * 4 + (bgra ? 0 : 2)] / 255.f;
            l.v[size_t(y) * w + x] = 0.2126f * R + 0.7152f * G + 0.0722f * B;
        }
    }
    return l;
}

inline double Psnr(const Luma& a, const Luma& b) {
    double mse = 0;
    for (size_t i = 0; i < a.v.size(); ++i) { const double d = double(a.v[i]) - b.v[i]; mse += d * d; }
    mse /= double(std::max<size_t>(1, a.v.size()));
    return mse <= 1e-12 ? std::numeric_limits<double>::infinity() : 10.0 * std::log10(1.0 / mse);
}

inline double Ssim(const Luma& a, const Luma& b) {
    constexpr int W = 8, S = 4;
    constexpr double C1 = (0.01 * 0.01), C2 = (0.03 * 0.03);
    double sum = 0; int n = 0;
    for (int y = 0; y + W <= a.h; y += S)
        for (int x = 0; x + W <= a.w; x += S) {
            double ma = 0, mb = 0;
            for (int j = 0; j < W; ++j) for (int i = 0; i < W; ++i) {
                ma += a.v[size_t(y + j) * a.w + x + i]; mb += b.v[size_t(y + j) * b.w + x + i];
            }
            ma /= W * W; mb /= W * W;
            double va = 0, vb = 0, cov = 0;
            for (int j = 0; j < W; ++j) for (int i = 0; i < W; ++i) {
                const double da = a.v[size_t(y + j) * a.w + x + i] - ma, db = b.v[size_t(y + j) * b.w + x + i] - mb;
                va += da * da; vb += db * db; cov += da * db;
            }
            va /= W * W - 1; vb /= W * W - 1; cov /= W * W - 1;
            sum += ((2 * ma * mb + C1) * (2 * cov + C2)) / ((ma * ma + mb * mb + C1) * (va + vb + C2));
            ++n;
        }
    return n ? sum / n : 1.0;
}

inline double WorstTileMae(const Luma& a, const Luma& b, double fraction = 0.05) {
    constexpr int T = 16;
    std::vector<double> tiles;
    for (int y = 0; y + T <= a.h; y += T)
        for (int x = 0; x + T <= a.w; x += T) {
            double e = 0;
            for (int j = 0; j < T; ++j) for (int i = 0; i < T; ++i)
                e += std::fabs(double(a.v[size_t(y + j) * a.w + x + i]) - b.v[size_t(y + j) * b.w + x + i]);
            tiles.push_back(e / (T * T));
        }
    if (tiles.empty()) return 0;
    std::sort(tiles.begin(), tiles.end(), std::greater<double>());
    const size_t k = std::max<size_t>(1, size_t(double(tiles.size()) * fraction));
    double s = 0; for (size_t i = 0; i < k; ++i) s += tiles[i];
    return s / double(k);
}

} // namespace fs::metrics
