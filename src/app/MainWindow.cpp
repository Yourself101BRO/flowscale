// FlowScale — LS-style control window, fully D2D-rendered (see MainWindow.h).
//
// Painting model: WM_PAINT -> a D2D hwnd render target redraws the whole
// window (background, sidebar, panels, sliders, switches, accent button).
// Native widgets survive only where the OS is genuinely better: the four
// combo boxes (keyboard nav + long lists) and the FPS-cap edit — both
// restyled dark via owner-draw + the DarkMode_CFD theme class.
#include "app/MainWindow.h"
#include "core/Recommend.h"
#include "core/PngWriter.h"
#include "util/Common.h"
#include "util/Log.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <algorithm>

#pragma comment(lib, "uxtheme.lib")

namespace fs {

// ------------------------------------------------------------------ palette --
namespace pal {
    constexpr unsigned Bg      = 0x1B1C21;   // window background
    constexpr unsigned Sidebar = 0x212228;
    constexpr unsigned Panel   = 0x24252B;
    constexpr unsigned Hover   = 0x2D2E35;
    constexpr unsigned PanelIn = 0x2A2B31;   // inset controls (refresh button)
    constexpr unsigned Border  = 0x2F3038;
    constexpr unsigned Accent  = 0x3B82F6;
    constexpr unsigned AccentH = 0x4C8DFF;
    constexpr unsigned Stop    = 0xE5484D;
    constexpr unsigned StopH   = 0xF06065;
    constexpr unsigned Text    = 0xEDEDF0;
    constexpr unsigned Text2   = 0x9A9BA3;
    constexpr unsigned Text3   = 0x6B6C75;
    constexpr unsigned Sel     = 0x28394E;   // selected profile row
    constexpr unsigned Track   = 0x3A3B42;   // slider track / switch off
    constexpr unsigned ComboTx = 0xE4E4E8;
}

// The palette is 0xRRGGBB (Direct2D's ColorF). GDI COLORREF is 0x00BBGGRR:
// convert before handing colours to native controls (CI screenshot showed the
// swapped channels as brown backgrounds).
static constexpr COLORREF Gdi(unsigned rgb) {
    return COLORREF(((rgb >> 16) & 0xFF) | (rgb & 0xFF00) | ((rgb & 0xFF) << 16));
}

// Layout metrics (logical 96-dpi pixels).
namespace lay {
    constexpr int Pad        = 26;   // main column side padding
    constexpr int PanelRad   = 10;
    constexpr int PanelPad   = 16;
    constexpr int FirstPanelY = 84;
    constexpr int TargetH  = 150;
    constexpr int ScaleH   = 228;
    constexpr int FgH      = 258;
    constexpr int OverlayH = 206;
    constexpr int Gap      = 10;
    constexpr int TabsH    = 34;
    constexpr int TitleGap = 18;     // tab panels have no title: content starts this much higher
}

static bool InR(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}
static D2D1_RECT_F RF(const RECT& r) {
    return { float(r.left), float(r.top), float(r.right), float(r.bottom) };
}
static float MapRange(float v, float lo, float hi) { return (v - lo) / (hi - lo); }

// ---------------------------------------------------------------- lifecycle --
bool MainWindow::Create(HINSTANCE hInst, const std::wstring& screenshotPath) {
    inst_ = hInst;
    screenshotPath_ = screenshotPath;

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;                    // everything is D2D-painted
    wc.lpszClassName = kClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    profiles_.Load();
    config_.Load();
    ui_ = config_.defaults;

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r{ 0, 0, kClientW, kClientH };            // 96-dpi size; re-scaled on WM_CREATE
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_APPWINDOW);
    hwnd_ = CreateWindowExW(WS_EX_APPWINDOW, kClass, L"FlowScale", style,
                            CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                            nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    return true;
}

int MainWindow::Run() {
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return static_cast<int>(m.wParam);
}

LRESULT CALLBACK MainWindow::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<MainWindow*>(reinterpret_cast<LPCREATESTRUCTW>(lp)->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    const LRESULT r = self ? self->Handle(h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    return msg == WM_NCCREATE && !self ? DefWindowProcW(h, msg, wp, lp) : r;
}

LRESULT MainWindow::Handle(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        // WM_CREATE runs inside CreateWindowExW — store the hwnd now (children
        // below need a valid parent), then re-scale the window to the real DPI.
        hwnd_ = h;
        dpi_ = GetDpiForWindow(h);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
        RECT r{ 0, 0, Dp(kClientW), Dp(kClientH) };
        AdjustWindowRectEx(&r, style, FALSE, WS_EX_APPWINDOW);
        SetWindowPos(h, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        D2DInit();
        BuildChildren();
        RefreshProfileRows();
        RefreshTargetList();
        SyncComboSelections();
        // Global hotkeys (work while any app has focus):
        RegisterHotkeys();
        SetTimer(h, kTimerStatus, 1000, nullptr);
        SetTimer(h, kTimerDetect, 500, nullptr);
        if (!screenshotPath_.empty()) SetTimer(h, kTimerShot, 1500, nullptr);
        ConfigureAutoStart();
        UpdateStatus();
        return 0;
    }

    case WM_PAINT:
        RTEnsure();
        RTPaint();
        ValidateRect(hwnd_, nullptr);
        return 0;

    case WM_ERASEBKGND:
        return 1;                                          // D2D covers every pixel

    case WM_TIMER:
        if (wp == kTimerCount) CountTick();
        else if (wp == kTimerStatus) UpdateStatus();
        else if (wp == kTimerDetect) OnDetectTick();
        else if (wp == kTimerShot) {
            KillTimer(h, kTimerShot);
            // One image per settings tab: <name>-0.png, <name>-1.png, <name>-2.png.
            std::wstring base = screenshotPath_;
            const size_t dot = base.find_last_of(L'.');
            if (dot != std::wstring::npos) base.resize(dot);
            bool ok = true;
            for (int t = 0; t < 3; ++t) {
                tab_ = t;
                Layout();
                const std::wstring file = base + L"-" + std::to_wstring(t) + L".png";
                const bool one = SaveScreenshot(file);
                LOGI("UI screenshot %ls: %s", file.c_str(), one ? "saved" : "FAILED");
                ok = ok && one;
            }
            PostQuitMessage(ok ? 0 : 2);
        }
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (captureHotkey_ >= 0 && HandleHotkeyCapture(msg, wp)) return 0;
        break;

    case WM_HOTKEY: {
        if (wp == 1) {                                     // start / stop (with countdown)
            if (countdown_) CancelCountdown(L"Start cancelled");
            else if (running_) { StopEngine(); autoStarter_.OnUserStopped(); }
            else BeginCountdown();
        } else if (wp == 2) {                              // cycle frame-gen mode
            ui_.SetFgChoice((ui_.FgChoice() + 1) % Settings::FgChoiceCount());
            building_ = true;
            SyncComboSelections();
            building_ = false;
            ApplySettingsLive();
        } else if (wp == 3) {                              // toggle FPS overlay
            ui_.showHud = !ui_.showHud;
            ApplySettingsLive();
        } else if (wp == 4) {                              // reload user shader
            Engine::I().RequestShaderReload();
        } else if (wp == 5) {                              // record session
            if (recFile_) StopRecording();
            else if (running_) StartRecording();
            else statusText_ = L"Start scaling first, then record";
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_COMMAND: {
        const int id = LOWORD(wp), code = HIWORD(wp);
        if (code == CBN_SELCHANGE && id == IDC_TARGET) {
            AutoMatchProfile();
        } else if (code == CBN_SELCHANGE && id == IDC_GPU) {
            if (!building_) { Settings s; CollectSettings(s); ui_ = s; }
            if (running_) { StopEngine(); StartEngine(); }      // device is recreated on start
        } else if (code == CBN_SELCHANGE && id == IDC_MONITOR) {
            if (!building_) { Settings s; CollectSettings(s); ui_ = s; }
            // The output window lives on one monitor: changing it restarts output.
            if (running_) { StopEngine(); StartEngine(); }
        } else if (code == CBN_SELCHANGE && (id == IDC_ALGO || id == IDC_FGMODE || id == IDC_QUAL ||
                                             id == IDC_SCALEMODE)) {
            if (!building_) {
                Settings s; CollectSettings(s);
                ui_ = s;                                   // keep ui_ the single source of truth
            }
            ApplySettingsLive();
        } else if (id == IDC_FPS_CAP && code == EN_CHANGE) {
            ApplySettingsLive();
        }
        return 0;
    }

    case WM_MEASUREITEM:
        reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = UINT(Dp(24));
        return TRUE;

    case WM_DRAWITEM:
        DrawComboItem(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, Gdi(pal::ComboTx));
        SetBkColor(dc, Gdi(pal::PanelIn));
        return reinterpret_cast<LRESULT>(gdiPanelBrush_);
    }

    case WM_MOUSEMOVE: {
        const int x = short(LOWORD(lp)), y = short(HIWORD(lp));
        if (drag_) { SetSliderFromX(drag_, x); return 0; }
        const int hot = HitTest(x, y);
        if (hot != hover_) { hover_ = hot; InvalidateRect(hwnd_, nullptr, FALSE); }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        const int x = short(LOWORD(lp)), y = short(HIWORD(lp));
        const int hit = HitTest(x, y);
        if (hit >= HIT_SL_SCALE && hit <= HIT_SL_ART) {
            drag_ = hit;
            SetCapture(hwnd_);
            SetSliderFromX(hit, x);
        } else if (hit == HIT_SCALE) {
            if (countdown_) CancelCountdown(L"Start cancelled");
            else if (running_) { StopEngine(); autoStarter_.OnUserStopped(); }
            else BeginCountdown();
        } else if (hit == HIT_REFRESH) {
            RefreshTargetList();
            RefreshMonitorList();
            building_ = true;
            RefreshUserShaders();
            SyncComboSelections();
            building_ = false;
        } else if (hit >= HIT_TAB && hit < HIT_TAB + 3) {
            tab_ = hit - HIT_TAB;
            Layout();
        } else if (hit == HIT_AUTOSETUP) {
            ApplyRecommendedSettings();
        } else if (hit == HIT_PLUS) {
            SaveCurrentAsProfile();
        } else if (hit == HIT_MINUS) {
            DeleteSelectedProfile();
        } else if (hit == HIT_SHADERS) {
            OpenShaderFolder();
        } else if (hit == HIT_SW_HUD) {
            ui_.showHud = !ui_.showHud;
            ApplySettingsLive();
        } else if (hit == HIT_SW_PRED) {
            ui_.predictive = !ui_.predictive;
            ApplySettingsLive();
        } else if (hit == HIT_SW_VRR) {
            ui_.allowTearing = !ui_.allowTearing;
            ApplySettingsLive();
        } else if (hit == HIT_SW_HUDLOCK) {
            ui_.hudProtect = !ui_.hudProtect;
            ApplySettingsLive();
        } else if (hit == HIT_SW_AUTOQ) {
            ui_.autoQuality = !ui_.autoQuality;
            ApplySettingsLive();
        } else if (hit == HIT_SW_AUTOPROF || hit == HIT_SW_AUTOFULL) {
            (hit == HIT_SW_AUTOPROF ? config_.autoStartProfiled : config_.autoStartFullscreen) ^= true;
            ConfigureAutoStart();
            config_.Save();
        } else if (hit == HIT_SW_HDR) {
            ui_.hdrPass = !ui_.hdrPass;
            if (running_) { StopEngine(); StartEngine(); }   // formats change: restart
        } else if (hit == HIT_SW_VCURSOR) {
            ui_.virtualCursor = !ui_.virtualCursor;
            // Cursor hiding/confinement is set up at start: apply by restarting.
            if (running_) { StopEngine(); StartEngine(); }
        } else if (hit >= HIT_HOTKEY && hit < HIT_HOTKEY + int(HotkeyAction::Count)) {
            captureHotkey_ = hit - HIT_HOTKEY;
            statusText_ = std::wstring(L"Press the new shortcut for \x201C") + AppConfig::ActionName(HotkeyAction(captureHotkey_)) +
                          L"\x201D (needs Ctrl, Alt or Win) \x00B7 Esc cancels \x00B7 Backspace clears";
            SetFocus(hwnd_);
        } else if (hit >= HIT_PROFILE && hit < HIT_HOTKEY) {
            SelectProfile(hit - HIT_PROFILE);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONUP:
        if (drag_) { drag_ = 0; ReleaseCapture(); }
        return 0;

    case WM_CAPTURECHANGED:
        drag_ = 0;
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd_, &pt);
            SetCursor(LoadCursorW(nullptr, HitTest(pt.x, pt.y) != HIT_NONE ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case Engine::kMsgEngineExited:
        OnEngineExited();
        return 0;

    case Engine::kMsgEngineRestart:                        // game moved to another monitor
        if (running_ || Engine::I().Running()) { StopEngine(); StartEngine(); }
        return 0;

    case WM_DESTROY:
        KillTimer(h, kTimerStatus);
        KillTimer(h, kTimerCount);
        KillTimer(h, kTimerDetect);
        for (int id = 1; id <= int(HotkeyAction::Count); ++id) UnregisterHotKey(h, id);
        Engine::I().Stop();
        SaveDefaultsIfSelected();
        config_.Save();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// --------------------------------------------------------------- D2D setup --
void MainWindow::D2DInit() {
    ThrowIfFailed(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()),
                  "D2D1CreateFactory");
    ThrowIfFailed(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
                  "DWriteCreateFactory");

    auto mk = [&](float px, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT ta,
                  DWRITE_PARAGRAPH_ALIGNMENT pa) {
        CPtr<IDWriteTextFormat> f;
        ThrowIfFailed(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                                DWRITE_FONT_STRETCH_NORMAL, Dpf(px), L"en-us",
                                                f.GetAddressOf()), "CreateTextFormat");
        f->SetTextAlignment(ta);
        f->SetParagraphAlignment(pa);
        return f;
    };
    fTitle_   = mk(17.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fSection_ = mk(12.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fLabel_   = mk(12.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fSmall_   = mk(12.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fTinyC_   = mk(11.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                   DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fTiny_    = mk(11.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fValue_   = mk(12.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fButton_  = mk(14.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                   DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fCount_   = mk(22.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                   DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    // GDI side: font + dark background brush for the native combo/edit.
    gfont_ = CreateFontW(-int(Dp(13)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    gdiPanelBrush_ = CreateSolidBrush(Gdi(pal::PanelIn));
}

void MainWindow::RTEnsure() {
    if (rt_) return;
    RECT crc{};
    GetClientRect(hwnd_, &crc);
    const D2D1_SIZE_U size{ UINT(crc.right - crc.left), UINT(crc.bottom - crc.top) };
    ThrowIfFailed(d2d_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
                                               D2D1::HwndRenderTargetProperties(hwnd_, size),
                                               rt_.GetAddressOf()),
                  "CreateHwndRenderTarget");
    brushCache_.clear();
}

ID2D1SolidColorBrush* MainWindow::Brush(unsigned rgb, float a) {
    const unsigned key = rgb | (unsigned(a * 255.f) << 24);
    for (auto& kv : brushCache_) if (kv.first == key) return kv.second.Get();
    CPtr<ID2D1SolidColorBrush> b;
    ThrowIfFailed(rt_->CreateSolidColorBrush(D2D1::ColorF(rgb, a), b.GetAddressOf()),
                  "CreateSolidColorBrush");
    brushCache_.push_back({ key, b });
    return b.Get();
}

void MainWindow::FillRound(const RECT& r, float rad, unsigned rgb, float a) {
    rt_->FillRoundedRectangle({ RF(r), rad, rad }, Brush(rgb, a));
}

void MainWindow::Txt(const RECT& r, const wchar_t* s, IDWriteTextFormat* f, unsigned rgb, float a) {
    rt_->DrawTextW(s, UINT32(wcslen(s)), f, RF(r), Brush(rgb, a));
}

void MainWindow::DrawSlider(const RECT& tr, float t, bool hot) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float cy = (tr.top + tr.bottom) / 2.f;
    const RECT line{ tr.left, int(cy - Dpf(2)), tr.right, int(cy + Dpf(2)) };
    FillRound(line, Dpf(2), pal::Track);
    const int fx = tr.left + int(t * float(tr.right - tr.left));
    if (fx > line.left + 2)
        FillRound({ tr.left, line.top, fx, line.bottom }, Dpf(2), hot ? pal::AccentH : pal::Accent);
    const float r = hot ? Dpf(7.5f) : Dpf(6.5f);
    rt_->FillEllipse({ { float(fx), cy }, r, r }, Brush(pal::Text));
}

void MainWindow::DrawSwitch(const RECT& sw, bool on, bool hot) {
    FillRound(sw, Dpf(10), on ? pal::Accent : (hot ? 0x46474F : pal::Track));
    const float cy = (sw.top + sw.bottom) / 2.f;
    const float cx = on ? sw.right - Dpf(10) : sw.left + Dpf(10);
    rt_->FillEllipse({ { cx, cy }, Dpf(6.5f), Dpf(6.5f) }, Brush(pal::Text));
}

void MainWindow::HoverGlyphButton(const RECT& r, const wchar_t* glyph, bool hot) {
    if (hot) FillRound(r, Dpf(6), pal::Hover);
    Txt(r, glyph, fLabel_.Get(), hot ? pal::Text : pal::Text2);
}

void MainWindow::DrawComboItem(const DRAWITEMSTRUCT* di) const {
    static HBRUSH bPanel = CreateSolidBrush(Gdi(pal::PanelIn));
    static HBRUSH bAcc   = CreateSolidBrush(Gdi(pal::Accent));
    const bool picked = (di->itemState & ODS_SELECTED) && !(di->itemState & ODS_COMBOBOXEDIT);
    FillRect(di->hDC, &di->rcItem, picked ? bAcc : bPanel);
    if (di->itemID == UINT(-1)) return;
    wchar_t buf[256]{};
    SendMessageW(di->hwndItem, CB_GETLBTEXT, di->itemID, reinterpret_cast<LPARAM>(buf));
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, picked ? Gdi(0xFFFFFF) : Gdi(pal::ComboTx));
    RECT rc = di->rcItem;
    rc.left += Dp(10);
    ::DrawTextW(di->hDC, buf, -1, &rc, UINT(DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS));
}

// ------------------------------------------------------------------ layout --
void MainWindow::MoveChild(int id, int x, int y, int w, int h) {
    HWND c = GetDlgItem(hwnd_, id);
    if (c) SetWindowPos(c, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void MainWindow::Layout() {
    RECT crc{};
    GetClientRect(hwnd_, &crc);
    const int mx = Dp(kSidebarW) + Dp(lay::Pad);
    const int mw = crc.right - mx - Dp(lay::Pad);
    const int sw = Dp(38);                               // switch width

    geo_.scaleBtn = { mx + mw - Dp(132), Dp(24), mx + mw, Dp(64) };

    int y = Dp(lay::FirstPanelY);
    {   // TARGET
        const int p = y;
        geo_.refresh = { mx + mw - Dp(lay::PanelPad) - Dp(58), p + Dp(38),
                         mx + mw - Dp(lay::PanelPad),          p + Dp(38) + Dp(26) };
        geo_.autoSetup = { mx + mw - Dp(lay::PanelPad) - Dp(58), p + Dp(72),
                           mx + mw - Dp(lay::PanelPad),          p + Dp(72) + Dp(26) };
        MoveChild(IDC_TARGET, mx + Dp(lay::PanelPad), p + Dp(38),
                  mw - 2 * Dp(lay::PanelPad) - Dp(58) - Dp(10), Dp(26));
        MoveChild(IDC_MONITOR, mx + Dp(lay::PanelPad), p + Dp(72),
                  mw - 2 * Dp(lay::PanelPad) - Dp(58) - Dp(10), Dp(26));
        MoveChild(IDC_GPU, mx + Dp(lay::PanelPad), p + Dp(106),
                  mw - 2 * Dp(lay::PanelPad) - Dp(58) - Dp(10), Dp(26));
        y += Dp(lay::TargetH + lay::Gap);
    }
    // Tab strip; the three settings panels share one area below it.
    {
        const int tw = mw / 3;
        for (int i = 0; i < 3; ++i)
            geo_.tabs[i] = { mx + i * tw, y, i == 2 ? mx + mw : mx + (i + 1) * tw, y + Dp(lay::TabsH) };
    }
    const int contentY = y + Dp(lay::TabsH + 8 - lay::TitleGap);
    {   // SCALING
        const int p = contentY;
        geo_.slScale = { mx + Dp(lay::PanelPad), p + Dp(104), mx + mw - Dp(lay::PanelPad), p + Dp(124) };
        geo_.slCas   = { mx + Dp(lay::PanelPad), p + Dp(152), mx + mw - Dp(lay::PanelPad), p + Dp(172) };
        geo_.swHdr   = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(190),
                         mx + mw - Dp(lay::PanelPad),      p + Dp(190) + Dp(20) };
        const int half = (mw - 2 * Dp(lay::PanelPad) - Dp(12)) / 2;
        MoveChild(IDC_ALGO, mx + Dp(lay::PanelPad), p + Dp(48), half, Dp(26));
        MoveChild(IDC_SCALEMODE, mx + Dp(lay::PanelPad) + half + Dp(12), p + Dp(48), half, Dp(26));
        y += Dp(lay::ScaleH + lay::Gap);
    }
    {   // FRAME GENERATION
        const int p = contentY;
        const int half = (mw - 2 * Dp(lay::PanelPad) - Dp(12)) / 2;
        MoveChild(IDC_FGMODE, mx + Dp(lay::PanelPad), p + Dp(48), half, Dp(26));
        MoveChild(IDC_QUAL, mx + Dp(lay::PanelPad) + half + Dp(12), p + Dp(48), half, Dp(26));
        geo_.slRcas = { mx + Dp(lay::PanelPad), p + Dp(104), mx + mw - Dp(lay::PanelPad), p + Dp(124) };
        geo_.slArt  = { mx + Dp(lay::PanelPad), p + Dp(152), mx + mw - Dp(lay::PanelPad), p + Dp(172) };
        geo_.swPred = { mx + Dp(lay::PanelPad) + half - sw, p + Dp(184),
                        mx + Dp(lay::PanelPad) + half,      p + Dp(184) + Dp(20) };
        geo_.swVrr  = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(184),
                        mx + mw - Dp(lay::PanelPad),      p + Dp(184) + Dp(20) };
        geo_.swHudLock = { mx + Dp(lay::PanelPad) + half - sw, p + Dp(216),
                           mx + Dp(lay::PanelPad) + half,      p + Dp(216) + Dp(20) };
        geo_.swAutoQ   = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(216),
                           mx + mw - Dp(lay::PanelPad),      p + Dp(216) + Dp(20) };
        y += Dp(lay::FgH + lay::Gap);
    }
    {   // OUTPUT & AUTOMATION
        const int p = contentY;
        geo_.swHud = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(36),
                       mx + mw - Dp(lay::PanelPad),      p + Dp(36) + Dp(20) };
        MoveChild(IDC_FPS_CAP, mx + mw - Dp(lay::PanelPad) - Dp(70), p + Dp(68), Dp(70), Dp(22));
        geo_.swVCursor = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(104),
                           mx + mw - Dp(lay::PanelPad),      p + Dp(104) + Dp(20) };
        geo_.swAutoProf = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(136),
                            mx + mw - Dp(lay::PanelPad),      p + Dp(136) + Dp(20) };
        geo_.swAutoFull = { mx + mw - Dp(lay::PanelPad) - sw, p + Dp(168),
                            mx + mw - Dp(lay::PanelPad),      p + Dp(168) + Dp(20) };
    }
    // Only the active tab's controls exist: hide the others' native children
    // and clear their hit rectangles.
    auto showFor = [&](int id, int t) { ShowWindow(GetDlgItem(hwnd_, id), tab_ == t ? SW_SHOWNA : SW_HIDE); };
    showFor(IDC_ALGO, 0); showFor(IDC_SCALEMODE, 0);
    showFor(IDC_FGMODE, 1); showFor(IDC_QUAL, 1);
    showFor(IDC_FPS_CAP, 2);
    if (tab_ != 0) { geo_.slScale = geo_.slCas = geo_.swHdr = RECT{}; }
    if (tab_ != 1) { geo_.slRcas = geo_.slArt = geo_.swPred = geo_.swVrr = geo_.swHudLock = geo_.swAutoQ = RECT{}; }
    if (tab_ != 2) { geo_.swHud = geo_.swVCursor = geo_.swAutoProf = geo_.swAutoFull = RECT{}; }

    // sidebar profile rows
    geo_.profileRows.assign(profileNames_.size(), RECT{});
    int py = Dp(120);
    for (auto& r : geo_.profileRows) {
        r = { Dp(20), py, Dp(kSidebarW) - Dp(20), py + Dp(34) };
        py += Dp(38);
    }
    // sidebar header buttons + bottom
    geo_.plus  = { Dp(kSidebarW) - Dp(20) - Dp(24), Dp(84), Dp(kSidebarW) - Dp(20), Dp(84) + Dp(24) };
    geo_.minus = { geo_.plus.left - Dp(30),          Dp(84), geo_.plus.left - Dp(6),  Dp(84) + Dp(24) };
    geo_.shaders = { Dp(20), crc.bottom - Dp(64), Dp(kSidebarW) - Dp(20), crc.bottom - Dp(34) };
    {
        const int by = crc.bottom - Dp(176);
        for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i)
            geo_.hotkeyRows[i] = { Dp(20), by + int(i) * Dp(20) - Dp(2), Dp(kSidebarW) - Dp(12), by + int(i) * Dp(20) + Dp(17) };
    }
}

void MainWindow::BuildChildren() {
    auto mk = [&](const wchar_t* cls, DWORD extra, int id) {
        HWND c = CreateWindowExW(0, cls, nullptr, WS_CHILD | WS_VISIBLE | extra,
                                 0, 0, 10, 10, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), inst_, nullptr);
        if (c) {
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(gfont_), TRUE);
            SetWindowTheme(c, L"DarkMode_CFD", nullptr);
        }
    };
    const DWORD combo = DWORD(CBS_DROPDOWNLIST) | DWORD(CBS_OWNERDRAWFIXED) | DWORD(CBS_HASSTRINGS);
    mk(L"COMBOBOX", combo | DWORD(WS_VSCROLL), IDC_TARGET);
    mk(L"COMBOBOX", combo, IDC_MONITOR);
    mk(L"COMBOBOX", combo, IDC_GPU);
    mk(L"COMBOBOX", combo | DWORD(WS_VSCROLL), IDC_ALGO);
    mk(L"COMBOBOX", combo, IDC_SCALEMODE);
    mk(L"COMBOBOX", combo, IDC_FGMODE);
    mk(L"COMBOBOX", combo, IDC_QUAL);
    mk(L"EDIT", DWORD(WS_BORDER) | DWORD(ES_CENTER) | DWORD(ES_NUMBER), IDC_FPS_CAP);
    SetDlgItemTextW(hwnd_, IDC_FPS_CAP, L"0");

    RefreshUserShaders();
    RefreshMonitorList();
    RefreshGpuList();
    for (int m = 0; m <= 3; ++m)
        ComboBox_AddString(GetDlgItem(hwnd_, IDC_SCALEMODE), Settings::ScaleModeName(ScaleMode(m)));
    for (int m = 0; m < Settings::FgChoiceCount(); ++m)
        ComboBox_AddString(GetDlgItem(hwnd_, IDC_FGMODE), Settings::FgChoiceName(m));
    for (int q = 0; q <= 2; ++q)
        ComboBox_AddString(GetDlgItem(hwnd_, IDC_QUAL), Settings::FgQualityName(FgQuality(q)));
}

// ---------------------------------------------------------------- painting --
void MainWindow::RTPaint() {
    rt_->BeginDraw();
    D2D1_COLOR_F bg = D2D1::ColorF(pal::Bg);
    rt_->Clear(&bg);
    PaintSidebar();
    PaintMain();
    if (FAILED(rt_->EndDraw())) rt_.Reset();             // device lost: recreate next frame
}

void MainWindow::PaintSidebar() {
    RECT crc{};
    GetClientRect(hwnd_, &crc);
    const int W = Dp(kSidebarW);
    FillRound({ 0, 0, W, crc.bottom }, 0, pal::Sidebar);
    rt_->DrawLine({ float(W) + .5f, 0 }, { float(W) + .5f, float(crc.bottom) }, Brush(pal::Border), 1.f);

    // logo block
    const RECT logo{ Dp(24), Dp(20), Dp(24) + Dp(28), Dp(20) + Dp(28) };
    FillRound(logo, Dpf(8), pal::Accent);
    Txt(logo, L"F", fButton_.Get(), pal::Text);
    Txt({ Dp(24) + Dp(38), Dp(18), W - Dp(12), Dp(42) }, L"FlowScale", fTitle_.Get(), pal::Text);
    Txt({ Dp(24) + Dp(38), Dp(44), W - Dp(12), Dp(60) }, L"v" FS_VERSION, fTiny_.Get(), pal::Text3);

    // profiles caption + add/delete
    Txt({ Dp(24), Dp(88), geo_.minus.left, Dp(106) }, L"PROFILES", fTiny_.Get(), pal::Text3);
    HoverGlyphButton(geo_.plus, L"+", hover_ == HIT_PLUS);
    HoverGlyphButton(geo_.minus, L"\x2013", hover_ == HIT_MINUS);

    // profile rows
    for (size_t i = 0; i < geo_.profileRows.size(); ++i) {
        const RECT& r = geo_.profileRows[i];
        if (r.bottom > crc.bottom - Dp(192)) break;      // keep legend visible
        const bool sel = int(i) == selProfile_;
        if (sel)                         FillRound(r, Dpf(8), pal::Sel);
        else if (hover_ == HIT_PROFILE + int(i)) FillRound(r, Dpf(8), pal::Hover);
        Txt({ r.left + Dp(12), r.top, r.right - Dp(8), r.bottom },
            profileNames_[i].c_str(), fLabel_.Get(), sel ? pal::Text : pal::Text2);
    }

    // hotkeys legend
    const int by = crc.bottom - Dp(176);
    rt_->DrawLine({ float(Dp(20)), float(by - Dp(12)) },
                  { float(W - Dp(20)), float(by - Dp(12)) }, Brush(pal::Border), 1.f);
    for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i) {
        const RECT& r = geo_.hotkeyRows[i];
        const bool capturing = captureHotkey_ == int(i);
        if (capturing) FillRound(r, Dpf(6), pal::Sel);
        else if (hover_ == HIT_HOTKEY + int(i)) FillRound(r, Dpf(6), pal::Hover);
        std::wstring line = capturing ? std::wstring(L"press keys\x2026") : HotkeyToText(config_.hotkeys[i]);
        if (!capturing && config_.hotkeys[i].Valid() && !hotkeyRegistered_[i]) line += L" (in use)";
        Txt({ r.left + Dp(4), r.top + Dp(1), r.left + Dp(104), r.bottom }, line.c_str(), fTiny_.Get(),
            capturing ? pal::Text : (hotkeyRegistered_[i] ? pal::Text2 : pal::Stop));
        Txt({ r.left + Dp(106), r.top + Dp(1), r.right, r.bottom }, AppConfig::ActionName(HotkeyAction(i)),
            fTiny_.Get(), pal::Text3);
    }

    // shader folder row
    if (hover_ == HIT_SHADERS) FillRound(geo_.shaders, Dpf(8), pal::Hover);
    Txt({ geo_.shaders.left + Dp(12), geo_.shaders.top, geo_.shaders.right, geo_.shaders.bottom },
        L"Open shader folder", fLabel_.Get(), pal::Text2);
}

void MainWindow::PaintMain() {
    RECT crc{};
    GetClientRect(hwnd_, &crc);
    const int mx = Dp(kSidebarW) + Dp(lay::Pad);
    const int mw = crc.right - mx - Dp(lay::Pad);

    // header: profile name + status
    const int ti = std::clamp(selProfile_, 0, int(profileNames_.size()) - 1);
    Txt({ mx, Dp(22), mx + mw - Dp(160), Dp(46) }, profileNames_[ti].c_str(), fTitle_.Get(), pal::Text);
    Txt({ mx, Dp(48), mx + mw - Dp(160), Dp(68) }, statusText_.c_str(), fSmall_.Get(), pal::Text2);

    // accent SCALE / countdown / STOP button
    const bool hot = hover_ == HIT_SCALE;
    const unsigned bg = (running_ || countdown_) ? (hot ? pal::StopH : pal::Stop)
                                                 : (hot ? pal::AccentH : pal::Accent);
    FillRound(geo_.scaleBtn, Dpf(8), bg);
    if (countdown_ > 0) {
        Txt(geo_.scaleBtn, std::to_wstring(countdown_).c_str(), fCount_.Get(), pal::Text);
    } else if (running_) {
        Txt(geo_.scaleBtn, L"STOP", fButton_.Get(), pal::Text);
    } else {
        Txt(geo_.scaleBtn, L"SCALE", fButton_.Get(), pal::Text);
    }

    auto panel = [&](int y, int h, const wchar_t* title) {
        const RECT r{ mx, y, mx + mw, y + h };
        FillRound(r, Dpf(lay::PanelRad), pal::Panel);
        rt_->DrawRoundedRectangle({ RF(r), Dpf(lay::PanelRad), Dpf(lay::PanelRad) },
                                  Brush(pal::Border), 1.f);
        if (title && *title)
            Txt({ mx + Dp(lay::PanelPad), y + Dp(12), mx + mw - Dp(lay::PanelPad), y + Dp(30) },
                title, fSection_.Get(), pal::Text);
    };
    auto caption = [&](int x, int y, int w, const wchar_t* s) {
        Txt({ x, y, x + w, y + Dp(16) }, s, fTiny_.Get(), pal::Text3);
    };

    int y = Dp(lay::FirstPanelY);

    // ---- TARGET ----
    panel(y, Dp(lay::TargetH), L"TARGET");
    {
        const bool hotR = hover_ == HIT_REFRESH;
        FillRound(geo_.refresh, Dpf(6), hotR ? pal::Hover : pal::PanelIn);
        Txt(geo_.refresh, L"REFRESH", fTinyC_.Get(), hotR ? pal::Text : pal::Text2);
        const bool hotA = hover_ == HIT_AUTOSETUP;
        FillRound(geo_.autoSetup, Dpf(6), hotA ? pal::AccentH : pal::Accent);
        Txt(geo_.autoSetup, L"AUTO", fTinyC_.Get(), pal::Text);
    }
    y += Dp(lay::TargetH + lay::Gap);

    // ---- tabs ----
    {
        static const wchar_t* names[3] = { L"SCALING", L"FRAME GENERATION", L"OUTPUT & AUTOMATION" };
        const RECT strip{ geo_.tabs[0].left, geo_.tabs[0].top, geo_.tabs[2].right, geo_.tabs[0].bottom };
        FillRound(strip, Dpf(8), pal::Panel);
        for (int i = 0; i < 3; ++i) {
            RECT r = geo_.tabs[i];
            InflateRect(&r, -Dp(3), -Dp(3));
            if (tab_ == i) FillRound(r, Dpf(6), pal::Accent);
            else if (hover_ == HIT_TAB + i) FillRound(r, Dpf(6), pal::Hover);
            Txt(r, names[i], fTinyC_.Get(), tab_ == i ? pal::Text : pal::Text2);
        }
    }
    y += Dp(lay::TabsH + 8 - lay::TitleGap);
    const int contentY = y;

    // ---- SCALING ----
    if (tab_ == 0) {
    panel(y + Dp(lay::TitleGap), Dp(lay::ScaleH - lay::TitleGap), nullptr);   // the tab names it
    {
        const int p = y;
        const int half = (mw - 2 * Dp(lay::PanelPad) - Dp(12)) / 2;
        caption(mx + Dp(lay::PanelPad), p + Dp(30), half, L"Algorithm");
        caption(mx + Dp(lay::PanelPad) + half + Dp(12), p + Dp(30), half, L"Fit to screen");
        wchar_t v[32];
        swprintf_s(v, L"%.2f\x00D7", double(ui_.scaleFactor));
        caption(mx + Dp(lay::PanelPad), p + Dp(84), mw / 2,
                ui_.scaleMode == ScaleMode::Custom ? L"Scale factor" : L"Scale factor (Custom mode only)");
        Txt({ geo_.slScale.left, p + Dp(84), geo_.slScale.right, p + Dp(100) }, v, fValue_.Get(), pal::Text2);
        DrawSlider(geo_.slScale, MapRange(ui_.scaleFactor, 0.25f, 4.0f), hover_ == HIT_SL_SCALE || drag_ == HIT_SL_SCALE);

        swprintf_s(v, L"%d%%", int(ui_.casAmount * 100.f + 0.5f));
        caption(mx + Dp(lay::PanelPad), p + Dp(132), mw / 2, L"Sharpen before scale (CAS)");
        Txt({ geo_.slCas.left, p + Dp(132), geo_.slCas.right, p + Dp(148) }, v, fValue_.Get(), pal::Text2);
        DrawSlider(geo_.slCas, ui_.casAmount, hover_ == HIT_SL_CAS || drag_ == HIT_SL_CAS);
        Txt({ mx + Dp(lay::PanelPad), p + Dp(188), geo_.swHdr.left - Dp(10), p + Dp(210) },
            L"HDR output (FP16 scRGB, needs Windows HDR on)", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swHdr, ui_.hdrPass, hover_ == HIT_SW_HDR);
    }
    }

    // ---- FRAME GENERATION ----
    y = contentY;
    if (tab_ == 1) {
    panel(y + Dp(lay::TitleGap), Dp(lay::FgH - lay::TitleGap), nullptr);
    {
        const int p = y;
        const int half = (mw - 2 * Dp(lay::PanelPad) - Dp(12)) / 2;
        caption(mx + Dp(lay::PanelPad), p + Dp(30), half, L"Mode");
        caption(mx + Dp(lay::PanelPad) + half + Dp(12), p + Dp(30), half,
                ui_.autoQuality ? L"Flow quality (max, auto)" : L"Flow quality");

        wchar_t v[32];
        swprintf_s(v, L"%d%%", int(ui_.rcasAmount * 100.f + 0.5f));
        caption(mx + Dp(lay::PanelPad), p + Dp(84), mw / 2, L"Sharpen after scaling (RCAS)");
        Txt({ geo_.slRcas.left, p + Dp(84), geo_.slRcas.right, p + Dp(100) }, v, fValue_.Get(), pal::Text2);
        DrawSlider(geo_.slRcas, ui_.rcasAmount, hover_ == HIT_SL_RCAS || drag_ == HIT_SL_RCAS);

        swprintf_s(v, L"%d%%", int(ui_.artifactSuppression * 100.f + 0.5f));
        caption(mx + Dp(lay::PanelPad), p + Dp(132), mw / 2, L"Artifact suppression");
        Txt({ geo_.slArt.left, p + Dp(132), geo_.slArt.right, p + Dp(148) }, v, fValue_.Get(), pal::Text2);
        DrawSlider(geo_.slArt, ui_.artifactSuppression, hover_ == HIT_SL_ART || drag_ == HIT_SL_ART);

        Txt({ mx + Dp(lay::PanelPad), p + Dp(182), geo_.swPred.left - Dp(8), p + Dp(204) },
            L"Predictive motion", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swPred, ui_.predictive, hover_ == HIT_SW_PRED);
        Txt({ mx + mw / 2 + Dp(12), p + Dp(182), geo_.swVrr.left - Dp(8), p + Dp(204) },
            L"VRR / allow tearing", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swVrr, ui_.allowTearing, hover_ == HIT_SW_VRR);
        Txt({ mx + Dp(lay::PanelPad), p + Dp(214), geo_.swHudLock.left - Dp(8), p + Dp(236) },
            L"Protect HUD / text", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swHudLock, ui_.hudProtect, hover_ == HIT_SW_HUDLOCK);
        Txt({ mx + mw / 2 + Dp(12), p + Dp(214), geo_.swAutoQ.left - Dp(8), p + Dp(236) },
            L"Auto quality (GPU budget)", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swAutoQ, ui_.autoQuality, hover_ == HIT_SW_AUTOQ);
    }
    }

    // ---- OUTPUT & AUTOMATION ----
    y = contentY;
    if (tab_ == 2) {
    panel(y + Dp(lay::TitleGap), Dp(lay::OverlayH - lay::TitleGap), nullptr);
    {
        const int p = y;
        Txt({ mx + Dp(lay::PanelPad), p + Dp(34), geo_.swHud.left - Dp(10), p + Dp(58) },
            L"Performance overlay (real / generated fps, latency, GPU)", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swHud, ui_.showHud, hover_ == HIT_SW_HUD);
        caption(mx + Dp(lay::PanelPad), p + Dp(70), mw - Dp(120),
                L"Output FPS cap / Adaptive target (0 = display refresh)");
        Txt({ mx + Dp(lay::PanelPad), p + Dp(102), geo_.swVCursor.left - Dp(10), p + Dp(124) },
            L"Virtual cursor for windowed games (experimental)", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swVCursor, ui_.virtualCursor, hover_ == HIT_SW_VCURSOR);
        Txt({ mx + Dp(lay::PanelPad), p + Dp(134), geo_.swAutoProf.left - Dp(10), p + Dp(156) },
            L"Auto-start for games with a saved profile", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swAutoProf, config_.autoStartProfiled, hover_ == HIT_SW_AUTOPROF);
        Txt({ mx + Dp(lay::PanelPad), p + Dp(166), geo_.swAutoFull.left - Dp(10), p + Dp(188) },
            L"Auto-start for any borderless / fullscreen game", fLabel_.Get(), pal::Text2);
        DrawSwitch(geo_.swAutoFull, config_.autoStartFullscreen, hover_ == HIT_SW_AUTOFULL);
    }
    }
}

// ------------------------------------------------------------ interaction --
int MainWindow::HitTest(int x, int y) const {
    if (InR(geo_.scaleBtn, x, y)) return HIT_SCALE;
    if (InR(geo_.refresh, x, y))  return HIT_REFRESH;
    for (int i = 0; i < 3; ++i) if (InR(geo_.tabs[i], x, y)) return HIT_TAB + i;
    if (InR(geo_.autoSetup, x, y)) return HIT_AUTOSETUP;
    if (InR(geo_.plus, x, y))     return HIT_PLUS;
    if (InR(geo_.minus, x, y))    return HIT_MINUS;
    if (InR(geo_.shaders, x, y))  return HIT_SHADERS;
    for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i)
        if (InR(geo_.hotkeyRows[i], x, y)) return HIT_HOTKEY + int(i);
    if (InR(geo_.slScale, x, y))  return HIT_SL_SCALE;
    if (InR(geo_.slCas, x, y))    return HIT_SL_CAS;
    if (InR(geo_.slRcas, x, y))   return HIT_SL_RCAS;
    if (InR(geo_.slArt, x, y))    return HIT_SL_ART;
    if (InR(geo_.swHud, x, y))    return HIT_SW_HUD;
    if (InR(geo_.swPred, x, y))   return HIT_SW_PRED;
    if (InR(geo_.swVrr, x, y))    return HIT_SW_VRR;
    if (InR(geo_.swHudLock, x, y)) return HIT_SW_HUDLOCK;
    if (InR(geo_.swAutoQ, x, y))  return HIT_SW_AUTOQ;
    if (InR(geo_.swVCursor, x, y)) return HIT_SW_VCURSOR;
    if (InR(geo_.swHdr, x, y))     return HIT_SW_HDR;
    if (InR(geo_.swAutoProf, x, y)) return HIT_SW_AUTOPROF;
    if (InR(geo_.swAutoFull, x, y)) return HIT_SW_AUTOFULL;
    RECT crc{};
    GetClientRect(hwnd_, &crc);                          // same cutoff as PaintSidebar
    for (size_t i = 0; i < geo_.profileRows.size(); ++i) {
        if (geo_.profileRows[i].bottom > crc.bottom - Dp(192)) break;
        if (InR(geo_.profileRows[i], x, y)) return HIT_PROFILE + int(i);
    }
    return HIT_NONE;
}

float MainWindow::SliderT(const RECT& track, int x) const {
    const float w = float(track.right - track.left);
    return std::clamp((float(x - track.left)) / w, 0.0f, 1.0f);
}

void MainWindow::SetSliderFromX(int hit, int x) {
    switch (hit) {
    case HIT_SL_SCALE: {
        const float t = SliderT(geo_.slScale, x);
        ui_.scaleFactor = 0.25f + t * (4.0f - 0.25f);
        break;
    }
    case HIT_SL_CAS:  ui_.casAmount = SliderT(geo_.slCas, x); break;
    case HIT_SL_RCAS: ui_.rcasAmount = SliderT(geo_.slRcas, x); break;
    case HIT_SL_ART:  ui_.artifactSuppression = SliderT(geo_.slArt, x); break;
    default: return;
    }
    ApplySettingsLive();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// --------------------------------------------------------------- data glue --
void MainWindow::SyncComboSelections() {
    int algoIdx = int(ui_.algo);
    if (ui_.algo == ScaleAlgo::UserShader) {
        algoIdx = int(ScaleAlgo::Lanczos3);              // shader missing: fall back visibly
        for (size_t i = 0; i < userShaders_.size(); ++i)
            if (_wcsicmp(userShaders_[i].c_str(), ui_.userShaderName.c_str()) == 0) algoIdx = kBuiltinAlgos + int(i);
    }
    ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_ALGO), algoIdx);
    ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_SCALEMODE), int(ui_.scaleMode));
    {
        int mi = 0;
        for (size_t i = 0; i < monitors_.size(); ++i)
            if (!ui_.outputMonitor.empty() && _wcsicmp(monitors_[i].device.c_str(), ui_.outputMonitor.c_str()) == 0) mi = int(i) + 1;
        ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_MONITOR), mi);
        int gi = 0;
        for (size_t i = 0; i < adapters_.size(); ++i)
            if (!ui_.gpuAdapter.empty() && adapters_[i].key == ui_.gpuAdapter) gi = int(i) + 1;
        ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_GPU), gi);
    }
    ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_FGMODE), ui_.FgChoice());
    ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_QUAL), int(ui_.fgQuality));
    SetDlgItemInt(hwnd_, IDC_FPS_CAP, UINT(std::max(0, ui_.fpsCap)), FALSE);
}

void MainWindow::CollectSettings(Settings& s) const {
    s = ui_;
    const int a  = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_ALGO));
    const int sm = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_SCALEMODE));
    const int m  = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_FGMODE));
    const int q  = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_QUAL));
    if (a >= 0 && a < kBuiltinAlgos) { s.algo = ScaleAlgo(a); }
    else if (a >= kBuiltinAlgos && a - kBuiltinAlgos < int(userShaders_.size())) {
        s.algo = ScaleAlgo::UserShader;
        s.userShaderName = userShaders_[size_t(a - kBuiltinAlgos)];
    }
    if (sm >= 0) s.scaleMode = ScaleMode(sm);
    {
        const int mi = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_MONITOR));
        s.outputMonitor = (mi > 0 && mi - 1 < int(monitors_.size())) ? monitors_[size_t(mi - 1)].device : std::wstring{};
        const int gi = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_GPU));
        s.gpuAdapter = (gi > 0 && gi - 1 < int(adapters_.size())) ? adapters_[size_t(gi - 1)].key : std::wstring{};
    }
    if (m >= 0) s.SetFgChoice(m);
    if (q >= 0) s.fgQuality = FgQuality(q);
    s.fpsCap = std::clamp(int(GetDlgItemInt(hwnd_, IDC_FPS_CAP, nullptr, FALSE)), 0, 1000);
    s.targetHwnd = nullptr;
}

void MainWindow::RefreshUserShaders() {
    HWND c = GetDlgItem(hwnd_, IDC_ALGO);
    ComboBox_ResetContent(c);
    for (int a = 0; a < kBuiltinAlgos; ++a) ComboBox_AddString(c, Settings::AlgoName(ScaleAlgo(a)));
    userShaders_.clear();
    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = ShaderDir() + L"\\user\\*.hlsl";
    HANDLE f = FindFirstFileW(pattern.c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (_wcsicmp(fd.cFileName, L"user_template.hlsl") == 0) continue;
            userShaders_.push_back(fd.cFileName);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    for (const auto& n : userShaders_) ComboBox_AddString(c, (L"User: " + n).c_str());
}

void MainWindow::RefreshMonitorList() {
    HWND c = GetDlgItem(hwnd_, IDC_MONITOR);
    ComboBox_ResetContent(c);
    monitors_ = Engine::EnumerateMonitors();
    ComboBox_AddString(c, L"Output: same monitor as the game (follows it)");
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const auto& m = monitors_[i];
        wchar_t buf[160];
        swprintf_s(buf, L"Output: display %zu  %ux%u%ls", i + 1, m.width, m.height, m.primary ? L"  (primary)" : L"");
        ComboBox_AddString(c, buf);
    }
}

void MainWindow::RefreshGpuList() {
    HWND c = GetDlgItem(hwnd_, IDC_GPU);
    ComboBox_ResetContent(c);
    adapters_ = Device::EnumerateAdapters();
    ComboBox_AddString(c, L"Processing GPU: automatic (fastest)");
    for (const auto& a : adapters_) {
        wchar_t buf[200];
        swprintf_s(buf, L"Processing GPU: %ls (%.1f GB)", a.key.c_str(), double(a.vramBytes) / (1024.0 * 1024.0 * 1024.0));
        ComboBox_AddString(c, buf);
    }
}

void MainWindow::SaveDefaultsIfSelected() {
    if (selProfile_ != 0) return;
    Settings s;
    CollectSettings(s);
    s.targetHwnd = nullptr; s.targetTitle.clear(); s.targetExe.clear();
    config_.defaults = s;
}

void MainWindow::RegisterHotkeys() {
    for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i) {
        UnregisterHotKey(hwnd_, int(i) + 1);
        hotkeyRegistered_[i] = false;
        const Hotkey& k = config_.hotkeys[i];
        if (k.Valid())
            hotkeyRegistered_[i] = RegisterHotKey(hwnd_, int(i) + 1, k.mods | MOD_NOREPEAT, k.vk) != FALSE;
    }
    hotkeyWarning_.clear();
    for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i)
        if (config_.hotkeys[i].Valid() && !hotkeyRegistered_[i])
            hotkeyWarning_ += (hotkeyWarning_.empty() ? L"Shortcut already used by another app: " : L", ") +
                              HotkeyToText(config_.hotkeys[i]);
}

bool MainWindow::HandleHotkeyCapture(UINT msg, WPARAM wp) {
    (void)msg;
    const UINT vk = UINT(wp);
    if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN) return true;   // wait for the key
    const int idx = captureHotkey_;
    captureHotkey_ = -1;
    if (vk == VK_ESCAPE) { statusText_ = L"Shortcut unchanged"; InvalidateRect(hwnd_, nullptr, FALSE); return true; }
    Hotkey k;
    if (vk != VK_BACK) {
        k.vk = vk;
        if (GetKeyState(VK_CONTROL) & 0x8000) k.mods |= Hotkey::kCtrl;
        if (GetKeyState(VK_MENU) & 0x8000)    k.mods |= Hotkey::kAlt;
        if (GetKeyState(VK_SHIFT) & 0x8000)   k.mods |= Hotkey::kShift;
        if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) k.mods |= Hotkey::kWin;
        if (!IsSafeGlobalHotkey(k)) {
            statusText_ = L"A global shortcut needs Ctrl, Alt or Win \x2014 unchanged";
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
        for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i)
            if (int(i) != idx && config_.hotkeys[i] == k) {
                statusText_ = HotkeyToText(k) + L" is already used for \x201C" + AppConfig::ActionName(HotkeyAction(i)) + L"\x201D";
                InvalidateRect(hwnd_, nullptr, FALSE);
                return true;
            }
    }
    config_.hotkeys[size_t(idx)] = k;                      // Backspace -> unassigned
    RegisterHotkeys();
    config_.Save();
    statusText_ = std::wstring(AppConfig::ActionName(HotkeyAction(idx))) + L": " + HotkeyToText(k) +
                  (k.Valid() && !hotkeyRegistered_[size_t(idx)] ? L" \x2014 already used by another app" : L"");
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void MainWindow::ApplyRecommendedSettings() {
    HardwareInfo hw;
    // GPU: the selected processing GPU, else the first (high-performance) one.
    if (!adapters_.empty()) {
        const AdapterInfo* a = &adapters_[0];
        for (const auto& x : adapters_) if (!ui_.gpuAdapter.empty() && x.key == ui_.gpuAdapter) a = &x;
        hw.gpuName = a->name; hw.vramBytes = a->vramBytes; hw.vendorId = a->vendorId;
    }
    // Monitor: the chosen output monitor, else the one holding the selected window.
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    HWND target = (sel >= 0 && sel < int(targets_.size())) ? targets_[size_t(sel)].hwnd : nullptr;
    HMONITOR mon = target ? MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    for (const auto& m : monitors_) if (!ui_.outputMonitor.empty() && m.device == ui_.outputMonitor) mon = m.handle;
    MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        hw.monitorW = uint32_t(mi.rcMonitor.right - mi.rcMonitor.left);
        hw.monitorH = uint32_t(mi.rcMonitor.bottom - mi.rcMonitor.top);
        DEVMODEW dm{}; dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            hw.refreshHz = double(dm.dmDisplayFrequency);
    }
    {
        CPtr<IDXGIFactory2> f;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(f.GetAddressOf())))) hw.monitorHdr = Presenter::MonitorIsHdr(f.Get(), mon);
    }
    // Source: the selected window's captured size; fps if FlowScale is running.
    if (target && target != GetShellWindow()) {
        RECT fb{};
        if (SUCCEEDED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof(fb)))) {
            hw.sourceW = uint32_t(std::max(0L, fb.right - fb.left));
            hw.sourceH = uint32_t(std::max(0L, fb.bottom - fb.top));
        }
    }
    if (running_) hw.sourceFps = Engine::I().stats.Snapshot().srcFps;

    Settings cur; CollectSettings(cur);
    const bool hdrBefore = cur.hdrPass;
    const Recommendation rec = RecommendSettings(hw, cur);
    ui_ = rec.settings;
    building_ = true;
    SyncComboSelections();
    building_ = false;
    for (const auto& why : rec.reasons) LOGI("auto-setup: %ls", why.c_str());
    std::wstring msg = L"Auto-setup applied";
    for (size_t i = 0; i < rec.reasons.size() && i < 3; ++i) msg += L" \x00B7 " + rec.reasons[i];
    statusText_ = msg;
    if (running_ && ui_.hdrPass != hdrBefore) { StopEngine(); StartEngine(); statusText_ = msg; }
    else ApplySettingsLive();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::SaveScreenshot(const std::wstring& path) {
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    HDC wdc = GetDC(hwnd_);
    HDC mem = CreateCompatibleDC(wdc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        // RENDERFULLCONTENT includes Direct2D/DirectComposition content.
        ok = PrintWindow(hwnd_, mem, PW_CLIENTONLY | PW_RENDERFULLCONTENT) != FALSE;
        GdiFlush();
        if (ok) {
            std::vector<uint8_t> rgba(size_t(w) * h * 4);
            const uint8_t* s = static_cast<const uint8_t*>(bits);
            for (size_t i = 0; i < size_t(w) * h; ++i) {
                rgba[i * 4 + 0] = s[i * 4 + 2]; rgba[i * 4 + 1] = s[i * 4 + 1];
                rgba[i * 4 + 2] = s[i * 4 + 0]; rgba[i * 4 + 3] = 255;
            }
            ok = png::WriteFile(WideToUtf8(path), png::EncodeRgba(rgba.data(), uint32_t(w), uint32_t(h)));
        }
        SelectObject(mem, old);
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(hwnd_, wdc);
    return ok;
}

static double NowSeconds() {
    LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return double(c.QuadPart) / double(f.QuadPart);
}

void MainWindow::StartRecording() {
    const std::wstring dir = AppDataDir() + L"\\sessions";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME st{}; GetLocalTime(&st);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring game;
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    if (sel >= 0 && sel < int(targets_.size())) game = targets_[size_t(sel)].exe;
    for (auto& c : game) if (c == L'\\' || c == L'/' || c == L':' || c == L'.') c = L'_';
    recPath_ = dir + L"\\" + stamp + (game.empty() ? L"" : L"-" + game) + L".csv";
    if (_wfopen_s(&recFile_, recPath_.c_str(), L"wb") != 0 || !recFile_) {
        recFile_ = nullptr;
        statusText_ = L"Could not create " + recPath_;
        return;
    }
    // Context first (as comment lines), then the header.
    Settings s; CollectSettings(s);
    std::string js = s.ToJson();                     // pretty JSON -> one comment line
    for (auto& c : js) if (c == '\n' || c == '\r') c = ' ';
    fprintf(recFile_, "# FlowScale %s session, GPU: %s\n# settings: %s\n%s\n", FS_VERSION,
            WideToUtf8(Engine::I().AdapterName()).c_str(), js.c_str(), SessionCsvHeader().c_str());
    recStart_ = NowSeconds();
    recSamples_.clear();
    statusText_ = L"Recording session \x2192 " + recPath_;
    LOGI("recording session to %ls", recPath_.c_str());
}

void MainWindow::RecordSample() {
    const HudState h = Engine::I().stats.Snapshot();
    SessionSample s;
    s.t = NowSeconds() - recStart_;
    s.realFps = h.srcFps; s.outFps = h.outFps; s.genFps = h.genFps;
    s.latencyP50 = h.latencyP50; s.latencyP95 = h.latencyP95; s.scanoutP50 = h.scanoutP50;
    s.displayHz = h.displayHz; s.frameMs = h.frameTimeMs; s.jitterMs = h.pacingJitterMs;
    s.gpuMs = h.gpuMs; s.gpuFlowMs = h.gpuFlowMs; s.gpuUtil = h.gpuUtil; s.gpuUtilOurs = h.gpuUtilOurs;
    s.fg = WideToUtf8(h.fgLabel); s.algo = WideToUtf8(h.algoLabel);
    recSamples_.push_back(s);
    fprintf(recFile_, "%s\n", SessionCsvRow(s).c_str());
    fflush(recFile_);
}

void MainWindow::StopRecording() {
    if (!recFile_) return;
    const SessionSummary m = Summarize(recSamples_);
    fprintf(recFile_, "# summary: %d s, real fps mean %.1f (1%% low %.1f), output %.1f, generated %.1f, "
                      "latency p50 %.2f ms, capture->scanout %.2f ms, jitter %.2f ms, GPU %.2f ms/frame, GPU util %.0f%%\n",
            m.samples, m.realFpsMean, m.realFpsLow1, m.outFpsMean, m.genFpsMean, m.latencyP50Mean,
            m.scanoutP50Mean, m.jitterMsMean, m.gpuMsMean, m.gpuUtilMean);
    fclose(recFile_);
    recFile_ = nullptr;
    wchar_t buf[256];
    swprintf_s(buf, L"Recorded %d s \x00B7 real %.1f fps (1%% low %.1f) \x00B7 out %.1f \x00B7 saved to sessions folder",
               m.samples, m.realFpsMean, m.realFpsLow1, m.outFpsMean);
    statusText_ = buf;
    LOGI("session saved: %ls", recPath_.c_str());
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ConfigureAutoStart() {
    autoStarter_.Configure({ config_.autoStartProfiled, config_.autoStartFullscreen, double(config_.autoStartDelaySec) });
}

void MainWindow::OnDetectTick() {
    if (!config_.autoStartProfiled && !config_.autoStartFullscreen) return;
    HWND fg = GetForegroundWindow();
    WindowFacts w;
    GameKind kind = GameKind::NotAGame;
    if (fg && fg != hwnd_) {
        w.id = reinterpret_cast<uintptr_t>(fg);
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        w.ownProcess = pid == GetCurrentProcessId();
        w.exe = Engine::ExeOfWindow(fg);
        wchar_t title[256]{};
        GetWindowTextW(fg, title, 256);
        w.title = title;
        RECT wr{};
        GetWindowRect(fg, &wr);
        w.winL = wr.left; w.winT = wr.top; w.winR = wr.right; w.winB = wr.bottom;
        MONITORINFO mi{ sizeof(mi) };
        if (GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &mi)) {
            w.monL = mi.rcMonitor.left; w.monT = mi.rcMonitor.top; w.monR = mi.rcMonitor.right; w.monB = mi.rcMonitor.bottom;
        }
        const LONG style = GetWindowLongW(fg, GWL_STYLE), ex = GetWindowLongW(fg, GWL_EXSTYLE);
        w.hasCaption = (style & WS_CAPTION) == WS_CAPTION;
        w.visible = IsWindowVisible(fg) != FALSE;
        w.minimized = IsIconic(fg) != FALSE;
        w.toolWindow = (ex & WS_EX_TOOLWINDOW) != 0;
        BOOL cloaked = FALSE;
        w.cloaked = SUCCEEDED(DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
        w.hasProfile = profiles_.Match(w.exe, w.title).has_value();
        kind = ClassifyWindow(w);
    }
    LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    const double now = double(c.QuadPart) / double(f.QuadPart);
    if (!autoStarter_.Update(now, w.id, kind, running_ || countdown_ > 0)) return;

    // Start on that window, with its profile when one matches.
    RefreshTargetList();
    for (size_t i = 0; i < targets_.size(); ++i)
        if (targets_[i].hwnd == fg) { ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_TARGET), int(i)); break; }
    if (ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET)) < 0 || targets_.empty() ||
        targets_[size_t(ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET)))].hwnd != fg) return;
    AutoMatchProfile();
    LOGI("auto-start: %ls (%ls, %ls)", w.title.c_str(), w.exe.c_str(), kind == GameKind::Profiled ? L"profile" : L"fullscreen");
    StartEngine();
    if (running_) {
        autoStarter_.OnStarted(w.id);
        statusText_ = L"Auto-started for " + w.title + L" \x00B7 " + HotkeyToText(config_.hotkeys[0]) + L" stops";
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::AutoMatchProfile() {
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    if (sel < 0 || sel >= int(targets_.size())) return;
    const auto match = profiles_.Match(targets_[size_t(sel)].exe, targets_[size_t(sel)].title);
    if (!match) return;
    for (size_t i = 1; i < profileNames_.size(); ++i)
        if (profileNames_[i] == match->name) { SelectProfile(int(i)); break; }
}

void MainWindow::OnEngineExited() {
    const std::wstring why = Engine::I().ExitReason();
    StopEngine();
    statusText_ = L"Stopped \x2014 " + (why.empty() ? std::wstring(L"engine ended") : why);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ApplySettingsLive() {
    if (building_) return;
    Settings s;
    CollectSettings(s);
    if (Engine::I().Running()) Engine::I().ApplySettings(s);
}

void MainWindow::RefreshTargetList() {
    building_ = true;
    ComboBox_ResetContent(GetDlgItem(hwnd_, IDC_TARGET));
    targets_ = Engine::EnumerateTargets();
    for (const auto& t : targets_) {
        const std::wstring entry = t.title + L"  [" + t.exe + L"]";
        ComboBox_AddString(GetDlgItem(hwnd_, IDC_TARGET), entry.c_str());
    }
    if (!targets_.empty()) ComboBox_SetCurSel(GetDlgItem(hwnd_, IDC_TARGET), 0);
    building_ = false;
}

void MainWindow::RefreshProfileRows() {
    profileNames_.assign(1, L"Default");
    for (const auto& p : profiles_.All()) profileNames_.push_back(p.name);
    if (selProfile_ >= int(profileNames_.size())) selProfile_ = 0;
    Layout();
}

void MainWindow::SelectProfile(int idx) {
    if (idx < 0 || idx >= int(profileNames_.size())) return;
    selProfile_ = idx;
    SaveDefaultsIfSelected();                      // keep edits made on "Default"
    ui_ = idx == 0 ? config_.defaults : profiles_.All()[idx - 1].settings;
    building_ = true;
    SyncComboSelections();
    building_ = false;
    ApplySettingsLive();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SaveCurrentAsProfile() {
    Profile p;
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    if (sel >= 0 && sel < int(targets_.size())) {
        p.matchExe = targets_[sel].exe;
        p.matchTitle = targets_[sel].title;
        p.name = targets_[sel].exe;
    } else {
        p.name = L"Profile " + std::to_wstring(profiles_.All().size() + 1);
    }
    CollectSettings(p.settings);
    profiles_.Upsert(p);
    profiles_.Save();
    RefreshProfileRows();
    for (size_t i = 1; i < profileNames_.size(); ++i)
        if (profileNames_[i] == p.name) { selProfile_ = int(i); break; }
    statusText_ = L"Profile saved: " + p.name;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::DeleteSelectedProfile() {
    if (selProfile_ <= 0) {
        statusText_ = L"Select a saved profile first, then \x2013";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    profiles_.Erase(profileNames_[selProfile_]);
    profiles_.Save();
    selProfile_ = 0;
    ui_ = config_.defaults;
    RefreshProfileRows();
    building_ = true;
    SyncComboSelections();
    building_ = false;
    statusText_ = L"Profile deleted";
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ------------------------------------------------------- start/stop + status --
void MainWindow::BeginCountdown() {
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    if (sel < 0 || sel >= int(targets_.size())) {
        statusText_ = L"Pick a target window first";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    countdown_ = 5;                                      // 5 s to focus the game window
    SetTimer(hwnd_, kTimerCount, 1000, nullptr);
    UpdateStatus();
}

void MainWindow::CancelCountdown(const wchar_t* why) {
    KillTimer(hwnd_, kTimerCount);
    countdown_ = 0;
    if (why) statusText_ = why;
    UpdateStatus();
}

void MainWindow::CountTick() {
    --countdown_;
    if (countdown_ <= 0) {
        KillTimer(hwnd_, kTimerCount);
        countdown_ = 0;
        StartEngine();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateStatus();
}

void MainWindow::StartEngine() {
    const int sel = ComboBox_GetCurSel(GetDlgItem(hwnd_, IDC_TARGET));
    if (sel < 0 || sel >= int(targets_.size())) {
        statusText_ = L"Pick a target window first";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    Settings s;
    CollectSettings(s);
    if (!Engine::I().Start(targets_[size_t(sel)].hwnd, s, hwnd_)) {
        statusText_ = L"Start failed \x2014 " + Engine::I().StartError() + L" (see flowscale.log)";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    gpuMon_.Open();                        // GPU utilisation for the HUD (if counters exist)
    UpdateStatus();
}

void MainWindow::StopEngine() {
    if (recFile_) StopRecording();
    Engine::I().Stop();
    gpuMon_.Close();
    statusText_.clear();
    UpdateStatus();
}

void MainWindow::UpdateStatus() {
    running_ = Engine::I().Running();
    if (recFile_ && running_) RecordSample();
    if (running_) {
        const GpuUtilization u = gpuMon_.Sample(Engine::I().AdapterLuid());
        if (u.valid) Engine::I().stats.SetGpuUtilization(float(u.total), float(u.ours));
    }
    if (countdown_ > 0) {
        statusText_ = L"Starting in " + std::to_wstring(countdown_)
                    + L" \x2014 focus the game window (click SCALE to cancel)";
    } else if (running_) {
        const HudState h = Engine::I().stats.Snapshot();
        wchar_t buf[160];
        if (h.gpuUtil >= 0.f)
            swprintf_s(buf, L"Running \x00B7 real %.0f fps \x00B7 out %.0f (+%.0f generated) \x00B7 p50 %.1f ms \x00B7 GPU %.0f%% (FlowScale %.0f%%)",
                       double(h.srcFps), double(h.outFps), double(h.genFps), double(h.latencyP50), double(h.gpuUtil), double(h.gpuUtilOurs));
        else
            swprintf_s(buf, L"Running \x00B7 real %.0f fps \x00B7 out %.0f (+%.0f generated) \x00B7 p50 %.1f ms \x00B7 GPU %.2f ms",
                       double(h.srcFps), double(h.outFps), double(h.genFps), double(h.latencyP50), double(h.gpuMs));
        statusText_ = buf;
    } else if (statusText_.rfind(L"Stopped \x2014", 0) != 0 && statusText_.rfind(L"Start failed", 0) != 0) {
        statusText_ = hotkeyWarning_.empty()
            ? L"Stopped \x00B7 pick a window, adjust, then SCALE (5 s head-start)"
            : hotkeyWarning_;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OpenShaderFolder() {
    const std::wstring dir = ShaderDir() + L"\\user";
    CreateDirectoryW(dir.c_str(), nullptr);
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace fs
