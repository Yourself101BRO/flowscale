// FlowScale — session recording (pure formatting + summary; unit-tested).
//
// While recording, the UI thread appends one row per second from the
// published HUD statistics. On stop, Summary() condenses the session into the
// numbers a benchmark report needs (means, and the 1 % / 0.1 % lows of the
// real frame rate as commonly reported by capture tools).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace fs {

struct SessionSample {
    double t = 0;                   // seconds since recording started
    double realFps = 0, outFps = 0, genFps = 0;
    double latencyP50 = 0, latencyP95 = 0, scanoutP50 = 0;   // ms (scanout 0 = n/a)
    double displayHz = 0, frameMs = 0, jitterMs = 0;
    double gpuMs = 0, gpuFlowMs = 0;
    double gpuUtil = -1, gpuUtilOurs = -1;                    // % (-1 = n/a)
    std::string fg, algo;           // labels (UTF-8)
};

namespace session_detail {
inline std::string Csv(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) { if (c == '"') o += '"'; o += c; }
    return o + "\"";
}
inline std::string Num(double v, int decimals) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.*f", decimals, v);
    return b;
}
} // namespace session_detail

inline std::string SessionCsvHeader() {
    return "t_s,real_fps,output_fps,generated_fps,latency_p50_ms,latency_p95_ms,capture_to_scanout_p50_ms,"
           "display_hz,frame_ms,frame_jitter_ms,gpu_ms_per_frame,gpu_flow_ms,gpu_util_pct,flowscale_gpu_pct,"
           "frame_generation,upscaler";
}

inline std::string SessionCsvRow(const SessionSample& s) {
    using namespace session_detail;
    return Num(s.t, 1) + "," + Num(s.realFps, 1) + "," + Num(s.outFps, 1) + "," + Num(s.genFps, 1) + "," +
           Num(s.latencyP50, 2) + "," + Num(s.latencyP95, 2) + "," + (s.scanoutP50 > 0 ? Num(s.scanoutP50, 2) : "") + "," +
           (s.displayHz > 0 ? Num(s.displayHz, 2) : "") + "," + Num(s.frameMs, 3) + "," + Num(s.jitterMs, 3) + "," +
           Num(s.gpuMs, 3) + "," + Num(s.gpuFlowMs, 3) + "," +
           (s.gpuUtil >= 0 ? Num(s.gpuUtil, 0) : "") + "," + (s.gpuUtilOurs >= 0 ? Num(s.gpuUtilOurs, 0) : "") + "," +
           Csv(s.fg) + "," + Csv(s.algo);
}

struct SessionSummary {
    int    samples = 0;
    double seconds = 0;
    double realFpsMean = 0, realFpsLow1 = 0;    // low1: mean of the worst 1 % of 1-second samples (>= 1 sample)
    double outFpsMean = 0, genFpsMean = 0;
    double latencyP50Mean = 0, scanoutP50Mean = 0, jitterMsMean = 0, gpuMsMean = 0, gpuUtilMean = -1;
};

inline SessionSummary Summarize(const std::vector<SessionSample>& v) {
    SessionSummary r;
    std::vector<double> real;
    double scanSum = 0, utilSum = 0; int scanN = 0, utilN = 0;
    for (const auto& s : v) {
        if (s.outFps <= 0) continue;                  // paused / not presenting
        ++r.samples;
        real.push_back(s.realFps);
        r.realFpsMean += s.realFps; r.outFpsMean += s.outFps; r.genFpsMean += s.genFps;
        r.latencyP50Mean += s.latencyP50; r.jitterMsMean += s.jitterMs; r.gpuMsMean += s.gpuMs;
        if (s.scanoutP50 > 0) { scanSum += s.scanoutP50; ++scanN; }
        if (s.gpuUtil >= 0) { utilSum += s.gpuUtil; ++utilN; }
    }
    if (!v.empty()) r.seconds = v.back().t - v.front().t;
    if (r.samples == 0) return r;
    const double n = r.samples;
    r.realFpsMean /= n; r.outFpsMean /= n; r.genFpsMean /= n;
    r.latencyP50Mean /= n; r.jitterMsMean /= n; r.gpuMsMean /= n;
    r.scanoutP50Mean = scanN ? scanSum / scanN : 0;
    r.gpuUtilMean = utilN ? utilSum / utilN : -1;
    std::sort(real.begin(), real.end());
    const size_t k = std::max<size_t>(1, real.size() / 100);
    double low = 0; for (size_t i = 0; i < k; ++i) low += real[i];
    r.realFpsLow1 = low / double(k);
    return r;
}

} // namespace fs
