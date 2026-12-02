// FlowScale — GPU utilisation from Windows "GPU Engine" performance counters
// (pure parsing/aggregation; unit-tested on every OS).
//
// Counter instances look like
//   pid_1234_luid_0x00000000_0x0000C3F2_phys_0_eng_3_engtype_3D
// with value = that process's utilisation of that engine, in percent.
// Like Task Manager, an adapter's utilisation is the busiest engine, where an
// engine's utilisation is the sum over processes.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace fs {

struct GpuEngineInstance {
    uint32_t pid = 0;
    uint32_t luidLow = 0;
    int32_t  luidHigh = 0;
    uint32_t phys = 0, eng = 0;
    std::wstring engType;          // "3D", "Compute_0", "VideoDecode", "Copy", ...
};

inline bool ParseGpuEngineInstance(const std::wstring& s, GpuEngineInstance* out) {
    GpuEngineInstance r;
    unsigned long pid = 0, lh = 0, ll = 0, phys = 0, eng = 0;
    wchar_t type[64] = {};
#if defined(_MSC_VER)
    const int n = swscanf_s(s.c_str(), L"pid_%lu_luid_0x%lx_0x%lx_phys_%lu_eng_%lu_engtype_%63ls",
                            &pid, &lh, &ll, &phys, &eng, type, unsigned(64));
#else
    const int n = std::swscanf(s.c_str(), L"pid_%lu_luid_0x%lx_0x%lx_phys_%lu_eng_%lu_engtype_%63ls",
                               &pid, &lh, &ll, &phys, &eng, type);
#endif
    if (n != 6) return false;
    r.pid = uint32_t(pid); r.luidHigh = int32_t(lh); r.luidLow = uint32_t(ll);
    r.phys = uint32_t(phys); r.eng = uint32_t(eng); r.engType = type;
    *out = r;
    return true;
}

struct GpuUtilization {
    double total = 0.0;   // busiest engine of the adapter, all processes (%)
    double ours = 0.0;    // our process's share of that same engine (%)
    bool   valid = false;
};

// samples: (instance name, utilisation %). Only instances on adapter
// (luidLow, luidHigh) are considered.
inline GpuUtilization AggregateGpuUtilization(const std::vector<std::pair<std::wstring, double>>& samples,
                                              uint32_t ourPid, uint32_t luidLow, int32_t luidHigh) {
    struct Engine { double all = 0.0, ours = 0.0; };
    std::map<std::pair<uint32_t, uint32_t>, Engine> engines;        // (phys, eng)
    bool any = false;
    for (const auto& s : samples) {
        GpuEngineInstance g;
        if (!ParseGpuEngineInstance(s.first, &g)) continue;
        if (g.luidLow != luidLow || g.luidHigh != luidHigh) continue;
        any = true;
        Engine& e = engines[{ g.phys, g.eng }];
        e.all += std::max(0.0, s.second);
        if (g.pid == ourPid) e.ours += std::max(0.0, s.second);
    }
    GpuUtilization u;
    u.valid = any;
    for (const auto& kv : engines)
        if (kv.second.all > u.total) { u.total = kv.second.all; u.ours = kv.second.ours; }
    u.total = std::min(u.total, 100.0);
    u.ours = std::min(u.ours, u.total);
    return u;
}

} // namespace fs
