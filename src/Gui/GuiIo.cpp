#include "Gui/GuiIo.h"

namespace sim36::gui {

namespace {

// Output kept while the window is behind; the oldest goes first.
constexpr std::size_t kMaxPending = 4u << 20;

}  // namespace

void GuiIo::attach(HWND window)
{
    std::lock_guard<std::mutex> lock(gate_);
    window_ = window;
    if (!output_.empty()) outputPosted_ = PostMessageW(window_, WM_APP_OUTPUT, 0, 0) != 0;
}

void GuiIo::close()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        closed_ = true;
        window_ = nullptr;
    }
    answered_.notify_all();
}

void GuiIo::write(std::string_view text)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (closed_) return;
    output_ += text;
    if (output_.size() > kMaxPending) output_.erase(0, output_.size() - kMaxPending / 2);
    if (window_ != nullptr && !outputPosted_) outputPosted_ = PostMessageW(window_, WM_APP_OUTPUT, 0, 0) != 0;
}

void GuiIo::writeError(std::string_view text) noexcept
{
    try {
        bool closed = false;
        {
            std::lock_guard<std::mutex> lock(gate_);
            closed = closed_;
        }
        if (closed) showError(nullptr, widen(std::string(text)));
        else write(text);
    } catch (const std::exception&) {
        // Out of memory: nothing can be shown.
    }
}

std::string GuiIo::takeOutput()
{
    std::lock_guard<std::mutex> lock(gate_);
    outputPosted_ = false;
    return std::exchange(output_, std::string());
}

std::optional<std::string> GuiIo::put(Question& question)
{
    std::unique_lock<std::mutex> lock(gate_);
    if (closed_ || window_ == nullptr) return std::nullopt;
    questions_.push_back(&question);
    PostMessageW(window_, WM_APP_QUESTION, 0, 0);
    // One that is on the screen is waited for even at the end: the window
    // thread still holds a pointer to it.
    answered_.wait(lock, [&] { return question.answered || (closed_ && !question.asking); });
    for (auto it = questions_.begin(); it != questions_.end(); ++it)
        if (*it == &question) {
            questions_.erase(it);
            break;
        }
    return question.answer;
}

std::optional<std::string> GuiIo::ask(const std::string& question)
{
    Question q;
    q.text = question;
    return put(q);
}

bool GuiIo::confirm(const std::string& question)
{
    Question q;
    q.text = question;
    q.yesNo = true;
    return put(q).has_value();
}

void GuiIo::put(TaskEvent event)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (closed_ || window_ == nullptr) return;
    if (tasks_.put(std::move(event))) PostMessageW(window_, WM_APP_TASK, 0, 0);
}

void GuiIo::taskBegan(host::TaskKind kind, const std::string& label)
{
    TaskEvent e;
    e.what = TaskEvent::What::Began;
    e.kind = kind;
    e.label = label;
    put(std::move(e));
}

void GuiIo::taskAdvanced(const host::TaskProgress& progress)
{
    TaskEvent e;
    e.what = TaskEvent::What::Advanced;
    e.progress = progress;
    put(std::move(e));
}

void GuiIo::taskEnded(host::TaskEnd end, const host::TaskFailure& /*failure*/)
{
    TaskEvent e;
    e.what = TaskEvent::What::Ended;
    e.end = end;
    put(std::move(e));
}

std::vector<TaskEvent> GuiIo::takeTasks()
{
    std::lock_guard<std::mutex> lock(gate_);
    return tasks_.take();
}

void GuiIo::answerQuestion(HWND owner)
{
    Question* q = nullptr;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (closed_ || questions_.empty()) return;
        q = questions_.front();
        questions_.pop_front();
        q->asking = true;
    }
    std::optional<std::string> answer;
    if (q->yesNo) {
        if (askYesNo(owner, widen(q->text))) answer = "y";
    } else if (const auto typed = askText(owner, widen(q->text))) {
        answer = narrow(*typed);
    }
    {
        std::lock_guard<std::mutex> lock(gate_);
        q->answer = answer;
        q->answered = true;
        q->asking = false;
    }
    answered_.notify_all();
}

}  // namespace sim36::gui
