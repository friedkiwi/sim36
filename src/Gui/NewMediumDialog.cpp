#include "Gui/NewMediumDialog.h"

#include <filesystem>

#include "Gui/Model/NewMedium.h"

namespace sim36::gui {

namespace {

constexpr int kVolumeLength = 6;

}  // namespace

std::string NewMediumDialog::run(HWND owner)
{
    DialogBoxParamW(instance(), MAKEINTRESOURCEW(tape_ ? IDD_NEW_TAPE : IDD_NEW_DISKETTE), owner, proc,
                    reinterpret_cast<LPARAM>(this));
    return command_;
}

INT_PTR CALLBACK NewMediumDialog::proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        auto* self = reinterpret_cast<NewMediumDialog*>(lp);
        self->dialog_ = dialog;
        self->start();
        return TRUE;
    }
    auto* self = reinterpret_cast<NewMediumDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (self == nullptr || message != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case IDC_NEW_BROWSE: self->browse(); return TRUE;
    case IDC_NEW_FILE:
    case IDC_NEW_VOLUME:
        if (HIWORD(wp) == EN_CHANGE) self->update();
        return TRUE;
    case IDC_NEW_TYPE:
        if (HIWORD(wp) == CBN_SELCHANGE) self->showUse();
        return TRUE;
    case IDOK: self->accept(); return TRUE;
    case IDCANCEL: EndDialog(dialog, IDCANCEL); return TRUE;
    default: return FALSE;
    }
}

void NewMediumDialog::start()
{
    if (tape_) {
        SendDlgItemMessageW(dialog_, IDC_NEW_VOLUME, EM_LIMITTEXT, kVolumeLength, 0);
        SetDlgItemTextW(dialog_, IDC_NEW_VOLUME, text(IDS_NEW_TAPE_VOLUME).c_str());
    } else {
        formats_ = offeredDiskettes();
        for (const auto& f : formats_) {
            const UINT name = f.diskette1 ? IDS_DISKETTE_8_SINGLE : f.eightInch ? IDS_DISKETTE_8 : IDS_DISKETTE_525;
            const std::wstring label = text(name, std::to_wstring(disketteKilobytes(f)));
            SendDlgItemMessageW(dialog_, IDC_NEW_TYPE, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
        SendDlgItemMessageW(dialog_, IDC_NEW_TYPE, CB_SETCURSEL, defaultDiskette(formats_, model_), 0);
        showUse();
    }
    const std::filesystem::path folder = documentsFolder();
    const std::wstring name = text(tape_ ? IDS_NEW_TAPE_FILE : IDS_NEW_DISKETTE_FILE);
    SetDlgItemTextW(dialog_, IDC_NEW_FILE, (folder / name).c_str());
    update();
}

std::wstring NewMediumDialog::value(int id) const
{
    const std::wstring s = windowText(GetDlgItem(dialog_, id));
    const std::size_t from = s.find_first_not_of(L" \t\"");
    return from == std::wstring::npos ? std::wstring() : s.substr(from, s.find_last_not_of(L" \t\"") - from + 1);
}

void NewMediumDialog::showUse()
{
    const LRESULT at = SendDlgItemMessageW(dialog_, IDC_NEW_TYPE, CB_GETCURSEL, 0, 0);
    if (at < 0) return;
    const auto& f = formats_[static_cast<std::size_t>(at)];
    const DisketteUse use = disketteUse(f);
    SetDlgItemTextW(dialog_, IDC_NEW_USE,
                    text(use == DisketteUse::BasicExchange ? IDS_DISKETTE_USE_BASIC
                         : use == DisketteUse::Save        ? (f.eightInch ? IDS_DISKETTE_USE_SAVE_8 : IDS_DISKETTE_USE_SAVE_525)
                         : f.eightInch                     ? IDS_DISKETTE_USE_EXCHANGE_8
                                                           : IDS_DISKETTE_USE_EXCHANGE_525).c_str());
}

void NewMediumDialog::browse()
{
    // Create asks about a file that is there.
    const std::wstring path = chooseFile(dialog_, true, tape_ ? IDS_FILTER_TAPE : IDS_FILTER_DISKETTE, value(IDC_NEW_FILE),
                                         tape_ ? L"tap" : L"img", false);
    if (!path.empty()) SetDlgItemTextW(dialog_, IDC_NEW_FILE, path.c_str());
}

void NewMediumDialog::update()
{
    const bool ready = !value(IDC_NEW_FILE).empty() && (!tape_ || !value(IDC_NEW_VOLUME).empty());
    EnableWindow(GetDlgItem(dialog_, IDOK), ready);
}

void NewMediumDialog::accept()
{
    // A name alone goes to the folder the dialog started with.
    std::filesystem::path path = std::filesystem::path(documentsFolder()) / value(IDC_NEW_FILE);
    if (!path.has_extension()) path += tape_ ? L".tap" : L".img";
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        showError(dialog_, text(IDS_IS_FOLDER, path.wstring()));
        return;
    }
    if (std::filesystem::exists(path, ec) && !askYesNo(dialog_, text(IDS_REPLACE_FILE, path.wstring()))) return;
    const std::string file = narrow(path.wstring());
    if (tape_) {
        command_ = createTapeCommand(file, narrow(value(IDC_NEW_VOLUME)));
    } else {
        const LRESULT at = SendDlgItemMessageW(dialog_, IDC_NEW_TYPE, CB_GETCURSEL, 0, 0);
        if (at < 0) return;
        command_ = createDisketteCommand(file, formats_[static_cast<std::size_t>(at)]);
    }
    EndDialog(dialog_, IDOK);
}

}  // namespace sim36::gui
