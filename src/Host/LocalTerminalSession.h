// A terminal inside this program: the GUI's tab for a display station.
//
// To a station backend it is a client in 5250 mode, as a TN5250 client is
// once it has negotiated.  To the program it is two calls: records from the
// machine arrive at a callback, and `submit` takes the terminal's own.
//
// Threads: any thread may call anything here.  A callback runs on the thread
// that sent the record, usually the guest's, and holds it up: hand the record
// over and return.  A callback may call `submit`, but must not wait for a
// thread that is in `attachTerminal`, `detachTerminal` or `dispose`.
#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "Host/GuardedTracer.h"
#include "Host/TerminalSession.h"

namespace sim36::host {

class LocalTerminalSession final : public TerminalSession {
public:
    // A 27x132 colour display, so SSP can use either screen size.
    static constexpr const char* kTerminalType = "IBM-3477-FC";
    // Records kept for a terminal that has not attached yet.
    static constexpr std::size_t kHeldRecords = 256;

    struct Terminal {
        // A record from the machine.
        std::function<void(const WorkstationRecord&)> record;
        // The session has ended; nothing follows.
        std::function<void()> closed;
    };

    LocalTerminalSession(std::string label, monitor::Tracer* trace);
    ~LocalTerminalSession() override;

    // ---- the terminal's side
    // Take the records from now on, in place of a previous terminal, after
    // those that arrived while there was none.
    void attachTerminal(Terminal terminal);
    // Once this returns no callback is running, unless the caller is in one.
    void detachTerminal();
    // Forget what is kept for the next terminal.
    void dropHeld();
    // One record from the terminal: what a TN5250 client would send.  False
    // when the session is closed.  Dropped while no machine has the station.
    bool submit(const WorkstationRecord& record);

    // ---- TerminalSession
    void setClosed(ClosedFn closed) override;
    bool readySignalled() const override { return true; }
    bool connected() const override { return !closed_; }
    bool ready() const override { return !closed_; }
    bool local() const override { return true; }
    bool answersInSend() const override { return attached_ && !closed_; }
    void setTracer(monitor::Tracer* trace) override { trace_.set(trace); }
    const std::string& peer() const override { return peer_; }
    const char* keeper() const override { return "the GUI"; }
    void retarget(DeliverFn deliver, ReadyFn ready, MismatchFn mismatch, const std::string& label) override;
    std::string terminalType() const override { return kTerminalType; }
    std::string deviceName() const override { return {}; }
    std::string userName() const override { return {}; }
    bool send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data, int offset,
              int length) override;
    // Printer records: a display has no use for them.
    bool sendFramed(const std::vector<uint8_t>&) override { return false; }
    void dispose() override;
    void waitForReader() override;

private:
    void hold(WorkstationRecord record);
    std::string label() const;

    const std::string peer_ = "GUI";
    GuardedTracer trace_;
    std::atomic<bool> closed_{false};
    // terminal_ takes records.  Read without terminalGate_, as a record from
    // the terminal holds stationGate_.
    std::atomic<bool> attached_{false};
    mutable std::mutex labelGate_;
    std::string label_;
    // Each held while its side's callback runs, so replacing the callback
    // waits for one in progress.  Recursive: a callback may come back here.
    // Taken in the order terminal, station.
    std::recursive_mutex terminalGate_;
    Terminal terminal_;
    std::deque<WorkstationRecord> held_;
    std::recursive_mutex stationGate_;
    DeliverFn deliver_;
    ClosedFn closedFn_;
};

}  // namespace sim36::host
