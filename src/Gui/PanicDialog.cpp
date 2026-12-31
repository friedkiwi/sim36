#include "Gui/PanicDialog.h"

#include <filesystem>

namespace sim36::gui {

namespace {

std::wstring firstName()
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t when[32];
    wsprintfW(when, L"%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return (std::filesystem::path(documentsFolder()) / text(IDS_PANIC_FILE, when)).wstring();
}

INT_PTR CALLBACK proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wp) != IDOK) return FALSE;
    // Without a file the dialog stays, with what was typed.
    const std::wstring file = chooseFile(dialog, true, IDS_FILTER_PANIC, firstName(), L"zip");
    if (file.empty()) return TRUE;
    auto& report = *reinterpret_cast<host::FaultReport*>(GetWindowLongPtrW(dialog, DWLP_USER));
    report.happened = narrow(windowText(GetDlgItem(dialog, IDC_PANIC_HAPPENED)));
    report.reproduction = narrow(windowText(GetDlgItem(dialog, IDC_PANIC_REPRODUCE)));
    report.file = narrow(file);
    EndDialog(dialog, IDOK);
    return TRUE;
}

}  // namespace

std::optional<host::FaultReport> askPanicDump(HWND owner)
{
    host::FaultReport report;
    if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_PANIC), owner, proc, reinterpret_cast<LPARAM>(&report)) != IDOK)
        return std::nullopt;
    return report;
}

}  // namespace sim36::gui
