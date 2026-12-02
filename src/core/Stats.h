// FlowScale — live statistics + HUD presentation state.
//
// Threading: every On*() call happens on the present thread, which owns the
// sample rings without locking. Once per publish interval the present thread
// condenses them into a HudState under a mutex; the UI thread and the HUD only
// ever read that published copy (Snapshot()). No ring is touched by two threads.
#pragma once
#include <cmath>
#include <cstdint>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace fs {

// Fixed-capacity ring of samples, with percentile queries.
class MetricRing {
public:
    explicit MetricRing(size_t capacity = 240) : buf_(capacity) {}

    void Push(double v) {
        buf_[head_] = v;
        head_ = (head_ + 1) % buf_.size();
        if (count_ < buf_.size()) ++count_;
    }
    void Clear() { head_ = 0; count_ = 0; }
    size_t Count() const { return count_; }

    double Percentile(double p) const;   // p in 0..1
    // Samples >= `from` (single pass); also reports their min and max.
    size_t CountAtLeast(double from, double* minOut, double* maxOut) const;
    double Mean() const;
    double StdDev() const;

private:
    std::vector<double> buf_;
    size_t head_ = 0, count_ = 0;
};

// Published snapshot (UI status line + HUD).
struct HudState {
    float srcFps = 0;         // real frames captured per second (what the game renders)
    float outFps = 0;         // frames presented per second (real + generated)
    float genFps = 0;         // generated frames presented per second
    float latencyP50 = 0;     // capture arrival -> present submit, ms
    float latencyP95 = 0;
    float frameTimeMs = 0;    // mean present-to-present interval, ms
    float pacingJitterMs = 0; // std-dev of present-to-present interval, ms
    float gpuMs = 0;          // GPU time per presented frame (scale + FG + HUD), ms
    float gpuFlowMs = 0;      // GPU time of the per-real-frame optical-flow pass, ms
    float scanoutP50 = 0;     // capture -> scanout (vblank) latency, ms; 0 = not reported by the OS
    float displayHz = 0;      // measured refresh rate (vblank timing); 0 = not reported
    float gpuUtil = -1;       // adapter utilisation %, all processes (Windows GPU counters); <0 = n/a
    float gpuUtilOurs = -1;   // FlowScale's share of it
    bool  neuralActive = false;
    std::wstring fgLabel = L"Off";
    std::wstring algoLabel;
    std::wstring status = L"Stopped";
};

class Stats {
public:
    // ---- present thread --------------------------------------------------
    void OnSourceFrame(double arrival) { srcArrivals_.Push(arrival); }
    void OnPresent(double submit, bool generated) {
        if (lastPresent_ > 0.0) presentGaps_.Push(submit - lastPresent_);
        lastPresent_ = submit;
        ++presentsInWindow_;
        if (generated) ++gensInWindow_;
    }
    void OnFrameLatency(double seconds) { latency_.Push(seconds); }
    void OnGpuTime(double ms)     { gpu_.Push(ms); }
    void OnGpuFlowTime(double ms) { gpuFlow_.Push(ms); }
    void OnScanout(double captureToScanout, double displayHz) {
        if (captureToScanout > 0.0) scanout_.Push(captureToScanout);
        displayHz_ = displayHz;
    }

    // Condenses the window into the published HudState when `now` passed the
    // publish interval. Returns true when it published.
    bool MaybePublish(double now, const std::wstring& fgLabel, const std::wstring& algoLabel);

    void Reset();   // present thread stopped: safe to call from the UI thread

    // ---- any thread ------------------------------------------------------
    HudState Snapshot() const {
        HudState h;
        { std::lock_guard<std::mutex> g(pubMtx_); h = published_; }
        h.gpuUtil = gpuUtil_.load(std::memory_order_relaxed);
        h.gpuUtilOurs = gpuUtilOurs_.load(std::memory_order_relaxed);
        return h;
    }
    // UI thread (GPU counters are sampled there, ~1 Hz).
    void SetGpuUtilization(float total, float ours) {
        gpuUtil_.store(total, std::memory_order_relaxed);
        gpuUtilOurs_.store(ours, std::memory_order_relaxed);
    }

private:
    MetricRing srcArrivals_{ 512 }, presentGaps_{ 512 }, latency_{ 512 }, gpu_{ 256 }, gpuFlow_{ 128 }, scanout_{ 512 };
    double     displayHz_ = 0.0;
    double   lastPresent_ = 0.0;
    double   windowStart_ = 0.0;
    uint32_t presentsInWindow_ = 0, gensInWindow_ = 0;

    std::atomic<float> gpuUtil_{ -1.f }, gpuUtilOurs_{ -1.f };
    mutable std::mutex pubMtx_;
    HudState published_;
};

} // namespace fs
