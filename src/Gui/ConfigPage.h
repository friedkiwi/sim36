// The Configuration tab: a draft of the machine definition, applied in one
// step (docs/gui.md, "Configuration").
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Gui/ConfigForm.h"
#include "Gui/Model/ConfigDraft.h"
#include "Gui/Page.h"

namespace sim36::gui {

class ConfigPage final : public Page {
public:
    ConfigPage(Shell& shell, HWND parent);
    ~ConfigPage() override;

    std::wstring title() const override { return text(IDS_TAB_CONFIG); }
    HWND window() const override { return window_; }
    void focus() override;
    bool translate(MSG& message) override;
    void dpiChanged(int dpi) override;
    void sessionStarted() override;
    void sessionEnded() override;
    void refresh(const monitor::SessionStatus& status) override;
    bool mayClose() override;
    bool edited() const override { return loaded_ && draft_.edited(); }
    bool mayGoWithout(UINT question) override;
    void setLocked(bool locked) override;

private:
    enum FormIndex { Machine, Storage, Stations, Lines, Advanced, FormCount };

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static INT_PTR CALLBACK frameProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void create();
    std::unique_ptr<ConfigForm> createForm(FormIndex index);
    void layout();
    void clicked(int id, int notification);
    void listChanged(const NMHDR& n);
    void selectForm(int index);

    // The line that offers a reset, above the pages.
    bool stripShown() const { return constructed_ && !locked_; }
    bool readOnly() const { return !loaded_ || constructed_ || locked_ || applying_; }
    // Show the draft everywhere; `all`: also where the operator types.
    void show(bool all);
    void showPages();
    void showFirmware();
    void showStations();
    void showLines();
    void showDrives();
    // The first problem of a dialog behind an Advanced settings button.
    std::optional<ConfigDraft::Problem> problemIn(const std::vector<ConfigDraft::Field>& fields) const;
    void take(const ConfigDraft::Config& definition);

    void apply();
    void showCommands();
    void browse(int edit, UINT filter);
    void browseFolder(int edit);
    void put(int edit, const std::wstring& path);
    void download(int edit);
    void createDisk();
    void setLine(const std::string& line, bool installed);
    // Go to where the operator can put a problem right.
    void goTo(const ConfigDraft::Field& field);
    // An advanced dialog over a copy of the draft; what it changed comes back.
    void editAdvanced(const std::vector<ConfigDraft::Field>& fields, const std::function<bool(ConfigDraft&)>& edit);

    ConfigDraft draft_;
    HWND window_ = nullptr, frame_ = nullptr;
    HWND last_ = nullptr;        // gets the focus when the tab does
    HIMAGELIST images_ = nullptr;
    std::array<std::unique_ptr<ConfigForm>, FormCount> forms_;
    int form_ = Machine;
    std::string station_ = "0.0";
    std::string line_ = "line1";
    std::wstring tokenCue_;
    bool showing_ = false;
    bool loaded_ = false;        // the draft is of the open session
    bool constructed_ = false;
    std::string diskette_, tape_;   // what the drives hold
    bool locked_ = false;
    bool applying_ = false;
    bool polling_ = false;
    ULONGLONG polled_ = 0;
    int session_ = 0;            // counts sessions; answers from an old one are dropped
};

}  // namespace sim36::gui
