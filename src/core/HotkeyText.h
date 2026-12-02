// FlowScale — global shortcut model + text form (pure; unit-tested on every OS).
//
// Values mirror Win32: modifier flags are RegisterHotKey's MOD_* bits and key
// codes are virtual-key codes, so a Hotkey can be registered directly.
#pragma once
#include <cstdint>
#include <cwctype>
#include <string>

namespace fs {

struct Hotkey {
    static constexpr uint32_t kAlt = 0x0001, kCtrl = 0x0002, kShift = 0x0004, kWin = 0x0008;
    uint32_t mods = 0;    // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN
    uint32_t vk = 0;      // virtual-key code; 0 = unassigned
    bool Valid() const { return vk != 0; }
    bool operator==(const Hotkey& o) const { return mods == o.mods && vk == o.vk; }
};

// Global shortcuts must include Ctrl or Alt (or Win), otherwise they steal a
// plain key (or Shift+key) from every application.
inline bool IsSafeGlobalHotkey(const Hotkey& h) {
    return h.Valid() && (h.mods & (Hotkey::kCtrl | Hotkey::kAlt | Hotkey::kWin)) != 0;
}

namespace hotkey_detail {
struct Named { const wchar_t* name; uint32_t vk; };
inline const Named* Table(size_t* n) {
    static const Named t[] = {
        { L"Space", 0x20 }, { L"PageUp", 0x21 }, { L"PageDown", 0x22 }, { L"End", 0x23 },
        { L"Home", 0x24 }, { L"Left", 0x25 }, { L"Up", 0x26 }, { L"Right", 0x27 }, { L"Down", 0x28 },
        { L"Insert", 0x2D }, { L"Delete", 0x2E }, { L"Pause", 0x13 }, { L"ScrollLock", 0x91 },
        { L"Num0", 0x60 }, { L"Num1", 0x61 }, { L"Num2", 0x62 }, { L"Num3", 0x63 }, { L"Num4", 0x64 },
        { L"Num5", 0x65 }, { L"Num6", 0x66 }, { L"Num7", 0x67 }, { L"Num8", 0x68 }, { L"Num9", 0x69 },
    };
    *n = sizeof(t) / sizeof(t[0]);
    return t;
}
inline std::wstring Upper(std::wstring s) { for (auto& c : s) c = wchar_t(std::towupper(c)); return s; }
} // namespace hotkey_detail

inline std::wstring KeyName(uint32_t vk) {
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::wstring(1, wchar_t(vk));
    if (vk >= 0x70 && vk <= 0x87) return L"F" + std::to_wstring(vk - 0x70 + 1);       // F1..F24
    size_t n = 0;
    const auto* t = hotkey_detail::Table(&n);
    for (size_t i = 0; i < n; ++i) if (t[i].vk == vk) return t[i].name;
    return L"VK" + std::to_wstring(vk);
}

inline std::wstring HotkeyToText(const Hotkey& h) {
    if (!h.Valid()) return L"(none)";
    std::wstring s;
    if (h.mods & Hotkey::kCtrl)  s += L"Ctrl+";
    if (h.mods & Hotkey::kAlt)   s += L"Alt+";
    if (h.mods & Hotkey::kShift) s += L"Shift+";
    if (h.mods & Hotkey::kWin)   s += L"Win+";
    return s + KeyName(h.vk);
}

// Parses "Ctrl+Alt+S", "ctrl + shift + f9", "Alt+Num5". Case-insensitive,
// spaces ignored, modifiers in any order. Returns false on anything else.
inline bool HotkeyFromText(const std::wstring& text, Hotkey* out) {
    using namespace hotkey_detail;
    std::wstring s;
    for (wchar_t c : text) if (c != L' ' && c != L'\t') s += c;
    if (s.empty()) return false;
    Hotkey h;
    size_t start = 0;
    while (true) {
        const size_t plus = s.find(L'+', start);
        const std::wstring part = Upper(s.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start));
        if (part.empty()) return false;
        if (plus != std::wstring::npos) {                    // a modifier
            if (part == L"CTRL" || part == L"CONTROL") h.mods |= Hotkey::kCtrl;
            else if (part == L"ALT")                       h.mods |= Hotkey::kAlt;
            else if (part == L"SHIFT")                     h.mods |= Hotkey::kShift;
            else if (part == L"WIN")                       h.mods |= Hotkey::kWin;
            else return false;
            start = plus + 1;
            continue;
        }
        // the key (last part)
        if (part.size() == 1 && ((part[0] >= L'A' && part[0] <= L'Z') || (part[0] >= L'0' && part[0] <= L'9'))) {
            h.vk = uint32_t(part[0]);
        } else if (part.size() >= 2 && part[0] == L'F') {
            int n = 0;
            for (size_t i = 1; i < part.size(); ++i) {
                if (part[i] < L'0' || part[i] > L'9') return false;
                n = n * 10 + int(part[i] - L'0');
            }
            if (n < 1 || n > 24) return false;
            h.vk = uint32_t(0x70 + n - 1);
        } else {
            size_t n = 0;
            const auto* t = Table(&n);
            for (size_t i = 0; i < n && !h.vk; ++i) if (Upper(t[i].name) == part) h.vk = t[i].vk;
            if (!h.vk) return false;
        }
        break;
    }
    *out = h;
    return true;
}

} // namespace fs
