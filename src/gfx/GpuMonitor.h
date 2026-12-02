// FlowScale — GPU utilisation sampler (PDH "GPU Engine" counters).
// Sample() is called about once per second (UI thread); the first call only
// primes the counters (rates need two samples).
#pragma once
#include "core/GpuEngineStats.h"
#include "util/Common.h"

namespace fs {

class GpuMonitor {
public:
    ~GpuMonitor() { Close(); }
    bool Open();                         // false if PDH / the counter set is unavailable
    void Close();
    // Utilisation of the adapter `luid`; valid == false until two samples exist.
    GpuUtilization Sample(const LUID& luid);

private:
    void* query_ = nullptr;              // PDH_HQUERY
    void* counter_ = nullptr;            // PDH_HCOUNTER
    bool  primed_ = false;
};

} // namespace fs
