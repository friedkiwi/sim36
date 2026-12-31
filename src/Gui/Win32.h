// Windows headers and the small helpers every window of the GUI uses.  The
// core speaks UTF-8; the window API is called in its wide form throughout.
#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>

// Windows 8.1; the core is built for the Windows 7 API.
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#include <optional>
#include <string>

#include "Gui/resource.h"

namespace sim36::gui {

std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& wide);

// A string resource, with %1 replaced when one is given.
std::wstring text(UINT id);
std::wstring text(UINT id, const std::wstring& one);
std::wstring text(UINT id, const std::wstring& one, const std::wstring& two);

std::wstring windowText(HWND window);
// A SysLink's address, in the browser.
void openLink(HWND owner, const NMHDR& link);

// The window's DPI: per monitor where Windows has it (8.1, 10), else the
// system's.
int dpiOf(HWND window);
// `value` in 96-DPI units, in the window's pixels.
int scaled(HWND window, int value);

// The font Windows uses for messages, and a fixed-width one, at this DPI.
// The caller deletes them.
HFONT messageFont(int dpi);
HFONT fixedFont(int dpi, int points);

// Open or save; empty when cancelled.  `filter` is a string resource with |
// for its separators.  Save asks before an existing file is chosen.  `type`
// is the filter's entry, from 1: the one to start with, then the one chosen.
std::wstring chooseFile(HWND owner, bool save, UINT filter, const std::wstring& start = {},
                        const wchar_t* extension = nullptr, bool askReplace = true, int* type = nullptr);
std::wstring chooseFolder(HWND owner, const std::wstring& start = {});
// The user's Documents folder; empty when there is none.
std::wstring documentsFolder();

// Message boxes with the program's name as the title.
void showError(HWND owner, const std::wstring& message);
bool askYesNo(HWND owner, const std::wstring& question, bool defaultYes = false);

// The question with a line for the answer; nullopt when cancelled.
std::optional<std::wstring> askText(HWND owner, const std::wstring& question);

// Per-user settings, in HKEY_CURRENT_USER\\Software\\SIM36.  Reading is false
// unless the value has exactly this size.
bool readSetting(const wchar_t* name, void* value, DWORD size);
void writeSetting(const wchar_t* name, const void* value, DWORD size);
// Text of any length; empty when there is none.
std::string readSettingText(const wchar_t* name);
void writeSettingText(const wchar_t* name, const std::string& value);

HINSTANCE instance();

}  // namespace sim36::gui
