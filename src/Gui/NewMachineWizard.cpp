#include "Gui/NewMachineWizard.h"

#include <filesystem>

#include "Gui/Model/ReleaseLabel.h"
#include "Install/ReleaseDefinition.h"

namespace sim36::gui {

std::wstring releaseName(const std::string& release)
{
    const install::ReleaseDefinition* d = install::findRelease(release);
    if (d == nullptr) return widen(release);
    const ReleaseLabel label = releaseLabel(*d);
    return label.cspModel.empty() ? text(IDS_WIZARD_RELEASE, widen(label.number))
                                  : text(IDS_WIZARD_RELEASE_CSP, widen(label.number), widen(label.cspModel));
}

namespace {

constexpr UINT kPageDialogs[] = {IDD_WIZARD_KIND, IDD_WIZARD_RELEASE, IDD_WIZARD_DISK, IDD_WIZARD_REVIEW};

// The releases that install, in the order they are listed.
std::vector<const install::ReleaseDefinition*> offered()
{
    std::vector<const install::ReleaseDefinition*> out;
    for (const install::ReleaseDefinition& d : install::releases())
        if (d.status == install::ReleaseStatus::Works) out.push_back(&d);
    return out;
}

bool exists(const std::wstring& path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::path(path), ec);
}

struct End {
    const std::wstring& heading;
    const std::wstring& details;
};

INT_PTR CALLBACK endProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        const End& end = *reinterpret_cast<const End*>(lp);
        SetDlgItemTextW(dialog, IDC_END_HEADING, end.heading.c_str());
        SetDlgItemTextW(dialog, IDC_END_TEXT, end.details.c_str());
        SetFocus(GetDlgItem(dialog, IDOK));
        return FALSE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

}  // namespace

void showInstallEnd(HWND owner, const std::wstring& heading, const std::wstring& details)
{
    const End end{heading, details};
    DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_INSTALL_END), owner, endProc, reinterpret_cast<LPARAM>(&end));
}

std::optional<NewMachineWizard::Choice> NewMachineWizard::run()
{
    alive_ = std::make_shared<int>(0);
    const INT_PTR end = DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_WIZARD), shell_.window(), frameProc,
                                        reinterpret_cast<LPARAM>(this));
    alive_.reset();
    if (end != IDOK) return std::nullopt;
    return choice_;
}

INT_PTR CALLBACK NewMachineWizard::frameProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        reinterpret_cast<NewMachineWizard*>(lp)->start(dialog);
        return FALSE;
    }
    auto* self = reinterpret_cast<NewMachineWizard*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (self == nullptr || message != WM_COMMAND) return FALSE;
    self->clicked(LOWORD(wp), HIWORD(wp));
    return TRUE;
}

INT_PTR CALLBACK NewMachineWizard::pageProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        return FALSE;
    }
    auto* self = reinterpret_cast<NewMachineWizard*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (self == nullptr || message != WM_COMMAND) return FALSE;
    self->clicked(LOWORD(wp), HIWORD(wp));
    return TRUE;
}

void NewMachineWizard::start(HWND dialog)
{
    frame_ = dialog;
    for (int i = 0; i < StepCount; ++i)
        pages_[i] = CreateDialogParamW(instance(), MAKEINTRESOURCEW(kPageDialogs[i]), dialog, pageProc,
                                       reinterpret_cast<LPARAM>(this));
    // Before the buttons in the order of the Tab key.
    for (int i = StepCount; i-- > 0;) SetWindowPos(pages_[i], HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    Button_SetCheck(item(StepKind, IDC_WIZARD_INSTALL), BST_CHECKED);
    const bool running = shell_.controller().status().running;
    ShowWindow(item(StepKind, IDC_WIZARD_RUNNING), running ? SW_SHOW : SW_HIDE);
    HWND list = item(StepRelease, IDC_WIZARD_RELEASES);
    for (const install::ReleaseDefinition* d : offered()) ListBox_AddString(list, releaseName(d->id).c_str());
    ListBox_SetCurSel(list, 0);
    show(StepKind);
}

void NewMachineWizard::show(Step step)
{
    step_ = step;
    for (int i = 0; i < StepCount; ++i) ShowWindow(pages_[i], i == step ? SW_SHOW : SW_HIDE);
    update();
    SetFocus(step == StepReview ? GetDlgItem(frame_, IDCANCEL) : GetNextDlgTabItem(pages_[step], nullptr, FALSE));
}

bool NewMachineWizard::last() const
{
    return step_ == StepReview || (step_ == StepKind && choice_.kind == Kind::Empty) ||
           (step_ == StepDisk && choice_.kind == Kind::Existing);
}

std::wstring NewMachineWizard::diskText() const { return windowText(item(StepDisk, IDC_WIZARD_DISK)); }

void NewMachineWizard::update()
{
    choice_.kind = Button_GetCheck(item(StepKind, IDC_WIZARD_INSTALL)) == BST_CHECKED    ? Kind::Install
                   : Button_GetCheck(item(StepKind, IDC_WIZARD_EXISTING)) == BST_CHECKED ? Kind::Existing
                                                                                         : Kind::Empty;
    const bool install = choice_.kind == Kind::Install;
    SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK_LABEL), text(install ? IDS_WIZARD_NEW_DISK : IDS_WIZARD_OLD_DISK).c_str());
    HWND next = GetDlgItem(frame_, IDC_WIZARD_NEXT);
    SetWindowTextW(next, text(!last() ? IDS_WIZARD_NEXT : install ? IDS_WIZARD_INSTALL : IDS_WIZARD_FINISH).c_str());
    const bool on = step_ == StepRelease  ? ListBox_GetCurSel(item(StepRelease, IDC_WIZARD_RELEASES)) >= 0
                    : step_ == StepDisk   ? !diskText().empty()
                    : step_ == StepReview ? ready_
                                          : true;
    EnableWindow(next, on);
    EnableWindow(GetDlgItem(frame_, IDC_WIZARD_BACK), step_ != StepKind);
}

void NewMachineWizard::clicked(int id, int notification)
{
    switch (id) {
    case IDCANCEL: EndDialog(frame_, IDCANCEL); break;
    case IDC_WIZARD_BACK: back(); break;
    case IDOK:   // Enter in a page
    case IDC_WIZARD_NEXT:
        if (IsWindowEnabled(GetDlgItem(frame_, IDC_WIZARD_NEXT))) next();
        break;
    case IDC_WIZARD_DISK_BROWSE: browse(); break;
    case IDC_WIZARD_INSTALL:
    case IDC_WIZARD_EXISTING:
    case IDC_WIZARD_EMPTY:
        if (notification == BN_CLICKED) update();
        break;
    case IDC_WIZARD_RELEASES:
        if (notification == LBN_SELCHANGE) update();
        if (notification == LBN_DBLCLK) next();
        break;
    case IDC_WIZARD_DISK:
        if (notification == EN_CHANGE) update();
        break;
    default: break;
    }
}

void NewMachineWizard::next()
{
    switch (step_) {
    case StepKind:
        if (choice_.kind == Kind::Install) {
            show(StepRelease);
        } else if (choice_.kind == Kind::Existing) {
            // A name suggested for an installation is no existing disk.
            if (diskText() == suggested_) SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), L"");
            show(StepDisk);
        } else {
            EndDialog(frame_, IDOK);
        }
        break;
    case StepRelease: {
        const auto releases = offered();
        const int chosen = ListBox_GetCurSel(item(StepRelease, IDC_WIZARD_RELEASES));
        const install::ReleaseDefinition& d = *releases.at(static_cast<std::size_t>(chosen));
        choice_.install.release = d.id;
        suggestDisk();
        show(StepDisk);
        break;
    }
    case StepDisk:
        choice_.disk = narrow(diskText());
        if (choice_.kind == Kind::Install) {
            review();
        } else if (!exists(diskText())) {
            showError(frame_, text(IDS_NOT_FOUND, diskText()));
        } else {
            EndDialog(frame_, IDOK);
        }
        break;
    default: EndDialog(frame_, IDOK); break;
    }
}

void NewMachineWizard::back()
{
    show(step_ == StepReview                                          ? StepDisk
         : step_ == StepDisk && choice_.kind == Kind::Install ? StepRelease
                                                                      : StepKind);
}

// Unless the operator chose a name.
void NewMachineWizard::suggestDisk()
{
    const std::wstring now = diskText();
    if (!now.empty() && now != suggested_) return;
    const std::wstring folder = documentsFolder();
    if (folder.empty()) return;
    suggested_ = folder + L"\\" + text(IDS_WIZARD_DISK_NAME, widen(choice_.install.release));
    SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), suggested_.c_str());
}

void NewMachineWizard::browse()
{
    // The review says what happens to a file that is there.
    const bool install = choice_.kind == Kind::Install;
    const std::wstring path = chooseFile(frame_, install, IDS_FILTER_DISK, install ? diskText() : std::wstring(), L"img", false);
    if (!path.empty()) SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), path.c_str());
}

// ---- the review ----------------------------------------------------------------

void NewMachineWizard::review()
{
    ready_ = false;
    SetWindowTextW(item(StepReview, IDC_WIZARD_REVIEW), L"");
    show(StepReview);
    auto plan = std::make_shared<monitor::AutoInstallPlan>();
    shell_.run(
        [plan, release = choice_.install.release, disk = choice_.disk](monitor::SimulatorSession& session) {
            // The installation runs in a new session, so the plan is made
            // for one.  Only the open session can tell its own hold on the
            // disk from another emulator's.
            const monitor::AutoInstallPlan here = session.planAutoInstall(release, disk);
            const monitor::SimulatorSession fresh;
            *plan = fresh.planAutoInstall(release, disk);
            if (here.machineReset && session.definition().volumePath == plan->disk) plan->problem = here.problem;
            plan->machineReset = here.machineReset;
            plan->machineRunning = here.machineRunning;
        },
        [this, plan, alive = std::weak_ptr<int>(alive_)](const Shell::Result& result) {
            if (alive.expired() || step_ != StepReview) return;
            if (!result.ok()) plan->problem = narrow(failureText(result));
            showPlan(*plan);
        });
}

void NewMachineWizard::showPlan(const monitor::AutoInstallPlan& plan)
{
    std::wstring lines;
    if (!plan.problem.empty()) {
        lines = widen(plan.problem);
    } else {
        const std::wstring disk = widen(plan.disk);
        if (plan.machineRunning) lines += text(IDS_REVIEW_STOP) + L"\r\n";
        else if (plan.machineReset) lines += text(IDS_REVIEW_RESET) + L"\r\n";
        lines += text(plan.diskErased ? IDS_REVIEW_ERASE : plan.diskExists ? IDS_REVIEW_USE : IDS_REVIEW_CREATE, disk) + L"\r\n";
        std::wstring files;
        for (const monitor::AutoInstallPlan::File& f : plan.files)
            if (!f.cached) files += L"    " + widen(f.name) + L"\r\n";
        if (!files.empty()) lines += text(IDS_REVIEW_DOWNLOAD) + L"\r\n" + files;
        choice_.install.disk = plan.disk;
        choice_.install.eraseDisk = plan.diskErased;
        choice_.install.resetMachine = false;   // a new session has none
        ready_ = true;
    }
    SetWindowTextW(item(StepReview, IDC_WIZARD_REVIEW), lines.c_str());
    update();
    if (ready_) SetFocus(GetDlgItem(frame_, IDC_WIZARD_NEXT));
}

}  // namespace sim36::gui
