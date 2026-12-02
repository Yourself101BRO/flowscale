#include "core/AppConfig.h"
#include "util/Common.h"
#include "util/Log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs {

using json = nlohmann::json;

static const wchar_t* kActionNames[] = { L"Start / Stop", L"Cycle frame gen", L"Toggle overlay", L"Reload shader",
                                        L"Record session" };
static const char*    kActionKeys[]  = { "startStop", "cycleFrameGen", "toggleHud", "reloadShader", "recordSession" };

const wchar_t* AppConfig::ActionName(HotkeyAction a) { return kActionNames[size_t(a)]; }

static std::wstring ConfigPath() { return AppDataDir() + L"\\config.json"; }

std::string AppConfig::ToJson() const {
    json j;
    j["version"] = 1;
    j["defaults"] = json::parse(defaults.ToJson(), nullptr, false);
    json hk = json::object();
    for (size_t i = 0; i < hotkeys.size(); ++i) hk[kActionKeys[i]] = WideToUtf8(HotkeyToText(hotkeys[i]));
    j["hotkeys"] = hk;
    j["autoStartProfiled"] = autoStartProfiled;
    j["autoStartFullscreen"] = autoStartFullscreen;
    j["autoStartDelaySec"] = autoStartDelaySec;
    j["theme"] = theme;
    j["windowW"] = windowW;
    j["windowH"] = windowH;
    j["lastProfile"] = WideToUtf8(lastProfile);
    return j.dump(2);
}

void AppConfig::FromJson(const std::string& text) {
    const json j = json::parse(text, nullptr, /*allow_exceptions*/ false);
    if (j.is_discarded() || !j.is_object()) return;
    if (const auto it = j.find("defaults"); it != j.end() && it->is_object()) defaults.FromJson(it->dump());
    if (const auto it = j.find("hotkeys"); it != j.end() && it->is_object()) {
        for (size_t i = 0; i < hotkeys.size(); ++i) {
            const auto h = it->find(kActionKeys[i]);
            if (h == it->end() || !h->is_string()) continue;
            Hotkey parsed;
            const std::wstring t = Utf8ToWide(h->get<std::string>());
            if (t == L"(none)") hotkeys[i] = Hotkey{};
            else if (HotkeyFromText(t, &parsed) && IsSafeGlobalHotkey(parsed)) hotkeys[i] = parsed;
        }
    }
    if (const auto it = j.find("autoStartProfiled"); it != j.end() && it->is_boolean()) autoStartProfiled = it->get<bool>();
    if (const auto it = j.find("autoStartFullscreen"); it != j.end() && it->is_boolean()) autoStartFullscreen = it->get<bool>();
    if (const auto it = j.find("autoStartDelaySec"); it != j.end() && it->is_number_integer())
        autoStartDelaySec = std::clamp(it->get<int>(), 0, 30);
    if (const auto it = j.find("theme"); it != j.end() && it->is_number_integer()) theme = std::clamp(it->get<int>(), 0, 2);
    if (const auto it = j.find("windowW"); it != j.end() && it->is_number_integer()) windowW = std::clamp(it->get<int>(), 0, 16384);
    if (const auto it = j.find("windowH"); it != j.end() && it->is_number_integer()) windowH = std::clamp(it->get<int>(), 0, 16384);
    if (const auto it = j.find("lastProfile"); it != j.end() && it->is_string()) {
        lastProfile = Utf8ToWide(it->get<std::string>());
        if (lastProfile.size() > 128) lastProfile.clear();
    }
}

void AppConfig::Load() {
    std::ifstream f{ std::filesystem::path(ConfigPath()), std::ios::binary };
    if (!f) return;
    std::stringstream ss; ss << f.rdbuf();
    FromJson(ss.str());
    LOGI("Loaded config.json");
}

bool AppConfig::Save() const {
    const std::filesystem::path dst(ConfigPath());
    std::filesystem::path tmp = dst; tmp += L".tmp";
    {
        std::ofstream f{ tmp, std::ios::trunc | std::ios::binary };
        if (!f) { LOGE("Cannot write config.json"); return false; }
        f << ToJson();
        if (!f.good()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, dst, ec);
    if (ec) { LOGE("Cannot replace config.json: %s", ec.message().c_str()); return false; }
    return true;
}

} // namespace fs
