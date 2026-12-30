// The Printers tab: the jobs of every printer with `output tray`, and a
// preview of the one that is open.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Gui/Model/PrinterJobs.h"
#include "Gui/Page.h"
#include "Gui/PrintPreview.h"
#include "Gui/RowList.h"
#include "Gui/Worker.h"

namespace sim36::gui {

class PrintersPage final : public Page {
public:
    PrintersPage(Shell& shell, HWND parent);
    ~PrintersPage() override;

    std::wstring title() const override;
    HWND window() const override { return window_; }
    void focus() override;
    bool translate(MSG& message) override;
    void dpiChanged(int dpi) override;
    void sessionStarted() override;
    void refresh(const monitor::SessionStatus& status) override;

private:
    struct Scan;
    using Change = std::function<bool(host::PrintTray&, const std::string& id, std::string& error)>;

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    HWND createBar(int id, const std::vector<std::pair<int, UINT>>& buttons);
    void layout();
    void drag(int x);
    void command(int id);
    void contextMenu(LPARAM lp);
    void updateActions();

    // The printers come from the session, the jobs from their folders.
    void tick();
    void pollPrinters();
    void setPrinters(TrayPrinters printers);
    void scan();
    void take(Scan& found);
    void fillList();
    void sortBy(int column);

    std::vector<const TrayJob*> selected() const;
    const TrayJob* find(const std::string& key) const;
    // Show the selected job; it becomes read.
    void openSelected();
    void load(const TrayJob& job, bool again);
    void showPageNumber();

    void print();
    void saveAs();
    void change(const Change& what, const std::vector<std::pair<std::string, std::string>>& jobs);   // folder, job
    void clearAll();
    void endJob();
    void useTray();

    HWND window_ = nullptr;
    HWND bar_ = nullptr, pageBar_ = nullptr, pageLabel_ = nullptr;
    HWND note_ = nullptr, useTray_ = nullptr;
    std::unique_ptr<RowList> list_;
    std::unique_ptr<PrintPreview> preview_;
    std::unique_ptr<Worker> worker_;
    HFONT font_ = nullptr;
    double split_ = 0.45;    // the list's share of the width
    bool dragging_ = false;

    TrayPrinters printers_;
    bool known_ = false;     // printers_ has been read
    bool constructed_ = false;
    std::vector<TrayJob> jobs_;
    int unread_ = 0;
    JobColumn sort_ = JobColumn::Time;
    bool ascending_ = false;

    bool polling_ = false, scanning_ = false, rescan_ = false, loading_ = false;
    bool openPosted_ = false;
    ULONGLONG polled_ = 0, scanned_ = 0;
    std::uint64_t changes_ = 0;
    std::string open_;       // the job in the preview; empty: none
    host::PrintTrayJob::State openState_ = host::PrintTrayJob::State::Finished;
    std::shared_ptr<std::atomic<int>> wanted_;   // the latest load
};

}  // namespace sim36::gui
