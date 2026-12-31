#include "Gui/Win32.h"

#include <shellapi.h>
#include <commdlg.h>
#include <shlobj.h>

#include <algorithm>
#include <vector>

namespace sim36::gui {

std::wstring widen(const std::string& utf8)
{
    if (utf8.empty()) return {};
    const int length = static_cast<int>(utf8.size());
    const int need = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), length, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), length, wide.data(), need);
    return wide;
}

std::string narrow(const std::wstring& wide)
{
    if (wide.empty()) return {};
    const int length = static_cast<int>(wide.size());
    const int need = WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, utf8.data(), need, nullptr, nullptr);
    return utf8;
}

HINSTANCE instance() { return GetModuleHandleW(nullptr); }

std::wstring text(UINT id)
{
    // With no buffer, LoadString gives a pointer into the resource.
    const wchar_t* found = nullptr;
    const int length = LoadStringW(instance(), id, reinterpret_cast<LPWSTR>(&found), 0);
    return length > 0 ? std::wstring(found, static_cast<std::size_t>(length)) : std::wstring();
}

std::wstring text(UINT id, const std::wstring& one)
{
    std::wstring s = text(id);
    const std::size_t at = s.find(L"%1");
    if (at != std::wstring::npos) s.replace(at, 2, one);
    return s;
}

std::wstring text(UINT id, const std::wstring& one, const std::wstring& two)
{
    std::wstring s = text(id);
    const std::size_t at = s.find(L"%2");
    if (at != std::wstring::npos) s.replace(at, 2, two);
    const std::size_t first = s.find(L"%1");
    if (first != std::wstring::npos) s.replace(first, 2, one);
    return s;
}

void openLink(HWND owner, const NMHDR& link)
{
    ShellExecuteW(owner, L"open", reinterpret_cast<const NMLINK&>(link).item.szUrl, nullptr, nullptr, SW_SHOWNORMAL);
}

std::wstring windowText(HWND window)
{
    std::wstring s(static_cast<std::size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    const int length = GetWindowTextW(window, s.data(), static_cast<int>(s.size()));
    s.resize(static_cast<std::size_t>(length));
    return s;
}

int dpiOf(HWND window)
{
    // Windows 10 1607; not in the import library's reach on Windows 8.
    using ForWindow = UINT(WINAPI*)(HWND);
    static const auto forWindow = reinterpret_cast<ForWindow>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (forWindow != nullptr && window != nullptr)
        if (const UINT dpi = forWindow(window)) return static_cast<int>(dpi);
    // Windows 8.1.
    using ForMonitor = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto forMonitor = shcore == nullptr ? nullptr
        : reinterpret_cast<ForMonitor>(reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor")));
    UINT x = 0, y = 0;
    if (forMonitor != nullptr && window != nullptr &&
        SUCCEEDED(forMonitor(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), 0, &x, &y)) && x != 0)
        return static_cast<int>(x);
    HDC dc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    return dpi;
}

int scaled(HWND window, int value) { return MulDiv(value, dpiOf(window), 96); }

HFONT messageFont(int dpi)
{
    NONCLIENTMETRICSW m{};
    m.cbSize = sizeof m;
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0);
    HDC dc = GetDC(nullptr);
    const int system = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    m.lfMessageFont.lfHeight = MulDiv(m.lfMessageFont.lfHeight, dpi, system);
    return CreateFontIndirectW(&m.lfMessageFont);
}

HFONT fixedFont(int dpi, int points)
{
    LOGFONTW f{};
    f.lfHeight = -MulDiv(points, dpi, 72);
    f.lfWeight = FW_NORMAL;
    f.lfCharSet = DEFAULT_CHARSET;
    f.lfQuality = CLEARTYPE_QUALITY;
    f.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    lstrcpynW(f.lfFaceName, L"Consolas", LF_FACESIZE);
    return CreateFontIndirectW(&f);
}

std::wstring chooseFile(HWND owner, bool save, UINT filterId, const std::wstring& start, const wchar_t* extension,
                        bool askReplace, int* type)
{
    std::wstring filter = text(filterId);
    std::replace(filter.begin(), filter.end(), L'|', L'\0');
    filter.push_back(L'\0');
    std::vector<wchar_t> path(32768, L'\0');
    lstrcpynW(path.data(), start.c_str(), static_cast<int>(path.size()));
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = owner;
    o.lpstrFilter = filter.c_str();
    o.lpstrFile = path.data();
    o.nMaxFile = static_cast<DWORD>(path.size());
    o.lpstrDefExt = extension;
    // NOCHANGEDIR: files the machine names stay relative to where it started.
    o.Flags = OFN_EXPLORER | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
              (!save ? OFN_FILEMUSTEXIST : askReplace ? OFN_OVERWRITEPROMPT : 0);
    if (type != nullptr) o.nFilterIndex = static_cast<DWORD>(*type);
    if (!(save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o))) return {};
    if (type != nullptr) *type = static_cast<int>(o.nFilterIndex);
    return path.data();
}

std::wstring chooseFolder(HWND owner, const std::wstring& start)
{
    std::wstring chosen;
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return chosen;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    IShellItem* item = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dialog->SetFolder(item);
        item->Release();
        item = nullptr;
    }
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            chosen = path;
            CoTaskMemFree(path);
        }
        item->Release();
    }
    dialog->Release();
    return chosen;
}

std::wstring documentsFolder()
{
    std::wstring folder;
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &path))) folder = path;
    CoTaskMemFree(path);
    return folder;
}

void showError(HWND owner, const std::wstring& message)
{
    MessageBoxW(owner, message.c_str(), text(IDS_APP_TITLE).c_str(), MB_OK | MB_ICONERROR);
}

bool askYesNo(HWND owner, const std::wstring& question, bool defaultYes)
{
    return MessageBoxW(owner, question.c_str(), text(IDS_APP_TITLE).c_str(),
                       MB_YESNO | MB_ICONQUESTION | (defaultYes ? MB_DEFBUTTON1 : MB_DEFBUTTON2)) == IDYES;
}

namespace {

struct Asked {
    std::wstring question;
    std::wstring answer;
};

INT_PTR CALLBACK askProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        SetDlgItemTextW(dialog, IDC_ASK_QUESTION, reinterpret_cast<Asked*>(lp)->question.c_str());
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        if (LOWORD(wp) == IDOK)
            reinterpret_cast<Asked*>(GetWindowLongPtrW(dialog, DWLP_USER))->answer =
                windowText(GetDlgItem(dialog, IDC_ASK_ANSWER));
        EndDialog(dialog, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

}  // namespace

std::optional<std::wstring> askText(HWND owner, const std::wstring& question)
{
    Asked asked{question, {}};
    if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_ASK), owner, askProc, reinterpret_cast<LPARAM>(&asked)) != IDOK)
        return std::nullopt;
    return asked.answer;
}

bool readSetting(const wchar_t* name, void* value, DWORD size)
{
    DWORD found = size;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\SIM36", name, RRF_RT_REG_BINARY, nullptr, value, &found) ==
               ERROR_SUCCESS &&
           found == size;
}

void writeSetting(const wchar_t* name, const void* value, DWORD size)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\SIM36", name, REG_BINARY, value, size);
}

std::string readSettingText(const wchar_t* name)
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\SIM36", name, RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS)
        return {};
    std::string value(size, '\0');
    return size != 0 && readSetting(name, value.data(), size) ? value : std::string();
}

void writeSettingText(const wchar_t* name, const std::string& value)
{
    writeSetting(name, value.data(), static_cast<DWORD>(value.size()));
}

}  // namespace sim36::gui
