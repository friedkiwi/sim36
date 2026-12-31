#include "Gui/GuiIo.h"

#include "Gui/PanicDialog.h"
#include "Host/HostFile.h"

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

void GuiIo::close(bool logoff)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        logoff_ = logoff;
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
            if (logoff_) return;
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

GuiIo::Question GuiIo::put(Question question)
{
    const auto asked = std::make_shared<Question>(std::move(question));
    std::unique_lock<std::mutex> lock(gate_);
    if (closed_ || window_ == nullptr) return *asked;
    questions_.push_back(asked);
    PostMessageW(window_, WM_APP_QUESTION, 0, 0);
    answered_.wait(lock, [&] { return asked->answered || closed_; });
    return *asked;
}

std::optional<std::string> GuiIo::ask(const std::string& question)
{
    Question q;
    q.text = question;
    return put(std::move(q)).answer;
}

bool GuiIo::confirm(const std::string& question)
{
    Question q;
    q.text = question;
    q.yesNo = true;
    return put(std::move(q)).answer.has_value();
}

std::optional<host::FaultReport> GuiIo::askFault()
{
    Question q;
    q.fault = true;
    return put(std::move(q)).report;
}

std::string GuiIo::printFolder() const
{
    try {
        return (host::HostFile::userDataDirectory() / "output").u8string();
    } catch (const std::exception&) {
        return {};   // no such folder on this host: text in the monitor
    }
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

void GuiIo::installBegan(const std::string& release)
{
    TaskEvent e;
    e.what = TaskEvent::What::InstallBegan;
    e.label = release;
    put(std::move(e));
}

void GuiIo::installEnded(const host::InstallReport& report)
{
    TaskEvent e;
    e.what = TaskEvent::What::InstallEnded;
    e.report = report;
    put(std::move(e));
}

std::vector<TaskEvent> GuiIo::takeTasks()
{
    std::lock_guard<std::mutex> lock(gate_);
    return tasks_.take();
}

void GuiIo::answerQuestion(HWND owner)
{
    std::shared_ptr<Question> q;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (closed_ || questions_.empty()) return;
        q = questions_.front();
        questions_.pop_front();
    }
    std::optional<std::string> answer;
    std::optional<host::FaultReport> report;
    if (q->fault) {
        report = askPanicDump(owner);
    } else if (q->yesNo) {
        if (askYesNo(owner, widen(q->text))) answer = "y";
    } else if (const auto typed = askText(owner, widen(q->text))) {
        answer = narrow(*typed);
    }
    {
        std::lock_guard<std::mutex> lock(gate_);
        q->answer = answer;
        q->report = report;
        q->answered = true;
    }
    answered_.notify_all();
}

}  // namespace sim36::gui
