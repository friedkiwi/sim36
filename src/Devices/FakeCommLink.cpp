#include "Devices/FakeCommLink.h"

#include <utility>

namespace sim36::devices {

namespace {

// Pairing is the only state two links share; a separate gate keeps the lock
// order simple: pairGate, then at most one link's own gate.
std::mutex& pairGate()
{
    static std::mutex gate;
    return gate;
}

}  // namespace

const char* commLinkEventName(CommLinkEventKind kind)
{
    switch (kind) {
    case CommLinkEventKind::LineReady: return "line-ready";
    case CommLinkEventKind::LineUnusable: return "line-unusable";
    case CommLinkEventKind::PermanentError: return "permanent-error";
    case CommLinkEventKind::CircuitUp: return "circuit-up";
    case CommLinkEventKind::XidReceived: return "xid";
    case CommLinkEventKind::TestReceived: return "test";
    case CommLinkEventKind::ContactReceived: return "contact";
    case CommLinkEventKind::PiuReceived: return "piu";
    case CommLinkEventKind::Disconnected: return "disconnected";
    case CommLinkEventKind::Timeout: return "timeout";
    case CommLinkEventKind::Writable: return "writable";
    case CommLinkEventKind::CarrierLost: return "carrier-lost";
    }
    return "unknown";
}

std::string CommLinkStatus::describeNames() const
{
    std::string s;
    if (!localCp.empty()) s += ", CP " + localCp + (localCpAutodetected ? " (autodetected)" : "");
    if (!partner.empty()) s += ", partner " + partner;
    return s;
}

const char* commLinkSendName(CommLinkSend result)
{
    switch (result) {
    case CommLinkSend::Accepted: return "accepted";
    case CommLinkSend::Busy: return "busy";
    case CommLinkSend::NoCircuit: return "no-circuit";
    case CommLinkSend::Invalid: return "invalid";
    }
    return "unknown";
}

FakeCommLink::~FakeCommLink()
{
    std::lock_guard<std::mutex> pair(pairGate());
    if (peer_ != nullptr) peer_->peer_ = nullptr;
    peer_ = nullptr;
}

void FakeCommLink::connect(FakeCommLink& a, FakeCommLink& b)
{
    std::lock_guard<std::mutex> pair(pairGate());
    a.peer_ = &b;
    b.peer_ = &a;
}

void FakeCommLink::setResponder(std::function<void(const Call&, FakeCommLink&)> responder)
{
    std::lock_guard<std::mutex> lock(gate_);
    responder_ = std::move(responder);
}

void FakeCommLink::setSendLimit(std::size_t limit)
{
    std::lock_guard<std::mutex> lock(gate_);
    sendLimit_ = limit;
}

void FakeCommLink::acknowledgeSent(std::size_t count)
{
    bool writable = false;
    {
        std::lock_guard<std::mutex> lock(gate_);
        unacknowledged_ = count >= unacknowledged_ ? 0 : unacknowledged_ - count;
        if (refusedSend_ && (sendLimit_ == 0 || unacknowledged_ < sendLimit_)) {
            refusedSend_ = false;
            writable = true;
        }
    }
    if (writable) inject(CommLinkEvent{CommLinkEventKind::Writable, {}, false, false, {}});
}

void FakeCommLink::inject(CommLinkEvent event)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        events_.push_back(std::move(event));
    }
    ring();
}

std::vector<FakeCommLink::Call> FakeCommLink::sent() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return calls_;
}

void FakeCommLink::clearSent()
{
    std::lock_guard<std::mutex> lock(gate_);
    calls_.clear();
}

std::size_t FakeCommLink::pendingEvents() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return events_.size();
}

std::size_t FakeCommLink::piuBytesTaken() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return piuBytesTaken_;
}

void FakeCommLink::setDoorbell(std::function<void()> doorbell)
{
    std::lock_guard<std::mutex> lock(gate_);
    doorbell_ = std::move(doorbell);
}

void FakeCommLink::ring()
{
    std::function<void()> doorbell;
    {
        std::lock_guard<std::mutex> lock(gate_);
        doorbell = doorbell_;
    }
    if (doorbell) doorbell();
}

void FakeCommLink::record(Call call)
{
    std::function<void(const Call&, FakeCommLink&)> responder;
    {
        std::lock_guard<std::mutex> lock(gate_);
        calls_.push_back(call);
        responder = responder_;
    }
    deliverToPeer(call);
    if (responder) responder(call, *this);
}

void FakeCommLink::deliverToPeer(const Call& call)
{
    std::lock_guard<std::mutex> pair(pairGate());
    if (peer_ == nullptr) return;
    CommLinkEvent e;
    e.data = call.data;
    e.response = call.response;
    e.pollFinal = call.pollFinal;
    switch (call.op) {
    case Op::Enable: return;
    case Op::Terminate:
    case Op::Disconnect:
        e.kind = CommLinkEventKind::Disconnected;
        e.detail = call.op == Op::Terminate ? "partner line terminated" : "partner disconnected";
        break;
    case Op::Xid: e.kind = CommLinkEventKind::XidReceived; break;
    case Op::Test: e.kind = CommLinkEventKind::TestReceived; break;
    case Op::Contact: e.kind = CommLinkEventKind::ContactReceived; break;
    case Op::Piu: e.kind = CommLinkEventKind::PiuReceived; break;
    }
    peer_->inject(std::move(e));
}

void FakeCommLink::enable()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        enabled_ = true;
        events_.push_back(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, "loopback"});
    }
    ring();
    record(Call{Op::Enable, {}, false, false});
}

void FakeCommLink::terminate()
{
    bool hadCircuit;
    {
        std::lock_guard<std::mutex> lock(gate_);
        hadCircuit = circuit_;
        enabled_ = false;
        circuit_ = false;
        contacted_ = false;
        events_.clear();
        unacknowledged_ = 0;
        refusedSend_ = false;
    }
    Call call{Op::Terminate, {}, false, false};
    if (hadCircuit) {
        record(call);
    } else {
        std::lock_guard<std::mutex> lock(gate_);
        calls_.push_back(call);
    }
}

bool FakeCommLink::sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return false;
        circuit_ = true;
    }
    record(Call{Op::Xid, info, response, pollFinal});
    return true;
}

bool FakeCommLink::sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return false;
        circuit_ = true;
    }
    record(Call{Op::Test, info, response, pollFinal});
    return true;
}

bool FakeCommLink::contact()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_ || !circuit_) return false;
        contacted_ = true;
    }
    record(Call{Op::Contact, {}, false, false});
    return true;
}

CommLinkSend FakeCommLink::sendPiu(const std::vector<uint8_t>& piu)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (piu.empty() || piu.size() > kMaxInformation) return CommLinkSend::Invalid;
        if (!enabled_ || !circuit_) return CommLinkSend::NoCircuit;
        if (sendLimit_ != 0 && unacknowledged_ >= sendLimit_) {
            refusedSend_ = true;
            return CommLinkSend::Busy;
        }
        ++unacknowledged_;
        ++piusSent_;
        bytesSent_ += piu.size();
    }
    record(Call{Op::Piu, piu, false, false});
    return CommLinkSend::Accepted;
}

void FakeCommLink::disconnect()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!circuit_) return;
        circuit_ = false;
        contacted_ = false;
    }
    record(Call{Op::Disconnect, {}, false, false});
}

bool FakeCommLink::pollEvent(CommLinkEvent& out, bool canTakePiu)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (events_.empty()) return false;
    CommLinkEvent& head = events_.front();
    if (head.kind == CommLinkEventKind::PiuReceived && !canTakePiu) return false;
    out = std::move(head);
    events_.pop_front();
    switch (out.kind) {
    case CommLinkEventKind::PiuReceived:
        piuBytesTaken_ += out.data.size();
        ++piusReceived_;
        bytesReceived_ += out.data.size();
        circuit_ = true;
        break;
    case CommLinkEventKind::XidReceived:
    case CommLinkEventKind::TestReceived:
    case CommLinkEventKind::ContactReceived:
    case CommLinkEventKind::CircuitUp:
        circuit_ = true;
        break;
    case CommLinkEventKind::Disconnected:
    case CommLinkEventKind::CarrierLost:
    case CommLinkEventKind::LineUnusable:
    case CommLinkEventKind::PermanentError:
        circuit_ = false;
        contacted_ = false;
        break;
    default:
        break;
    }
    return true;
}

void FakeCommLink::setLocalCp(std::string name, bool autodetected)
{
    std::lock_guard<std::mutex> lock(gate_);
    localCp_ = std::move(name);
    localCpAutodetected_ = autodetected;
}

CommLinkStatus FakeCommLink::status() const
{
    std::lock_guard<std::mutex> lock(gate_);
    CommLinkStatus s;
    s.enabled = enabled_;
    s.lineReady = enabled_;
    s.circuitOpen = circuit_;
    s.contacted = contacted_;
    s.localCp = localCp_;
    s.localCpAutodetected = localCpAutodetected_;
    s.state = !enabled_ ? "disabled" : circuit_ ? (contacted_ ? "contacted" : "circuit open") : "ready";
    s.piusSent = piusSent_;
    s.piusReceived = piusReceived_;
    s.bytesSent = bytesSent_;
    s.bytesReceived = bytesReceived_;
    return s;
}

}  // namespace sim36::devices
