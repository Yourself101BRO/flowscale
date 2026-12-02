// shellapi.h stub
#pragma once
#include <windows.h>
inline void* ShellExecuteW(HWND hwnd, LPCWSTR op, LPCWSTR file, LPCWSTR params, LPCWSTR dir, int show) {
    (void)hwnd; (void)op; (void)file; (void)params; (void)dir; (void)show; return nullptr;
}
inline LPWSTR* CommandLineToArgvW(LPCWSTR, int* argc) { if (argc) *argc = 0; return nullptr; }
