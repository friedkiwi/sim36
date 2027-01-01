#include "Host/LocalTerminalSession.h"

#include <algorithm>
#include <utility>

namespace sim36::host {

LocalTerminalSession::LocalTerminalSession(std::string label, monitor::Tracer* trace)
    : trace_(trace), label_(std::move(label))
{
}

LocalTerminalSession::~LocalTerminalSession() { dispose(); }

std::string LocalTerminalSession::label() const
{
    std::lock_guard<std::mutex> lock(labelGate_);
    return label_;
}

// ---- the terminal's side ---------------------------------------------------------

void LocalTerminalSession::attachTerminal(Terminal terminal)
{
    std::lock_guard<std::recursive_mutex> lock(terminalGate_);
    terminal_ = std::move(terminal);
    attached_ = terminal_.record != nullptr;
    const Terminal now = terminal_;
    std::deque<WorkstationRecord> held;
    held.swap(held_);
    if (now.record)
        for (const WorkstationRecord& r : held) now.record(r);
    if (closed_ && now.closed) now.closed();
}

void LocalTerminalSession::detachTerminal()
{
    std::lock_guard<std::recursive_mutex> lock(terminalGate_);
    attached_ = false;
    terminal_ = {};
}

void LocalTerminalSession::dropHeld()
{
    std::lock_guard<std::recursive_mutex> lock(terminalGate_);
    held_.clear();
}

bool LocalTerminalSession::submit(const WorkstationRecord& record)
{
    trace_->ws("{}: RECV record opcode={} flags={} {} data bytes: body={}", label(), opcodeName(record.opcode),
               flagsName(record.flags), record.data.size(),
               hexDash(record.data.data(), static_cast<int>(record.data.size())));
    std::lock_guard<std::recursive_mutex> lock(stationGate_);
    if (closed_) return false;
    countIn(record.data.size());
    const DeliverFn deliver = deliver_;
    if (deliver) deliver(record);
    return true;
}

// ---- the station's side ------------------------------------------------------------

void LocalTerminalSession::setClosed(ClosedFn closed)
{
    std::lock_guard<std::recursive_mutex> lock(stationGate_);
    closedFn_ = std::move(closed);
}

void LocalTerminalSession::retarget(DeliverFn deliver, ReadyFn, MismatchFn, const std::string& label)
{
    {
        std::lock_guard<std::recursive_mutex> lock(stationGate_);
        deliver_ = std::move(deliver);
    }
    if (label.empty()) return;
    std::lock_guard<std::mutex> lock(labelGate_);
    label_ = label;
}

bool LocalTerminalSession::send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data,
                                int offset, int length)
{
    if (closed_) return false;
    WorkstationRecord record(opcode, flags, {});
    if (length > 0) record.data.assign(data + offset, data + offset + length);
    trace_->ws("{}: SEND record opcode={} flags={} {} data bytes: body={}", label(), opcodeName(opcode),
               flagsName(flags), length, hexDash(record.data.data(), length));
    std::lock_guard<std::recursive_mutex> lock(terminalGate_);
    if (closed_) return false;
    countOut(record.data.size());
    const auto deliver = terminal_.record;
    if (deliver) deliver(record);
    else hold(std::move(record));
    return true;
}

// A Clear Unit, of either size, makes what was written before it invisible.
// Requests the terminal must answer, and the message light, stay.  Not a Read
// Immediate: its answer is for now only, and later it would pass for input.
void LocalTerminalSession::hold(WorkstationRecord record)
{
    if (record.opcode == WorkstationOpcode::ReadImmediate) return;
    const bool writes = record.opcode == WorkstationOpcode::OutputOnly || record.opcode == WorkstationOpcode::PutGet;
    if (writes && record.data.size() >= 2 && record.data[0] == 0x04 &&
        (record.data[1] == 0x40 || record.data[1] == 0x20)) {
        held_.erase(std::remove_if(held_.begin(), held_.end(),
                                   [](const WorkstationRecord& r) {
                                       return r.opcode == WorkstationOpcode::OutputOnly ||
                                              r.opcode == WorkstationOpcode::PutGet ||
                                              r.opcode == WorkstationOpcode::RestoreScreen ||
                                              r.opcode == WorkstationOpcode::Invite ||
                                              r.opcode == WorkstationOpcode::CancelInvite;
                                   }),
                    held_.end());
    }
    if (held_.size() >= kHeldRecords) held_.pop_front();
    held_.push_back(std::move(record));
}

void LocalTerminalSession::dispose()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true)) return;
    trace_->ws("{}: session closed", label());
    {
        std::lock_guard<std::recursive_mutex> lock(stationGate_);
        const ClosedFn closed = closedFn_;
        if (closed) closed();
    }
    std::lock_guard<std::recursive_mutex> lock(terminalGate_);
    held_.clear();
    const auto closed = terminal_.closed;
    if (closed) closed();
}

// Records arrive on the terminal's own thread: one in progress holds the gate.
void LocalTerminalSession::waitForReader() { std::lock_guard<std::recursive_mutex> lock(stationGate_); }

}  // namespace sim36::host
