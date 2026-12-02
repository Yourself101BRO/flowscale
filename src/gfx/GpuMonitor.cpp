#include "gfx/GpuMonitor.h"
#include "util/Log.h"
#include <pdh.h>
#include <pdhmsg.h>   // PDH_MORE_DATA
#include <vector>

#pragma comment(lib, "pdh.lib")

namespace fs {

bool GpuMonitor::Open() {
    Close();
    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) return false;
    PDH_HCOUNTER c = nullptr;
    // English name so it works on every Windows display language.
    if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c) != ERROR_SUCCESS) {
        PdhCloseQuery(q);
        LOGW("GPU Engine performance counters unavailable");
        return false;
    }
    query_ = q; counter_ = c; primed_ = false;
    return true;
}

void GpuMonitor::Close() {
    if (query_) PdhCloseQuery(static_cast<PDH_HQUERY>(query_));
    query_ = counter_ = nullptr;
    primed_ = false;
}

GpuUtilization GpuMonitor::Sample(const LUID& luid) {
    GpuUtilization u;
    if (!query_) return u;
    if (PdhCollectQueryData(static_cast<PDH_HQUERY>(query_)) != ERROR_SUCCESS) return u;
    if (!primed_) { primed_ = true; return u; }

    DWORD bytes = 0, count = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(static_cast<PDH_HCOUNTER>(counter_), PDH_FMT_DOUBLE,
                                                 &bytes, &count, nullptr);
    if (st != PDH_MORE_DATA || bytes == 0) return u;
    std::vector<unsigned char> buf(bytes);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    st = PdhGetFormattedCounterArrayW(static_cast<PDH_HCOUNTER>(counter_), PDH_FMT_DOUBLE, &bytes, &count, items);
    if (st != ERROR_SUCCESS) return u;

    std::vector<std::pair<std::wstring, double>> samples;
    samples.reserve(count);
    for (DWORD i = 0; i < count; ++i)
        if (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].szName)
            samples.emplace_back(items[i].szName, items[i].FmtValue.doubleValue);
    return AggregateGpuUtilization(samples, GetCurrentProcessId(), uint32_t(luid.LowPart), int32_t(luid.HighPart));
}

} // namespace fs
