// The core's way to its operator, whichever program it runs in.
//
// The command line writes to standard output and asks at its prompt; a GUI
// has neither.  Everything the core prints for the operator goes through
// `host::print`, and every question through `ask` and `confirm`.
//
// There is one per process: stations, the tracer and the guest thread print
// with no session at hand.  Any thread may call `write`; an implementation
// keeps one call's text together.
//
// Long work (a download, an installation) is reported twice: as the text the
// command line shows, and as a task a GUI can draw a progress bar from.  One
// task runs at a time.
#pragma once

#include <atomic>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

namespace sim36::host {

// Set by the program, from any thread, to end the long work the core is
// doing.  The core only reads it: the program resets it before it starts the
// next operation.
class CancellationToken {
public:
    void cancel() noexcept { cancelled_.store(true); }
    void reset() noexcept { cancelled_.store(false); }
    bool cancelled() const noexcept { return cancelled_.load(); }
    // Throws Cancelled once cancel() was called.
    void check() const;

private:
    std::atomic<bool> cancelled_{false};
};

// The operator cancelled the work: an end of its own, not a failure.
class Cancelled : public std::runtime_error {
public:
    explicit Cancelled(const std::string& what = "cancelled") : std::runtime_error(what) {}
};

inline void CancellationToken::check() const
{
    if (cancelled()) throw Cancelled();
}

// Why a task failed, in the few words a dialog has room for.
struct TaskFailure {
    std::string reason;
    std::string step;   // an installation: where it stopped
    std::string hint;   // an installation: what may help
};

// An error whose what() is the command line's text and whose failure() is
// the dialog's.  Without a failure of its own the two are the same.
class TaskError : public std::runtime_error {
public:
    explicit TaskError(const std::string& what) : TaskError(what, TaskFailure{what, "", ""}) {}
    TaskError(const std::string& what, const std::string& reason) : TaskError(what, TaskFailure{reason, "", ""}) {}
    TaskError(const std::string& what, TaskFailure failure) : std::runtime_error(what), failure_(std::move(failure)) {}
    const TaskFailure& failure() const noexcept { return failure_; }

private:
    TaskFailure failure_;
};

enum class TaskKind { Download, Install, Import };
enum class TaskEnd { Succeeded, Failed, Cancelled };

struct TaskProgress {
    // Download and import: bytes; -1 when unknown.
    long long done = -1;
    long long total = -1;
    // Installation: the step under way, from 1, and how many there are; both
    // 0 while it prepares.
    int step = 0;
    int steps = 0;
    std::string text;
};

// What the operator says about a fault.
struct FaultReport {
    std::string happened;
    std::string reproduction;
    std::string file;   // where the panic dump goes; empty: a new file in the temporary folder
};

// How an installation ended, for a summary.
struct InstallReport {
    std::string release, disk;              // the release as `autoinstall` names it
    TaskEnd end = TaskEnd::Succeeded;
    TaskFailure failure;                    // Failed only
    std::vector<std::string> installed;     // licensed programs
    std::vector<std::string> skipped;       // "name (reason)"
    std::vector<std::string> damage;        // "diskette: what is missing"
};

class OperatorIo {
public:
    virtual ~OperatorIo() = default;

    // Text for the operator, with its newlines.  May throw std::system_error
    // when it cannot be written.
    virtual void write(std::string_view text) = 0;
    // A loss reported from a destructor: standard error unless overridden.
    virtual void writeError(std::string_view text) noexcept;
    // Show now what was written.
    virtual void flush() {}

    // An operator is there to answer.  Without one, a command that needs a
    // yes is refused and a listener that cannot bind is an error.
    virtual bool interactive() const { return false; }
    // A line of text in answer to `question`; nullopt when there is none.
    virtual std::optional<std::string> ask(const std::string& question) = 0;
    // Yes or no.  Called only when interactive.
    virtual bool confirm(const std::string& question) = 0;
    // For a panic dump; nullopt when the operator thinks better of it.  Two
    // questions unless overridden, and no answer is an answer.
    virtual std::optional<FaultReport> askFault();
    // Where this program keeps the jobs of a printer with console output;
    // empty: it writes them as text.
    virtual std::string printFolder() const { return {}; }

    // One long-running task: it begins, advances and ends, all on the thread
    // that runs the command.  `label` names it in a few words ("5362 IPL
    // ROS").  `failure` is filled in only for TaskEnd::Failed.
    virtual void taskBegan(TaskKind, const std::string& /*label*/) {}
    virtual void taskAdvanced(const TaskProgress&) {}
    virtual void taskEnded(TaskEnd, const TaskFailure& /*failure*/) {}
    // Around a whole installation with its downloads, whoever asked for it: a
    // command, a command file or a dialog.  All was agreed to before.
    virtual void installBegan(const std::string& /*release*/) {}
    virtual void installEnded(const InstallReport&) {}
    // What the core's long work checks.
    CancellationToken& cancellation() { return cancellation_; }

    // Standard output and no operator, until a program installs its own.
    static OperatorIo& current();
    // Install `io`, or the default with nullptr.  It is borrowed: install it
    // before the first session and remove it after the last.
    static void use(OperatorIo* io);

private:
    CancellationToken cancellation_;
};

// Runs `work` as a task of the current OperatorIo and reports how it ended;
// what `work` throws is passed on.
template <typename Work>
void runTask(TaskKind kind, const std::string& label, Work&& work)
{
    OperatorIo& io = OperatorIo::current();
    io.taskBegan(kind, label);
    try {
        std::forward<Work>(work)();
    } catch (const Cancelled&) {
        io.taskEnded(TaskEnd::Cancelled, {});
        throw;
    } catch (const TaskError& e) {
        io.taskEnded(TaskEnd::Failed, e.failure());
        throw;
    } catch (const std::exception& e) {
        io.taskEnded(TaskEnd::Failed, TaskFailure{e.what(), "", ""});
        throw;
    }
    io.taskEnded(TaskEnd::Succeeded, {});
}

template <typename... Args>
void print(fmt::format_string<Args...> format, Args&&... args)
{
    OperatorIo::current().write(fmt::format(format, std::forward<Args>(args)...));
}

template <typename... Args>
void printError(fmt::format_string<Args...> format, Args&&... args)
{
    OperatorIo::current().writeError(fmt::format(format, std::forward<Args>(args)...));
}

}  // namespace sim36::host
