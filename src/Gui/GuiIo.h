// The core's operator output and questions, carried to the window thread.
#pragma once

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Gui/Model/TaskFeed.h"
#include "Gui/Win32.h"
#include "Host/OperatorIo.h"

namespace sim36::gui {

// Posted to the main window; it then calls takeOutput or answerQuestion.
constexpr UINT WM_APP_OUTPUT = WM_APP + 1;
constexpr UINT WM_APP_QUESTION = WM_APP + 2;
// The window calls takeTasks.
constexpr UINT WM_APP_TASK = WM_APP + 6;

class GuiIo final : public host::OperatorIo {
public:
    // The window the messages go to.  Output before it is kept.
    void attach(HWND window);
    // The program is ending: every question, now and later, gets no answer,
    // so the session thread can finish.  At a `logoff` nothing more is shown.
    void close(bool logoff = false);

    // ---- any thread
    void write(std::string_view text) override;
    // After close() there is no output left to show it in: a message box.
    void writeError(std::string_view text) noexcept override;
    bool interactive() const override { return true; }
    std::optional<std::string> ask(const std::string& question) override;
    bool confirm(const std::string& question) override;
    std::optional<host::FaultReport> askFault() override;
    // The Printers tab lists these.
    std::string printFolder() const override;
    void taskBegan(host::TaskKind kind, const std::string& label) override;
    void taskAdvanced(const host::TaskProgress& progress) override;
    // The failure comes with the command's result.
    void taskEnded(host::TaskEnd end, const host::TaskFailure& failure) override;
    void installBegan(const std::string& release) override;
    void installEnded(const host::InstallReport& report) override;

    // ---- the window thread
    std::string takeOutput();
    void answerQuestion(HWND owner);
    std::vector<TaskEvent> takeTasks();

private:
    struct Question {
        std::string text;
        bool yesNo = false;
        bool fault = false;
        bool answered = false;
        std::optional<std::string> answer;
        std::optional<host::FaultReport> report;
    };

    // The question again, with its answer.
    Question put(Question question);
    void put(TaskEvent event);

    std::mutex gate_;
    std::condition_variable answered_;
    HWND window_ = nullptr;
    std::string output_;
    bool outputPosted_ = false;
    bool closed_ = false;
    bool logoff_ = false;
    // Shared: the session thread may give up one that is on the screen.
    std::deque<std::shared_ptr<Question>> questions_;
    TaskFeed tasks_;
};

}  // namespace sim36::gui
