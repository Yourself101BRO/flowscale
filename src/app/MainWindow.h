// Lossful Shrinking — main window.
//
// Compact Fluent-style desktop layout, drawn entirely with Direct2D/DirectWrite:
//   * left sidebar: game profiles (+ / edit / delete) and Settings / About;
//   * header: status line and the accent Scale button;
//   * content: the selected profile as a multi-column grid of settings cards
//     (label left, compact control right), scrollable;
//   * modal dialogs for creating, editing and deleting profiles.
//
// The UI is immediate-mode: Frame() lays out, paints and registers hit
// regions in one pass, so what is drawn is exactly what is clickable. The same
// Frame() renders into the window or into an offscreen WIC bitmap (CI
// screenshots of every page and theme). A self-test mode drives the real
// widgets by id (press/release at their centres) and verifies that the
// settings persist across a restart.
#pragma once
#include "core/AppConfig.h"
#include "core/Engine.h"
#include "core/GameDetect.h"
#include "core/Profile.h"
#include "core/SessionLog.h"
#include "gfx/Device.h"
#include "gfx/GpuMonitor.h"
#include "ui/Theme.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fs {

struct UiOptions {
    std::wstring screenshotDir;     // non-empty: render every page to PNGs here, then exit
    std::wstring selfTest;          // "write" | "verify": drive the UI, check persistence, exit 0/1
};

class MainWindow {
public:
    bool Create(HINSTANCE hInst, const UiOptions& opt = {});
    int  Run();                                      // message loop

private:
    using R = D2D1_RECT_F;
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(HWND h, UINT msg, WPARAM wp, LPARAM lp);

    // ================================================================ UI core
    enum class Page { Profile, Settings, About };
    enum class Btn { Standard, Accent, Danger, Subtle };
    enum class Font { Caption, Body, BodyStrong, Subtitle, Title, Display };
    struct Hit {
        R        r{};
        uint32_t id = 0;
        int      cursor = 0;                         // 0 arrow, 1 hand, 2 I-beam
        std::function<void()> click;                 // released over the hit
        std::function<void(float x, float y)> drag;  // pressed / dragged (sliders)
        std::function<void(int dir)> wheel;          // spin boxes
        std::wstring tip;
    };
    struct Popup {                                   // open dropdown list
        uint32_t owner = 0;
        R        anchor{};
        std::vector<std::wstring> items;
        int      sel = -1, hot = -1;
        float    scroll = 0;
        std::function<void(int)> pick;
        double   openedAt = 0;
    };
    enum class Dlg { None, NewProfile, EditProfile, DeleteProfile };
    struct Dialog {
        Dlg          kind = Dlg::None;
        std::wstring title, exe, windowTitle, error;
        bool         autoScale = true;
        double       openedAt = 0;
    };

    // Frame: lay out + paint + register hits. Logical (96-dpi) units.
    void    Frame(float W, float H);
    void    PaintSidebar(float W, float H);
    void    PaintHeader(float W);
    void    PaintPage(float W, float H);
    void    PageProfile();
    void    PageSettings();
    void    PageAbout();
    void    PaintPopup(float W, float H);
    void    PaintDialog(float W, float H);
    void    PaintTooltip(float W, float H);

    // Card grid (two passes: measure heights, then place + paint).
    void    BeginCard(const wchar_t* title, int column);
    void    EndCard();
    R       Row(const wchar_t* label, float h, const wchar_t* tip = nullptr, bool enabled = true,
                const std::wstring& value = {});
    void    Divider();
    void    Note(const std::wstring& text);

    // Widgets (draw + register; no-ops in the measure pass).
    void    Toggle(uint32_t id, R ctrl, bool on, std::function<void()> flip, bool enabled = true);
    void    Dropdown(uint32_t id, R r, const std::vector<std::wstring>& items, int sel,
                     std::function<void(int)> pick, bool enabled = true);
    void    Spin(uint32_t id, R r, const std::wstring& text, std::function<void(int)> step, bool enabled = true);
    void    Slider(uint32_t id, R r, float t, std::function<void(float)> set, bool enabled = true);
    void    Button(uint32_t id, R r, const wchar_t* text, Btn style, std::function<void()> click,
                   bool enabled = true, wchar_t glyph = 0);
    void    TextBox(uint32_t id, R r, std::wstring* text, const wchar_t* placeholder);
    void    HotkeyBox(uint32_t id, R r, int action);
    void    NavItem(uint32_t id, R r, const std::wstring& text, wchar_t glyph, bool selected,
                    std::function<void()> click);
    void    Logo(float x, float y, float size);

    void    AddHit(Hit h);
    void    PushClip(R r);
    void    PopClip();
    void    Say(const std::wstring& msg);             // transient status line
    const Hit* HitAt(float x, float y) const;
    const Hit* HitById(uint32_t id) const;

    // Drawing primitives (current render target, logical units).
    ID2D1SolidColorBrush* Brush(unsigned rgb, float a = 1.0f);
    IDWriteTextFormat*    Fmt(Font f, DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING,
                              DWRITE_PARAGRAPH_ALIGNMENT pa = DWRITE_PARAGRAPH_ALIGNMENT_CENTER, bool wrap = false);
    IDWriteTextFormat*    IconFmt(float size);
    void    Fill(R r, unsigned c, float a = 1.f);
    void    Round(R r, float rad, unsigned c, float a = 1.f);
    void    Stroke(R r, float rad, unsigned c, float w = 1.f, float a = 1.f);
    void    Text(R r, const std::wstring& s, Font f, unsigned c,
                 DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING, float a = 1.f, bool wrap = false);
    void    Glyph(R r, wchar_t g, float size, unsigned c, float a = 1.f);
    void    Shadow(R r, float rad, float depth);
    float   Measure(const std::wstring& s, Font f);
    bool    Animate(uint32_t id, float target, float seconds, float* out);   // true while moving

    // ============================================================ behaviour
    void    ApplyTheme();                            // theme_ from config_.theme / system
    static bool SystemUsesLightTheme();
    void    Changed(bool restartEngine = false);     // ui_ edited: apply live + commit to profile
    void    CommitProfile();                          // ui_ -> selected profile (debounced save)
    void    FlushSaves();
    void    RefreshTargetList();
    void    RefreshMonitorList();
    void    RefreshGpuList();
    void    RefreshUserShaders();
    void    SelectProfile(int idx);                   // 0 = Default
    void    OpenProfileDialog(Dlg kind);
    void    SubmitDialog();
    void    CloseDialog();
    void    AutoMatchProfile();
    void    ApplyRecommendedSettings();
    void    RegisterHotkeys();
    bool    HandleHotkeyCapture(UINT vk, uint32_t mods);
    uint32_t CurrentMods() const;
    void    ToggleScale();                            // Scale button / hotkey
    void    BeginCountdown();
    void    CancelCountdown(const wchar_t* why);
    void    CountTick();
    void    StartEngine();
    void    StopEngine();
    void    UpdateStatus();
    void    OnEngineExited();
    void    StartRecording();
    void    StopRecording();
    void    RecordSample();
    void    OnDetectTick();
    void    ConfigureAutoStart();
    void    OpenFolder(const std::wstring& dir);
    bool    BrowseExe(std::wstring* path);
    static bool RunAtLogon();
    static void SetRunAtLogon(bool on);

    // Text input (focused text box).
    void    OnChar(wchar_t c);
    void    OnTextKey(UINT vk);
    void    Focus(uint32_t id, std::wstring* text);

    // Algorithm list = built-ins + shaders\user\*.hlsl.
    std::vector<std::wstring> AlgoItems() const;
    int     AlgoIndex() const;
    void    SetAlgoIndex(int i);

    // ============================================================ rendering
    void    D2DInit();
    void    RTEnsure();
    void    Paint();
    bool    RenderToPng(const std::wstring& path, float W, float H, float scale);
    void    TakeScreenshots();
    int     RunSelfTest(bool write);
    const Hit* SimFind(uint32_t id);                  // lays out; scrolls the page until the widget is visible
    bool    SimClick(uint32_t id);
    bool    SimDrag(uint32_t id, float t);
    void    SimType(const std::wstring& s);
    void    SimFrame();
    float   LogicalW() const;
    float   LogicalH() const;
    float   Scale() const { return float(dpi_) / 96.f; }

    // ================================================================ state
    static constexpr wchar_t kClass[] = L"LossfulShrinkingMainWnd";
    static constexpr float kDefaultW = 1040, kDefaultH = 700, kMinW = 760, kMinH = 520;
    static constexpr float kSidebarW = 248, kHeaderH = 56;

    HWND      hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    UINT      dpi_ = 96;
    UiOptions opt_;

    CPtr<ID2D1Factory1>         d2d_;
    CPtr<IDWriteFactory>        dwrite_;
    CPtr<ID2D1HwndRenderTarget> hwndRt_;
    ID2D1RenderTarget*          rt_ = nullptr;        // current target (window or offscreen)
    std::vector<std::pair<unsigned, CPtr<ID2D1SolidColorBrush>>> brushes_;
    std::map<uint64_t, CPtr<IDWriteTextFormat>> formats_;
    std::wstring uiFont_ = L"Segoe UI", iconFont_ = L"Segoe MDL2 Assets";
    float     opacity_ = 1.f;                         // multiplies every draw (fades)

    ui::Theme theme_ = ui::Theme::Dark();
    Page      page_ = Page::Profile;
    std::vector<Hit> hits_;
    std::vector<std::pair<uint32_t, std::wstring*>> focusOrder_;   // text boxes, in frame order (Tab)
    R         clip_{ 0, 0, 1e9f, 1e9f };
    std::vector<R> clipStack_;
    std::wstring pendingTip_;                         // attached to the next AddHit
    bool      snapAnims_ = false;                     // offscreen renders: no transitions
    double    dt_ = 0;
    double    statusHold_ = 0;                        // transient status message visible until
    int       exitCode_ = 0;
    uint32_t  hot_ = 0, pressed_ = 0, dragId_ = 0;
    std::function<void(float, float)> dragFn_;
    float     mouseX_ = -1, mouseY_ = -1;
    uint32_t  tipId_ = 0;
    double    tipSince_ = 0;
    std::wstring tipText_;
    float     scroll_ = 0, contentH_ = 0, viewH_ = 0;
    float     sideScroll_ = 0;
    Popup     popup_;
    bool      popupOpen_ = false;
    Dialog    dlg_;
    uint32_t  focusId_ = 0;
    std::wstring* focusText_ = nullptr;
    size_t    caret_ = 0;
    bool      caretOn_ = true;
    struct AnimState { float v = 0; bool init = false; };
    std::map<uint32_t, AnimState> anims_;
    double    lastFrame_ = 0;
    bool      animating_ = false;

    // Card grid state.
    bool      measure_ = false;
    std::vector<float> cardH_;
    std::vector<int>   cardCol_;
    int       cardIdx_ = 0, cols_ = 2;
    float     colX_[2]{}, colY_[2]{}, colW_ = 0, gridTop_ = 0;
    float     cardX_ = 0, cardY_ = 0, cy_ = 0;

    // Application state.
    Settings     ui_;                                 // settings of the selected profile
    AppConfig    config_;
    ProfileStore profiles_;
    int          selProfile_ = 0;                     // 0 = Default, i = profiles_.All()[i-1]
    std::vector<TargetWindow> targets_;
    int          selTarget_ = -1;
    std::vector<MonitorInfo> monitors_;
    std::vector<AdapterInfo> adapters_;
    std::vector<std::wstring> userShaders_;
    static constexpr int kBuiltinAlgos = 6;           // Nearest..FSR1; user shaders follow
    bool         configDirty_ = false, profilesDirty_ = false;

    int          captureHotkey_ = -1;                 // HotkeyAction being rebound, -1 = none
    bool         hotkeyRegistered_[size_t(HotkeyAction::Count)]{};
    std::wstring hotkeyWarning_;

    int          countdown_ = 0;
    bool         running_ = false;
    std::wstring statusText_;
    GpuMonitor   gpuMon_;
    AutoStarter  autoStarter_;
    FILE*        recFile_ = nullptr;
    double       recStart_ = 0;
    std::wstring recPath_;
    std::vector<SessionSample> recSamples_;

    // Self-test.
    int          testFailures_ = 0;
    uint32_t     simMods_ = 0;
    bool         simulating_ = false;

    static constexpr UINT_PTR kTimerStatus = 4, kTimerCount = 5, kTimerDetect = 6, kTimerStartup = 7,
                              kTimerSave = 8, kTimerCaret = 9, kTimerAnim = 10, kTimerTip = 11;
};

} // namespace fs
