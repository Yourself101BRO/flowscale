// Lossful Shrinking — main window: messages, profiles, engine control,
// persistence, offscreen screenshots and the UI self-test.
// The widgets and pages themselves live in MainWindowUi.cpp.
#include "app/MainWindow.h"
#include "core/PngWriter.h"
#include "core/Recommend.h"
#include "gfx/Presenter.h"
#include "ui/Id.h"
#include "util/Brand.h"
#include "util/Common.h"
#include "util/Log.h"
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwctype>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace fs {

using ui::Id;
using ui::Sub;

static double NowSec() {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return double(c.QuadPart) / double(f.QuadPart);
}

static constexpr DWORD kStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
static constexpr DWORD kExStyle = WS_EX_APPWINDOW;
static constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static std::wstring FileNameOf(const std::wstring& path) {
    const size_t s = path.find_last_of(L"\\/");
    return s == std::wstring::npos ? path : path.substr(s + 1);
}
static std::wstring Trim(std::wstring s) {
    while (!s.empty() && std::iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::iswspace(s[i])) ++i;
    return s.substr(i);
}

// ---------------------------------------------------------------- lifecycle --
bool MainWindow::Create(HINSTANCE hInst, const UiOptions& opt) {
    inst_ = hInst;
    opt_ = opt;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;                          // every pixel is Direct2D
    wc.lpszClassName = kClass;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);

    profiles_.Load();
    config_.Load();
    ui_ = config_.defaults;
    if (!config_.lastProfile.empty())
        for (size_t i = 0; i < profiles_.All().size(); ++i)
            if (profiles_.All()[i].name == config_.lastProfile) { selProfile_ = int(i) + 1; ui_ = profiles_.All()[i].settings; }

    hwnd_ = CreateWindowExW(kExStyle, kClass, brand::kName, kStyle, CW_USEDEFAULT, CW_USEDEFAULT,
                            800, 600, nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;
    const bool headless = !opt_.screenshotDir.empty() || !opt_.selfTest.empty();
    if (!headless) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    }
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

float MainWindow::LogicalW() const { RECT r{}; GetClientRect(hwnd_, &r); return float(r.right) / Scale(); }
float MainWindow::LogicalH() const { RECT r{}; GetClientRect(hwnd_, &r); return float(r.bottom) / Scale(); }

LRESULT MainWindow::Handle(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    const float s = Scale();
    switch (msg) {
    case WM_CREATE: {
        hwnd_ = h;
        dpi_ = GetDpiForWindow(h);
        // Size: the last size (logical), clamped to the monitor work area; centred.
        POINT pt{};
        GetCursorPos(&pt);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
        const float sc = Scale();
        const float workW = float(mi.rcWork.right - mi.rcWork.left) / sc, workH = float(mi.rcWork.bottom - mi.rcWork.top) / sc;
        float w = config_.windowW > 0 ? float(config_.windowW) : kDefaultW;
        float hh = config_.windowH > 0 ? float(config_.windowH) : kDefaultH;
        w = std::clamp(w, kMinW, std::max(kMinW, workW * 0.96f));
        hh = std::clamp(hh, kMinH, std::max(kMinH, workH * 0.94f));
        RECT r{ 0, 0, LONG(w * sc), LONG(hh * sc) };
        AdjustWindowRectExForDpi(&r, kStyle, FALSE, kExStyle, dpi_);
        const int ww = r.right - r.left, wh = r.bottom - r.top;
        SetWindowPos(h, nullptr, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2,
                     mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2, ww, wh,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        D2DInit();
        ApplyTheme();
        RefreshTargetList();
        RefreshMonitorList();
        RefreshGpuList();
        RefreshUserShaders();
        RegisterHotkeys();
        SetTimer(h, kTimerStatus, 1000, nullptr);
        SetTimer(h, kTimerDetect, 500, nullptr);
        ConfigureAutoStart();
        UpdateStatus();
        if (!opt_.screenshotDir.empty() || !opt_.selfTest.empty()) SetTimer(h, kTimerStartup, 300, nullptr);
        return 0;
    }

    case WM_PAINT:
        Paint();
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE:
        if (hwndRt_) {
            const D2D1_SIZE_U sz{ UINT(LOWORD(lp)), UINT(HIWORD(lp)) };
            hwndRt_->Resize(&sz);
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        RECT r{ 0, 0, LONG(kMinW * s), LONG(kMinH * s) };
        AdjustWindowRectExForDpi(&r, kStyle, FALSE, kExStyle, dpi_);
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const RECT* nr = reinterpret_cast<const RECT*>(lp);
        hwndRt_.Reset();                                   // recreated at the new DPI
        brushes_.clear();
        SetWindowPos(h, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorScheme") == 0 && config_.theme == 0)
            ApplyTheme();
        return 0;

    case WM_TIMER:
        if (wp == kTimerCount) CountTick();
        else if (wp == kTimerStatus) UpdateStatus();
        else if (wp == kTimerDetect) OnDetectTick();
        else if (wp == kTimerSave) { KillTimer(h, kTimerSave); FlushSaves(); }
        else if (wp == kTimerCaret) { caretOn_ = !caretOn_; if (focusId_) InvalidateRect(h, nullptr, FALSE); else KillTimer(h, kTimerCaret); }
        else if (wp == kTimerAnim) InvalidateRect(h, nullptr, FALSE);
        else if (wp == kTimerTip) { KillTimer(h, kTimerTip); InvalidateRect(h, nullptr, FALSE); }
        else if (wp == kTimerStartup) {
            KillTimer(h, kTimerStartup);
            if (!opt_.screenshotDir.empty()) {
                TakeScreenshots();
                exitCode_ = 0;
            } else {
                exitCode_ = RunSelfTest(opt_.selfTest == L"write") == 0 ? 0 : 3;
            }
            DestroyWindow(h);
        }
        return 0;

    case WM_MOUSEMOVE: {
        const float x = float(GET_X_LPARAM(lp)) / s, y = float(GET_Y_LPARAM(lp)) / s;
        if (mouseX_ < 0) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
        }
        mouseX_ = x; mouseY_ = y;
        if (dragId_ && dragFn_) { dragFn_(x, y); InvalidateRect(h, nullptr, FALSE); return 0; }
        const Hit* hit = HitAt(x, y);
        const uint32_t id = hit ? hit->id : 0;
        if (id != hot_) {
            hot_ = id;
            tipId_ = hit && !hit->tip.empty() ? id : 0;
            tipText_ = hit ? hit->tip : std::wstring{};
            tipSince_ = NowSec();
            if (tipId_) SetTimer(h, kTimerTip, 560, nullptr);
            InvalidateRect(h, nullptr, FALSE);
        } else if (popupOpen_) {
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        mouseX_ = mouseY_ = -1;
        hot_ = 0; tipId_ = 0;
        InvalidateRect(h, nullptr, FALSE);
        return 0;

    case WM_LBUTTONDOWN: {
        const float x = float(GET_X_LPARAM(lp)) / s, y = float(GET_Y_LPARAM(lp)) / s;
        mouseX_ = x; mouseY_ = y;
        if (!simulating_) SetFocus(h);
        tipId_ = 0;
        const Hit* hit = HitAt(x, y);
        // Clicking anything but a text box (or its clear button) ends text editing.
        if (focusId_ && (!hit || (hit->cursor != 2 && hit->id != Sub(focusId_, 1)))) { focusId_ = 0; focusText_ = nullptr; }
        pressed_ = hit ? hit->id : 0;
        if (hit && hit->drag) {
            dragId_ = hit->id;
            dragFn_ = hit->drag;
            dragFn_(x, y);
        }
        if (!simulating_) SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONUP: {
        const float x = float(GET_X_LPARAM(lp)) / s, y = float(GET_Y_LPARAM(lp)) / s;
        if (GetCapture() == h) ReleaseCapture();
        if (dragId_) { dragId_ = 0; dragFn_ = nullptr; pressed_ = 0; InvalidateRect(h, nullptr, FALSE); return 0; }
        const Hit* hit = HitAt(x, y);
        if (hit && hit->id == pressed_ && hit->click) {
            const auto fn = hit->click;                  // the handler may rebuild hits_
            pressed_ = 0;
            fn();
        }
        pressed_ = 0;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }

    case WM_CAPTURECHANGED:
        dragId_ = 0; dragFn_ = nullptr;
        return 0;

    case WM_MOUSEWHEEL: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &p);
        const float x = float(p.x) / s, y = float(p.y) / s;
        const float notches = float(GET_WHEEL_DELTA_WPARAM(wp)) / float(WHEEL_DELTA);
        const Hit* hit = HitAt(x, y);
        if (popupOpen_) popup_.scroll -= notches * 34.f * 3.f;
        else if (hit && hit->wheel) hit->wheel(notches > 0 ? 1 : -1);
        else if (dlg_.kind != Dlg::None) {}
        else if (x < kSidebarW) sideScroll_ -= notches * 48.f;
        else scroll_ -= notches * 64.f;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        const UINT vk = UINT(wp);
        if (captureHotkey_ >= 0) { HandleHotkeyCapture(vk, CurrentMods()); return 0; }
        if (popupOpen_) {
            const int n = int(popup_.items.size());
            if (vk == VK_ESCAPE) popupOpen_ = false;
            else if (vk == VK_DOWN || vk == VK_UP) {
                int hsel = popup_.hot >= 0 ? popup_.hot : popup_.sel;
                hsel = std::clamp(hsel + (vk == VK_DOWN ? 1 : -1), 0, std::max(0, n - 1));
                popup_.hot = hsel;
                const float itemH = 34.f, viewHh = float(std::min(n, 9)) * itemH;
                if (float(hsel) * itemH < popup_.scroll) popup_.scroll = float(hsel) * itemH;
                if (float(hsel + 1) * itemH > popup_.scroll + viewHh) popup_.scroll = float(hsel + 1) * itemH - viewHh;
            } else if ((vk == VK_RETURN || vk == VK_SPACE) && popup_.hot >= 0 && popup_.hot < n) {
                popupOpen_ = false;
                const auto pick = popup_.pick;
                const int i = popup_.hot;
                if (pick) pick(i);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (focusId_) { OnTextKey(vk); InvalidateRect(h, nullptr, FALSE); return 0; }
        if (dlg_.kind != Dlg::None) {
            if (vk == VK_ESCAPE) CloseDialog();
            else if (vk == VK_RETURN) SubmitDialog();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (vk == VK_ESCAPE && page_ != Page::Profile) { page_ = Page::Profile; scroll_ = 0; InvalidateRect(h, nullptr, FALSE); return 0; }
        break;
    }

    case WM_CHAR:
        if (focusId_ && captureHotkey_ < 0) { OnChar(wchar_t(wp)); InvalidateRect(h, nullptr, FALSE); }
        return 0;

    case WM_HOTKEY: {
        if (wp == 1) {
            ToggleScale();
        } else if (wp == 2) {                              // cycle frame-gen mode
            ui_.SetFgChoice((ui_.FgChoice() + 1) % Settings::FgChoiceCount());
            Changed();
        } else if (wp == 3) {                              // toggle FPS overlay
            ui_.showHud = !ui_.showHud;
            Changed();
        } else if (wp == 4) {                              // reload user shader
            Engine::I().RequestShaderReload();
        } else if (wp == 5) {                              // record session
            if (recFile_) StopRecording();
            else if (running_) StartRecording();
            else Say(L"Start scaling first, then record");
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            const Hit* hit = HitAt(float(pt.x) / s, float(pt.y) / s);
            const int c = hit ? hit->cursor : 0;
            SetCursor(LoadCursorW(nullptr, c == 1 ? IDC_HAND : c == 2 ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;

    case Engine::kMsgEngineExited:
        OnEngineExited();
        return 0;

    case Engine::kMsgEngineRestart:                        // game moved to another monitor
        if (running_ || Engine::I().Running()) { StopEngine(); StartEngine(); }
        return 0;

    case WM_DESTROY: {
        for (UINT_PTR t : { kTimerStatus, kTimerCount, kTimerDetect, kTimerSave, kTimerCaret, kTimerAnim, kTimerTip })
            KillTimer(h, t);
        for (int id = 1; id <= int(HotkeyAction::Count); ++id) UnregisterHotKey(h, id);
        if (recFile_) StopRecording();
        Engine::I().Stop();
        if (opt_.screenshotDir.empty()) {                  // screenshot runs never touch the user's files
            WINDOWPLACEMENT wpl{ sizeof(wpl) };
            if (GetWindowPlacement(h, &wpl) && IsWindowVisible(h)) {
                const RECT& r = wpl.rcNormalPosition;
                RECT adj{ 0, 0, 0, 0 };
                AdjustWindowRectExForDpi(&adj, kStyle, FALSE, kExStyle, dpi_);
                config_.windowW = int(float((r.right - r.left) - (adj.right - adj.left)) / s);
                config_.windowH = int(float((r.bottom - r.top) - (adj.bottom - adj.top)) / s);
            }
            config_.lastProfile = selProfile_ > 0 ? profiles_.All()[size_t(selProfile_ - 1)].name : std::wstring{};
            configDirty_ = true;
            FlushSaves();
        }
        PostQuitMessage(exitCode_);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------ theming --
bool MainWindow::SystemUsesLightTheme() {
    DWORD v = 0, cb = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &cb) != ERROR_SUCCESS)
        return false;
    return v != 0;
}

void MainWindow::ApplyTheme() {
    const bool dark = config_.theme == 1 || (config_.theme == 0 && !SystemUsesLightTheme());
    theme_ = dark ? ui::Theme::Dark() : ui::Theme::Light();
    if (hwnd_) {
        const BOOL d = dark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &d, sizeof(d));
        // Windows 11: caption in the window colour so title bar and sidebar read as one surface.
        const COLORREF cap = RGB((theme_.window >> 16) & 0xFF, (theme_.window >> 8) & 0xFF, theme_.window & 0xFF);
        const COLORREF txt = RGB((theme_.text >> 16) & 0xFF, (theme_.text >> 8) & 0xFF, theme_.text & 0xFF);
        DwmSetWindowAttribute(hwnd_, DWMWA_CAPTION_COLOR, &cap, sizeof(cap));
        DwmSetWindowAttribute(hwnd_, DWMWA_TEXT_COLOR, &txt, sizeof(txt));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

// ------------------------------------------------------------ persistence --
static Settings Stripped(Settings s) {
    s.targetHwnd = nullptr;
    s.targetTitle.clear();
    s.targetExe.clear();
    return s;
}

void MainWindow::Changed(bool restartEngine) {
    if (Engine::I().Running()) {
        if (restartEngine) { StopEngine(); StartEngine(); }
        else Engine::I().ApplySettings(Stripped(ui_));
    }
    CommitProfile();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::CommitProfile() {
    if (selProfile_ == 0) {
        config_.defaults = Stripped(ui_);
        configDirty_ = true;
    } else if (selProfile_ - 1 < int(profiles_.All().size())) {
        Profile p = profiles_.All()[size_t(selProfile_ - 1)];
        p.settings = Stripped(ui_);
        profiles_.Replace(p.name, p);
        profilesDirty_ = true;
    }
    if (hwnd_) SetTimer(hwnd_, kTimerSave, 800, nullptr);   // debounced (sliders commit continuously)
}

void MainWindow::FlushSaves() {
    if (!opt_.screenshotDir.empty()) { configDirty_ = profilesDirty_ = false; return; }
    if (configDirty_) { config_.Save(); configDirty_ = false; }
    if (profilesDirty_) { profiles_.Save(); profilesDirty_ = false; }
}

// ------------------------------------------------------------------ lists --
void MainWindow::RefreshTargetList() {
    HWND keep = selTarget_ >= 0 && selTarget_ < int(targets_.size()) ? targets_[size_t(selTarget_)].hwnd : nullptr;
    targets_ = Engine::EnumerateTargets();
    selTarget_ = targets_.empty() ? -1 : 0;
    for (size_t i = 0; i < targets_.size(); ++i)
        if (targets_[i].hwnd == keep) selTarget_ = int(i);
}

void MainWindow::RefreshMonitorList() { monitors_ = Engine::EnumerateMonitors(); }
void MainWindow::RefreshGpuList() { adapters_ = Device::EnumerateAdapters(); }

void MainWindow::RefreshUserShaders() {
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
}

std::vector<std::wstring> MainWindow::AlgoItems() const {
    std::vector<std::wstring> v;
    for (int a = 0; a < kBuiltinAlgos; ++a) v.push_back(Settings::AlgoName(ScaleAlgo(a)));
    for (const auto& n : userShaders_) v.push_back(L"Custom: " + n);
    return v;
}

int MainWindow::AlgoIndex() const {
    if (ui_.algo != ScaleAlgo::UserShader) return int(ui_.algo);
    for (size_t i = 0; i < userShaders_.size(); ++i)
        if (_wcsicmp(userShaders_[i].c_str(), ui_.userShaderName.c_str()) == 0) return kBuiltinAlgos + int(i);
    return int(ScaleAlgo::Lanczos3);                     // shader file missing: shown as the fallback
}

void MainWindow::SetAlgoIndex(int i) {
    if (i >= 0 && i < kBuiltinAlgos) ui_.algo = ScaleAlgo(i);
    else if (i >= kBuiltinAlgos && i - kBuiltinAlgos < int(userShaders_.size())) {
        ui_.algo = ScaleAlgo::UserShader;
        ui_.userShaderName = userShaders_[size_t(i - kBuiltinAlgos)];
    }
}

// --------------------------------------------------------------- profiles --
void MainWindow::SelectProfile(int idx) {
    if (idx < 0 || idx > int(profiles_.All().size())) return;
    FlushSaves();
    selProfile_ = idx;
    ui_ = idx == 0 ? config_.defaults : profiles_.All()[size_t(idx - 1)].settings;
    page_ = Page::Profile;
    scroll_ = 0;
    config_.lastProfile = idx > 0 ? profiles_.All()[size_t(idx - 1)].name : std::wstring{};
    configDirty_ = true;
    if (hwnd_) SetTimer(hwnd_, kTimerSave, 800, nullptr);
    if (Engine::I().Running()) Engine::I().ApplySettings(Stripped(ui_));
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OpenProfileDialog(Dlg kind) {
    popupOpen_ = false;
    if ((kind == Dlg::EditProfile || kind == Dlg::DeleteProfile) && selProfile_ <= 0) return;
    dlg_ = Dialog{};
    dlg_.kind = kind;
    dlg_.openedAt = NowSec();
    if (kind == Dlg::NewProfile) {
        if (selTarget_ >= 0 && selTarget_ < int(targets_.size())) {
            dlg_.exe = targets_[size_t(selTarget_)].exe;
            std::wstring stem = dlg_.exe;
            const size_t dot = stem.find_last_of(L'.');
            if (dot != std::wstring::npos) stem.resize(dot);
            dlg_.title = stem;
        }
        dlg_.autoScale = true;
        Focus(Id("dlg.title"), &dlg_.title);
    } else if (kind == Dlg::EditProfile) {
        const Profile& p = profiles_.All()[size_t(selProfile_ - 1)];
        dlg_.title = p.name;
        dlg_.exe = p.matchExe;
        dlg_.windowTitle = p.matchTitle;
        dlg_.autoScale = p.autoScale;
        Focus(Id("dlg.title"), &dlg_.title);
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::CloseDialog() {
    dlg_.kind = Dlg::None;
    focusId_ = 0;
    focusText_ = nullptr;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SubmitDialog() {
    if (dlg_.kind == Dlg::DeleteProfile) {
        if (selProfile_ > 0) {
            const std::wstring name = profiles_.All()[size_t(selProfile_ - 1)].name;
            profiles_.Erase(name);
            profiles_.Save();
            CloseDialog();
            SelectProfile(0);
            Say(L"Deleted \x201C" + name + L"\x201D");
        } else {
            CloseDialog();
        }
        return;
    }
    const std::wstring name = Trim(dlg_.title);
    const std::wstring exe = FileNameOf(Trim(dlg_.exe));
    const std::wstring wtitle = Trim(dlg_.windowTitle);
    const std::wstring oldName = dlg_.kind == Dlg::EditProfile && selProfile_ > 0
        ? profiles_.All()[size_t(selProfile_ - 1)].name : std::wstring{};
    if (name.empty()) { dlg_.error = L"Enter a name"; return; }
    if (name.size() > 64) { dlg_.error = L"Use 64 characters or fewer"; return; }
    if (_wcsicmp(name.c_str(), L"Default") == 0) { dlg_.error = L"\x201C" L"Default\x201D is reserved"; return; }
    for (const auto& p : profiles_.All())
        if (_wcsicmp(p.name.c_str(), name.c_str()) == 0 && _wcsicmp(p.name.c_str(), oldName.c_str()) != 0) {
            dlg_.error = L"A profile with this name exists";
            return;
        }
    Profile p;
    if (dlg_.kind == Dlg::EditProfile) {
        p = profiles_.All()[size_t(selProfile_ - 1)];
    } else {
        p.settings = Stripped(ui_);                       // a new profile starts from what is on screen
    }
    p.name = name;
    p.matchExe = exe;
    p.matchTitle = wtitle;
    p.autoScale = dlg_.autoScale;
    if (dlg_.kind == Dlg::EditProfile) profiles_.Replace(oldName, p);
    else profiles_.Upsert(p);
    profiles_.Save();
    const bool created = dlg_.kind == Dlg::NewProfile;
    CloseDialog();
    for (size_t i = 0; i < profiles_.All().size(); ++i)
        if (profiles_.All()[i].name == name) SelectProfile(int(i) + 1);
    Say(created ? L"Created \x201C" + name + L"\x201D" : L"Saved \x201C" + name + L"\x201D");
}

bool MainWindow::BrowseExe(std::wstring* path) {
    wchar_t buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Programs (*.exe)\0*.exe\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    *path = buf;
    return true;
}

void MainWindow::AutoMatchProfile() {
    if (selTarget_ < 0 || selTarget_ >= int(targets_.size())) return;
    const auto match = profiles_.Match(targets_[size_t(selTarget_)].exe, targets_[size_t(selTarget_)].title);
    if (!match) return;
    for (size_t i = 0; i < profiles_.All().size(); ++i)
        if (profiles_.All()[i].name == match->name) { SelectProfile(int(i) + 1); break; }
}

// ---------------------------------------------------------------- hotkeys --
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
            hotkeyWarning_ += (hotkeyWarning_.empty() ? L"Shortcut in use by another app: " : L", ") +
                              HotkeyToText(config_.hotkeys[i]);
}

uint32_t MainWindow::CurrentMods() const {
    if (simulating_) return simMods_;
    uint32_t m = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= Hotkey::kCtrl;
    if (GetKeyState(VK_MENU) & 0x8000)    m |= Hotkey::kAlt;
    if (GetKeyState(VK_SHIFT) & 0x8000)   m |= Hotkey::kShift;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= Hotkey::kWin;
    return m;
}

bool MainWindow::HandleHotkeyCapture(UINT vk, uint32_t mods) {
    if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN) return true;
    const int idx = captureHotkey_;
    captureHotkey_ = -1;
    if (vk == VK_ESCAPE) { Say(L"Shortcut unchanged"); return true; }
    Hotkey k;
    if (vk != VK_BACK) {
        k.vk = vk;
        k.mods = mods;
        if (!IsSafeGlobalHotkey(k)) { Say(L"Shortcuts need Ctrl, Alt or Win \x2014 unchanged"); return true; }
        for (size_t i = 0; i < size_t(HotkeyAction::Count); ++i)
            if (int(i) != idx && config_.hotkeys[i] == k) {
                Say(HotkeyToText(k) + L" is already used for " + AppConfig::ActionName(HotkeyAction(i)));
                return true;
            }
    }
    config_.hotkeys[size_t(idx)] = k;                      // Backspace = unassigned
    RegisterHotkeys();
    configDirty_ = true;
    FlushSaves();
    Say(std::wstring(AppConfig::ActionName(HotkeyAction(idx))) + L": " + HotkeyToText(k) +
        (k.Valid() && !hotkeyRegistered_[size_t(idx)] ? L" \x2014 in use by another app" : L""));
    return true;
}

// --------------------------------------------------------------- text input --
void MainWindow::Focus(uint32_t id, std::wstring* text) {
    focusId_ = id;
    focusText_ = text;
    caret_ = text ? text->size() : 0;
    caretOn_ = true;
    if (hwnd_) SetTimer(hwnd_, kTimerCaret, 530, nullptr);
}

void MainWindow::OnChar(wchar_t c) {
    if (!focusText_ || c < 0x20 || c == 0x7F) return;
    if (focusText_->size() >= 260) return;
    caret_ = std::min(caret_, focusText_->size());
    focusText_->insert(caret_, 1, c);
    ++caret_;
    caretOn_ = true;
    dlg_.error.clear();
}

void MainWindow::OnTextKey(UINT vk) {
    if (!focusText_) return;
    std::wstring& t = *focusText_;
    caret_ = std::min(caret_, t.size());
    caretOn_ = true;
    const bool ctrl = (CurrentMods() & Hotkey::kCtrl) != 0;
    switch (vk) {
    case VK_BACK:   if (caret_ > 0) { t.erase(caret_ - 1, 1); --caret_; } dlg_.error.clear(); break;
    case VK_DELETE: if (caret_ < t.size()) t.erase(caret_, 1); break;
    case VK_LEFT:   if (caret_ > 0) --caret_; break;
    case VK_RIGHT:  if (caret_ < t.size()) ++caret_; break;
    case VK_HOME:   caret_ = 0; break;
    case VK_END:    caret_ = t.size(); break;
    case VK_RETURN: if (dlg_.kind != Dlg::None) SubmitDialog(); else { focusId_ = 0; focusText_ = nullptr; } break;
    case VK_ESCAPE: if (dlg_.kind != Dlg::None) CloseDialog(); else { focusId_ = 0; focusText_ = nullptr; } break;
    case VK_TAB: {
        if (focusOrder_.empty()) break;
        size_t i = 0;
        while (i < focusOrder_.size() && focusOrder_[i].first != focusId_) ++i;
        const bool back = (CurrentMods() & Hotkey::kShift) != 0;
        const size_t n = focusOrder_.size();
        const size_t next = i >= n ? 0 : (back ? (i + n - 1) % n : (i + 1) % n);
        Focus(focusOrder_[next].first, focusOrder_[next].second);
        break;
    }
    default:
        if (ctrl && vk == 'V' && OpenClipboard(hwnd_)) {
            if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                if (const auto* p = static_cast<const wchar_t*>(GlobalLock(hData))) {
                    std::wstring paste;
                    for (const wchar_t* q = p; *q && paste.size() < 260; ++q)
                        if (*q >= 0x20) paste += *q;
                    GlobalUnlock(hData);
                    paste.resize(std::min(paste.size(), size_t(260) - std::min<size_t>(260, t.size())));
                    t.insert(caret_, paste);
                    caret_ += paste.size();
                }
            }
            CloseClipboard();
        } else if (ctrl && vk == 'A') {
            caret_ = t.size();
        }
        break;
    }
}

// ----------------------------------------------------------- auto-setup --
void MainWindow::ApplyRecommendedSettings() {
    HardwareInfo hw;
    if (!adapters_.empty()) {
        const AdapterInfo* a = &adapters_[0];
        for (const auto& x : adapters_) if (!ui_.gpuAdapter.empty() && x.key == ui_.gpuAdapter) a = &x;
        hw.gpuName = a->name; hw.vramBytes = a->vramBytes; hw.vendorId = a->vendorId;
    }
    HWND target = (selTarget_ >= 0 && selTarget_ < int(targets_.size())) ? targets_[size_t(selTarget_)].hwnd : nullptr;
    HMONITOR mon = target ? MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    for (const auto& m : monitors_) if (!ui_.outputMonitor.empty() && m.device == ui_.outputMonitor) mon = m.handle;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        hw.monitorW = uint32_t(mi.rcMonitor.right - mi.rcMonitor.left);
        hw.monitorH = uint32_t(mi.rcMonitor.bottom - mi.rcMonitor.top);
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            hw.refreshHz = double(dm.dmDisplayFrequency);
    }
    {
        CPtr<IDXGIFactory2> f;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(f.GetAddressOf())))) hw.monitorHdr = Presenter::MonitorIsHdr(f.Get(), mon);
    }
    if (target && target != GetShellWindow()) {
        RECT fb{};
        if (SUCCEEDED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof(fb)))) {
            hw.sourceW = uint32_t(std::max(0L, fb.right - fb.left));
            hw.sourceH = uint32_t(std::max(0L, fb.bottom - fb.top));
        }
    }
    if (running_) hw.sourceFps = Engine::I().stats.Snapshot().srcFps;

    const bool hdrBefore = ui_.hdrPass;
    const Recommendation rec = RecommendSettings(hw, Stripped(ui_));
    ui_ = rec.settings;
    for (const auto& why : rec.reasons) LOGI("auto-setup: %ls", why.c_str());
    std::wstring msg = L"Recommended settings applied";
    for (size_t i = 0; i < rec.reasons.size() && i < 2; ++i) msg += L" \x00B7 " + rec.reasons[i];
    Changed(running_ && ui_.hdrPass != hdrBefore);
    Say(msg);
}

// ------------------------------------------------------ start/stop + status --
void MainWindow::Say(const std::wstring& msg) {
    statusText_ = msg;
    statusHold_ = NowSec() + 4.0;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ToggleScale() {
    if (countdown_) CancelCountdown(L"Start cancelled");
    else if (running_) { StopEngine(); autoStarter_.OnUserStopped(); }
    else BeginCountdown();
}

void MainWindow::BeginCountdown() {
    if (selTarget_ < 0 || selTarget_ >= int(targets_.size())) { Say(L"Pick a game window first (Capture \x2192 Window)"); return; }
    countdown_ = 5;                                        // time to focus the game window
    SetTimer(hwnd_, kTimerCount, 1000, nullptr);
    UpdateStatus();
}

void MainWindow::CancelCountdown(const wchar_t* why) {
    KillTimer(hwnd_, kTimerCount);
    countdown_ = 0;
    if (why) Say(why);
    UpdateStatus();
}

void MainWindow::CountTick() {
    if (--countdown_ <= 0) {
        KillTimer(hwnd_, kTimerCount);
        countdown_ = 0;
        StartEngine();
    }
    UpdateStatus();
}

void MainWindow::StartEngine() {
    if (selTarget_ < 0 || selTarget_ >= int(targets_.size())) { Say(L"Pick a game window first (Capture \x2192 Window)"); return; }
    if (!Engine::I().Start(targets_[size_t(selTarget_)].hwnd, Stripped(ui_), hwnd_)) {
        Say(L"Start failed \x2014 " + Engine::I().StartError() + L" (see the log)");
        statusHold_ = NowSec() + 30.0;
        return;
    }
    gpuMon_.Open();                                        // GPU utilisation for the overlay
    UpdateStatus();
}

void MainWindow::StopEngine() {
    if (recFile_) StopRecording();
    Engine::I().Stop();
    gpuMon_.Close();
    UpdateStatus();
}

void MainWindow::OnEngineExited() {
    const std::wstring why = Engine::I().ExitReason();
    StopEngine();
    Say(L"Stopped \x2014 " + (why.empty() ? std::wstring(L"the engine ended") : why));
    statusHold_ = NowSec() + 30.0;
}

void MainWindow::UpdateStatus() {
    running_ = Engine::I().Running();
    if (recFile_ && running_) RecordSample();
    if (running_) {
        const GpuUtilization u = gpuMon_.Sample(Engine::I().AdapterLuid());
        if (u.valid) Engine::I().stats.SetGpuUtilization(float(u.total), float(u.ours));
    }
    if (NowSec() < statusHold_ && countdown_ == 0) {
        // keep the transient message
    } else if (countdown_ > 0) {
        statusText_ = L"Starting in " + std::to_wstring(countdown_) + L" s \x2014 click into the game window";
    } else if (running_) {
        const HudState hs = Engine::I().stats.Snapshot();
        wchar_t buf[200];
        if (hs.gpuUtil >= 0.f)
            swprintf_s(buf, L"%.0f fps \x2192 %.0f fps \x00B7 %.1f ms latency \x00B7 GPU %.0f%% (this app %.0f%%)%ls",
                       double(hs.srcFps), double(hs.outFps), double(hs.latencyP50), double(hs.gpuUtil), double(hs.gpuUtilOurs),
                       recFile_ ? L" \x00B7 recording" : L"");
        else
            swprintf_s(buf, L"%.0f fps \x2192 %.0f fps \x00B7 %.1f ms latency \x00B7 %.2f ms GPU%ls",
                       double(hs.srcFps), double(hs.outFps), double(hs.latencyP50), double(hs.gpuMs),
                       recFile_ ? L" \x00B7 recording" : L"");
        statusText_ = buf;
    } else if (!hotkeyWarning_.empty()) {
        statusText_ = hotkeyWarning_;
    } else if (selTarget_ >= 0 && selTarget_ < int(targets_.size())) {
        statusText_ = L"Ready \x00B7 " + HotkeyToText(config_.hotkeys[0]) + L" or Scale";
    } else {
        statusText_ = L"Open your game, then pick its window under Capture";
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ------------------------------------------------------- session recording --
void MainWindow::StartRecording() {
    const std::wstring dir = AppDataDir() + L"\\sessions";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring game;
    if (selTarget_ >= 0 && selTarget_ < int(targets_.size())) game = targets_[size_t(selTarget_)].exe;
    for (auto& c : game) if (c == L'\\' || c == L'/' || c == L':' || c == L'.') c = L'_';
    recPath_ = dir + L"\\" + stamp + (game.empty() ? L"" : L"-" + game) + L".csv";
    if (_wfopen_s(&recFile_, recPath_.c_str(), L"wb") != 0 || !recFile_) {
        recFile_ = nullptr;
        Say(L"Could not create " + recPath_);
        return;
    }
    std::string js = Stripped(ui_).ToJson();
    for (auto& c : js) if (c == '\n' || c == '\r') c = ' ';
    fprintf(recFile_, "# %s %s session, GPU: %s\n# settings: %s\n%s\n", brand::kNameA, FS_VERSION,
            WideToUtf8(Engine::I().AdapterName()).c_str(), js.c_str(), SessionCsvHeader().c_str());
    recStart_ = NowSec();
    recSamples_.clear();
    Say(L"Recording \x2192 " + recPath_);
    LOGI("recording session to %ls", recPath_.c_str());
}

void MainWindow::RecordSample() {
    const HudState h = Engine::I().stats.Snapshot();
    SessionSample s;
    s.t = NowSec() - recStart_;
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
    swprintf_s(buf, L"Recorded %d s \x00B7 %.1f fps real (1%% low %.1f) \x00B7 %.1f fps out \x00B7 saved",
               m.samples, m.realFpsMean, m.realFpsLow1, m.outFpsMean);
    Say(buf);
    LOGI("session saved: %ls", recPath_.c_str());
}

// ----------------------------------------------------- automatic detection --
void MainWindow::ConfigureAutoStart() {
    autoStarter_.Configure({ config_.autoStartProfiled, config_.autoStartFullscreen, double(config_.autoStartDelaySec) });
}

void MainWindow::OnDetectTick() {
    if (!config_.autoStartProfiled && !config_.autoStartFullscreen) return;
    if (!opt_.screenshotDir.empty() || !opt_.selfTest.empty()) return;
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
        const auto match = profiles_.Match(w.exe, w.title);
        w.hasProfile = match.has_value() && match->autoScale;
        kind = ClassifyWindow(w);
    }
    if (!autoStarter_.Update(NowSec(), w.id, kind, running_ || countdown_ > 0)) return;

    RefreshTargetList();
    int found = -1;
    for (size_t i = 0; i < targets_.size(); ++i)
        if (targets_[i].hwnd == fg) found = int(i);
    if (found < 0) return;
    selTarget_ = found;
    AutoMatchProfile();
    LOGI("auto-start: %ls (%ls, %ls)", w.title.c_str(), w.exe.c_str(), kind == GameKind::Profiled ? L"profile" : L"fullscreen");
    StartEngine();
    if (running_) {
        autoStarter_.OnStarted(w.id);
        Say(L"Auto-started for " + w.title + L" \x00B7 " + HotkeyToText(config_.hotkeys[0]) + L" stops");
    }
}

// ------------------------------------------------------------ OS helpers --
void MainWindow::OpenFolder(const std::wstring& dir) {
    CreateDirectoryW(dir.c_str(), nullptr);
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool MainWindow::RunAtLogon() {
    DWORD cb = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, brand::kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, &cb) == ERROR_SUCCESS;
}

void MainWindow::SetRunAtLogon(bool on) {
    if (on) {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, brand::kRunValue, REG_SZ, cmd.c_str(),
                        DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, brand::kRunValue);
    }
}

// --------------------------------------------------------------- rendering --
void MainWindow::D2DInit() {
    ThrowIfFailed(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()), "D2D1CreateFactory");
    ThrowIfFailed(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
                  "DWriteCreateFactory");
    // Windows 11 fonts when present, Windows 10 equivalents otherwise.
    CPtr<IDWriteFontCollection> fonts;
    if (SUCCEEDED(dwrite_->GetSystemFontCollection(fonts.GetAddressOf(), FALSE)) && fonts) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(fonts->FindFamilyName(L"Segoe UI Variable Text", &idx, &exists)) && exists) uiFont_ = L"Segoe UI Variable Text";
        exists = FALSE;
        if (SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &idx, &exists)) && exists) iconFont_ = L"Segoe Fluent Icons";
    }
}

void MainWindow::RTEnsure() {
    if (hwndRt_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const D2D1_SIZE_U size{ UINT(std::max<LONG>(1, rc.right)), UINT(std::max<LONG>(1, rc.bottom)) };
    const float dpi = float(dpi_);
    ThrowIfFailed(d2d_->CreateHwndRenderTarget(
                      D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                   D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                                   dpi, dpi),
                      D2D1::HwndRenderTargetProperties(hwnd_, size), hwndRt_.GetAddressOf()),
                  "CreateHwndRenderTarget");
    brushes_.clear();
}

void MainWindow::Paint() {
    PAINTSTRUCT ps;
    BeginPaint(hwnd_, &ps);
    EndPaint(hwnd_, &ps);
    RTEnsure();
    rt_ = hwndRt_.Get();
    rt_->BeginDraw();
    Frame(LogicalW(), LogicalH());
    const HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) { hwndRt_.Reset(); brushes_.clear(); }
    rt_ = nullptr;
    if (animating_) SetTimer(hwnd_, kTimerAnim, 15, nullptr);
    else KillTimer(hwnd_, kTimerAnim);
}

// Renders one frame into an offscreen WIC bitmap (W x H logical at `scale`).
// Empty path: just lay out (the self-test uses this to refresh hit regions).
bool MainWindow::RenderToPng(const std::wstring& path, float W, float H, float scale) {
    CPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()))))
        return false;
    const UINT pw = UINT(std::lround(W * scale)), ph = UINT(std::lround(H * scale));
    CPtr<IWICBitmap> bmp;
    if (FAILED(wic->CreateBitmap(pw, ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bmp.GetAddressOf()))) return false;
    CPtr<ID2D1RenderTarget> rt;
    const float dpi = 96.f * scale;
    if (FAILED(d2d_->CreateWicBitmapRenderTarget(
            bmp.Get(),
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi),
            rt.GetAddressOf())))
        return false;
    auto savedBrushes = std::move(brushes_);
    brushes_.clear();
    const bool savedSnap = snapAnims_;
    snapAnims_ = true;
    rt_ = rt.Get();
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    rt_->BeginDraw();
    Frame(W, H);
    const HRESULT hr = rt_->EndDraw();
    rt_ = nullptr;
    brushes_ = std::move(savedBrushes);
    snapAnims_ = savedSnap;
    if (FAILED(hr)) return false;
    if (path.empty()) return true;

    WICRect lr{ 0, 0, INT(pw), INT(ph) };
    CPtr<IWICBitmapLock> lock;
    if (FAILED(bmp->Lock(&lr, WICBitmapLockRead, lock.GetAddressOf()))) return false;
    UINT stride = 0, size = 0;
    BYTE* data = nullptr;
    lock->GetStride(&stride);
    lock->GetDataPointer(&size, &data);
    if (!data) return false;
    std::vector<uint8_t> rgba(size_t(pw) * ph * 4);
    for (UINT y = 0; y < ph; ++y)
        for (UINT x = 0; x < pw; ++x) {
            const uint8_t* s = data + size_t(y) * stride + size_t(x) * 4;
            uint8_t* d = &rgba[(size_t(y) * pw + x) * 4];
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255;
        }
    return png::WriteFile(WideToUtf8(path), png::EncodeRgba(rgba.data(), pw, ph));
}

// Every page and dialog, both themes, at 100 % scale (the reference
// screenshots are at 100 %) plus one narrow window and one 150 % render.
void MainWindow::TakeScreenshots() {
    const std::wstring dir = opt_.screenshotDir;
    CreateDirectoryW(dir.c_str(), nullptr);
    // Sample profiles so the sidebar shows a realistic list (never saved).
    for (const wchar_t* n : { L"Racing game", L"Strategy game", L"Platformer" }) {
        Profile p;
        p.name = n;
        p.matchExe = std::wstring(n).substr(0, 4) + L".exe";
        p.settings = config_.defaults;
        profiles_.Upsert(p);
    }
    const float W = kDefaultW, H = kDefaultH;
    int ok = 0, total = 0;
    auto shot = [&](const wchar_t* name, float w = kDefaultW, float h = kDefaultH, float scale = 1.f) {
        // Two frames: the first settles layout-dependent state (scroll range, popup anchor).
        RenderToPng({}, w, h, scale);
        const bool r = RenderToPng(dir + L"\\" + name + L".png", w, h, scale);
        LOGI("UI screenshot %ls: %s", name, r ? "saved" : "FAILED");
        ok += r ? 1 : 0;
        ++total;
    };
    auto setTheme = [&](int t) { config_.theme = t; ApplyTheme(); };
    hot_ = 0; mouseX_ = mouseY_ = -1;

    for (int t : { 1, 2 }) {
        const std::wstring suffix = t == 1 ? L"dark" : L"light";
        setTheme(t);
        selProfile_ = 0; ui_ = config_.defaults; page_ = Page::Profile; scroll_ = 0;
        shot((L"01-profile-" + suffix).c_str());
        scroll_ = 1e6f;
        shot((L"02-profile-scrolled-" + suffix).c_str());
        scroll_ = 0;
        // Open dropdown: lay out once to find the anchor, then click it.
        RenderToPng({}, W, H, 1.f);
        if (const Hit* hm = HitById(Id("fg.mode"))) {
            const auto click = hm->click;
            if (click) click();
            popup_.hot = 3;
            shot((L"03-dropdown-" + suffix).c_str());
            popupOpen_ = false;
        }
        SelectProfile(1);
        shot((L"04-profile-selected-" + suffix).c_str());
        OpenProfileDialog(Dlg::NewProfile);
        dlg_.title = L"Racing game 2";
        dlg_.exe = L"racer2.exe";
        shot((L"05-dialog-new-" + suffix).c_str());
        CloseDialog();
        OpenProfileDialog(Dlg::EditProfile);
        dlg_.error = L"A profile with this name exists";
        shot((L"06-dialog-edit-" + suffix).c_str());
        CloseDialog();
        OpenProfileDialog(Dlg::DeleteProfile);
        shot((L"07-dialog-delete-" + suffix).c_str());
        CloseDialog();
        SelectProfile(0);
        page_ = Page::Settings;
        shot((L"08-settings-" + suffix).c_str());
        captureHotkey_ = 1;
        shot((L"09-settings-capture-" + suffix).c_str());
        captureHotkey_ = -1;
        page_ = Page::About;
        shot((L"10-about-" + suffix).c_str());
        page_ = Page::Profile;
        shot((L"11-narrow-" + suffix).c_str(), kMinW, 600.f);
    }
    setTheme(1);
    shot(L"12-profile-dark-150pct", W, H, 1.5f);
    LOGI("UI screenshots: %d / %d saved to %ls", ok, total, dir.c_str());
}

// --------------------------------------------------------------- self-test --
// Drives the real widgets: every interaction is a press + release at the
// widget's centre through the window procedure, exactly like a mouse click.
void MainWindow::SimFrame() { RenderToPng({}, LogicalW(), LogicalH(), Scale()); }

const MainWindow::Hit* MainWindow::SimFind(uint32_t id) {
    SimFrame();
    if (const Hit* h = HitById(id)) return h;
    // Scroll the page like a user would, half a screen at a time.
    for (float s = 0; s <= contentH_ + viewH_; s += std::max(40.f, viewH_ * 0.5f)) {
        scroll_ = s;
        SimFrame();
        SimFrame();                                        // second pass: clamped scroll range applied
        if (const Hit* h = HitById(id)) return h;
    }
    return nullptr;
}

bool MainWindow::SimClick(uint32_t id) {
    const Hit* h = SimFind(id);
    if (!h) { LOGE("self-test: widget %08x not on screen", id); return false; }
    const float x = (h->r.left + h->r.right) / 2, y = (h->r.top + h->r.bottom) / 2;
    const Hit* top = HitAt(x, y);
    if (!top || top->id != id) { LOGE("self-test: widget %08x is covered", id); return false; }
    const float s = Scale();
    const LPARAM lp = MAKELPARAM(int(x * s), int(y * s));
    Handle(hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    Handle(hwnd_, WM_LBUTTONUP, 0, lp);
    return true;
}

bool MainWindow::SimDrag(uint32_t id, float t) {
    const Hit* h = SimFind(id);
    if (!h) { LOGE("self-test: slider %08x not on screen", id); return false; }
    const float x = h->r.left + 10.f + t * (h->r.right - h->r.left - 20.f), y = (h->r.top + h->r.bottom) / 2;
    const float s = Scale();
    const LPARAM lp = MAKELPARAM(int(std::lround(x * s)), int(y * s));
    Handle(hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    Handle(hwnd_, WM_LBUTTONUP, 0, lp);
    return true;
}

void MainWindow::SimType(const std::wstring& s) {
    Handle(hwnd_, WM_KEYDOWN, VK_END, 0);                                  // clear the field first
    for (int i = 0; i < 80; ++i) Handle(hwnd_, WM_KEYDOWN, VK_BACK, 0);
    for (wchar_t c : s) Handle(hwnd_, WM_CHAR, WPARAM(c), 0);
}

int MainWindow::RunSelfTest(bool write) {
    simulating_ = true;
    testFailures_ = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) LOGI("self-test ok:   %s", what);
        else { LOGE("self-test FAIL: %s", what); ++testFailures_; }
    };
    const Hotkey wantKey{ Hotkey::kCtrl | Hotkey::kShift, 'K' };
    auto findProfile = [&](const wchar_t* n) -> const Profile* {
        for (const auto& p : profiles_.All()) if (p.name == n) return &p;
        return nullptr;
    };

    if (write) {
        LOGI("self-test (write): driving every control type through the window procedure");
        SelectProfile(0);
        check(SimClick(Id("nav.settings")) && page_ == Page::Settings, "Settings nav item opens Settings");
        check(SimClick(Id("set.theme")) && popupOpen_, "theme dropdown opens");
        check(SimClick(Id("popup.item", 2)) && config_.theme == 2 && !theme_.dark && !popupOpen_, "theme dropdown picks Light");
        const bool autoBefore = config_.autoStartProfiled;
        check(SimClick(Id("set.autoprof")) && config_.autoStartProfiled != autoBefore, "auto-scale toggle flips");
        const int delayBefore = config_.autoStartDelaySec;
        check(SimClick(Sub(Id("set.delay"), 1)) && config_.autoStartDelaySec == delayBefore + 1, "start-delay spin steps up");
        check(SimClick(Id("set.hk", 1)) && captureHotkey_ == 1, "shortcut box enters capture mode");
        simMods_ = wantKey.mods;
        Handle(hwnd_, WM_KEYDOWN, wantKey.vk, 0);
        simMods_ = 0;
        check(config_.hotkeys[1] == wantKey && captureHotkey_ < 0, "shortcut rebinds to Ctrl+Shift+K");
        check(SimClick(Id("nav.back")) && page_ == Page::Profile, "back button returns to the profile");

        check(SimClick(Id("fg.mode")) && popupOpen_, "frame generation mode dropdown opens");
        check(SimClick(Id("popup.item", 2)) && ui_.FgChoice() == 2 && config_.defaults.FgChoice() == 2, "frame generation x3 committed");
        const bool hudBefore = ui_.hudProtect;
        check(SimClick(Id("fg.hudlock")) && ui_.hudProtect != hudBefore, "keep-HUD-sharp toggle flips");
        check(SimDrag(Id("sc.rcas"), 0.75f) && std::fabs(ui_.rcasAmount - 0.75f) < 0.03f, "sharpness slider drags to 75 %");
        check(SimClick(Id("sc.algo")) && SimClick(Id("popup.item", 5)) && ui_.algo == ScaleAlgo::FSR1, "scaling type picks FSR 1");
        const int fpsBefore = ui_.fpsCap;
        check(SimClick(Sub(Id("fg.fps"), 1)) && ui_.fpsCap > fpsBefore, "frame-rate spin steps up");
        check(SimClick(Sub(Id("fg.fps"), 2)) && ui_.fpsCap == fpsBefore, "frame-rate spin steps down");

        check(SimClick(Id("prof.add")) && dlg_.kind == Dlg::NewProfile, "+ opens the new-profile dialog");
        check(SimClick(Id("dlg.title")) && focusId_ == Id("dlg.title"), "name box takes focus");
        SimType(L"CI Game");
        check(SimClick(Id("dlg.exe")) && focusId_ == Id("dlg.exe"), "executable box takes focus");
        SimType(L"C:\\Games\\ci_game.exe");
        check(SimClick(Id("dlg.ok")) && dlg_.kind == Dlg::None && findProfile(L"CI Game") != nullptr, "profile created");
        check(selProfile_ > 0 && profiles_.All()[size_t(selProfile_ - 1)].name == L"CI Game", "new profile selected");
        if (const Profile* p = findProfile(L"CI Game")) check(p->matchExe == L"ci_game.exe", "executable path reduced to its file name");
        check(SimClick(Id("sc.mode")) && SimClick(Id("popup.item", 2)) && ui_.scaleMode == ScaleMode::Integer, "fit mode picks Integer");
        FlushSaves();
        if (const Profile* p = findProfile(L"CI Game")) check(p->settings.scaleMode == ScaleMode::Integer, "edit stored in the selected profile");

        check(SimClick(Id("prof.edit")) && dlg_.kind == Dlg::EditProfile, "edit opens the edit dialog");
        check(SimClick(Id("dlg.title")), "edit: name box");
        SimType(L"CI Game 2");
        check(SimClick(Id("dlg.ok")) && findProfile(L"CI Game 2") && !findProfile(L"CI Game"), "profile renamed");
        if (const Profile* p = findProfile(L"CI Game 2"))
            check(p->settings.scaleMode == ScaleMode::Integer && p->matchExe == L"ci_game.exe", "rename keeps settings and filters");

        check(SimClick(Id("prof.add")) && SimClick(Id("dlg.title")), "second profile dialog");
        SimType(L"");
        check(SimClick(Id("dlg.ok")) && dlg_.kind == Dlg::NewProfile && !dlg_.error.empty(), "empty name rejected with a message");
        SimClick(Id("dlg.title"));
        SimType(L"CI Game 2");
        check(SimClick(Id("dlg.ok")) && dlg_.kind == Dlg::NewProfile && !dlg_.error.empty(), "duplicate name rejected");
        SimClick(Id("dlg.title"));
        SimType(L"Temp");
        check(SimClick(Id("dlg.ok")) && findProfile(L"Temp") != nullptr, "temporary profile created");
        check(SimClick(Id("prof.delete")) && dlg_.kind == Dlg::DeleteProfile, "delete asks for confirmation");
        check(SimClick(Id("dlg.ok")) && !findProfile(L"Temp") && selProfile_ == 0, "profile deleted");
        check(SimClick(Id("prof.add")) && SimClick(Id("dlg.cancel")) && dlg_.kind == Dlg::None, "cancel closes the dialog");

        int row = -1;
        for (size_t i = 0; i < profiles_.All().size(); ++i) if (profiles_.All()[i].name == L"CI Game 2") row = int(i) + 1;
        check(row > 0 && SimClick(Id("prof.row", uint32_t(row))) && selProfile_ == row, "sidebar row selects the profile");
        check(SimClick(Id("prof.row", 0)) && selProfile_ == 0 && ui_.FgChoice() == 2, "Default row restores the default settings");
        check(SimClick(Id("prof.row", uint32_t(row))) && selProfile_ == row, "select CI Game 2 for the restart check");
        check(SimClick(Id("nav.about")) && page_ == Page::About, "About nav item opens About");
        check(SimClick(Id("nav.back")) && page_ == Page::Profile, "About back button");
        check(SimClick(Id("cap.refresh")), "window list refresh button");
        check(SimClick(Id("scale")), "Scale button responds (no window or countdown)");
        if (countdown_) ToggleScale();
    } else {
        LOGI("self-test (verify): settings after a restart");
        check(config_.theme == 2 && !theme_.dark, "theme Light persisted and applied");
        check(config_.autoStartProfiled, "auto-scale toggle persisted");
        check(config_.autoStartDelaySec == AppConfig{}.autoStartDelaySec + 1, "start delay persisted");
        check(config_.hotkeys[1] == wantKey, "rebound shortcut persisted");
        check(config_.defaults.FgChoice() == 2, "default profile: frame generation x3 persisted");
        check(config_.defaults.hudProtect != Settings{}.hudProtect, "default profile: toggle persisted");
        check(std::fabs(config_.defaults.rcasAmount - 0.75f) < 0.03f, "default profile: slider persisted");
        check(config_.defaults.algo == ScaleAlgo::FSR1, "default profile: dropdown persisted");
        const Profile* p = findProfile(L"CI Game 2");
        check(p != nullptr, "renamed profile persisted");
        if (p) {
            check(p->matchExe == L"ci_game.exe", "profile executable filter persisted");
            check(p->settings.scaleMode == ScaleMode::Integer, "profile settings persisted");
            check(p->autoScale, "profile auto-scale persisted");
        }
        check(!findProfile(L"Temp") && !findProfile(L"CI Game"), "deleted / renamed profiles stay gone");
        check(selProfile_ > 0 && profiles_.All()[size_t(selProfile_ - 1)].name == L"CI Game 2", "last selected profile restored");
        check(ui_.scaleMode == ScaleMode::Integer, "restored profile settings are on screen");
    }
    simulating_ = false;
    LOGI("self-test %s: %d failure(s)", write ? "write" : "verify", testFailures_);
    return testFailures_;
}

} // namespace fs
