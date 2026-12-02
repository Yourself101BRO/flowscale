// Application configuration persisted across runs
// (%LOCALAPPDATA%\LossfulShrinking\config.json): the "Default" profile's settings,
// the global shortcuts and the automatic game detection options.
// Per-game profiles live separately in profiles.json (ProfileStore).
#pragma once
#include <array>
#include <string>
#include "core/HotkeyText.h"
#include "core/Settings.h"

namespace fs {

enum class HotkeyAction { StartStop = 0, CycleFrameGen, ToggleHud, ReloadShader, RecordSession, Count };

struct AppConfig {
    Settings defaults;                                     // the "Default" profile
    std::array<Hotkey, size_t(HotkeyAction::Count)> hotkeys{ {
        { Hotkey::kCtrl | Hotkey::kAlt, 'S' },
        { Hotkey::kCtrl | Hotkey::kAlt, 'G' },
        { Hotkey::kCtrl | Hotkey::kAlt, 'H' },
        { Hotkey::kCtrl | Hotkey::kAlt, 0x74 },           // F5
        { Hotkey::kCtrl | Hotkey::kAlt, 'R' },            // record session
    } };
    // Automatic game detection (Phase 3): start scaling when a matching game
    // comes to the foreground.
    bool autoStartProfiled = false;      // games that have a saved profile
    bool autoStartFullscreen = false;    // any borderless/fullscreen app not on the deny list
    int  autoStartDelaySec = 3;          // grace period before starting (focus switches cancel it)
    // Interface.
    int          theme = 0;              // 0 = follow Windows, 1 = dark, 2 = light
    int          windowW = 0, windowH = 0;   // last client size (logical px); 0 = default
    std::wstring lastProfile;            // selected profile at exit ("" = Default)

    static const wchar_t* ActionName(HotkeyAction a);

    std::string ToJson() const;
    void        FromJson(const std::string& text);   // tolerant: bad fields keep defaults
    void        Load();                               // missing file = defaults
    bool        Save() const;                         // atomic (write + rename)
};

} // namespace fs
