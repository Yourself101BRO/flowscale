#include "core/Stats.h"
#include <algorithm>
#include <numeric>

namespace fs {

double MetricRing::Percentile(double p) const {
    if (count_ == 0) return 0.0;
    std::vector<double> sorted;
    sorted.reserve(count_);
    const size_t start = (head_ + buf_.size() - count_) % buf_.size();
    for (size_t i = 0; i < count_; ++i) sorted.push_back(buf_[(start + i) % buf_.size()]);
    std::sort(sorted.begin(), sorted.end());
    const size_t idx = std::min(sorted.size() - 1,
                                static_cast<size_t>(std::clamp(p, 0.0, 1.0) * double(sorted.size() - 1) + 0.5));
    return sorted[idx];
}

double MetricRing::Mean() const {
    if (count_ == 0) return 0.0;
    double sum = 0;
    const size_t start = (head_ + buf_.size() - count_) % buf_.size();
    for (size_t i = 0; i < count_; ++i) sum += buf_[(start + i) % buf_.size()];
    return sum / static_cast<double>(count_);
}

double MetricRing::StdDev() const {
    if (count_ < 2) return 0.0;
    const double m = Mean();
    double acc = 0;
    const size_t start = (head_ + buf_.size() - count_) % buf_.size();
    for (size_t i = 0; i < count_; ++i) {
        const double d = buf_[(start + i) % buf_.size()] - m;
        acc += d * d;
    }
    return std::sqrt(acc / static_cast<double>(count_ - 1));
}

size_t MetricRing::CountAtLeast(double from, double* minOut, double* maxOut) const {
    size_t n = 0;
    double mn = 0.0, mx = 0.0;
    const size_t start = (head_ + buf_.size() - count_) % buf_.size();
    for (size_t i = 0; i < count_; ++i) {
        const double v = buf_[(start + i) % buf_.size()];
        if (v < from) continue;
        if (n == 0 || v < mn) mn = v;
        if (n == 0 || v > mx) mx = v;
        ++n;
    }
    if (minOut) *minOut = mn;
    if (maxOut) *maxOut = mx;
    return n;
}

bool Stats::MaybePublish(double now, const std::wstring& fgLabel, const std::wstring& algoLabel) {
    constexpr double kInterval = 0.5;
    if (windowStart_ <= 0.0) { windowStart_ = now; return false; }
    const double span = now - windowStart_;
    if (span < kInterval) return false;

    HudState h;
    // Real FPS from arrival timestamps inside the last second.
    {
        double first = 0.0, last = 0.0;
        const size_t n = srcArrivals_.CountAtLeast(now - 1.0, &first, &last);
        h.srcFps = (n >= 2 && last > first) ? float(double(n - 1) / (last - first)) : 0.f;
        if (n == 0 || now - last > 0.5) h.srcFps = 0.f;               // source stalled
    }
    h.outFps        = float(double(presentsInWindow_) / span);
    h.genFps        = float(double(gensInWindow_) / span);
    h.latencyP50    = float(latency_.Percentile(0.50) * 1000.0);
    h.latencyP95    = float(latency_.Percentile(0.95) * 1000.0);
    h.frameTimeMs   = float(presentGaps_.Mean() * 1000.0);
    h.pacingJitterMs= float(presentGaps_.StdDev() * 1000.0);
    h.gpuMs         = float(gpu_.Mean());
    h.gpuFlowMs     = float(gpuFlow_.Mean());
    h.scanoutP50    = float(scanout_.Percentile(0.50) * 1000.0);
    h.displayHz     = float(displayHz_);
    h.fgLabel       = fgLabel;
    h.algoLabel     = algoLabel;
    h.status        = L"Running";

    presentsInWindow_ = gensInWindow_ = 0;
    windowStart_ = now;
    // Keep latency/pacing windows short so the HUD reacts to setting changes.
    latency_.Clear(); presentGaps_.Clear(); gpu_.Clear(); gpuFlow_.Clear(); scanout_.Clear();

    std::lock_guard<std::mutex> g(pubMtx_);
    published_ = std::move(h);
    return true;
}

void Stats::Reset() {
    srcArrivals_.Clear(); presentGaps_.Clear(); latency_.Clear(); gpu_.Clear(); gpuFlow_.Clear(); scanout_.Clear();
    displayHz_ = 0.0;
    lastPresent_ = 0.0; windowStart_ = 0.0;
    presentsInWindow_ = gensInWindow_ = 0;
    std::lock_guard<std::mutex> g(pubMtx_);
    published_ = HudState{};
    gpuUtil_ = -1.f; gpuUtilOurs_ = -1.f;
}

} // namespace fs
