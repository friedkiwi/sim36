// The program's one window: menu, toolbar, tabs and status bar.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Gui/GuiIo.h"
#include "Gui/Model/MachineFile.h"
#include "Gui/NewMachineWizard.h"
#include "Gui/Page.h"
#include "Gui/Model/RecentMedia.h"
#include "Gui/Model/StationSettings.h"
#include "Gui/SrcDisplay.h"
#include "Gui/TaskWindow.h"
#include "Gui/TerminalPage.h"
#include "Gui/TerminalsWindow.h"
#include "Gui/Win32.h"
#include "Monitor/SessionController.h"

namespace sim36::gui {

class MainWindow final : public Shell, public monitor::SessionController::Listener {
public:
    explicit MainWindow(GuiIo& io) : io_(io) {}
    ~MainWindow() override;

    // Creates the window and opens `file`, or the built-in machine.
    bool create(int show, const std::wstring& file);
    int run();

    HWND window() const override { return window_; }
    HWND front() const override { return wizard_ != nullptr ? wizard_->window() : window_; }
    monitor::SessionController& controller() override { return *controller_; }
    void command(const std::string& line) override;
    void typed(const std::string& line) override;
    void run(monitor::SessionController::Work work, Done done) override;
    void startMachine(monitor::SessionController::Work work) override;
    void poll(monitor::SessionController::Work work, Done done) override;
    void withTerminals(const std::function<void(host::LocalTerminals&)>& use) override { if (controller_) controller_->withTerminals(use); }
    void definitionChanged() override {}
    void selectPage(Page& page) override;
    void titleChanged(Page& page) override;

private:
    // Session thread; each posts to the window.
    void sessionStarted(const std::string& file, const std::string& error, const monitor::SessionStatus& status) override;
    void finished(long long item, const Result& result) override;
    void sessionEnded() override;

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    bool translate(MSG& message);
    void createToolbar();
    void loadToolbarImages();
    void toolbarMenu(const NMTOOLBARW& info);
    void createPages();
    void addPage(std::unique_ptr<Page> page) { insertPage(pages_.size(), std::move(page)); }
    void insertPage(std::size_t at, std::unique_ptr<Page> page);
    void removePage(std::size_t at);
    // Have a tab for each of these stations, before all others.
    void syncTerminals(const std::vector<std::string>& stations);
    // nullptr when the console is not reached through the GUI.
    TerminalPage* consolePage() const;
    void showPage(int index);
    int shownPage() const { return TabCtrl_GetCurSel(tabs_); }
    void layout();
    void dpiChanged(int dpi, const RECT* suggested);
    void menuCommand(int id);
    void refresh();
    void updateTitle();
    void track(long long item, Done done);
    void onFinished(long long item, const Result& result);
    void report(const Result& result);
    void perform(const std::string& line, bool showErrors);
    // Offers a download of the IPL ROS that the machine needs and does not
    // have.  Then `go`, unless something is missing and the user declines it.
    void beforeStart(std::function<void()> go);
    void onStarted(const std::string& file, const std::string& error, const std::string& settings);
    // The session has this file's machine now.
    void opened(const std::string& file, bool complete, const std::string& settings);
    void onEnded();
    void open(const std::wstring& file);
    // Then `saved`, when the file was written.
    void save(bool as, std::function<void()> saved = nullptr);
    void attach(const char* device, UINT filter);
    // ---- the images last used, 0 the diskettes, 1 the tapes
    void rememberMedia();
    // What an installation left in the drives is not the user's.
    void leaveMedia();
    void updateQuiet();
    void fillRecent(HMENU submenu, int drive, bool enabled);
    void recentCommand(int drive, int at);
    void configureStations();
    // Do what ends the session, after asking about what it would lose.
    // `stops`: a running machine or command is asked about too.
    void leave(bool stops, std::function<void()> go);
    // Windows is shutting down.
    void endNow();
    // Leaving now loses settings that the open file does not have.
    bool unsaved(const monitor::SessionStatus& now) const;
    // Ask before saving over a file loses something in it.
    bool maySaveOver(const std::wstring& file);
    // Every page lets go of unfinished work.
    bool pagesMayClose();
    bool pagesMayGoWithout(UINT question);

    // ---- tasks and installations
    void onTasks();
    void showBar(const std::wstring& label);
    void hideBar();
    void newMachine();
    std::wstring fileName() const;
    void install(const NewMachineWizard::Choice& choice);
    void setInstalling(bool on);
    void showInstallReport(const host::InstallReport& done);

    GuiIo& io_;
    std::unique_ptr<monitor::SessionController> controller_;
    HWND window_ = nullptr, toolbar_ = nullptr, tabs_ = nullptr, status_ = nullptr;
    HMENU menu_ = nullptr;
    HMENU recentMenus_[2] = {};   // of the Media menu
    RecentMedia recent_[2];
    std::vector<std::string> offered_[2];   // by the menu filled last
    std::string drives_[2];       // what was in them at the last refresh
    StationSettings stations_;
    HACCEL accelerators_ = nullptr;
    HIMAGELIST images_ = nullptr;
    std::unique_ptr<SrcDisplay> src_;   // on the toolbar, at its right end
    HFONT font_ = nullptr;
    std::vector<std::unique_ptr<Page>> pages_;
    std::unique_ptr<TerminalsWindow> networkTerminals_;   // hidden while closed
    std::vector<TerminalPage*> terminals_;   // in pages_ too
    std::map<long long, Done> waiting_;
    std::wstring file_;
    OpenFile onDisk_;
    const NewMachineWizard* wizard_ = nullptr;   // while it is open
    bool sessionOpen_ = false;
    monitor::SessionStatus shown_;
    std::unique_ptr<TaskWindow> dialog_;     // a download or an import
    std::unique_ptr<TaskWindow> bar_;        // an installation, above the tabs
    bool barTask_ = false;                   // the running task is shown in the bar
    bool installing_ = false;                // an installation has the machine
    std::wstring installTitle_;              // the release it installs
    bool installReported_ = false;           // it began, so its end is shown
    bool installStarted_ = false;            // its disk is being written
};

}  // namespace sim36::gui
