// FlowScale — automatic game detection and auto-start policy
// (pure; unit-tested on every OS).
//
// The UI thread polls the foreground window (~2 Hz), fills WindowFacts, asks
// ClassifyWindow() whether it is a game FlowScale should take over, and feeds
// the answer to AutoStarter, which decides WHEN to start:
//   * the same candidate must stay in the foreground for `delaySec`
//     (quick Alt+Tab / focus flicker never starts anything);
//   * after the user stops FlowScale manually while a game is in the
//     foreground, that window is not auto-started again until it has lost
//     and regained the foreground.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>

namespace fs {

struct WindowFacts {
    uintptr_t    id = 0;                    // HWND value (identity only)
    std::wstring exe;                       // process image name, e.g. "game.exe"
    std::wstring title;
    int  winL = 0, winT = 0, winR = 0, winB = 0;      // window rect (screen px)
    int  monL = 0, monT = 0, monR = 0, monB = 0;      // its monitor's rect
    bool hasCaption = false;                // WS_CAPTION
    bool visible = true, minimized = false, cloaked = false, toolWindow = false;
    bool ownProcess = false;                // FlowScale itself
    bool hasProfile = false;                // a saved profile matches exe/title
};

enum class GameKind { NotAGame, Profiled, Fullscreen };

inline bool IsDeniedExe(const std::wstring& exe) {
    std::wstring e;
    for (wchar_t c : exe) e += wchar_t(std::towlower(c));
    static const wchar_t* deny[] = {
        // shell / system UI
        L"explorer.exe", L"applicationframehost.exe", L"searchhost.exe", L"searchapp.exe",
        L"startmenuexperiencehost.exe", L"shellexperiencehost.exe", L"textinputhost.exe",
        L"lockapp.exe", L"taskmgr.exe", L"systemsettings.exe", L"dwm.exe", L"logonui.exe",
        // browsers, video, communication, tools that often run borderless fullscreen
        L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"vivaldi.exe",
        L"vlc.exe", L"mpc-hc64.exe", L"mpv.exe", L"wmplayer.exe", L"discord.exe", L"teams.exe",
        L"ms-teams.exe", L"zoom.exe", L"slack.exe", L"obs64.exe", L"code.exe", L"devenv.exe",
        L"powerpnt.exe", L"winword.exe", L"excel.exe", L"acrobat.exe", L"acrord32.exe",
        // launchers
        L"steam.exe", L"steamwebhelper.exe", L"epicgameslauncher.exe", L"battle.net.exe",
        L"eadesktop.exe", L"galaxyclient.exe", L"upc.exe",
        // ourselves and the original
        L"flowscale.exe", L"losslessscaling.exe",
    };
    for (const wchar_t* d : deny) if (e == d) return true;
    return false;
}

inline GameKind ClassifyWindow(const WindowFacts& w) {
    if (w.ownProcess || !w.visible || w.minimized || w.cloaked || w.toolWindow) return GameKind::NotAGame;
    if (w.exe.empty() || IsDeniedExe(w.exe)) return GameKind::NotAGame;
    if (w.hasProfile) return GameKind::Profiled;
    const int tol = 2;
    const bool coversMonitor = w.monR > w.monL && w.monB > w.monT &&
                               w.winL <= w.monL + tol && w.winT <= w.monT + tol &&
                               w.winR >= w.monR - tol && w.winB >= w.monB - tol;
    if (coversMonitor && !w.hasCaption) return GameKind::Fullscreen;
    return GameKind::NotAGame;
}

class AutoStarter {
public:
    struct Config { bool profiled = false, fullscreen = false; double delaySec = 3.0; };

    void Configure(const Config& c) { cfg_ = c; }

    // Call ~2 Hz. `kind` is ClassifyWindow() of the current foreground window
    // (id 0 = none). Returns true exactly once when the engine should start
    // on `id`; the caller then starts and reports it with OnStarted().
    bool Update(double now, uintptr_t id, GameKind kind, bool engineRunning) {
        if (id != fgId_) {                   // foreground changed
            if (suppressId_ && fgId_ == suppressId_) suppressId_ = 0;   // left: lift suppression
            fgId_ = id;
            since_ = now;
        }
        if (engineRunning || id == 0 || id == suppressId_) return false;
        const bool wanted = (kind == GameKind::Profiled && (cfg_.profiled || cfg_.fullscreen)) ||
                            (kind == GameKind::Fullscreen && cfg_.fullscreen);
        if (!wanted) return false;
        return now - since_ >= cfg_.delaySec;
    }

    // The engine was started for `id` (by us or by the user).
    void OnStarted(uintptr_t id) { runningId_ = id; }
    // The user stopped the engine; do not restart this window while it stays foreground.
    void OnUserStopped() { suppressId_ = fgId_ ? fgId_ : runningId_; runningId_ = 0; }

    uintptr_t Suppressed() const { return suppressId_; }

private:
    Config    cfg_{};
    uintptr_t fgId_ = 0, suppressId_ = 0, runningId_ = 0;
    double    since_ = 0.0;
};

} // namespace fs
