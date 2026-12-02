// FlowScale — virtual cursor for windowed games (experimental, opt-in).
//
// While active:
//   * only while the game (or a window it owns) is in the foreground — after
//     Alt+Tab the cursor is released and shown again immediately,
//   * the system cursor is hidden (Magnification API MagShowSystemCursor),
//   * the REAL cursor is confined to the game's captured area (ClipCursor),
//     so clicks and hovers land on the game pixel the user is pointing at,
//   * FlowScale draws the current cursor shape on its output, scaled, at the
//     matching position of the enlarged image (fs::CursorMap).
// Everything is restored on Stop(), and by EmergencyRestore() from the
// process's unhandled-exception filter, so a crash never leaves the user
// without a cursor.
#pragma once
#include <cstdint>
#include <mutex>
#include <vector>
#include "core/CursorMap.h"
#include "util/Common.h"

namespace fs {

struct CursorSprite {
    uint32_t w = 0, h = 0;
    int      hotX = 0, hotY = 0;
    std::vector<uint8_t> bgra;      // premultiplied BGRA, top-down
    uintptr_t id = 0;               // HCURSOR the pixels came from (cache key)
};

struct CursorDraw {                  // what the presenter draws this frame
    bool  visible = false;
    float x = 0, y = 0;             // top-left on the output monitor, in its client px
    float scale = 1.0f;
    const CursorSprite* sprite = nullptr;
};

class VirtualCursor {
public:
    // UI thread. `target`: the captured window; `overlay`: the output rect in
    // screen coordinates; `captureW/H`: captured image size (WGC == the
    // window's extended frame bounds). Returns false (and changes nothing)
    // when the system refuses (e.g. Magnification API unavailable).
    bool Start(HWND target, const ScreenRect& overlay, uint32_t captureW, uint32_t captureH);
    void Stop();                                    // UI thread; idempotent
    bool Active() const { return active_; }

    // Present thread, once per presented frame: refreshes the mapping (window
    // moved / resized), keeps the cursor confined, captures the cursor shape
    // when it changes. `monitorOrigin`: screen position of the output
    // monitor's top-left (draw positions are relative to it).
    CursorDraw Update(int monitorOriginX, int monitorOriginY, uint32_t captureW, uint32_t captureH);

    // Unhandled-exception filter path: undo global state, nothing else.
    static void EmergencyRestore();

private:
    bool RefreshSourceRect(uint32_t captureW, uint32_t captureH);
    bool CaptureShape(HCURSOR c);

    HWND       target_ = nullptr;
    ScreenRect overlay_{};
    CursorMap  map_{};
    CursorSprite sprite_{};
    bool       active_ = false;
    bool       suspended_ = false;                 // game not in the foreground: cursor released
    double     lastClip_ = 0.0;
};

} // namespace fs
