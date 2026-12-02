// FlowScale — capture backend selection.
#include "capture/DDACapture.h"
#include "capture/WGCCapture.h"
#include "util/Log.h"

namespace fs {

std::unique_ptr<ICapture> CreateCapture(Device& dev, HWND hwnd, bool hdr) {
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    const bool isDesktop = hwnd == GetDesktopWindow() || hwnd == GetShellWindow() ||
                           _wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0;

    if (!isDesktop) {
        if (!WgcAvailable()) { LOGE("Windows.Graphics.Capture unavailable (needs Win10 1903+)"); return nullptr; }
        auto c = std::make_unique<WGCCapture>(false, hdr);
        if (c->Start(dev, hwnd)) return c;
        return nullptr;
    }

    // Desktop / whole monitor: Desktop Duplication first (lowest overhead),
    // then WGC monitor capture (works across GPUs).
    {
        auto c = std::make_unique<DDACapture>(hdr);
        if (c->Start(dev, hwnd)) return c;
    }
    if (WgcAvailable()) {
        auto c = std::make_unique<WGCCapture>(true, hdr);
        if (c->Start(dev, hwnd)) return c;
    }
    LOGE("No capture backend could start for this target");
    return nullptr;
}

} // namespace fs
