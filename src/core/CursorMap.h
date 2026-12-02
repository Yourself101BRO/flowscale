// FlowScale — cursor coordinate mapping for windowed games (pure math; unit-tested).
//
// FlowScale shows the captured game image enlarged on the output monitor, but
// the real game window stays where it is, at its real size. With the
// virtual-cursor option, the REAL cursor is confined to the game's captured
// area (so clicks land on the right game pixel) and FlowScale draws the cursor
// at the matching position of the enlarged image:
//
//   source (screen px, inside the captured area)  <->  overlay (screen px, inside the output rect)
//
// Both rectangles are in virtual-desktop screen coordinates.
#pragma once
#include <algorithm>
#include <cmath>

namespace fs {

struct ScreenRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool Contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

class CursorMap {
public:
    CursorMap() = default;
    CursorMap(const ScreenRect& source, const ScreenRect& overlay) : src_(source), out_(overlay) {}

    bool Valid() const { return src_.w > 0 && src_.h > 0 && out_.w > 0 && out_.h > 0; }

    // Real cursor position (inside the game) -> where to draw it on the overlay.
    // Pixel centres map to pixel centres; positions are clamped into the rect.
    void SourceToOverlay(int sx, int sy, int* ox, int* oy) const {
        const double fx = (std::clamp(sx - src_.x, 0, src_.w - 1) + 0.5) * double(out_.w) / src_.w;
        const double fy = (std::clamp(sy - src_.y, 0, src_.h - 1) + 0.5) * double(out_.h) / src_.h;
        *ox = out_.x + std::clamp(int(std::floor(fx)), 0, out_.w - 1);
        *oy = out_.y + std::clamp(int(std::floor(fy)), 0, out_.h - 1);
    }

    // Overlay position -> the game pixel underneath it (used to place the real
    // cursor when the mapping starts, so the drawn cursor appears where the
    // user's cursor was).
    void OverlayToSource(int ox, int oy, int* sx, int* sy) const {
        const double fx = (std::clamp(ox - out_.x, 0, out_.w - 1) + 0.5) * double(src_.w) / out_.w;
        const double fy = (std::clamp(oy - out_.y, 0, out_.h - 1) + 0.5) * double(src_.h) / out_.h;
        *sx = src_.x + std::clamp(int(std::floor(fx)), 0, src_.w - 1);
        *sy = src_.y + std::clamp(int(std::floor(fy)), 0, src_.h - 1);
    }

    // Cursor sprites are scaled by the same factor as the image.
    double ScaleX() const { return double(out_.w) / std::max(1, src_.w); }
    double ScaleY() const { return double(out_.h) / std::max(1, src_.h); }

    const ScreenRect& Source() const { return src_; }
    const ScreenRect& Overlay() const { return out_; }

private:
    ScreenRect src_, out_;
};

} // namespace fs
