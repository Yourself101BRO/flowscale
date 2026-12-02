// Lossful Shrinking — immediate-mode UI: drawing primitives, widgets, the
// card grid, pages and dialogs (see MainWindow.h for the model).
//
// Layout metrics (logical 96-dpi px), shared by every page:
//   sidebar 248 · header 56 · page padding 28 · card radius 8 · card padding 16
//   card gap 12 · control height 32 · dropdown rows 44 · toggle/slider rows 36
//   text: caption 12 · body 14 · body-strong 14 semibold · card title 18 · page title 26
#include "app/MainWindow.h"
#include "ui/Id.h"
#include "util/Brand.h"
#include "util/Common.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>

namespace fs {

using ui::Id;
using ui::Sub;

namespace {
constexpr float kPad = 28, kCardPad = 16, kGap = 12, kCtrlH = 32, kRadius = 8, kCtrlRadius = 4;
constexpr float kRowDrop = 44, kRowToggle = 36, kCardTitleH = 48, kMaxGridW = 940;

// Glyphs shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets (Windows 10).
constexpr wchar_t gAdd = 0xE710, gEdit = 0xE70F, gDelete = 0xE74D, gSettings = 0xE713, gInfo = 0xE946,
                  gDown = 0xE70D, gUp = 0xE70E, gBack = 0xE72B, gRefresh = 0xE72C, gFolder = 0xE838,
                  gClear = 0xE894, gWarning = 0xE7BA, gGame = 0xE7FC, gPlay = 0xE768, gStop = 0xE71A,
                  gMagic = 0xE945, gLink = 0xE71B;

D2D1_RECT_F Rc(float l, float t, float r, float b) { return D2D1_RECT_F{ l, t, r, b }; }
bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
D2D1_RECT_F Isect(const D2D1_RECT_F& a, const D2D1_RECT_F& b) {
    return Rc(std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom));
}
bool Empty(const D2D1_RECT_F& r) { return r.right <= r.left || r.bottom <= r.top; }
float Mid(const D2D1_RECT_F& r) { return (r.top + r.bottom) * 0.5f; }
std::wstring Pct(float v) { return std::to_wstring(int(std::lround(v * 100.f))) + L"%"; }

double NowSec() {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return double(c.QuadPart) / double(f.QuadPart);
}

int StepFps(int cur, int dir) {
    static const int v[] = { 0, 30, 40, 45, 48, 50, 60, 72, 75, 90, 100, 120, 144, 165, 170, 180, 200, 240, 280, 300, 360, 480, 500 };
    constexpr int n = int(sizeof(v) / sizeof(v[0]));
    int i = 0;
    while (i + 1 < n && v[i] < cur) ++i;                   // first value >= cur
    if (dir > 0 && v[i] <= cur) i = std::min(n - 1, i + 1);
    else if (dir < 0) i = std::max(0, v[i] >= cur ? i - 1 : i);
    return v[i];
}
} // namespace

// =============================================================== primitives ==
ID2D1SolidColorBrush* MainWindow::Brush(unsigned rgb, float a) {
    a = std::clamp(a * opacity_, 0.f, 1.f);
    const unsigned key = (rgb & 0xFFFFFF) | (unsigned(a * 255.f + 0.5f) << 24);
    for (auto& kv : brushes_) if (kv.first == key) return kv.second.Get();
    CPtr<ID2D1SolidColorBrush> b;
    ThrowIfFailed(rt_->CreateSolidColorBrush(D2D1::ColorF(rgb, float(key >> 24) / 255.f), b.GetAddressOf()),
                  "CreateSolidColorBrush");
    brushes_.push_back({ key, b });
    return b.Get();
}

IDWriteTextFormat* MainWindow::Fmt(Font f, DWRITE_TEXT_ALIGNMENT ta, DWRITE_PARAGRAPH_ALIGNMENT pa, bool wrap) {
    const uint64_t key = uint64_t(f) | (uint64_t(ta) << 8) | (uint64_t(pa) << 16) | (uint64_t(wrap) << 24);
    if (auto it = formats_.find(key); it != formats_.end()) return it->second.Get();
    float size = 14.f;
    DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
    switch (f) {
    case Font::Caption:    size = 12.f; break;
    case Font::Body:       size = 14.f; break;
    case Font::BodyStrong: size = 14.f; w = DWRITE_FONT_WEIGHT_SEMI_BOLD; break;
    case Font::Subtitle:   size = 18.f; w = DWRITE_FONT_WEIGHT_SEMI_BOLD; break;
    case Font::Title:      size = 26.f; w = DWRITE_FONT_WEIGHT_SEMI_BOLD; break;
    case Font::Display:    size = 34.f; w = DWRITE_FONT_WEIGHT_SEMI_BOLD; break;
    }
    CPtr<IDWriteTextFormat> fmt;
    ThrowIfFailed(dwrite_->CreateTextFormat(uiFont_.c_str(), nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                            DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", fmt.GetAddressOf()),
                  "CreateTextFormat");
    fmt->SetTextAlignment(ta);
    fmt->SetParagraphAlignment(pa);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap) {
        CPtr<IDWriteInlineObject> sign;
        dwrite_->CreateEllipsisTrimmingSign(fmt.Get(), sign.GetAddressOf());
        DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        fmt->SetTrimming(&tr, sign.Get());
    }
    formats_[key] = fmt;
    return fmt.Get();
}

IDWriteTextFormat* MainWindow::IconFmt(float size) {
    const uint64_t key = (uint64_t(1) << 40) | uint64_t(size * 4.f);
    if (auto it = formats_.find(key); it != formats_.end()) return it->second.Get();
    CPtr<IDWriteTextFormat> fmt;
    ThrowIfFailed(dwrite_->CreateTextFormat(iconFont_.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                            DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", fmt.GetAddressOf()),
                  "CreateTextFormat(icons)");
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    formats_[key] = fmt;
    return fmt.Get();
}

void MainWindow::Fill(R r, unsigned c, float a) { rt_->FillRectangle(r, Brush(c, a)); }
void MainWindow::Round(R r, float rad, unsigned c, float a) { rt_->FillRoundedRectangle(D2D1_ROUNDED_RECT{ r, rad, rad }, Brush(c, a)); }
void MainWindow::Stroke(R r, float rad, unsigned c, float w, float a) {
    const float h = w * 0.5f;
    rt_->DrawRoundedRectangle(D2D1_ROUNDED_RECT{ Rc(r.left + h, r.top + h, r.right - h, r.bottom - h), rad, rad }, Brush(c, a), w);
}
void MainWindow::Text(R r, const std::wstring& s, Font f, unsigned c, DWRITE_TEXT_ALIGNMENT ta, float a, bool wrap) {
    if (s.empty()) return;
    rt_->DrawTextW(s.c_str(), UINT32(s.size()), Fmt(f, ta, wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER, wrap),
                   r, Brush(c, a));
}
void MainWindow::Glyph(R r, wchar_t g, float size, unsigned c, float a) {
    rt_->DrawTextW(&g, 1, IconFmt(size), r, Brush(c, a));
}
void MainWindow::Shadow(R r, float rad, float depth) {
    for (int i = 4; i >= 1; --i) {
        const float e = depth * float(i) / 4.f;
        Round(Rc(r.left - e * 0.5f, r.top - e * 0.25f + e * 0.5f, r.right + e * 0.5f, r.bottom + e), rad + e * 0.5f, 0x000000,
              theme_.shadowAlpha / float(i + 1));
    }
}
float MainWindow::Measure(const std::wstring& s, Font f) {
    if (s.empty()) return 0.f;
    CPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(s.c_str(), UINT32(s.size()), Fmt(f), 10000.f, 100.f, layout.GetAddressOf()))) return 0.f;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}
bool MainWindow::Animate(uint32_t id, float target, float seconds, float* out) {
    AnimState& a = anims_[id];
    if (!a.init || snapAnims_) { a.v = target; a.init = true; }
    const float step = float(dt_) / std::max(0.001f, seconds);
    if (a.v < target) a.v = std::min(target, a.v + step);
    else if (a.v > target) a.v = std::max(target, a.v - step);
    *out = a.v;
    return a.v != target;
}

void MainWindow::PushClip(R r) {
    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    clipStack_.push_back(clip_);
    clip_ = Isect(clip_, r);
}
void MainWindow::PopClip() {
    rt_->PopAxisAlignedClip();
    clip_ = clipStack_.back();
    clipStack_.pop_back();
}

// ================================================================== hits ==
void MainWindow::AddHit(Hit h) {
    h.r = Isect(h.r, clip_);
    if (h.tip.empty()) h.tip = std::move(pendingTip_);
    pendingTip_.clear();
    if (Empty(h.r)) return;
    hits_.push_back(std::move(h));
}
const MainWindow::Hit* MainWindow::HitAt(float x, float y) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (In(it->r, x, y)) return &*it;
    return nullptr;
}
const MainWindow::Hit* MainWindow::HitById(uint32_t id) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (it->id == id) return &*it;
    return nullptr;
}

// ================================================================= frame ==
void MainWindow::Frame(float W, float H) {
    const double now = NowSec();
    dt_ = lastFrame_ > 0 ? std::clamp(now - lastFrame_, 0.0, 0.1) : 0.0;
    lastFrame_ = now;
    animating_ = false;
    hits_.clear();
    focusOrder_.clear();
    clipStack_.clear();
    clip_ = Rc(0, 0, W, H);
    opacity_ = 1.f;
    pendingTip_.clear();
    const D2D1_COLOR_F bg = D2D1::ColorF(theme_.window);
    rt_->Clear(&bg);

    PaintSidebar(W, H);
    PaintHeader(W);
    PaintPage(W, H);
    if (popupOpen_) PaintPopup(W, H);
    if (dlg_.kind != Dlg::None) PaintDialog(W, H);
    PaintTooltip(W, H);
}

// ================================================================ sidebar ==
void MainWindow::Logo(float x, float y, float s) {
    // Original mark: a rounded tile with four arrows pulling inward to a
    // small square — "shrink to fit".
    const R tile = Rc(x, y, x + s, y + s);
    Round(tile, s * 0.26f, theme_.accent);
    Round(Rc(x, y, x + s, y + s * 0.5f), s * 0.26f, 0xFFFFFF, 0.10f);
    const float c = s * 0.5f, q = s * 0.13f;
    Round(Rc(x + c - q, y + c - q, x + c + q, y + c + q), s * 0.05f, theme_.onAccent);
    const float w = std::max(1.2f, s * 0.085f);
    auto* b = Brush(theme_.onAccent);
    const float a0 = s * 0.20f, a1 = s * 0.36f, hd = s * 0.09f;
    const float sx[4] = { 1, -1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
    const float ox[4] = { x, x + s, x, x + s }, oy[4] = { y, y, y + s, y + s };
    for (int i = 0; i < 4; ++i) {
        const D2D1_POINT_2F p0{ ox[i] + sx[i] * a0, oy[i] + sy[i] * a0 }, p1{ ox[i] + sx[i] * a1, oy[i] + sy[i] * a1 };
        rt_->DrawLine(p0, p1, b, w);
        rt_->DrawLine(p1, D2D1_POINT_2F{ p1.x - sx[i] * hd, p1.y }, b, w);
        rt_->DrawLine(p1, D2D1_POINT_2F{ p1.x, p1.y - sy[i] * hd }, b, w);
    }
}

void MainWindow::NavItem(uint32_t id, R r, const std::wstring& text, wchar_t glyph, bool selected, std::function<void()> click) {
    const bool hot = hot_ == id, down = pressed_ == id;
    if (selected || hot) Round(r, kCtrlRadius, selected ? theme_.navSelected : theme_.navHover, down ? 0.7f : 1.f);
    if (selected) {
        float a = 0;
        animating_ |= Animate(id ^ 0x5E1u, 1.f, 0.15f, &a);
        const float m = Mid(r), hh = 8.f * a;
        Round(Rc(r.left, m - hh, r.left + 3, m + hh), 1.5f, theme_.accent);
    }
    float x = r.left + 14;
    if (glyph) { Glyph(Rc(x, r.top, x + 16, r.bottom), glyph, 15, theme_.text); x += 30; }
    Text(Rc(x, r.top, r.right - 10, r.bottom), text, selected ? Font::BodyStrong : Font::Body, theme_.text);
    Hit h; h.r = r; h.id = id; h.cursor = 1; h.click = std::move(click);
    AddHit(std::move(h));
}

void MainWindow::PaintSidebar(float W, float H) {
    (void)W;
    const float sw = kSidebarW;
    Logo(18, 16, 24);
    Text(Rc(52, 12, sw - 12, 44), brand::kName, Font::BodyStrong, theme_.text);
    Text(Rc(20, 58, sw - 12, 82), L"Game profiles", Font::Caption, theme_.text3);

    // Profile list (scrolls with the wheel when it does not fit).
    const float listTop = 86, listBottom = H - 148, rowH = 36, rowGap = 2;
    const int n = int(profiles_.All().size()) + 1;
    const float listH = float(n) * (rowH + rowGap);
    sideScroll_ = std::clamp(sideScroll_, 0.f, std::max(0.f, listH - (listBottom - listTop)));
    PushClip(Rc(0, listTop, sw, listBottom));
    for (int i = 0; i < n; ++i) {
        const float y = listTop + float(i) * (rowH + rowGap) - sideScroll_;
        if (y + rowH < listTop || y > listBottom) continue;
        const std::wstring name = i == 0 ? std::wstring(L"Default") : profiles_.All()[size_t(i - 1)].name;
        NavItem(Id("prof.row", uint32_t(i)), Rc(8, y, sw - 8, y + rowH), name, 0, selProfile_ == i && page_ == Page::Profile,
                [this, i] { SelectProfile(i); });
    }
    PopClip();

    // + / edit / delete.
    const float by = H - 136, bw = 40, bg = 8;
    const float addR = sw - 8 - 2 * (bw + bg);
    pendingTip_ = L"New profile";
    Button(Id("prof.add"), Rc(8, by, addR, by + kCtrlH), L"", Btn::Accent, [this] { OpenProfileDialog(Dlg::NewProfile); }, true, gAdd);
    pendingTip_ = L"Edit profile";
    Button(Id("prof.edit"), Rc(addR + bg, by, addR + bg + bw, by + kCtrlH), L"", Btn::Standard,
           [this] { OpenProfileDialog(Dlg::EditProfile); }, selProfile_ > 0, gEdit);
    pendingTip_ = L"Delete profile";
    Button(Id("prof.delete"), Rc(sw - 8 - bw, by, sw - 8, by + kCtrlH), L"", Btn::Standard,
           [this] { OpenProfileDialog(Dlg::DeleteProfile); }, selProfile_ > 0, gDelete);

    Fill(Rc(8, by + 48, sw - 8, by + 49), theme_.divider);
    NavItem(Id("nav.settings"), Rc(8, by + 58, sw - 8, by + 94), L"Settings", gSettings, page_ == Page::Settings,
            [this] { page_ = Page::Settings; scroll_ = 0; });
    NavItem(Id("nav.about"), Rc(8, by + 96, sw - 8, by + 132), L"About", gInfo, page_ == Page::About,
            [this] { page_ = Page::About; scroll_ = 0; });
}

// ================================================================= header ==
void MainWindow::PaintHeader(float W) {
    const float x0 = kSidebarW;
    const R btn = Rc(W - 16 - 120, 12, W - 16, 12 + 34);
    if (countdown_ > 0)
        Button(Id("scale"), btn, (L"Cancel  " + std::to_wstring(countdown_)).c_str(), Btn::Standard, [this] { ToggleScale(); });
    else if (running_)
        Button(Id("scale"), btn, L"Stop", Btn::Danger, [this] { ToggleScale(); }, true, gStop);
    else
        Button(Id("scale"), btn, L"Scale", Btn::Accent, [this] { ToggleScale(); }, true, gPlay);

    const unsigned dot = countdown_ > 0 ? theme_.warning : running_ ? (recFile_ ? theme_.danger : theme_.accent) : theme_.text3;
    const float right = btn.left - 16;
    const float tw = std::min(Measure(statusText_, Font::Body), right - x0 - kPad - 18);
    const float tx = right - tw;
    if (!statusText_.empty()) {
        rt_->FillEllipse(D2D1_ELLIPSE{ D2D1_POINT_2F{ tx - 12, 29 }, 4, 4 }, Brush(dot));
        Text(Rc(tx, 12, right, 46), statusText_, Font::Body, theme_.text2, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
}

// =================================================================== page ==
void MainWindow::PaintPage(float W, float H) {
    const R layer = Rc(kSidebarW, kHeaderH, W + 20, H + 20);
    Round(layer, kRadius, theme_.layer);
    Stroke(layer, kRadius, theme_.layerStroke);
    const R view = Rc(kSidebarW + 1, kHeaderH + 1, W, H);
    viewH_ = view.bottom - view.top;
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, contentH_ - viewH_));

    const float avail = W - kSidebarW - 2 * kPad - 8;
    const float gridW = std::min(avail, kMaxGridW);
    cols_ = gridW >= 2 * 320 + kGap ? 2 : 1;
    colW_ = cols_ == 2 ? (gridW - kGap) / 2 : gridW;
    const float gx = kSidebarW + kPad + std::max(0.f, (avail - gridW) / 2);
    const float y0 = view.top + 26 - scroll_;

    PushClip(view);
    // Title row.
    float tx = gx;
    if (page_ != Page::Profile) {
        pendingTip_ = L"Back";
        Button(Id("nav.back"), Rc(gx - 6, y0 + 1, gx + 34, y0 + 37), L"", Btn::Subtle, [this] { page_ = Page::Profile; scroll_ = 0; },
               true, gBack);
        tx = gx + 44;
    }
    std::wstring title, sub;
    if (page_ == Page::Profile) {
        if (selProfile_ == 0) {
            title = L"Default";
            sub = L"Used for every game without its own profile";
        } else {
            const Profile& p = profiles_.All()[size_t(selProfile_ - 1)];
            title = p.name;
            std::wstring rule = !p.matchExe.empty() ? p.matchExe : p.matchTitle;
            if (!p.matchExe.empty() && !p.matchTitle.empty()) rule += L" \x00B7 \x201C" + p.matchTitle + L"\x201D";
            sub = rule.empty() ? L"No game filter \x2014 edit the profile to add one"
                               : L"Applies to " + rule + (p.autoScale && config_.autoStartProfiled ? L" \x00B7 scales automatically" : L"");
        }
    } else if (page_ == Page::Settings) {
        title = L"Settings";
        sub = L"Shortcuts, automation and appearance";
    } else {
        title = L"About";
        sub = std::wstring(L"Version ") + Utf8ToWide(FS_VERSION);
    }
    Text(Rc(tx, y0, gx + gridW, y0 + 38), title, Font::Title, theme_.text);
    Text(Rc(tx, y0 + 38, gx + gridW, y0 + 58), sub, Font::Caption, theme_.text3);
    gridTop_ = y0 + 76;

    // Cards: measure pass (heights), then the placed + painted pass.
    auto page = [this] {
        if (page_ == Page::Profile) PageProfile();
        else if (page_ == Page::Settings) PageSettings();
        else PageAbout();
    };
    measure_ = true;
    cardIdx_ = 0;
    cardH_.clear();
    cardCol_.clear();
    page();
    measure_ = false;
    cardIdx_ = 0;
    colX_[0] = gx;
    colX_[1] = gx + colW_ + kGap;
    colY_[0] = colY_[1] = gridTop_;
    page();
    const float bottom = std::max(colY_[0], colY_[1]);
    const float newH = bottom + scroll_ - view.top + 16;
    if (std::fabs(newH - contentH_) > 0.5f) { contentH_ = newH; animating_ = true; }   // repaint with the new scroll range
    PopClip();

    // Scrollbar (thin, appears only when the page overflows).
    if (contentH_ > viewH_ + 1) {
        const float trackT = view.top + 4, trackB = view.bottom - 4, trackH = trackB - trackT;
        const float th = std::max(32.f, trackH * viewH_ / contentH_);
        const float maxScroll = contentH_ - viewH_;
        const float ty = trackT + (trackH - th) * (scroll_ / maxScroll);
        const bool hot = hot_ == Id("scrollbar") || dragId_ == Id("scrollbar");
        Round(Rc(W - (hot ? 8.f : 6.f), ty, W - 3, ty + th), 2, theme_.text3, hot ? 0.8f : 0.45f);
        Hit h;
        h.r = Rc(W - 12, trackT, W, trackB);
        h.id = Id("scrollbar");
        h.drag = [this, trackT, trackH, th, maxScroll](float, float y) {
            scroll_ = std::clamp((y - trackT - th / 2) / std::max(1.f, trackH - th) * maxScroll, 0.f, maxScroll);
        };
        AddHit(std::move(h));
    }
}

// ============================================================ card grid ==
void MainWindow::BeginCard(const wchar_t* title, int column) {
    if (measure_) {
        cardX_ = 0; cardY_ = 0; cy_ = kCardTitleH;
        cardCol_.push_back(cols_ == 2 ? column : 0);
        return;
    }
    const int col = cardCol_[size_t(cardIdx_)];
    const float h = cardH_[size_t(cardIdx_)];
    cardX_ = colX_[col];
    cardY_ = colY_[col];
    const R r = Rc(cardX_, cardY_, cardX_ + colW_, cardY_ + h);
    Round(r, kRadius, theme_.card);
    Stroke(r, kRadius, theme_.cardStroke);
    Text(Rc(cardX_ + kCardPad, cardY_ + 12, cardX_ + colW_ - kCardPad, cardY_ + 40), title, Font::Subtitle, theme_.text);
    cy_ = cardY_ + kCardTitleH;
}

void MainWindow::EndCard() {
    const float h = cy_ - cardY_ + 10;
    if (measure_) { cardH_.push_back(h); return; }
    colY_[cardCol_[size_t(cardIdx_)]] += h + kGap;
    ++cardIdx_;
}

MainWindow::R MainWindow::Row(const wchar_t* label, float h, const wchar_t* tip, bool enabled, const std::wstring& value) {
    const float top = cy_;
    cy_ += h;
    if (measure_) return R{};
    const float l = cardX_ + kCardPad, r = cardX_ + colW_ - kCardPad;
    const float ctrlW = std::min(224.f, (r - l) * 0.54f);
    const float labelR = r - ctrlW - 12;
    const unsigned c = enabled ? theme_.text : theme_.textDisabled;
    const float lw = std::min(Measure(label, Font::BodyStrong), labelR - l);
    Text(Rc(l, top, labelR, top + h), label, Font::BodyStrong, c);
    if (!value.empty())
        Text(Rc(l + lw + 8, top, labelR, top + h), value, Font::Body, enabled ? theme_.text3 : theme_.textDisabled);
    if (tip) {
        Hit th;
        th.r = Rc(l, top + 4, l + lw, top + h - 4);
        th.id = Id("tip", uint32_t(uintptr_t(tip) & 0xFFFFFFFF));
        th.tip = tip;
        AddHit(std::move(th));
    }
    return Rc(r - ctrlW, top + (h - kCtrlH) / 2, r, top + (h + kCtrlH) / 2);
}

void MainWindow::Divider() {
    const float y = cy_ + 6;
    cy_ += 13;
    if (measure_) return;
    Fill(Rc(cardX_ + kCardPad, y, cardX_ + colW_ - kCardPad, y + 1), theme_.divider);
}

void MainWindow::Note(const std::wstring& text) {
    const float w = colW_ - 2 * kCardPad;
    const int lines = std::max(1, int(std::ceil(Measure(text, Font::Caption) / std::max(40.f, w - 12))));
    const float h = float(lines) * 17.f + 8.f;
    const float top = cy_;
    cy_ += h;
    if (measure_) return;
    Text(Rc(cardX_ + kCardPad, top + 2, cardX_ + colW_ - kCardPad, top + h), text, Font::Caption, theme_.text3,
         DWRITE_TEXT_ALIGNMENT_LEADING, 1.f, true);
}

// =============================================================== widgets ==
void MainWindow::Button(uint32_t id, R r, const wchar_t* text, Btn style, std::function<void()> click, bool enabled, wchar_t glyph) {
    if (measure_) { pendingTip_.clear(); return; }
    const bool hot = enabled && hot_ == id, down = enabled && pressed_ == id && hot;
    unsigned fill = theme_.ctrl, fg = theme_.text;
    bool stroke = true;
    float fillA = 1.f;
    switch (style) {
    case Btn::Accent:
        fill = down ? theme_.accentPressed : hot ? theme_.accentHover : theme_.accent; fg = theme_.onAccent; stroke = false; break;
    case Btn::Danger:
        fill = hot ? theme_.dangerHover : theme_.danger; fg = 0xFFFFFF; stroke = false; break;
    case Btn::Standard:
        fill = down ? theme_.ctrlPressed : hot ? theme_.ctrlHover : theme_.ctrl; break;
    case Btn::Subtle:
        fill = theme_.ctrlHover; fillA = down ? 0.6f : hot ? 1.f : 0.f; stroke = false; break;
    }
    if (!enabled) { fill = theme_.ctrlDisabled; fg = theme_.textDisabled; fillA = style == Btn::Subtle ? 0.f : 1.f; stroke = style != Btn::Subtle; }
    if (fillA > 0) Round(r, kCtrlRadius, fill, fillA);
    if (stroke) Stroke(r, kCtrlRadius, theme_.ctrlStroke);
    const std::wstring label = text ? text : L"";
    const float fgA = down && style == Btn::Accent ? 0.8f : 1.f;
    if (label.empty()) {
        if (glyph) Glyph(r, glyph, 14, fg, fgA);
    } else if (glyph) {
        const float tw = Measure(label, Font::Body), total = 14 + 8 + tw;
        const float sx = (r.left + r.right) / 2 - total / 2;
        Glyph(Rc(sx, r.top, sx + 14, r.bottom), glyph, 13, fg, fgA);
        Text(Rc(sx + 22, r.top, r.right, r.bottom), label, Font::Body, fg, DWRITE_TEXT_ALIGNMENT_LEADING, fgA);
    } else {
        Text(r, label, Font::Body, fg, DWRITE_TEXT_ALIGNMENT_CENTER, fgA);
    }
    Hit h; h.r = r; h.id = id; h.cursor = enabled ? 1 : 0;
    if (enabled) h.click = std::move(click);
    AddHit(std::move(h));
}

void MainWindow::Toggle(uint32_t id, R ctrl, bool on, std::function<void()> flip, bool enabled) {
    if (measure_) return;
    const bool hot = enabled && hot_ == id, down = enabled && pressed_ == id;
    float a = 0;
    animating_ |= Animate(id, on ? 1.f : 0.f, 0.12f, &a);
    const float cy = Mid(ctrl);
    const R sw = Rc(ctrl.right - 30 - 40, cy - 10, ctrl.right - 30, cy + 10);
    if (on) {
        Round(sw, 10, enabled ? (hot ? theme_.accentHover : theme_.accent) : theme_.textDisabled);
    } else {
        if (hot) Round(sw, 10, theme_.ctrlHover);
        Stroke(sw, 10, enabled ? theme_.toggleOffStroke : theme_.textDisabled);
    }
    const float kr = down ? 7.f : hot ? 6.f : 5.f;
    const float kx = sw.left + 10 + a * 20;
    rt_->FillEllipse(D2D1_ELLIPSE{ D2D1_POINT_2F{ kx, cy }, kr, kr },
                     Brush(on ? (enabled ? theme_.onAccent : theme_.ctrlDisabled) : (enabled ? theme_.toggleOffKnob : theme_.textDisabled)));
    Text(Rc(sw.right + 8, ctrl.top, ctrl.right + 2, ctrl.bottom), on ? L"On" : L"Off", Font::Body,
         enabled ? theme_.text : theme_.textDisabled);
    Hit h; h.r = Rc(sw.left - 4, ctrl.top, ctrl.right, ctrl.bottom); h.id = id; h.cursor = enabled ? 1 : 0;
    if (enabled) h.click = std::move(flip);
    AddHit(std::move(h));
}

void MainWindow::Dropdown(uint32_t id, R r, const std::vector<std::wstring>& items, int sel, std::function<void(int)> pick, bool enabled) {
    if (measure_) return;
    const bool hot = enabled && hot_ == id, open = popupOpen_ && popup_.owner == id;
    const unsigned fill = !enabled ? theme_.ctrlDisabled : (pressed_ == id || open) ? theme_.ctrlPressed : hot ? theme_.ctrlHover : theme_.ctrl;
    Round(r, kCtrlRadius, fill);
    Stroke(r, kCtrlRadius, open ? theme_.accent : theme_.ctrlStroke);
    const std::wstring text = sel >= 0 && sel < int(items.size()) ? items[size_t(sel)] : (items.empty() ? L"None available" : L"");
    Text(Rc(r.left + 11, r.top, r.right - 34, r.bottom), text, Font::Body,
         enabled && !items.empty() ? theme_.text : theme_.textDisabled);
    Glyph(Rc(r.right - 32, r.top, r.right - 8, r.bottom), gDown, 11, enabled ? theme_.text2 : theme_.textDisabled);
    Hit h; h.r = r; h.id = id; h.cursor = enabled ? 1 : 0;
    if (enabled && !items.empty())
        h.click = [this, id, r, items, sel, pick] {
            popup_ = Popup{};
            popup_.owner = id; popup_.anchor = r; popup_.items = items; popup_.sel = sel; popup_.pick = pick;
            popup_.openedAt = NowSec();
            const float itemH = 34.f;
            popup_.scroll = std::max(0.f, float(sel) * itemH - 3 * itemH);
            popupOpen_ = true;
        };
    AddHit(std::move(h));
}

void MainWindow::Spin(uint32_t id, R r, const std::wstring& text, std::function<void(int)> step, bool enabled) {
    if (measure_) return;
    Round(r, kCtrlRadius, enabled ? theme_.ctrl : theme_.ctrlDisabled);
    Stroke(r, kCtrlRadius, theme_.ctrlStroke);
    Text(Rc(r.left + 11, r.top, r.right - 66, r.bottom), text, Font::Body, enabled ? theme_.text : theme_.textDisabled);
    const R up = Rc(r.right - 62, r.top + 3, r.right - 34, r.bottom - 3), dn = Rc(r.right - 31, r.top + 3, r.right - 3, r.bottom - 3);
    const uint32_t upId = Sub(id, 1), dnId = Sub(id, 2);
    for (int k = 0; k < 2; ++k) {
        const R& b = k == 0 ? up : dn;
        const uint32_t bid = k == 0 ? upId : dnId;
        if (enabled && hot_ == bid) Round(b, 3, pressed_ == bid ? theme_.ctrlPressed : theme_.ctrlHover);
        Glyph(b, k == 0 ? gUp : gDown, 11, enabled ? theme_.text2 : theme_.textDisabled);
    }
    Hit body; body.r = r; body.id = id;
    if (enabled) body.wheel = step;
    AddHit(std::move(body));
    Hit hu; hu.r = up; hu.id = upId; hu.cursor = enabled ? 1 : 0;
    Hit hd; hd.r = dn; hd.id = dnId; hd.cursor = enabled ? 1 : 0;
    if (enabled) {
        hu.click = [step] { step(1); };   hu.wheel = step;
        hd.click = [step] { step(-1); };  hd.wheel = step;
    }
    AddHit(std::move(hu));
    AddHit(std::move(hd));
}

void MainWindow::Slider(uint32_t id, R r, float t, std::function<void(float)> set, bool enabled) {
    if (measure_) return;
    t = std::clamp(t, 0.f, 1.f);
    const float cy = Mid(r), x0 = r.left + 10, x1 = r.right - 10, tx = x0 + t * (x1 - x0);
    const bool hot = enabled && (hot_ == id || dragId_ == id), down = dragId_ == id;
    Round(Rc(x0, cy - 2, x1, cy + 2), 2, enabled ? theme_.toggleOffStroke : theme_.textDisabled, 0.55f);
    Round(Rc(x0, cy - 2, tx, cy + 2), 2, enabled ? theme_.accent : theme_.textDisabled);
    rt_->FillEllipse(D2D1_ELLIPSE{ D2D1_POINT_2F{ tx, cy }, 10, 10 }, Brush(theme_.ctrl));
    rt_->DrawEllipse(D2D1_ELLIPSE{ D2D1_POINT_2F{ tx, cy }, 9.5f, 9.5f }, Brush(theme_.ctrlStroke), 1.f);
    const float ir = down ? 5.f : hot ? 7.f : 6.f;
    rt_->FillEllipse(D2D1_ELLIPSE{ D2D1_POINT_2F{ tx, cy }, ir, ir }, Brush(enabled ? (hot ? theme_.accentHover : theme_.accent) : theme_.textDisabled));
    Hit h; h.r = r; h.id = id; h.cursor = enabled ? 1 : 0;
    if (enabled)
        h.drag = [x0, x1, set](float x, float) { set(std::clamp((x - x0) / std::max(1.f, x1 - x0), 0.f, 1.f)); };
    AddHit(std::move(h));
}

void MainWindow::TextBox(uint32_t id, R r, std::wstring* text, const wchar_t* placeholder) {
    if (measure_) return;
    focusOrder_.push_back({ id, text });
    const bool focused = focusId_ == id, hot = hot_ == id;
    Round(r, kCtrlRadius, focused ? (theme_.dark ? 0x1E1E20 : 0xFFFFFF) : hot ? theme_.ctrlHover : theme_.ctrl);
    Stroke(r, kCtrlRadius, theme_.ctrlStroke);
    if (focused) Round(Rc(r.left + 1, r.bottom - 2, r.right - 1, r.bottom), 1, theme_.accent);
    const bool showClear = focused && !text->empty();
    const R inner = Rc(r.left + 10, r.top, r.right - (showClear ? 34.f : 10.f), r.bottom);
    caret_ = std::min(caret_, text->size());
    const float caretX = focused ? Measure(text->substr(0, caret_), Font::Body) : 0.f;
    const float off = std::max(0.f, caretX - (inner.right - inner.left - 4));
    PushClip(inner);
    if (text->empty()) {
        if (placeholder) Text(inner, placeholder, Font::Body, theme_.text3);
    } else {
        rt_->DrawTextW(text->c_str(), UINT32(text->size()), Fmt(Font::Body), Rc(inner.left - off, r.top, inner.left - off + 4000, r.bottom),
                       Brush(theme_.text));
    }
    if (focused && (caretOn_ || snapAnims_)) {
        const float cx = std::floor(inner.left - off + caretX) + 0.5f;
        rt_->DrawLine(D2D1_POINT_2F{ cx, Mid(r) - 9 }, D2D1_POINT_2F{ cx, Mid(r) + 9 }, Brush(theme_.text), 1.f);
    }
    PopClip();
    Hit h; h.r = r; h.id = id; h.cursor = 2;
    const float left = inner.left - off;
    h.click = [this, id, text, left] {
        Focus(id, text);
        // Caret at the character boundary nearest the click.
        size_t best = text->size();
        float bestD = 1e9f;
        for (size_t i = 0; i <= text->size(); ++i) {
            const float d = std::fabs(left + Measure(text->substr(0, i), Font::Body) - mouseX_);
            if (d < bestD) { bestD = d; best = i; }
        }
        caret_ = best;
    };
    AddHit(std::move(h));
    if (showClear) {
        const R cb = Rc(r.right - 32, r.top + 4, r.right - 4, r.bottom - 4);
        if (hot_ == Sub(id, 1)) Round(cb, 3, theme_.ctrlHover);
        Glyph(cb, gClear, 11, theme_.text2);
        Hit c; c.r = cb; c.id = Sub(id, 1); c.cursor = 1;
        c.click = [this, id, text] { text->clear(); Focus(id, text); dlg_.error.clear(); };
        AddHit(std::move(c));
    }
}

void MainWindow::HotkeyBox(uint32_t id, R r, int action) {
    if (measure_) return;
    const bool capturing = captureHotkey_ == action, hot = hot_ == id;
    Round(r, kCtrlRadius, capturing ? (theme_.dark ? 0x1E1E20 : 0xFFFFFF) : hot ? theme_.ctrlHover : theme_.ctrl);
    Stroke(r, kCtrlRadius, capturing ? theme_.accent : theme_.ctrlStroke, capturing ? 1.5f : 1.f);
    const Hotkey& k = config_.hotkeys[size_t(action)];
    const bool clash = k.Valid() && !hotkeyRegistered_[size_t(action)];
    if (capturing) Text(Rc(r.left + 11, r.top, r.right - 8, r.bottom), L"Press keys\x2026", Font::Body, theme_.accentText);
    else Text(Rc(r.left + 11, r.top, r.right - 30, r.bottom), HotkeyToText(k), Font::Body, k.Valid() ? theme_.text : theme_.text3);
    if (clash && !capturing) Glyph(Rc(r.right - 30, r.top, r.right - 6, r.bottom), gWarning, 13, theme_.warning);
    Hit h; h.r = r; h.id = id; h.cursor = 1;
    h.tip = clash ? L"Another app already uses this shortcut" : L"Click, then press the new shortcut";
    h.click = [this, action] {
        captureHotkey_ = action;
        if (!simulating_) SetFocus(hwnd_);
        Say(L"Press the new shortcut \x00B7 Esc cancels \x00B7 Backspace clears");
    };
    AddHit(std::move(h));
}

// ================================================================= pages ==
void MainWindow::PageProfile() {
    const bool fgOn = ui_.fgMode != FgMode::Off;
    const bool adaptive = ui_.fgMode == FgMode::Adaptive;

    BeginCard(L"Frame generation", 0);
    {
        std::vector<std::wstring> items;
        for (int i = 0; i < Settings::FgChoiceCount(); ++i) items.push_back(Settings::FgChoiceName(i));
        Dropdown(Id("fg.mode"), Row(L"Mode", kRowDrop, L"Frames shown per real frame. Adaptive fills your refresh rate."),
                 items, ui_.FgChoice(), [this](int i) { ui_.SetFgChoice(i); Changed(); });
    }
    Spin(Id("fg.fps"),
         Row(adaptive ? L"Target" : L"Frame cap", kRowDrop,
             adaptive ? L"Output frame rate for Adaptive. Auto = display refresh rate." : L"Upper limit for the output frame rate."),
         ui_.fpsCap > 0 ? std::to_wstring(ui_.fpsCap) + L" fps" : std::wstring(adaptive ? L"Auto" : L"Off"),
         [this](int d) { ui_.fpsCap = StepFps(ui_.fpsCap, d); Changed(); });
    {
        std::vector<std::wstring> q;
        for (int i = 0; i < 3; ++i) q.push_back(Settings::FgQualityName(FgQuality(i)));
        Dropdown(Id("fg.quality"), Row(L"Flow quality", kRowDrop, L"Motion search precision. Higher costs more GPU time.", fgOn),
                 q, int(ui_.fgQuality), [this](int i) { ui_.fgQuality = FgQuality(i); Changed(); }, fgOn);
    }
    Slider(Id("fg.art"), Row(L"Artifact control", kRowToggle, L"Higher hides warping errors on fast motion; lower keeps more motion detail.", fgOn, Pct(ui_.artifactSuppression)),
           ui_.artifactSuppression, [this](float t) { ui_.artifactSuppression = std::round(t * 100.f) / 100.f; Changed(); }, fgOn);
    Divider();
    Toggle(Id("fg.hudlock"), Row(L"Keep HUD sharp", kRowToggle, L"Static text and HUD are not warped.", fgOn),
           ui_.hudProtect, [this] { ui_.hudProtect = !ui_.hudProtect; Changed(); }, fgOn);
    Toggle(Id("fg.pred"), Row(L"Low latency", kRowToggle, L"Predicts ahead instead of interpolating: less delay, more artifacts.", fgOn),
           ui_.predictive, [this] { ui_.predictive = !ui_.predictive; Changed(); }, fgOn);
    Toggle(Id("fg.autoq"), Row(L"Auto quality", kRowToggle, L"Lowers flow quality when the GPU is overloaded.", fgOn),
           ui_.autoQuality, [this] { ui_.autoQuality = !ui_.autoQuality; Changed(); }, fgOn);
    EndCard();

    BeginCard(L"Scaling", 1);
    Dropdown(Id("sc.algo"), Row(L"Type", kRowDrop, L"Upscaling filter. FSR 1 and FS1 are sharpest; Nearest keeps pixel art crisp."),
             AlgoItems(), AlgoIndex(), [this](int i) { SetAlgoIndex(i); Changed(); });
    {
        std::vector<std::wstring> modes;
        for (int i = 0; i < 4; ++i) modes.push_back(Settings::ScaleModeName(ScaleMode(i)));
        Dropdown(Id("sc.mode"), Row(L"Fit", kRowDrop, L"How the game image fills the screen."), modes, int(ui_.scaleMode),
                 [this](int i) { ui_.scaleMode = ScaleMode(i); Changed(); });
    }
    {
        const bool custom = ui_.scaleMode == ScaleMode::Custom;
        wchar_t f[32];
        swprintf_s(f, L"%.2f\x00D7", double(ui_.scaleFactor));
        Spin(Id("sc.factor"), Row(L"Factor", kRowDrop, L"Size multiplier for the Custom fit.", custom), f,
             [this](int d) { ui_.scaleFactor = std::clamp(std::round((ui_.scaleFactor + 0.05f * float(d)) * 20.f) / 20.f, 0.25f, 6.f); Changed(); },
             custom);
    }
    Divider();
    Slider(Id("sc.cas"), Row(L"Pre-sharpen", kRowToggle, L"Sharpens the game image before scaling.", true, Pct(ui_.casAmount)),
           ui_.casAmount, [this](float t) { ui_.casAmount = std::round(t * 100.f) / 100.f; Changed(); });
    Slider(Id("sc.rcas"), Row(L"Sharpness", kRowToggle, L"Sharpens after scaling (contrast-adaptive).", true, Pct(ui_.rcasAmount)),
           ui_.rcasAmount, [this](float t) { ui_.rcasAmount = std::round(t * 100.f) / 100.f; Changed(); });
    {
        const R c = Row(L"Custom shaders", kRowDrop, L"Your own .hlsl filters appear in Type.");
        if (!measure_) {
            Button(Id("sc.shaders"), Rc(c.left, c.top, c.right - 40, c.bottom), L"Open folder", Btn::Standard,
                   [this] { OpenFolder(ShaderDir() + L"\\user"); }, true, gFolder);
            pendingTip_ = L"Reload shaders";
            Button(Id("sc.reload"), Rc(c.right - 32, c.top, c.right, c.bottom), L"", Btn::Standard,
                   [this] { RefreshUserShaders(); Engine::I().RequestShaderReload(); Say(L"Shaders reloaded"); }, true, gRefresh);
        }
    }
    EndCard();

    BeginCard(L"Capture", 0);
    {
        const R c = Row(L"Window", kRowDrop, L"The game to scale. Run it in windowed or borderless mode.");
        if (!measure_) {
            std::vector<std::wstring> items;
            for (const auto& t : targets_) items.push_back(t.title.empty() ? t.exe : t.title + L"  \x00B7  " + t.exe);
            const R wide = Rc(cardX_ + kCardPad + 76, c.top, c.right - 40, c.bottom);
            Dropdown(Id("cap.window"), wide, items, selTarget_, [this](int i) { selTarget_ = i; AutoMatchProfile(); UpdateStatus(); });
            pendingTip_ = L"Refresh window list";
            Button(Id("cap.refresh"), Rc(c.right - 32, c.top, c.right, c.bottom), L"", Btn::Standard,
                   [this] { RefreshTargetList(); RefreshMonitorList(); RefreshGpuList(); RefreshUserShaders(); UpdateStatus(); }, true, gRefresh);
        }
    }
    Button(Id("cap.auto"), Row(L"Recommended", kRowDrop, L"Picks settings for your GPU, display and game."), L"Apply", Btn::Standard,
           [this] { ApplyRecommendedSettings(); }, true, gMagic);
    Note(L"Scale starts after 5 s \x2014 click into the game meanwhile. " + HotkeyToText(config_.hotkeys[0]) + L" starts and stops.");
    EndCard();

    BeginCard(L"Rendering", 1);
    Toggle(Id("rd.hud"), Row(L"Draw FPS", kRowToggle, L"Overlay with real and output frame rates, latency and GPU load."),
           ui_.showHud, [this] { ui_.showHud = !ui_.showHud; Changed(); });
    Toggle(Id("rd.vrr"), Row(L"Allow tearing", kRowToggle, L"Lowest latency on G-SYNC / FreeSync displays."),
           ui_.allowTearing, [this] { ui_.allowTearing = !ui_.allowTearing; Changed(); });
    Toggle(Id("rd.hdr"), Row(L"HDR", kRowToggle, L"Keeps HDR colour end to end when Windows HDR is on."),
           ui_.hdrPass, [this] { ui_.hdrPass = !ui_.hdrPass; Changed(true); });
    EndCard();

    BeginCard(L"Cursor", 0);
    Toggle(Id("cu.virtual"), Row(L"Scale cursor", kRowToggle, L"Experimental: maps the mouse into the scaled image for windowed games."),
           ui_.virtualCursor, [this] { ui_.virtualCursor = !ui_.virtualCursor; Changed(true); });
    EndCard();

    BeginCard(L"GPU & display", 1);
    {
        std::vector<std::wstring> items{ L"Automatic" };
        int sel = 0;
        for (size_t i = 0; i < adapters_.size(); ++i) {
            wchar_t b[200];
            swprintf_s(b, L"%ls (%.0f GB)", adapters_[i].name.c_str(), double(adapters_[i].vramBytes) / (1024.0 * 1024.0 * 1024.0));
            items.push_back(b);
            if (!ui_.gpuAdapter.empty() && adapters_[i].key == ui_.gpuAdapter) sel = int(i) + 1;
        }
        Dropdown(Id("gpu.adapter"), Row(L"Preferred GPU", kRowDrop, L"GPU that does the scaling and frame generation."), items, sel,
                 [this](int i) { ui_.gpuAdapter = i > 0 ? adapters_[size_t(i - 1)].key : std::wstring{}; Changed(true); });
    }
    {
        std::vector<std::wstring> items{ L"Same as game" };
        int sel = 0;
        for (size_t i = 0; i < monitors_.size(); ++i) {
            wchar_t b[120];
            swprintf_s(b, L"Display %zu \x00B7 %u\x00D7%u%ls", i + 1, monitors_[i].width, monitors_[i].height, monitors_[i].primary ? L" (main)" : L"");
            items.push_back(b);
            if (!ui_.outputMonitor.empty() && _wcsicmp(monitors_[i].device.c_str(), ui_.outputMonitor.c_str()) == 0) sel = int(i) + 1;
        }
        Dropdown(Id("gpu.output"), Row(L"Output display", kRowDrop, L"Where the scaled image is shown."), items, sel,
                 [this](int i) { ui_.outputMonitor = i > 0 ? monitors_[size_t(i - 1)].device : std::wstring{}; Changed(true); });
    }
    EndCard();
}

void MainWindow::PageSettings() {
    BeginCard(L"Shortcuts", 0);
    for (int i = 0; i < int(HotkeyAction::Count); ++i)
        HotkeyBox(Id("set.hk", uint32_t(i)), Row(AppConfig::ActionName(HotkeyAction(i)), kRowDrop), i);
    Note(L"Shortcuts work in every app and need Ctrl, Alt or Win.");
    EndCard();

    BeginCard(L"Automation", 1);
    Toggle(Id("set.autoprof"), Row(L"Auto-scale profiled games", kRowToggle, L"Starts scaling when a game with a profile comes to the front."),
           config_.autoStartProfiled, [this] { config_.autoStartProfiled = !config_.autoStartProfiled; ConfigureAutoStart(); configDirty_ = true; FlushSaves(); });
    Toggle(Id("set.autofull"), Row(L"Auto-scale fullscreen apps", kRowToggle, L"Starts scaling for any borderless fullscreen app."),
           config_.autoStartFullscreen, [this] { config_.autoStartFullscreen = !config_.autoStartFullscreen; ConfigureAutoStart(); configDirty_ = true; FlushSaves(); });
    Spin(Id("set.delay"), Row(L"Start delay", kRowDrop, L"Wait before auto-scaling starts."),
         std::to_wstring(config_.autoStartDelaySec) + L" s",
         [this](int d) { config_.autoStartDelaySec = std::clamp(config_.autoStartDelaySec + d, 0, 30); ConfigureAutoStart(); configDirty_ = true; FlushSaves(); });
    Divider();
    Toggle(Id("set.logon"), Row(L"Start with Windows", kRowToggle), RunAtLogon(), [this] { SetRunAtLogon(!RunAtLogon()); });
    EndCard();

    BeginCard(L"Appearance", 0);
    Dropdown(Id("set.theme"), Row(L"Theme", kRowDrop), { L"Use Windows setting", L"Dark", L"Light" }, config_.theme,
             [this](int i) { config_.theme = i; ApplyTheme(); configDirty_ = true; FlushSaves(); });
    EndCard();

    BeginCard(L"Data", 1);
    Button(Id("set.rec"), Row(L"Session recording", kRowDrop, L"Saves real/output fps, latency and GPU load once per second."),
           recFile_ ? L"Stop" : L"Record", recFile_ ? Btn::Danger : Btn::Standard,
           [this] { if (recFile_) StopRecording(); else StartRecording(); }, running_ || recFile_);
    Button(Id("set.sessions"), Row(L"Recorded sessions", kRowDrop), L"Open folder", Btn::Standard,
           [this] { OpenFolder(AppDataDir() + L"\\sessions"); }, true, gFolder);
    Button(Id("set.logs"), Row(L"Settings and log", kRowDrop), L"Open folder", Btn::Standard,
           [this] { OpenFolder(AppDataDir()); }, true, gFolder);
    EndCard();
}

void MainWindow::PageAbout() {
    BeginCard(brand::kName, 0);
    {
        const float top = cy_;
        cy_ += 72;
        if (!measure_) {
            Logo(cardX_ + kCardPad, top + 4, 52);
            Text(Rc(cardX_ + kCardPad + 68, top + 4, cardX_ + colW_ - kCardPad, top + 30), std::wstring(L"Version ") + Utf8ToWide(FS_VERSION),
                 Font::BodyStrong, theme_.text);
            Text(Rc(cardX_ + kCardPad + 68, top + 30, cardX_ + colW_ - kCardPad, top + 56), L"Free, open-source scaling and frame generation",
                 Font::Body, theme_.text2);
        }
    }
    {
        const R c = Row(L"Graphics", kRowToggle);
        if (!measure_) {
            const std::wstring gpu = running_ ? Engine::I().AdapterName() : (adapters_.empty() ? L"\x2014" : adapters_[0].name);
            Text(c, gpu, Font::Body, theme_.text2, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
    }
    Divider();
    Button(Id("about.src"), Row(L"Source code", kRowDrop), L"GitHub", Btn::Standard,
           [this] { ShellExecuteW(hwnd_, L"open", brand::kRepoUrl, nullptr, nullptr, SW_SHOWNORMAL); }, true, gLink);
    Button(Id("about.lic"), Row(L"Third-party licenses", kRowDrop), L"View", Btn::Standard,
           [this] {
               wchar_t exe[MAX_PATH]{};
               GetModuleFileNameW(nullptr, exe, MAX_PATH);
               std::wstring dir = exe;
               dir.resize(dir.find_last_of(L'\\'));
               const std::wstring notices = dir + L"\\THIRD_PARTY_NOTICES.md";
               if (GetFileAttributesW(notices.c_str()) != INVALID_FILE_ATTRIBUTES)
                   ShellExecuteW(hwnd_, L"open", notices.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
               else
                   OpenFolder(dir + L"\\licenses");
           });
    EndCard();

    BeginCard(L"Not affiliated", 1);
    Note(L"An independent project. Not affiliated with, endorsed by or connected to any other scaling software or its developers.");
    EndCard();
}

// ================================================================= popup ==
void MainWindow::PaintPopup(float W, float H) {
    Popup& p = popup_;
    const int n = int(p.items.size());
    const float itemH = 34.f;
    const int visible = std::min(n, 9);
    float h = float(visible) * itemH + 8.f;
    float maxText = 0;
    for (const auto& s : p.items) maxText = std::max(maxText, Measure(s, Font::Body));
    const float w = std::clamp(maxText + 40.f, p.anchor.right - p.anchor.left, std::min(520.f, W - 16.f));
    float x = std::min(p.anchor.left, W - 8 - w);
    float y = p.anchor.bottom + 4;
    if (y + h > H - 8) y = p.anchor.top - 4 - h;
    if (y < 8) { y = 8; h = std::min(h, H - 16); }
    float a = snapAnims_ ? 1.f : float(std::clamp((NowSec() - p.openedAt) / 0.12, 0.0, 1.0));
    if (a < 1.f) animating_ = true;
    y += (1.f - a) * -6.f;

    // Clicking outside closes the list.
    Hit block; block.r = Rc(0, 0, W, H); block.id = Id("popup.dismiss"); block.click = [this] { popupOpen_ = false; };
    AddHit(std::move(block));
    opacity_ = a;
    const R r = Rc(x, y, x + w, y + h);
    Shadow(r, kRadius, 10);
    Round(r, kRadius, theme_.popup);
    Stroke(r, kRadius, theme_.popupStroke);
    const R inner = Rc(x + 4, y + 4, x + w - 4, y + h - 4);
    p.scroll = std::clamp(p.scroll, 0.f, std::max(0.f, float(n) * itemH - (inner.bottom - inner.top)));
    PushClip(inner);
    for (int i = 0; i < n; ++i) {
        const R ir = Rc(inner.left, inner.top + float(i) * itemH - p.scroll, inner.right, inner.top + float(i + 1) * itemH - p.scroll);
        if (ir.bottom < inner.top || ir.top > inner.bottom) continue;
        const uint32_t iid = Id("popup.item", uint32_t(i));
        const bool hot = hot_ == iid || p.hot == i;
        if (i == p.sel) Round(Rc(ir.left, ir.top + 1, ir.right, ir.bottom - 1), kCtrlRadius, theme_.navSelected);
        else if (hot) Round(Rc(ir.left, ir.top + 1, ir.right, ir.bottom - 1), kCtrlRadius, theme_.ctrlHover);
        if (i == p.sel) Round(Rc(ir.left, Mid(ir) - 8, ir.left + 3, Mid(ir) + 8), 1.5f, theme_.accent);
        Text(Rc(ir.left + 14, ir.top, ir.right - 10, ir.bottom), p.items[size_t(i)], Font::Body, theme_.text);
        Hit hi; hi.r = ir; hi.id = iid; hi.cursor = 1;
        const auto pick = p.pick;
        hi.click = [this, pick, i] { popupOpen_ = false; if (pick) pick(i); };
        AddHit(std::move(hi));
    }
    PopClip();
    opacity_ = 1.f;
}

// ================================================================ dialog ==
void MainWindow::PaintDialog(float W, float H) {
    const float a = snapAnims_ ? 1.f : float(std::clamp((NowSec() - dlg_.openedAt) / 0.15, 0.0, 1.0));
    if (a < 1.f) animating_ = true;
    Fill(Rc(0, 0, W, H), 0x000000, theme_.overlayAlpha * a);
    Hit block; block.r = Rc(0, 0, W, H); block.id = Id("dlg.block");
    AddHit(std::move(block));
    opacity_ = a;

    const bool del = dlg_.kind == Dlg::DeleteProfile;
    const float dw = std::min(460.f, W - 32), pad = 24, footerH = 80;
    const float fieldH = 20 + 6 + kCtrlH + 14;                  // label + box + gap
    const float bodyH = del ? 72.f : (3 * fieldH + 36 + (dlg_.error.empty() ? 0.f : 22.f));
    const float dh = pad + 32 + 16 + bodyH + footerH;
    const float x = std::floor((W - dw) / 2), y = std::floor((H - dh) / 2 + (1.f - a) * 10.f);
    const R r = Rc(x, y, x + dw, y + dh);
    Shadow(r, kRadius, 18);
    Round(r, kRadius, theme_.dark ? 0x2B2B2E : 0xFFFFFF);
    const R footer = Rc(x, y + dh - footerH, x + dw, y + dh);
    PushClip(footer);
    Round(r, kRadius, theme_.dark ? 0x202022 : 0xF3F3F5);
    PopClip();
    Fill(Rc(x, footer.top, x + dw, footer.top + 1), theme_.divider);
    Stroke(r, kRadius, theme_.popupStroke);

    const float l = x + pad, rr = x + dw - pad;
    const wchar_t* title = dlg_.kind == Dlg::NewProfile ? L"New profile" : dlg_.kind == Dlg::EditProfile ? L"Edit profile" : L"Delete profile?";
    Text(Rc(l, y + pad, rr, y + pad + 32), title, Font::Subtitle, theme_.text);
    float cy = y + pad + 48;

    if (del) {
        const std::wstring name = selProfile_ > 0 ? profiles_.All()[size_t(selProfile_ - 1)].name : L"";
        Text(Rc(l, cy, rr, cy + 64), L"\x201C" + name + L"\x201D and its settings will be removed. This can\x2019t be undone.",
             Font::Body, theme_.text2, DWRITE_TEXT_ALIGNMENT_LEADING, 1.f, true);
    } else {
        auto label = [&](const wchar_t* s) { Text(Rc(l, cy, rr, cy + 20), s, Font::Body, theme_.text2); cy += 26; };
        label(L"Name");
        TextBox(Id("dlg.title"), Rc(l, cy, rr, cy + kCtrlH), &dlg_.title, L"e.g. My game");
        cy += kCtrlH + 14;
        label(L"Game executable");
        TextBox(Id("dlg.exe"), Rc(l, cy, rr - 96, cy + kCtrlH), &dlg_.exe, L"game.exe");
        Button(Id("dlg.browse"), Rc(rr - 88, cy, rr, cy + kCtrlH), L"Browse", Btn::Standard, [this] {
            std::wstring path;
            if (!BrowseExe(&path)) return;
            const size_t s = path.find_last_of(L"\\/");
            dlg_.exe = s == std::wstring::npos ? path : path.substr(s + 1);
            if (dlg_.title.empty()) {
                dlg_.title = dlg_.exe;
                const size_t dot = dlg_.title.find_last_of(L'.');
                if (dot != std::wstring::npos) dlg_.title.resize(dot);
            }
        });
        cy += kCtrlH + 14;
        label(L"Window title contains (optional)");
        TextBox(Id("dlg.wtitle"), Rc(l, cy, rr, cy + kCtrlH), &dlg_.windowTitle, L"Any title");
        cy += kCtrlH + 14;
        Text(Rc(l, cy, rr - 90, cy + 32), L"Scale automatically", Font::Body, theme_.text);
        Toggle(Id("dlg.auto"), Rc(rr - 100, cy, rr, cy + 32), dlg_.autoScale, [this] { dlg_.autoScale = !dlg_.autoScale; });
        cy += 36;
        if (!dlg_.error.empty()) {
            Glyph(Rc(l, cy, l + 16, cy + 20), gWarning, 12, theme_.danger);
            Text(Rc(l + 22, cy, rr, cy + 20), dlg_.error, Font::Caption, theme_.danger);
        }
    }

    const float by = footer.top + 24, mid = x + dw / 2;
    const wchar_t* primary = dlg_.kind == Dlg::NewProfile ? L"Create" : dlg_.kind == Dlg::EditProfile ? L"Save" : L"Delete";
    Button(Id("dlg.ok"), Rc(l, by, mid - 4, by + kCtrlH), primary, del ? Btn::Danger : Btn::Accent, [this] { SubmitDialog(); });
    Button(Id("dlg.cancel"), Rc(mid + 4, by, rr, by + kCtrlH), L"Cancel", Btn::Standard, [this] { CloseDialog(); });
    opacity_ = 1.f;
}

// =============================================================== tooltip ==
void MainWindow::PaintTooltip(float W, float H) {
    if (!tipId_ || hot_ != tipId_ || tipText_.empty() || dragId_ || popupOpen_ || mouseX_ < 0) return;
    if (NowSec() - tipSince_ < 0.5) return;
    const float maxW = 300;
    const float tw = std::min(Measure(tipText_, Font::Caption), maxW);
    const int lines = std::max(1, int(std::ceil(Measure(tipText_, Font::Caption) / maxW)));
    const float w = tw + 18, h = float(lines) * 16 + 12;
    float x = std::min(mouseX_ + 8, W - 8 - w), y = mouseY_ + 22;
    if (y + h > H - 8) y = mouseY_ - 8 - h;
    const R r = Rc(x, y, x + w, y + h);
    Shadow(r, 4, 6);
    Round(r, 4, theme_.popup);
    Stroke(r, 4, theme_.popupStroke);
    Text(Rc(x + 9, y + 5, x + w - 7, y + h - 4), tipText_, Font::Caption, theme_.text, DWRITE_TEXT_ALIGNMENT_LEADING, 1.f, true);
}

} // namespace fs
