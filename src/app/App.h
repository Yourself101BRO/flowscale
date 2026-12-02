// FlowScale — application shell (owns the main window; kept tiny on purpose).
#pragma once
#include "app/MainWindow.h"

namespace fs {

class App {
public:
    // screenshotPath: non-empty = render the main window once, save it as PNG, exit
    // (CI uses this for visual checks of the UI).
    int Run(HINSTANCE hInst, const std::wstring& screenshotPath = {}) {
        if (!wnd_.Create(hInst, screenshotPath)) return 1;
        return wnd_.Run();
    }

private:
    MainWindow wnd_;
};

} // namespace fs
