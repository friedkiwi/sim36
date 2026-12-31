// File > New Machine: what the machine starts with, and for an installation
// or an import what it needs and the review that starts it.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Gui/Page.h"
#include "Monitor/AutoInstall.h"
#include "Monitor/SaveFileImport.h"

namespace sim36::gui {

class NewMachineWizard {
public:
    enum class Kind { Install, Existing, Import, Empty };
    struct Choice {
        Kind kind = Kind::Install;
        std::string disk;                    // empty for Empty
        monitor::AutoInstallRequest install; // Install only
        monitor::SaveFileImportRequest import;   // Import only
    };
    // What a new machine does to the open one.
    struct Open {
        // Asks about what would be lost, then goes on.  Not for an import:
        // its review says it.
        std::function<void(std::function<void()>)> leave;
        // The open file's name when it lacks settings, else nothing.
        std::function<std::optional<std::wstring>()> unsaved;
        std::function<bool()> edited;   // the Configuration tab
    };

    NewMachineWizard(Shell& shell, Open open) : shell_(shell), open_(std::move(open)) {}
    // nullopt when the operator cancels.
    std::optional<Choice> run();
    HWND window() const { return frame_; }

private:
    enum Step { StepKind, StepRelease, StepFile, StepMachine, StepDisk, StepReview, StepCount };

    static INT_PTR CALLBACK frameProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    static INT_PTR CALLBACK pageProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void start(HWND dialog);
    void clicked(int id, int notification);
    void show(Step step);
    void next();
    void back();
    void update();
    void leaveKind();
    // Runs `work` on the session's thread with Next off.  `done` is dropped
    // when the wizard has moved on.
    void ask(monitor::SessionController::Work work, Shell::Done done);
    void forget();
    void listMachines();
    const monitor::SaveFileMachine* machine() const;
    void chooseMachine();
    void suggestDisk(const std::wstring& name);
    void browse();
    void browseSaveFile();
    void review();
    void reviewImport();
    void showImport(const monitor::SaveFileImportPlan& plan);
    void showReview(const std::wstring& lines);
    void showPlan(const monitor::AutoInstallPlan& plan);
    bool last() const;
    std::wstring diskText() const;
    HWND item(Step step, int id) const { return GetDlgItem(pages_[step], id); }

    Shell& shell_;
    Open open_;
    HWND frame_ = nullptr;
    HWND pages_[StepCount] = {};
    Step step_ = StepKind;
    Choice choice_;
    std::wstring suggested_;
    std::string file_;                   // the save file whose machines are listed
    std::vector<monitor::SaveFileMachine> machines_;
    bool left_ = false;                  // the open machine may go
    bool asking_ = false;
    int asked_ = 0;
    bool ready_ = false;                 // the review found nothing in the way
    // Lives as long as the dialog; an answer after it is dropped.
    std::shared_ptr<int> alive_;
};

// "r5.1" as the user reads it.
std::wstring releaseName(const std::string& release);

// What an installation ended with, in a dialog.
void showInstallEnd(HWND owner, const std::wstring& heading, const std::wstring& details);

}  // namespace sim36::gui
