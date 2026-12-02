// Process paths + UTF-8/UTF-16 helpers (shared by the app and the GPU tests).
#include "util/Common.h"
#include "util/Brand.h"
#include <shlobj.h>

#pragma comment(lib, "shell32.lib")

namespace fs {

namespace {
// Resolved once, on first use (no static-initialization-order dependency).
struct Paths {
    std::wstring appData, shaderDir, modelsDir;
    Paths() {
        wchar_t base[MAX_PATH]{};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, base))) {
            appData = std::wstring(base) + L"\\" + brand::kDataDir;
            // First start after the rename: move the old settings folder over.
            const std::wstring legacy = std::wstring(base) + L"\\" + brand::kLegacyDataDir;
            if (GetFileAttributesW(appData.c_str()) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES)
                MoveFileW(legacy.c_str(), appData.c_str());
            CreateDirectoryW(appData.c_str(), nullptr);
        }
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash);
        shaderDir = dir + L"\\shaders";
        modelsDir = dir + L"\\models";
        CreateDirectoryW(modelsDir.c_str(), nullptr);
    }
};
const Paths& P() { static const Paths p; return p; }
} // namespace

std::wstring AppDataDir() { return P().appData; }
std::wstring ShaderDir()  { return P().shaderDir; }
std::wstring ModelsDir()  { return P().modelsDir; }

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace fs
