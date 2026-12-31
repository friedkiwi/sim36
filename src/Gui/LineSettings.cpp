#include "Gui/LineSettings.h"

#include <algorithm>
#include <memory>

#include "Gui/ConfigForm.h"

namespace sim36::gui {

const char* const kLineSettings[4] = {"snusnu", "snusnu-ca-file", "snusnu-cp", "snusnu-partner"};

namespace {

struct Dialog {
    ConfigDraft draft;   // a copy: Cancel drops it
    std::string line;
    bool readOnly;
    std::unique_ptr<ConfigForm> form;

    void show(HWND window, bool all)
    {
        form->show(all, readOnly);
        form->enable(IDC_CFG_LINE_CA_BROWSE, !readOnly);
        const auto problems = draft.problems();
        const bool bad = std::any_of(problems.begin(), problems.end(), [this](const ConfigDraft::Problem& p) {
            return p.field.object == line &&
                   std::find(std::begin(kLineSettings), std::end(kLineSettings), p.field.field) != std::end(kLineSettings);
        });
        EnableWindow(GetDlgItem(window, IDOK), !readOnly && !bad);
    }

    void create(HWND window)
    {
        ConfigForm::Events events;
        events.changed = [this, window] { show(window, false); };
        events.command = [this, window](int id, int notification) {
            if (id != IDC_CFG_LINE_CA_BROWSE || notification != BN_CLICKED) return;
            const std::wstring path = chooseFile(window, false, IDS_FILTER_ANY);
            if (path.empty()) return;
            draft.set(form->field(IDC_CFG_LINE_CA), narrow(path));
            show(window, true);
        };
        const std::vector<FieldBinding> bindings = {{IDC_CFG_LINE_URL, FieldKind::Edit, nullptr, kLineSettings[0]},
                                                    {IDC_CFG_LINE_CA, FieldKind::Edit, nullptr, kLineSettings[1]},
                                                    {IDC_CFG_LINE_CP, FieldKind::Edit, nullptr, kLineSettings[2]},
                                                    {IDC_CFG_LINE_PARTNER, FieldKind::Edit, nullptr, kLineSettings[3]}};
        form = std::make_unique<ConfigForm>(window, IDD_LINE_SETTINGS_FORM, "communications", bindings, draft, std::move(events));
        form->select(line);
        // What an empty field means; shown with the focus there too.
        const auto whenEmpty = [this](int id, const std::wstring& value) {
            SendMessageW(form->control(id), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(value.c_str()));
        };
        whenEmpty(IDC_CFG_LINE_URL, widen(configuration::CommLineConfig::kDefaultSnusnuUrl));
        whenEmpty(IDC_CFG_LINE_CP, text(IDS_LINE_CP_AUTODETECTED));
        whenEmpty(IDC_CFG_LINE_PARTNER, widen(configuration::CommLineConfig::kDefaultSnusnuPartner));
        SetWindowPos(form->window(), HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE);
        ShowWindow(form->window(), SW_SHOW);
        show(window, true);
        SetFocus(form->control(IDC_CFG_LINE_URL));
    }
};

INT_PTR CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(window, DWLP_USER, lp);
        reinterpret_cast<Dialog*>(lp)->create(window);
        return FALSE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        EndDialog(window, LOWORD(wp));
        return TRUE;
    }
    // The form goes before the window it is in.
    if (message == WM_DESTROY)
        if (auto* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, DWLP_USER))) self->form.reset();
    return FALSE;
}

}  // namespace

bool editLineSettings(HWND owner, ConfigDraft& draft, const std::string& line, bool readOnly)
{
    Dialog dialog{draft, line, readOnly, nullptr};
    if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_LINE_SETTINGS), owner, proc, reinterpret_cast<LPARAM>(&dialog)) != IDOK)
        return false;
    draft = std::move(dialog.draft);
    return true;
}

}  // namespace sim36::gui
