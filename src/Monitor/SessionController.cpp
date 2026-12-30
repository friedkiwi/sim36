#include "Monitor/SessionController.h"

#include <exception>
#include <utility>

#include "Host/OperatorIo.h"

namespace sim36::monitor {

SessionController::SessionController(Listener& listener, bool guiTerminals)
    : listener_(listener), guiTerminals_(guiTerminals), thread_([this] { loop(); })
{
}

SessionController::~SessionController()
{
    {
        std::lock_guard<std::mutex> lock(queueGate_);
        stopping_ = true;
        queue_.clear();
    }
    cancel();
    wake_.notify_all();
    thread_.join();
}

long long SessionController::queue(std::function<void()> run, bool quiet)
{
    long long number = 0;
    {
        std::lock_guard<std::mutex> lock(queueGate_);
        number = ++lastNumber_;
        if (!stopping_) {
            queue_.push_back({number, std::move(run), quiet});
            if (!quiet) ++loud_;
        }
    }
    wake_.notify_all();
    return number;
}

long long SessionController::open(const std::string& file)
{
    return queue([this, file] { start(file); });
}

long long SessionController::submit(const std::string& command)
{
    return post([command](SimulatorSession& session) { session.execute(command); });
}

long long SessionController::post(Work work, bool quiet)
{
    return queue([this, work = std::move(work)] {
        if (!session_) throw MonitorError("no session is open");
        work(*session_);
    }, quiet);
}

void SessionController::cancel() { host::OperatorIo::current().cancellation().cancel(); }

bool SessionController::busy() const
{
    std::lock_guard<std::mutex> lock(queueGate_);
    return loud_ > 0;
}

SessionStatus SessionController::status() const
{
    std::lock_guard<std::mutex> lock(sessionGate_);
    return session_ ? session_->status() : SessionStatus();
}

bool SessionController::withTerminals(const std::function<void(host::LocalTerminals&)>& use)
{
    std::lock_guard<std::mutex> lock(sessionGate_);
    if (!session_) return false;
    use(session_->localTerminals());
    return true;
}

void SessionController::replaceSession(std::unique_ptr<SimulatorSession> next)
{
    {
        std::lock_guard<std::mutex> lock(sessionGate_);
        session_.swap(next);
    }
    // The old session, now `next`, ends outside the lock.
}

void SessionController::start(const std::string& file)
{
    // The old session goes first: its ports and image locks are wanted.
    replaceSession(nullptr);
    std::exception_ptr stopped;
    std::unique_ptr<SimulatorSession> next;
    try {
        next = SimulatorSession::open(file, guiTerminals_, stopped);
    } catch (const std::exception&) {
        stopped = std::current_exception();
        next = SimulatorSession::open("", guiTerminals_);
    }
    replaceSession(std::move(next));
    if (!stopped) {
        listener_.sessionStarted(file, {}, session_->status());
        return;
    }
    try {
        std::rethrow_exception(stopped);
    } catch (const std::exception& e) {
        listener_.sessionStarted(file, e.what(), session_->status());
        throw;   // the item ends as the file did
    }
}

void SessionController::loop()
{
    for (;;) {
        Item item;
        {
            std::unique_lock<std::mutex> lock(queueGate_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) break;
            item = std::move(queue_.front());
            queue_.pop_front();
            // Under the gate, so that ending the program is not undone.
            if (!item.quiet) host::OperatorIo::current().cancellation().reset();
        }
        Result result;
        try {
            item.run();
        } catch (const host::Cancelled& e) {
            result.cancelled = true;
            host::print("{}\n", e.what());
        } catch (const host::TaskError& e) {
            result.error = e.what();
            result.failure = e.failure();
        } catch (const std::exception& e) {
            result.error = e.what();
        }
        if (!result.error.empty() && !item.quiet) host::print("error: {}\n", result.error);
        if (session_) result.saved = session_->takeSaved();
        const bool ended = session_ && session_->quitRequested();
        if (ended) replaceSession(nullptr);
        if (!item.quiet) {
            std::lock_guard<std::mutex> lock(queueGate_);
            --loud_;
        }
        listener_.finished(item.number, result);
        if (ended) listener_.sessionEnded();
    }
    replaceSession(nullptr);
}

}  // namespace sim36::monitor
