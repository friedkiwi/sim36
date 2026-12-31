#include "Gui/AdvancedSettings.h"

#include <algorithm>
#include <functional>
#include <memory>

#include "Gui/ConfigForm.h"

namespace sim36::gui {

namespace {

const std::vector<FieldBinding> kLineBindings = {{IDC_CFG_LINE_URL, FieldKind::Edit, nullptr, "snusnu"},
                                                 {IDC_CFG_LINE_CA, FieldKind::Edit, nullptr, "snusnu-ca-file"},
                                                 {IDC_CFG_LINE_CP, FieldKind::Edit, nullptr, "snusnu-cp"},
                                                 {IDC_CFG_LINE_PARTNER, FieldKind::Edit, nullptr, "snusnu-partner"}};

const std::vector<FieldBinding> kStationBindings = {{IDC_CFG_GUI_DEFAULT, FieldKind::Option, "terminal", "gui", "default"},
                                                    {IDC_CFG_GUI_ON, FieldKind::Option, "terminal", "gui", "on"},
                                                    {IDC_CFG_GUI_OFF, FieldKind::Option, "terminal", "gui", "off"},
                                                    {IDC_CFG_TWX1_0, FieldKind::Edit, "twx1-0", "listen"},
                                                    {IDC_CFG_TWX1_0 + 1, FieldKind::Edit, "twx1-1", "listen"},
                                                    {IDC_CFG_TWX1_0 + 2, FieldKind::Edit, "twx1-2", "listen"},
                                                    {IDC_CFG_TWX1_0 + 3, FieldKind::Edit, "twx1-3", "listen"},
                                                    {IDC_CFG_TWX1_0 + 4, FieldKind::Edit, "twx1-4", "listen"},
                                                    {IDC_CFG_TWX1_0 + 5, FieldKind::Edit, "twx1-5", "listen"},
                                                    {IDC_CFG_TWX1_0 + 6, FieldKind::Edit, "twx1-6", "listen"},
                                                    {IDC_CFG_TWX1_0 + 7, FieldKind::Edit, "twx1-7", "listen"}};

std::vector<ConfigDraft::Field> fieldsOf(const char* page, const std::string& object, const std::vector<FieldBinding>& bindings)
{
    std::vector<ConfigDraft::Field> fields;
    for (const FieldBinding& b : bindings) {
        const ConfigDraft::Field f{page, b.object != nullptr ? b.object : object, b.field};
        if (fields.empty() || !(fields.back() == f)) fields.push_back(f);
    }
    return fields;
}

struct Dialog {
    UINT frame, page;
    std::vector<ConfigDraft::Field> fields;
    const std::vector<FieldBinding>& bindings;
    ConfigDraft draft;   // a copy: Cancel drops it
    bool readOnly;
    // What an empty field means, or how it is written.
    std::function<void(const ConfigForm&)> cues;
    std::unique_ptr<ConfigForm> form;

    void show(HWND window, bool all)
    {
        form->show(all, readOnly);
        if (HWND browse = form->control(IDC_CFG_LINE_CA_BROWSE)) EnableWindow(browse, !readOnly);
        const auto problems = draft.refusals();
        const bool bad = std::any_of(problems.begin(), problems.end(), [this](const ConfigDraft::Problem& p) {
            return std::find(fields.begin(), fields.end(), p.field) != fields.end();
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
        form = std::make_unique<ConfigForm>(window, page, fields.front().page.c_str(), bindings, draft, std::move(events));
        form->select(fields.front().object);
        cues(*form);
        SetWindowPos(form->window(), HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE);
        ShowWindow(form->window(), SW_SHOW);
        show(window, true);
        SetFocus(first());
    }

    // The first field with a problem, else the first one: of radio buttons,
    // the chosen one.
    HWND first() const
    {
        for (const ConfigDraft::Problem& p : draft.problems())
            if (const int id = form->controlOf(p.field)) return form->control(id);
        for (const FieldBinding& b : bindings)
            if (b.kind != FieldKind::Option || Button_GetCheck(form->control(b.control)) == BST_CHECKED)
                return form->control(b.control);
        return nullptr;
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

bool run(HWND owner, ConfigDraft& draft, Dialog dialog)
{
    if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(dialog.frame), owner, proc, reinterpret_cast<LPARAM>(&dialog)) != IDOK)
        return false;
    draft = std::move(dialog.draft);
    return true;
}

// Shown with the focus there too.
void cue(const ConfigForm& form, int id, const std::wstring& value)
{
    SendMessageW(form.control(id), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(value.c_str()));
}

}  // namespace

std::vector<ConfigDraft::Field> advancedLineSettings(const std::string& line)
{
    return fieldsOf("communications", line, kLineBindings);
}

std::vector<ConfigDraft::Field> advancedStationSettings() { return fieldsOf("network", {}, kStationBindings); }

bool editLineSettings(HWND owner, ConfigDraft& draft, const std::string& line, bool readOnly)
{
    const auto cues = [](const ConfigForm& form) {
        cue(form, IDC_CFG_LINE_URL, widen(configuration::CommLineConfig::kDefaultSnusnuUrl));
        cue(form, IDC_CFG_LINE_CP, text(IDS_LINE_CP_AUTODETECTED));
        cue(form, IDC_CFG_LINE_PARTNER, widen(configuration::CommLineConfig::kDefaultSnusnuPartner));
    };
    return run(owner, draft,
               {IDD_LINE_SETTINGS, IDD_LINE_SETTINGS_FORM, advancedLineSettings(line), kLineBindings, draft, readOnly, cues, nullptr});
}

bool editStationSettings(HWND owner, ConfigDraft& draft, bool readOnly)
{
    const auto cues = [](const ConfigForm& form) {
        for (int id = IDC_CFG_TWX1_0; id <= IDC_CFG_TWX1_7; ++id) cue(form, id, text(IDS_ENDPOINT_CUE));
    };
    return run(owner, draft,
               {IDD_STATION_ADVANCED, IDD_STATION_ADVANCED_FORM, advancedStationSettings(), kStationBindings, draft, readOnly, cues,
                nullptr});
}

}  // namespace sim36::gui
