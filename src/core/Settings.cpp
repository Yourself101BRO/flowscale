#include "core/Settings.h"
#include "util/Common.h"
#include <nlohmann/json.hpp>
#include <algorithm>

namespace fs {

using json = nlohmann::json;

static const wchar_t* kAlgoNames[]  = { L"Nearest", L"Bilinear", L"Sharp Bilinear", L"Lanczos 3", L"FS1 (Edge-adaptive)",
                                        L"AMD FSR 1 (EASU)", L"User shader" };
static const wchar_t* kModeNames[]  = { L"Fit (keep aspect)", L"Stretch", L"Integer", L"Custom factor" };
static const wchar_t* kQualNames[]  = { L"Performance", L"Balanced", L"Quality" };
// Frame-generation choices: index -> (mode, multiplier).
struct FgChoiceDef { const wchar_t* name; FgMode mode; int mult; };
static const FgChoiceDef kFgChoices[] = {
    { L"Off", FgMode::Off, 2 },
    { L"x2", FgMode::Fixed, 2 }, { L"x3", FgMode::Fixed, 3 }, { L"x4", FgMode::Fixed, 4 },
    { L"x5", FgMode::Fixed, 5 }, { L"x6", FgMode::Fixed, 6 }, { L"x7", FgMode::Fixed, 7 },
    { L"x8", FgMode::Fixed, 8 },
    { L"Adaptive (fill refresh)", FgMode::Adaptive, 2 },
};

std::string Settings::ToJson() const {
    json j;
    j["version"]      = 3;
    j["algo"]         = static_cast<int>(algo);
    j["scaleMode"]    = static_cast<int>(scaleMode);
    j["scale"]        = scaleFactor;
    j["fg"]           = static_cast<int>(fgMode);
    j["fgMult"]       = fgMultiplier;
    j["fgQuality"]    = static_cast<int>(fgQuality);
    j["predictive"]   = predictive;
    j["cas"]          = casAmount;
    j["rcas"]         = rcasAmount;
    j["artifactSup"]  = artifactSuppression;
    j["hud"]          = showHud;
    j["hdr"]          = hdrPass;
    j["tearing"]      = allowTearing;
    j["hudLock"]      = hudProtect;
    j["autoQuality"]  = autoQuality;
    j["virtualCursor"] = virtualCursor;
    j["fpsCap"]       = fpsCap;
    j["userShader"]   = WideToUtf8(userShaderName);
    j["outputMonitor"] = WideToUtf8(outputMonitor);
    j["gpu"]          = WideToUtf8(gpuAdapter);
    j["title"]        = WideToUtf8(targetTitle);
    j["exe"]          = WideToUtf8(targetExe);
    return j.dump(2);
}

void Settings::FromJson(const std::string& text) {
    json j = json::parse(text, /*cb*/ nullptr, /*allow_exceptions*/ false);
    if (j.is_discarded() || !j.is_object()) return;
    auto get = [&](const char* k) { return j.contains(k) ? j.at(k) : json(); };

    // v3 inserted FSR1 at index 5: in older files 5 meant "User shader".
    const int ver = (j.contains("version") && j.at("version").is_number_integer()) ? j.at("version").get<int>() : 1;
    if (auto v = get("algo");    v.is_number_integer()) {
        int a = v.get<int>();
        if (ver < 3 && a == 5) a = int(ScaleAlgo::UserShader);
        algo = static_cast<ScaleAlgo>(std::clamp(a, 0, int(ScaleAlgo::UserShader)));
    }
    if (auto v = get("scale");   v.is_number())         scaleFactor = std::clamp(v.get<float>(), 0.25f, 6.0f);
    if (auto v = get("scaleMode"); v.is_number_integer()) scaleMode = static_cast<ScaleMode>(std::clamp(v.get<int>(), 0, 3));
    if (auto v = get("fg");      v.is_number_integer()) fgMode     = static_cast<FgMode>(std::clamp(v.get<int>(), 0, 2));
    else if (auto o = get("fgMode"); o.is_number_integer()) {      // v1 schema: 0=Off 1=x2 2=x3 3=x4
        const int m = std::clamp(o.get<int>(), 0, 3);
        fgMode = m == 0 ? FgMode::Off : FgMode::Fixed;
        fgMultiplier = m + 1;
    }
    if (auto v = get("fgMult");  v.is_number_integer()) fgMultiplier = std::clamp(v.get<int>(), 2, 8);
    if (auto v = get("fgQuality"); v.is_number_integer()) fgQuality = static_cast<FgQuality>(std::clamp(v.get<int>(), 0, 2));
    if (auto v = get("predictive"); v.is_boolean())     predictive = v.get<bool>();
    if (auto v = get("cas");     v.is_number())         casAmount  = std::clamp(v.get<float>(), 0.0f, 1.0f);
    if (auto v = get("rcas");    v.is_number())         rcasAmount = std::clamp(v.get<float>(), 0.0f, 1.0f);
    if (auto v = get("artifactSup"); v.is_number())     artifactSuppression = std::clamp(v.get<float>(), 0.0f, 1.0f);
    if (auto v = get("hud");     v.is_boolean())        showHud    = v.get<bool>();
    if (auto v = get("hdr");     v.is_boolean())        hdrPass    = v.get<bool>();
    if (auto v = get("tearing"); v.is_boolean())        allowTearing = v.get<bool>();
    if (auto v = get("hudLock"); v.is_boolean())        hudProtect = v.get<bool>();
    if (auto v = get("autoQuality"); v.is_boolean())    autoQuality = v.get<bool>();
    if (auto v = get("virtualCursor"); v.is_boolean())  virtualCursor = v.get<bool>();
    if (auto v = get("fpsCap");  v.is_number_integer()) fpsCap     = std::clamp(v.get<int>(), 0, 1000);
    if (auto v = get("userShader"); v.is_string())      userShaderName = Utf8ToWide(v.get<std::string>());
    if (auto v = get("outputMonitor"); v.is_string())   outputMonitor = Utf8ToWide(v.get<std::string>());
    if (auto v = get("gpu"); v.is_string())             gpuAdapter = Utf8ToWide(v.get<std::string>());
    if (auto v = get("title");   v.is_string())         targetTitle = Utf8ToWide(v.get<std::string>());
    if (auto v = get("exe");     v.is_string())         targetExe   = Utf8ToWide(v.get<std::string>());
}

const wchar_t* Settings::AlgoName(ScaleAlgo a)      { return kAlgoNames[static_cast<int>(a)]; }
const wchar_t* Settings::ScaleModeName(ScaleMode m) { return kModeNames[static_cast<int>(m)]; }

int Settings::FgChoiceCount() { return int(sizeof(kFgChoices) / sizeof(kFgChoices[0])); }
const wchar_t* Settings::FgChoiceName(int i) { return kFgChoices[std::clamp(i, 0, FgChoiceCount() - 1)].name; }
void Settings::SetFgChoice(int i) {
    const auto& c = kFgChoices[std::clamp(i, 0, FgChoiceCount() - 1)];
    fgMode = c.mode;
    if (c.mode == FgMode::Fixed) fgMultiplier = c.mult;
}
int Settings::FgChoice() const {
    for (int i = 0; i < FgChoiceCount(); ++i) {
        const auto& c = kFgChoices[i];
        if (c.mode == fgMode && (fgMode != FgMode::Fixed || c.mult == fgMultiplier)) return i;
    }
    return 0;
}
std::wstring Settings::FgLabel() const {
    switch (fgMode) {
    case FgMode::Off:      return L"Off";
    case FgMode::Fixed:    return L"x" + std::to_wstring(fgMultiplier);
    case FgMode::Adaptive: return L"Adaptive";
    }
    return L"Off";
}
const wchar_t* Settings::FgQualityName(FgQuality q) { return kQualNames[static_cast<int>(q)]; }

} // namespace fs
