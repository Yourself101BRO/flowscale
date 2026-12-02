// FlowScale entry point.
#include "app/App.h"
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

    // Command line: --ui-screenshot <file.png> renders the UI once and exits.
    std::wstring screenshot;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; ++i)
            if (std::wstring(argv[i]) == L"--ui-screenshot") screenshot = argv[i + 1];
        if (argv) LocalFree(argv);
    }

    // Single instance (not for screenshot runs).
    HANDLE mutex = screenshot.empty() ? CreateMutexW(nullptr, TRUE, L"FlowScale.SingleInstance") : nullptr;
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"FlowScale is already running.", L"FlowScale", MB_ICONINFORMATION);
        return 0;
    }

    // Per-monitor DPI awareness (topmost presenter geometry depends on it).
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // COM/WinRT apartment: MTA. Windows.Graphics.Capture factory activation
    // (RoGetActivationFactory / CreateFreeThreaded) needs an initialized
    // apartment, and MTA keeps the WGC threadpool handler free-threaded.
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
    catch (...) { /* keep going: DDA and the flow pipeline work without WinRT */ }

    fs::Log::OpenFile(fs::AppDataDir() + L"\\flowscale.log");
    LOGI("FlowScale %s starting", FS_VERSION);

    fs::App app;
    const int rc = app.Run(inst, screenshot);

    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return rc;
}
