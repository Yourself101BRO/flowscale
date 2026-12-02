// Lossful Shrinking entry point.
#include "app/App.h"
#include "util/Brand.h"
#include "util/Common.h"
#include "util/Log.h"
#include "gfx/VirtualCursor.h"
#include <shellapi.h>
#include <winrt/base.h>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    UNREFERENCED_PARAMETER(show);

    // DLL planting hardening: never resolve DLLs from the current directory or
    // PATH; only the exe directory (onnxruntime.dll, DirectML.dll) and System32.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

    // A crash must never leave the system cursor hidden or confined.
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS*) -> LONG {
        fs::VirtualCursor::EmergencyRestore();
        return EXCEPTION_CONTINUE_SEARCH;
    });

    // Command line (CI / testing):
    //   --ui-screenshots <dir>        render every page and dialog to PNGs, then exit
    //   --ui-selftest write|verify    drive the UI and check settings persistence; exit code 0 = pass
    fs::UiOptions opt;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; ++i) {
            const std::wstring a = argv[i];
            if (a == L"--ui-screenshots") opt.screenshotDir = argv[i + 1];
            else if (a == L"--ui-selftest") opt.selfTest = argv[i + 1];
        }
        if (argv) LocalFree(argv);
    }
    const bool headless = !opt.screenshotDir.empty() || !opt.selfTest.empty();

    // Single instance (not for test runs).
    HANDLE mutex = headless ? nullptr : CreateMutexW(nullptr, TRUE, fs::brand::kMutex);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"Lossful Shrinking is already running.", fs::brand::kName, MB_ICONINFORMATION);
        return 0;
    }

    // Per-monitor DPI awareness (topmost presenter geometry depends on it).
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // COM/WinRT apartment: MTA. Windows.Graphics.Capture factory activation
    // (RoGetActivationFactory / CreateFreeThreaded) needs an initialized
    // apartment, and MTA keeps the WGC threadpool handler free-threaded.
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
    catch (...) { /* keep going: DDA and the flow pipeline work without WinRT */ }

    fs::Log::OpenFile(fs::AppDataDir() + L"\\" + fs::brand::kLogFile);
    LOGI("%s %s starting", fs::brand::kNameA, FS_VERSION);

    fs::App app;
    const int rc = app.Run(inst, opt);

    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return rc;
}
