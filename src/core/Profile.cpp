#include "core/Profile.h"
#include "util/Common.h"
#include "util/Log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <shlwapi.h>

#pragma comment(lib, "shlwapi.lib")

namespace fs {

using json = nlohmann::json;

std::wstring ProfileStore::FilePath() const { return AppDataDir() + L"\\profiles.json"; }

void ProfileStore::Load() {
    profiles_.clear();
    std::ifstream f{ std::filesystem::path(FilePath()) };
    if (!f) return;

    json j = json::parse(f, nullptr, /*allow_exceptions*/ false);
    if (j.is_discarded() || !j.is_array()) return;

    // Untrusted file: every field is type-checked; a bad entry is skipped,
    // never thrown (nlohmann's get<>() throws on type mismatch).
    auto str = [](const json& e, const char* k) -> std::wstring {
        const auto it = e.find(k);
        return (it != e.end() && it->is_string()) ? Utf8ToWide(it->get<std::string>()) : std::wstring{};
    };
    for (const auto& e : j) {
        if (!e.is_object()) continue;
        Profile p;
        p.name = str(e, "name");
        if (p.name.empty() || p.name.size() > 128) continue;
        p.matchExe   = str(e, "matchExe");
        p.matchTitle = str(e, "matchTitle");
        if (const auto it = e.find("autoScale"); it != e.end() && it->is_boolean()) p.autoScale = it->get<bool>();
        if (const auto it = e.find("settings"); it != e.end() && it->is_object())
            p.settings.FromJson(it->dump());
        profiles_.push_back(std::move(p));
        if (profiles_.size() >= 512) break;
    }
    LOGI("Loaded %zu profiles", profiles_.size());
}

bool ProfileStore::Save() const {
    json j = json::array();
    for (const auto& p : profiles_) {
        j.push_back({
            { "name",      WideToUtf8(p.name) },
            { "matchExe",  WideToUtf8(p.matchExe) },
            { "matchTitle",WideToUtf8(p.matchTitle) },
            { "autoScale", p.autoScale },
            { "settings",  json::parse(p.settings.ToJson(), nullptr, false) },
        });
    }
    // Write-then-rename so a crash mid-write never corrupts the store.
    const std::filesystem::path dst(FilePath());
    std::filesystem::path tmp = dst; tmp += L".tmp";
    {
        std::ofstream f{ tmp, std::ios::trunc | std::ios::binary };
        if (!f) { LOGE("Cannot write profiles.json"); return false; }
        f << j.dump(2);
        if (!f.good()) { LOGE("Write to profiles.json failed"); return false; }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, dst, ec);
    if (ec) { LOGE("Cannot replace profiles.json: %s", ec.message().c_str()); return false; }
    return true;
}

void ProfileStore::Upsert(const Profile& p) {
    const auto it = std::find_if(profiles_.begin(), profiles_.end(),
        [&](const Profile& e) { return _wcsicmp(e.name.c_str(), p.name.c_str()) == 0; });
    if (it != profiles_.end()) *it = p; else profiles_.push_back(p);
}

bool ProfileStore::Replace(const std::wstring& oldName, const Profile& p) {
    for (auto& e : profiles_)
        if (_wcsicmp(e.name.c_str(), oldName.c_str()) == 0) { e = p; return true; }
    profiles_.push_back(p);
    return false;
}

bool ProfileStore::Erase(const std::wstring& name) {
    const auto it = std::remove_if(profiles_.begin(), profiles_.end(),
        [&](const Profile& e) { return _wcsicmp(e.name.c_str(), name.c_str()) == 0; });
    const bool removed = it != profiles_.end();
    profiles_.erase(it, profiles_.end());
    return removed;
}

static bool ContainsCI(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return false;
    return StrStrIW(hay.c_str(), needle.c_str()) != nullptr;
}

std::optional<Profile> ProfileStore::Match(const std::wstring& exe, const std::wstring& title) const {
    for (const auto& p : profiles_) {
        if (!p.matchExe.empty() && !ContainsCI(exe, p.matchExe)) continue;
        if (!p.matchTitle.empty() && !ContainsCI(title, p.matchTitle)) continue;
        if (p.matchExe.empty() && p.matchTitle.empty()) continue;
        return p;
    }
    return std::nullopt;
}

} // namespace fs
