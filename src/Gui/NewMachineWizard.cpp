#include "Gui/NewMachineWizard.h"

#include <filesystem>
#include <utility>

#include "Gui/Model/ImportReview.h"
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

constexpr UINT kPageDialogs[] = {IDD_WIZARD_KIND,    IDD_WIZARD_RELEASE, IDD_WIZARD_FILE,
                                  IDD_WIZARD_MACHINE, IDD_WIZARD_DISK,    IDD_WIZARD_REVIEW};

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
    frame_ = nullptr;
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
                   : Button_GetCheck(item(StepKind, IDC_WIZARD_IMPORT)) == BST_CHECKED   ? Kind::Import
                                                                                         : Kind::Empty;
    const bool install = choice_.kind == Kind::Install, import = choice_.kind == Kind::Import;
    SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK_LABEL),
                   text(install ? IDS_WIZARD_NEW_DISK : import ? IDS_WIZARD_IMPORT_DISK : IDS_WIZARD_OLD_DISK).c_str());
    const monitor::SaveFileMachine* chosen = machine();
    SetWindowTextW(item(StepMachine, IDC_WIZARD_PROBLEM), chosen == nullptr ? L"" : widen(chosen->problem).c_str());
    HWND next = GetDlgItem(frame_, IDC_WIZARD_NEXT);
    SetWindowTextW(next, text(!last() ? IDS_WIZARD_NEXT : install ? IDS_WIZARD_INSTALL : import ? IDS_WIZARD_IMPORT : IDS_WIZARD_FINISH).c_str());
    const bool on = asking_               ? false
                    : step_ == StepRelease ? ListBox_GetCurSel(item(StepRelease, IDC_WIZARD_RELEASES)) >= 0
                    : step_ == StepFile    ? !windowText(item(StepFile, IDC_WIZARD_FILE)).empty()
                    : step_ == StepMachine ? chosen != nullptr && chosen->problem.empty()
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
    case IDC_WIZARD_FILE_BROWSE: browseSaveFile(); break;
    case IDC_WIZARD_INSTALL:
    case IDC_WIZARD_EXISTING:
    case IDC_WIZARD_IMPORT:
    case IDC_WIZARD_EMPTY:
        if (notification == BN_CLICKED) update();
        break;
    case IDC_WIZARD_RELEASES:
        if (notification == LBN_SELCHANGE) update();
        if (notification == LBN_DBLCLK) next();
        break;
    case IDC_WIZARD_MACHINES:
        if (notification == LBN_SELCHANGE) {
            forget();
            update();
        }
        if (notification == LBN_DBLCLK) clicked(IDC_WIZARD_NEXT, BN_CLICKED);
        break;
    case IDC_WIZARD_FILE:
    case IDC_WIZARD_DISK:
        if (notification == EN_CHANGE) {
            forget();
            update();
        }
        break;
    default: break;
    }
}

void NewMachineWizard::next()
{
    switch (step_) {
    case StepKind:
        if (choice_.kind == Kind::Import) {
            show(StepFile);
        } else if (left_) {
            leaveKind();
        } else {
            open_.leave([this, alive = std::weak_ptr<int>(alive_)] {
                if (alive.expired() || step_ != StepKind) return;
                left_ = true;
                leaveKind();
            });
        }
        break;
    case StepFile: listMachines(); break;
    case StepMachine: chooseMachine(); break;
    case StepRelease: {
        const auto releases = offered();
        const int chosen = ListBox_GetCurSel(item(StepRelease, IDC_WIZARD_RELEASES));
        const install::ReleaseDefinition& d = *releases.at(static_cast<std::size_t>(chosen));
        choice_.install.release = d.id;
        suggestDisk(text(IDS_WIZARD_DISK_NAME, widen(d.id)));
        show(StepDisk);
        break;
    }
    case StepDisk:
        choice_.disk = narrow(diskText());
        if (choice_.kind == Kind::Install) {
            review();
        } else if (choice_.kind == Kind::Import) {
            reviewImport();
        } else if (!exists(diskText())) {
            showError(frame_, text(IDS_NOT_FOUND, diskText()));
        } else {
            EndDialog(frame_, IDOK);
        }
        break;
    default: EndDialog(frame_, IDOK); break;
    }
}

// After the first page, when the open machine may go.
void NewMachineWizard::leaveKind()
{
    if (choice_.kind == Kind::Install) {
        show(StepRelease);
    } else if (choice_.kind == Kind::Existing) {
        // A name suggested for a new disk is no existing one.
        if (diskText() == suggested_) SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), L"");
        show(StepDisk);
    } else {
        EndDialog(frame_, IDOK);
    }
}

void NewMachineWizard::back()
{
    forget();
    show(step_ == StepReview                                  ? StepDisk
         : step_ == StepDisk && choice_.kind == Kind::Install ? StepRelease
         : step_ == StepDisk && choice_.kind == Kind::Import  ? StepMachine
         : step_ == StepMachine                               ? StepFile
                                                              : StepKind);
}

void NewMachineWizard::ask(monitor::SessionController::Work work, Shell::Done done)
{
    asking_ = true;
    // A button that is off cannot keep the keyboard.
    if (GetFocus() == GetDlgItem(frame_, IDC_WIZARD_NEXT)) SetFocus(GetNextDlgTabItem(pages_[step_], nullptr, FALSE));
    update();
    shell_.run(std::move(work),
               [this, done = std::move(done), asked = ++asked_, alive = std::weak_ptr<int>(alive_)](const Shell::Result& result) {
                   if (alive.expired() || asked != asked_) return;
                   asking_ = false;
                   done(result);
                   update();
               });
}

void NewMachineWizard::forget()
{
    ++asked_;
    asking_ = false;
}

// ---- the save file --------------------------------------------------------------

void NewMachineWizard::browseSaveFile()
{
    HWND edit = item(StepFile, IDC_WIZARD_FILE);
    const std::wstring path = chooseFile(frame_, false, IDS_FILTER_SAVE_FILE, windowText(edit));
    if (!path.empty()) SetWindowTextW(edit, path.c_str());
}

void NewMachineWizard::listMachines()
{
    file_ = narrow(windowText(item(StepFile, IDC_WIZARD_FILE)));
    auto found = std::make_shared<monitor::SaveFileContents>();
    ask([found, file = file_](monitor::SimulatorSession& session) { *found = session.listSaveFile(file); },
        [this, found](const Shell::Result& result) {
            if (!result.ok() || found->machines.empty()) {
                showError(frame_, result.ok() ? text(IDS_WIZARD_NO_MACHINE, widen(file_)) : failureText(result));
                return;
            }
            machines_ = found->machines;
            HWND list = item(StepMachine, IDC_WIZARD_MACHINES);
            ListBox_ResetContent(list);
            for (const monitor::SaveFileMachine& m : machines_) ListBox_AddString(list, widen(m.name).c_str());
            ListBox_SetCurSel(list, 0);
            show(StepMachine);
        });
}

const monitor::SaveFileMachine* NewMachineWizard::machine() const
{
    const int at = ListBox_GetCurSel(item(StepMachine, IDC_WIZARD_MACHINES));
    return at >= 0 && at < static_cast<int>(machines_.size()) ? &machines_[static_cast<std::size_t>(at)] : nullptr;
}

void NewMachineWizard::chooseMachine()
{
    // The import names the image after the machine.
    auto plan = std::make_shared<monitor::SaveFileImportPlan>();
    ask([plan, file = file_, name = machine()->name](
            monitor::SimulatorSession& session) { *plan = session.planSaveFileImport(file, name); },
        [this, plan](const Shell::Result& result) {
            if (!result.ok()) {
                showError(frame_, failureText(result));
                return;
            }
            suggestDisk(std::filesystem::u8path(plan->image).filename().wstring());
            show(StepDisk);
        });
}

// Unless the operator chose a name.
void NewMachineWizard::suggestDisk(const std::wstring& name)
{
    const std::wstring now = diskText();
    if (!now.empty() && now != suggested_) return;
    const std::wstring folder = documentsFolder();
    suggested_ = folder.empty() || name.empty() ? std::wstring() : folder + L"\\" + name;
    SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), suggested_.c_str());
}

void NewMachineWizard::browse()
{
    // The review says what happens to a file that is there.
    const bool fresh = choice_.kind != Kind::Existing;
    const std::wstring path = chooseFile(frame_, fresh, IDS_FILTER_DISK, fresh ? diskText() : std::wstring(), L"img", false);
    if (!path.empty()) SetWindowTextW(item(StepDisk, IDC_WIZARD_DISK), path.c_str());
}

// ---- the review ----------------------------------------------------------------

void NewMachineWizard::review()
{
    ready_ = false;
    SetWindowTextW(item(StepReview, IDC_WIZARD_REVIEW), L"");
    show(StepReview);
    auto plan = std::make_shared<monitor::AutoInstallPlan>();
    ask([plan, release = choice_.install.release, disk = choice_.disk](monitor::SimulatorSession& session) {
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
        [this, plan](const Shell::Result& result) {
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
    showReview(lines);
}

void NewMachineWizard::showReview(const std::wstring& lines)
{
    SetWindowTextW(item(StepReview, IDC_WIZARD_REVIEW), lines.c_str());
    update();
    if (ready_) SetFocus(GetDlgItem(frame_, IDC_WIZARD_NEXT));
}

void NewMachineWizard::reviewImport()
{
    ready_ = false;
    SetWindowTextW(item(StepReview, IDC_WIZARD_REVIEW), L"");
    show(StepReview);
    auto plan = std::make_shared<monitor::SaveFileImportPlan>();
    ask([plan, file = file_, name = machine()->name, disk = choice_.disk](
            monitor::SimulatorSession& session) { *plan = session.planSaveFileImport(file, name, disk); },
        [this, plan](const Shell::Result& result) {
            if (!result.ok()) plan->problem = narrow(failureText(result));
            showImport(*plan);
        });
}

void NewMachineWizard::showImport(const monitor::SaveFileImportPlan& plan)
{
    if (!plan.problem.empty()) {
        showReview(widen(plan.problem));
        return;
    }
    const std::optional<std::wstring> unsaved = open_.unsaved();
    std::wstring lines;
    for (const ImportStep step : importSteps(plan, unsaved.has_value(), open_.edited())) {
        switch (step) {
        case ImportStep::StopMachine: lines += text(IDS_REVIEW_STOP); break;
        case ImportStep::ResetMachine: lines += text(IDS_REVIEW_RESET); break;
        case ImportStep::DiscardSettings: lines += text(IDS_REVIEW_UNSAVED, *unsaved); break;
        case ImportStep::DiscardEdits: lines += text(IDS_REVIEW_EDITS); break;
        case ImportStep::CreateDisk: lines += text(IDS_REVIEW_CREATE, widen(plan.image)); break;
        case ImportStep::OverwriteDisk: lines += text(IDS_REVIEW_OVERWRITE, widen(plan.image)); break;
        case ImportStep::CreateConfig: lines += text(IDS_REVIEW_CREATE_CONFIG, widen(plan.config)); break;
        case ImportStep::OverwriteConfig: lines += text(IDS_REVIEW_OVERWRITE_CONFIG, widen(plan.config)); break;
        }
        lines += L"\r\n";
    }
    choice_.import = agreedImport(file_, plan);
    ready_ = true;
    showReview(lines);
}

}  // namespace sim36::gui
