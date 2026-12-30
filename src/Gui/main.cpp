// sim36w - SIM/36 with a Windows user interface.
#include "Gui/Win32.h"

#include <objbase.h>
#include <shellapi.h>

#include "Gui/GuiIo.h"
#include "Gui/MainWindow.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int show)
{
    using namespace sim36;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof controls;
    controls.dwICC = ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES | ICC_USEREX_CLASSES | ICC_LINK_CLASS;
    InitCommonControlsEx(&controls);

    // One argument: the machine to open, as from a double click.
    std::wstring file;
    int count = 0;
    if (LPWSTR* words = CommandLineToArgvW(GetCommandLineW(), &count)) {
        if (count > 1) file = words[1];
        LocalFree(words);
    }

    int code = 2;
    gui::GuiIo io;
    host::OperatorIo::use(&io);
    {
        gui::MainWindow window(io);
        if (window.create(show, file)) code = window.run();
    }
    host::OperatorIo::use(nullptr);
    CoUninitialize();
    return code;
}
