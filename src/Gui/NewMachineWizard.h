// File > New Machine: what the machine starts with, and for an installation
// its release, its disk and the review that starts it.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Gui/Page.h"
#include "Monitor/AutoInstall.h"

namespace sim36::gui {

class NewMachineWizard {
public:
    enum class Kind { Install, Existing, Empty };
    struct Choice {
        Kind kind = Kind::Install;
        std::string disk;                    // empty for Empty
        monitor::AutoInstallRequest install; // Install only
    };

    explicit NewMachineWizard(Shell& shell) : shell_(shell) {}
    // nullopt when the operator cancels.
    std::optional<Choice> run();

private:
    enum Step { StepKind, StepRelease, StepDisk, StepReview, StepCount };

    static INT_PTR CALLBACK frameProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    static INT_PTR CALLBACK pageProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void start(HWND dialog);
    void clicked(int id, int notification);
    void show(Step step);
    void next();
    void back();
    void update();
    void suggestDisk();
    void browse();
    void review();
    void showPlan(const monitor::AutoInstallPlan& plan);
    bool last() const;
    std::wstring diskText() const;
    HWND item(Step step, int id) const { return GetDlgItem(pages_[step], id); }

    Shell& shell_;
    HWND frame_ = nullptr;
    HWND pages_[StepCount] = {};
    Step step_ = StepKind;
    Choice choice_;
    std::wstring suggested_;
    bool ready_ = false;                 // the review found nothing in the way
    // Lives as long as the dialog; an answer after it is dropped.
    std::shared_ptr<int> alive_;
};

// "r5.1" as the user reads it.
std::wstring releaseName(const std::string& release);

// What an installation ended with, in a dialog.
void showInstallEnd(HWND owner, const std::wstring& heading, const std::wstring& details);

}  // namespace sim36::gui
