// The core's operator output and questions, carried to the window thread.
#pragma once

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "Gui/Win32.h"
#include "Host/OperatorIo.h"

namespace sim36::gui {

// Posted to the main window; it then calls takeOutput or answerQuestion.
constexpr UINT WM_APP_OUTPUT = WM_APP + 1;
constexpr UINT WM_APP_QUESTION = WM_APP + 2;

class GuiIo final : public host::OperatorIo {
public:
    // The window the messages go to.  Output before it is kept.
    void attach(HWND window);
    // The program is ending: every question, now and later, gets no answer,
    // so the session thread can finish.
    void close();

    // ---- any thread
    void write(std::string_view text) override;
    // After close() there is no output left to show it in: a message box.
    void writeError(std::string_view text) noexcept override;
    bool interactive() const override { return true; }
    std::optional<std::string> ask(const std::string& question) override;
    bool confirm(const std::string& question) override;

    // ---- the window thread
    std::string takeOutput();
    void answerQuestion(HWND owner);

private:
    struct Question {
        std::string text;
        bool yesNo = false;
        bool asking = false;
        bool answered = false;
        std::optional<std::string> answer;
    };

    std::optional<std::string> put(Question& question);

    std::mutex gate_;
    std::condition_variable answered_;
    HWND window_ = nullptr;
    std::string output_;
    bool outputPosted_ = false;
    bool closed_ = false;
    std::deque<Question*> questions_;
};

}  // namespace sim36::gui
