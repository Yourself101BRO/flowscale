// FlowScale — scanout feedback from DXGI frame statistics (pure logic; unit-tested).
//
// After each Present the presenter records (present id, submit time, capture
// arrival time of the real frame shown). DXGI's frame statistics later report
// which present id reached the screen and the vblank time it was scanned out
// at (SyncQPCTime). From that:
//   * submit -> scanout latency   (queue + compositor/flip)
//   * capture -> scanout latency  (everything FlowScale controls, end to end)
//   * the display's real refresh period (vblank time deltas / vblank count deltas),
//     which is more accurate than the integer Hz of the display mode.
#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace fs {

class ScanoutTracker {
public:
    // Our side, right after a successful Present.
    void OnPresent(uint32_t presentId, double submitTime, double arrivalTime) {
        Entry& e = ring_[presentId % ring_.size()];
        e.id = presentId; e.submit = submitTime; e.arrival = arrivalTime; e.valid = true;
    }

    // DXGI side: last displayed present id, the vblank count it was shown at
    // (SyncRefreshCount) and that vblank's time (SyncQPCTime, seconds).
    // Returns true when a new displayed frame produced latency samples.
    bool OnFrameStatistics(uint32_t presentCount, uint32_t syncRefreshCount, double syncTime) {
        // Refresh period from consecutive statistics (robust to skipped polls).
        if (havePrev_ && syncRefreshCount > prevRefresh_ && syncTime > prevSync_) {
            const double p = (syncTime - prevSync_) / double(syncRefreshCount - prevRefresh_);
            if (period_ <= 0.0) period_ = p;
            else if (p > 0.5 * period_ && p < 2.0 * period_) period_ += 0.05 * (p - period_);
        }
        const bool newFrame = !havePrev_ || presentCount != prevPresent_;
        havePrev_ = true;
        prevRefresh_ = syncRefreshCount; prevSync_ = syncTime; prevPresent_ = presentCount;
        if (!newFrame) return false;

        const Entry& e = ring_[presentCount % ring_.size()];
        if (!e.valid || e.id != presentCount || syncTime < e.submit) return false;
        lastSubmitToScanout_ = syncTime - e.submit;
        lastCaptureToScanout_ = e.arrival > 0.0 ? syncTime - e.arrival : -1.0;
        return true;
    }

    double RefreshHz() const { return period_ > 0.0 ? 1.0 / period_ : 0.0; }
    double LastSubmitToScanout() const { return lastSubmitToScanout_; }     // seconds
    double LastCaptureToScanout() const { return lastCaptureToScanout_; }   // seconds, <0 if unknown

private:
    struct Entry { uint32_t id = 0; double submit = 0, arrival = 0; bool valid = false; };
    std::array<Entry, 64> ring_{};
    bool     havePrev_ = false;
    uint32_t prevRefresh_ = 0, prevPresent_ = 0;
    double   prevSync_ = 0.0, period_ = 0.0;
    double   lastSubmitToScanout_ = 0.0, lastCaptureToScanout_ = -1.0;
};

} // namespace fs
