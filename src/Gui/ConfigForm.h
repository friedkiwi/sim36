// One page of the Configuration tab: a dialog whose controls are bound to
// fields of the draft by a table.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Gui/Model/ChoiceLabels.h"
#include "Gui/Model/ConfigDraft.h"
#include "Gui/Win32.h"

namespace sim36::gui {

enum class FieldKind {
    Edit,
    List,       // a drop-down list
    EditList,   // a list that also takes text
    Switch,     // a check box: "on" and "off"
    Option,     // a radio button: sets `value`
};

struct FieldBinding {
    int control;
    FieldKind kind;
    const char* object;   // nullptr: the one chosen with select()
    const char* field;
    const char* value = nullptr;   // Option only
    const char* page = nullptr;    // the field's, where it is not the form's
};

// What the lists show for a value of a field.
std::wstring labelText(const std::string& field, const std::string& value);

class ConfigForm {
public:
    struct Events {
        // The operator changed the draft here.
        std::function<void()> changed;
        // Any control the table does not name.
        std::function<void(int id, int notification)> command;
        std::function<void(const NMHDR&)> notify;
    };

    ConfigForm(HWND parent, UINT dialog, const char* page, std::vector<FieldBinding> bindings, ConfigDraft& draft,
               Events events);
    ~ConfigForm();
    ConfigForm(const ConfigForm&) = delete;
    ConfigForm& operator=(const ConfigForm&) = delete;

    HWND window() const { return window_; }
    HWND control(int id) const { return GetDlgItem(window_, id); }
    // The station or line the bindings without an object show.
    void select(const std::string& object) { object_ = object; }
    // Give a control another field of the same object.
    void bind(int control, const std::string& field) { fields_[control] = field; }
    configuration::ConfigField field(int control) const;

    // Show the draft.  An edit control being typed in keeps its text unless
    // `all`.
    void show(bool all, bool readOnly);
    void enable(int id, bool on) { EnableWindow(control(id), on); }
    // The setting has a meaning now, a problem, or the focus.
    bool used(int id) const;
    // Show the rows whose first control is used, without gaps between them.
    void stack(const std::vector<std::vector<int>>& rows);
    // A problem elsewhere, in a text control of this page.
    void showProblem(int id, const std::wstring& problem);
    // The control that shows a field; 0 when this page has none.
    int controlOf(const configuration::ConfigField& field) const;

    // Take this area of the parent; what does not fit in it scrolls.
    void place(int x, int y, int width, int height);
    // Scroll a control of this page into view.
    void reveal(HWND control);

private:
    static INT_PTR CALLBACK proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    configuration::ConfigField field(const FieldBinding& b) const;
    const FieldBinding* binding(int control) const;
    bool command(int id, int notification);
    void createMessages();
    void showList(const FieldBinding& b, const std::string& value);

    const char* page_;
    std::vector<FieldBinding> bindings_;
    ConfigDraft& draft_;
    Events events_;
    HWND window_ = nullptr;
    std::string object_;
    std::map<int, std::string> fields_;
    // What each list offers now.
    std::map<int, std::vector<ConfigDraft::Choice>> offered_;
    // The line for a problem under each control, by control.
    std::map<int, HWND> messages_;
    std::map<int, bool> used_;
    std::map<HWND, int> tops_;   // where the template has each control
    void updateBars();
    void scrollTo(int x, int y);
    void scrollBar(int bar, int request);

    bool showing_ = false;
    SIZE natural_{};     // the page as the dialog template has it
    POINT scrolled_{};   // how far, in pixels
    int wheel_ = 0;      // what is left of a turn after whole notches
};

}  // namespace sim36::gui
