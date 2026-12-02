#include "gfx/VirtualCursor.h"
#include "util/Log.h"
#include "util/Timer.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <dwmapi.h>
#include <magnification.h>

#pragma comment(lib, "Magnification.lib")
#pragma comment(lib, "dwmapi.lib")

namespace fs {

// Global "something to undo" flags for the crash path (no allocation, no locks).
static std::atomic<bool> g_cursorHidden{ false }, g_cursorClipped{ false }, g_magInit{ false };

void VirtualCursor::EmergencyRestore() {
    if (g_cursorClipped.exchange(false)) ClipCursor(nullptr);
    if (g_cursorHidden.exchange(false)) MagShowSystemCursor(TRUE);
    if (g_magInit.exchange(false)) MagUninitialize();
}

bool VirtualCursor::RefreshSourceRect(uint32_t captureW, uint32_t captureH) {
    // WGC window capture covers the DWM extended frame bounds; its size is the
    // capture size. Use the capture size so the mapping matches the pixels.
    RECT fb{};
    if (FAILED(DwmGetWindowAttribute(target_, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof(fb)))) return false;
    if (!captureW || !captureH) return false;
    map_ = CursorMap({ int(fb.left), int(fb.top), int(captureW), int(captureH) }, overlay_);
    return map_.Valid();
}

bool VirtualCursor::Start(HWND target, const ScreenRect& overlay, uint32_t captureW, uint32_t captureH) {
    Stop();
    target_ = target;
    overlay_ = overlay;
    if (!IsWindow(target) || !RefreshSourceRect(captureW, captureH)) {
        LOGW("virtual cursor: no geometry for the target window");
        return false;
    }
    if (!MagInitialize()) { LOGW("virtual cursor: Magnification API unavailable"); return false; }
    g_magInit = true;

    // Place the real cursor on the game pixel under the user's current cursor,
    // so the drawn cursor appears exactly where the user's cursor was.
    POINT p{};
    GetCursorPos(&p);
    if (overlay_.Contains(int(p.x), int(p.y))) {
        int sx = 0, sy = 0;
        map_.OverlayToSource(int(p.x), int(p.y), &sx, &sy);
        SetCursorPos(sx, sy);
    }
    const ScreenRect& s = map_.Source();
    const RECT clip{ s.x, s.y, s.x + s.w, s.y + s.h };
    if (ClipCursor(&clip)) g_cursorClipped = true;
    if (MagShowSystemCursor(FALSE)) g_cursorHidden = true;
    active_ = true;
    lastClip_ = Timer::Now();
    LOGI("virtual cursor on: source %dx%d at (%d,%d) -> output %dx%d", s.w, s.h, s.x, s.y, overlay.w, overlay.h);
    return true;
}

void VirtualCursor::Stop() {
    if (!active_) { EmergencyRestore(); return; }
    // Put the real cursor where the user saw the drawn one.
    POINT p{};
    GetCursorPos(&p);
    int ox = 0, oy = 0;
    map_.SourceToOverlay(int(p.x), int(p.y), &ox, &oy);
    EmergencyRestore();
    SetCursorPos(ox, oy);
    active_ = false;
    target_ = nullptr;
    sprite_ = CursorSprite{};
    LOGI("virtual cursor off");
}

// Rasterizes the cursor twice (on black and on white) and derives straight
// alpha from the difference; this also works for legacy masked cursors.
bool VirtualCursor::CaptureShape(HCURSOR c) {
    ICONINFO ii{};
    if (!GetIconInfo(c, &ii)) return false;
    BITMAP bm{};
    const bool haveColor = ii.hbmColor != nullptr;
    GetObjectW(haveColor ? ii.hbmColor : ii.hbmMask, sizeof(bm), &bm);
    const int w = bm.bmWidth, h = haveColor ? bm.bmHeight : bm.bmHeight / 2;   // mono: AND+XOR stacked
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return false;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;       // top-down
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    std::vector<uint8_t> onBlack, onWhite;
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) { ok = false; break; }
        HGDIOBJ old = SelectObject(dc, dib);
        std::memset(bits, pass == 0 ? 0x00 : 0xFF, size_t(w) * h * 4);
        DrawIconEx(dc, 0, 0, c, w, h, 0, nullptr, DI_NORMAL);
        GdiFlush();
        (pass == 0 ? onBlack : onWhite).assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + size_t(w) * h * 4);
        SelectObject(dc, old);
        DeleteObject(dib);
    }
    DeleteDC(dc);
    if (!ok) return false;

    sprite_.w = uint32_t(w); sprite_.h = uint32_t(h);
    sprite_.hotX = int(ii.xHotspot); sprite_.hotY = int(ii.yHotspot);
    sprite_.id = reinterpret_cast<uintptr_t>(c);
    sprite_.bgra.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        int diff = 0;
        for (int k = 0; k < 3; ++k) diff = std::max(diff, int(onWhite[i * 4 + k]) - int(onBlack[i * 4 + k]));
        const int a = std::clamp(255 - diff, 0, 255);
        // On black the composite equals colour * alpha: already premultiplied.
        for (int k = 0; k < 3; ++k) sprite_.bgra[i * 4 + k] = uint8_t(std::min<int>(onBlack[i * 4 + k], a));
        sprite_.bgra[i * 4 + 3] = uint8_t(a);
    }
    return true;
}

// True when the game (or a window it owns, e.g. a dialog) is in the foreground.
static bool TargetIsForeground(HWND target) {
    HWND fg = GetForegroundWindow();
    if (!fg || !target) return false;
    return fg == target || GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(target, GA_ROOTOWNER);
}

CursorDraw VirtualCursor::Update(int monitorOriginX, int monitorOriginY, uint32_t captureW, uint32_t captureH) {
    CursorDraw d;
    if (!active_) return d;
    const double now = Timer::Now();
    if (now - lastClip_ > 0.1) {
        lastClip_ = now;
        // Only take over the cursor while the game is in the foreground: after
        // Alt+Tab the user must get a normal, free cursor immediately.
        const bool fg = IsWindow(target_) && TargetIsForeground(target_);
        if (!fg) {
            if (g_cursorClipped.exchange(false)) ClipCursor(nullptr);
            if (g_cursorHidden.exchange(false)) MagShowSystemCursor(TRUE);
            suspended_ = true;
        } else if (RefreshSourceRect(captureW, captureH)) {   // also follows window moves/resizes
            const ScreenRect& s = map_.Source();
            const RECT clip{ s.x, s.y, s.x + s.w, s.y + s.h };
            if (ClipCursor(&clip)) g_cursorClipped = true;
            if (!g_cursorHidden && MagShowSystemCursor(FALSE)) g_cursorHidden = true;
            suspended_ = false;
        }
    }
    if (suspended_) return d;                     // the real cursor is in use elsewhere
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return d;   // game hid it
    if (sprite_.id != reinterpret_cast<uintptr_t>(ci.hCursor) && !CaptureShape(ci.hCursor)) return d;
    int ox = 0, oy = 0;
    map_.SourceToOverlay(int(ci.ptScreenPos.x), int(ci.ptScreenPos.y), &ox, &oy);
    // Cursor sprites scale with the image (a 2x image gets a 2x cursor), capped
    // so huge scale factors do not produce a giant cursor.
    d.scale = float(std::min(3.0, std::max(1.0, map_.ScaleY())));
    d.x = float(ox - monitorOriginX) - float(sprite_.hotX) * d.scale;
    d.y = float(oy - monitorOriginY) - float(sprite_.hotY) * d.scale;
    d.sprite = &sprite_;
    d.visible = true;
    return d;
}

} // namespace fs
