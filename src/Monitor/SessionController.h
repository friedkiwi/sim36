// The emulator for a program with a user interface: one session on a thread
// of its own.  The program queues commands and gets events; it never reaches
// the session or the machine except inside a function it posts.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Monitor/SimulatorSession.h"

namespace sim36::monitor {

class SessionController {
public:
    // How an item ended.
    struct Result {
        std::string error;       // empty when it worked; as the command line shows it
        host::TaskFailure failure;   // the same for a dialog, when it was a task
        bool cancelled = false;
        std::vector<SavedConfig> saved;   // also when the item failed later
        bool ok() const { return error.empty() && !cancelled; }
    };

    // Called on the session thread; hand the work to your own.
    class Listener {
    public:
        virtual ~Listener() = default;
        // A new session is up.  `error` says why its file stopped, or is
        // empty; the session exists either way.  `status` is from before
        // anything queued after it.
        virtual void sessionStarted(const std::string& file, const std::string& error, const SessionStatus& status) = 0;
        // The queued item with this number has ended.  Its error, if any,
        // was also written to the operator output.
        virtual void finished(long long item, const Result& result) = 0;
        // `quit` or a panic dump ended the session.  Open another to go on.
        virtual void sessionEnded() = 0;
    };

    // Runs on the session thread with the session as it is then.
    using Work = std::function<void(SimulatorSession&)>;

    // `guiTerminals`: the program shows display stations itself.
    SessionController(Listener& listener, bool guiTerminals);
    // Ends the session: a running machine is stopped and released.
    ~SessionController();
    SessionController(const SessionController&) = delete;
    SessionController& operator=(const SessionController&) = delete;

    // Replace the session with a new one from a command file, a legacy INI
    // definition, or (empty) the built-in machine.
    long long open(const std::string& file);
    // Run one monitor command.
    long long submit(const std::string& command);
    // `quiet` is for what a display polls: busy() does not count it.
    long long post(Work work, bool quiet = false);

    // Cancel the download or installation that is running now.  It ends at
    // its next check; other commands run on.
    void cancel();

    // Something is running or queued.
    bool busy() const;
    // Any thread, also while a command runs.
    SessionStatus status() const;
    // Any thread, also while a command runs: `use` gets the session's
    // terminals and must not call this class.  False without a session.
    bool withTerminals(const std::function<void(host::LocalTerminals&)>& use);

private:
    struct Item {
        long long number = 0;
        std::function<void()> run;
        bool quiet = false;
    };

    long long queue(std::function<void()> run, bool quiet = false);
    void loop();
    void start(const std::string& file);
    void replaceSession(std::unique_ptr<SimulatorSession> next);

    Listener& listener_;
    const bool guiTerminals_;
    mutable std::mutex queueGate_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    long long lastNumber_ = 0;
    int loud_ = 0;            // items queued or running that are not quiet
    bool stopping_ = false;

    // Guards the pointer: the session thread changes it, status() and
    // withTerminals() read it.
    mutable std::mutex sessionGate_;
    std::unique_ptr<SimulatorSession> session_;
    std::thread thread_;
};

}  // namespace sim36::monitor
