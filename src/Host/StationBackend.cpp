#include "Host/StationBackend.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <system_error>

#include <fmt/format.h>

#include "Storage/Ebcdic.h"
#include "Host/PrinterPdf.h"
#include "Host/DataStream5250.h"
#include "Host/OperatorIo.h"
#include "Host/Telnet5250Session.h"
#include "Host/TerminalTypes.h"

namespace sim36::host {

namespace {

const char* kindText(StationKind kind) { return kind == StationKind::Printer ? "printer" : "display"; }

}  // namespace

// ---- StationBackend ------------------------------------------------------------

StationBackend::StationBackend(StationKind kind, const std::string& host, int port, const std::string& label,
                               monitor::Tracer* trace, std::function<void()> signalMachine)
    : trace_(trace), kind_(kind), host_(host), port_(port), label_(label), signalMachine_(std::move(signalMachine))
{
}

StationBackend::~StationBackend() { dispose(); }

std::shared_ptr<TerminalSession> StationBackend::session() const
{
    std::lock_guard<std::mutex> lock(sessionGate_);
    return session_;
}

bool StationBackend::sessionAttached() const
{
    auto s = session();
    return s != nullptr && s->connected();
}

bool StationBackend::attached() const { return sessionAttached(); }

bool StationBackend::ready() const
{
    auto s = session();
    return s != nullptr && s->ready();
}

std::string StationBackend::terminalType() const
{
    auto s = session();
    return s == nullptr ? std::string() : s->terminalType();
}

std::string StationBackend::deviceName() const
{
    auto s = session();
    return s == nullptr ? std::string() : s->deviceName();
}

std::string StationBackend::userName() const
{
    auto s = session();
    return s == nullptr ? std::string() : s->userName();
}

bool StationBackend::takePowerOffPending()
{
    bool expected = true;
    return powerOffPending_.compare_exchange_strong(expected, false);
}

bool StationBackend::disconnectClient()
{
    auto s = session();
    if (s == nullptr || !s->connected()) return false;
    s->dispose();
    return true;
}

std::optional<TerminalSessionInfo> StationBackend::clientInfo(const std::string& station) const
{
    auto s = session();
    if (s == nullptr || !s->connected()) return std::nullopt;
    return TerminalSessionInfo::of(*s, station, kind_, TerminalSessionInfo::State::Attached);
}

bool StationBackend::takeAttentionPending()
{
    bool expected = true;
    return attentionPending_.compare_exchange_strong(expected, false);
}

void StationBackend::onSessionGone(const std::shared_ptr<TerminalSession>& session)
{
    if (!session->readySignalled()) return;
    trace_->ws("{}: session gone; display powered off", label_);
    latchPowerOff();
}

void StationBackend::latchPowerOff()
{
    powerOffPending_ = true;
    signalMachine();
}

void StationBackend::raiseAttention()
{
    attentionPending_ = true;
    signalMachine();
}

void StationBackend::signalMachine()
{
    // Called under the binding lock, so bindMachine cannot return - and the
    // machine behind the old doorbell cannot be destroyed - while a reader
    // thread is still ringing it.
    std::lock_guard<std::mutex> lock(bindingGate_);
    if (signalMachine_) signalMachine_();
}

void StationBackend::resetAttention(bool pending)
{
    attentionPending_ = pending;
    if (pending) signalMachine();
}

void StationBackend::rebind(const std::string& host, int port, monitor::Tracer* trace,
                            std::function<void()> signalMachine)
{
    stopping_ = true;
    detach();
    stopListener();
    host_ = host;
    port_ = port;
    bindMachine(trace, std::move(signalMachine));
    stopping_ = false;
    listen();
}

// Reader and accept threads trace and ring the doorbell at any moment.  Both
// are re-pointed under their locks, which also wait for a call already in
// flight, so once this returns nothing reaches the previous machine's tracer
// or doorbell and that machine may be destroyed.  An attached session
// traces through its own pointer, which moves with this one.
void StationBackend::bindMachine(monitor::Tracer* trace, std::function<void()> signalMachine)
{
    trace_.set(trace);
    {
        std::lock_guard<std::mutex> lock(bindingGate_);
        signalMachine_ = std::move(signalMachine);
    }
    if (auto s = session()) s->setTracer(trace);
}

void StationBackend::resetForMachine()
{
    // The new guest never saw a display that went off before.
    takePowerOffPending();
    resetAttention(attached());
}

void StationBackend::listen()
{
    if (port_ == 0) return;
    // The chassis opens the listener when the definition is reconciled and
    // the machine asks again when it starts; the second request finds the
    // socket already open.
    if (listener_ != kInvalidSocket) return;
    std::string error;
    listener_ = Sockets::listenOn(host_, port_, error);
    if (listener_ == kInvalidSocket) throw std::runtime_error(label_ + ": cannot listen on " + endpoint() + ": " + error);
    stopping_ = false;
    accept_ = std::thread([this]() { acceptLoop(); });
    trace_->ws("{}: listening on {} for a {} client", label_, endpoint(), kindText(kind_));
}

void StationBackend::stopListener()
{
    stopping_ = true;
    if (accept_.joinable()) {
        if (accept_.get_id() == std::this_thread::get_id()) accept_.detach();
        else accept_.join();
    }
    Sockets::close(listener_);
    listener_ = kInvalidSocket;
}

void StationBackend::acceptLoop()
{
    while (!stopping_) {
        // A bounded wait so a stop is noticed without the socket library's
        // help.
        if (!Sockets::waitReadable(listener_, 250)) continue;
        if (stopping_) return;
        std::string peer;
        SocketHandle client = Sockets::accept(listener_, peer);
        if (client == kInvalidSocket) return;
        if (stopping_) {
            Sockets::close(client);
            return;
        }

        if (auto current = session(); current != nullptr && current->connected()) {
            if (current->ready()) {
                // One session per endpoint: this configuration is one
                // listener per station address, so a second client has
                // nowhere to go while the first is in 5250 mode.
                sessionsRefused_++;
                trace_->ws("{}: second client refused, session already attached", label_);
                Sockets::close(client);
                continue;
            }
            // The current client never reached 5250 mode, so it was never
            // present to the guest: a stalled or abandoned negotiation must
            // not lock the station against a client that will finish.
            trace_->ws("{}: client from {} replaces a session that never completed Telnet negotiation", label_, peer);
        }

        sessionsAccepted_++;
        auto session = std::make_shared<Telnet5250Session>(
            client, peer, label_, kind_, trace_.get(), [this](const WorkstationRecord& r) { onRecord(r); },
            [this]() { sessionReady(); },
            [this](const std::string& type, StationKind announced) { onKindMismatch(type, announced); });
        std::weak_ptr<TerminalSession> weak = session;
        session->setClosed([this, weak]() {
            if (auto s = weak.lock()) onSessionGone(s);
        });
        installSession(session);
        trace_->ws("{}: session attached from {}", label_, peer);
        session->start();
    }
}

// The previous session, if any, has dropped its connection but still owns a
// socket handle; it is released before it is forgotten.
void StationBackend::installSession(std::shared_ptr<TerminalSession> session)
{
    std::shared_ptr<TerminalSession> stale;
    {
        std::lock_guard<std::mutex> lock(sessionGate_);
        stale = session_;
        session_ = std::move(session);
    }
    if (stale != nullptr) stale->dispose();
}

// A client whose announced terminal type belongs to the other family
// reached this endpoint.  A printer client and a display client agree on
// every Telnet option and differ only in the record framing they expect, so
// a mismatched pair negotiates all the way through and then silently fails
// to communicate; refusing here turns a silent misconfiguration into a
// traced one.
void StationBackend::onKindMismatch(const std::string& terminalType, StationKind announced)
{
    sessionsRejected_++;
    trace_->ws("{}: session refused: terminal type {} is a {}, this is a {} station", label_, terminalType,
               kindText(announced), kindText(kind_));
    detach();
}

// The device becoming present (negotiation reached 5250 mode) is an I/O
// attention: raise the latch, then run whatever the subclass does on ready.
void StationBackend::sessionReady()
{
    raiseAttention();
    onReady();
}

bool StationBackend::adoptSession(std::shared_ptr<TerminalSession> session)
{
    if (session == nullptr) throw std::invalid_argument("session");
    // attached() can also mean an intrinsic attachment (the system
    // console's monitor display).  Only another network session makes a
    // multiplexer hand-over collide.
    if (sessionAttached()) return false;

    session->retarget([this](const WorkstationRecord& r) { onRecord(r); }, [this]() { sessionReady(); },
                      [this](const std::string& type, StationKind announced) { onKindMismatch(type, announced); }, label_);
    std::weak_ptr<TerminalSession> weak = session;
    session->setClosed([this, weak]() {
        if (auto s = weak.lock()) onSessionGone(s);
    });
    installSession(session);
    sessionsAccepted_++;
    trace_->ws("{}: session adopted from {}", label_, session->keeper());
    sessionAdopted();
    return true;
}

void StationBackend::countReceived(const WorkstationRecord& r)
{
    recordsReceived_++;
    bytesReceived_ += static_cast<long long>(r.data.size());
}

bool StationBackend::sendRecord(const std::vector<uint8_t>& record, int payloadBytes, const std::string& what)
{
    auto s = session();
    if (s == nullptr || !s->connected()) {
        recordsDropped_++;
        trace_->ws("{}: {} dropped, no session attached", label_, what);
        return false;
    }
    if (!s->ready()) {
        recordsDropped_++;
        trace_->ws("{}: {} dropped, Telnet negotiation incomplete (needs BINARY, EOR and TERMINAL-TYPE)",
                   label_, what);
        return false;
    }
    if (!s->sendFramed(record)) {
        recordsDropped_++;
        return false;
    }
    recordsSent_++;
    bytesSent_ += payloadBytes;
    trace_->ws("{}: record out {}", label_, what);
    return true;
}

std::shared_ptr<TerminalSession> StationBackend::releaseSession()
{
    std::shared_ptr<TerminalSession> s;
    {
        std::lock_guard<std::mutex> lock(sessionGate_);
        s = session_;
        session_.reset();
    }
    if (s == nullptr) return nullptr;
    if (!s->connected()) {
        s->dispose();
        return nullptr;
    }
    // The connection outlives this backend's ownership, and may outlive the
    // backend: whoever adopts it next installs its own handlers.
    s->setClosed(nullptr);
    s->retarget(nullptr, nullptr, nullptr, std::string());
    trace_->ws("{}: session released to {}", label_, s->keeper());
    return s;
}

void StationBackend::detach()
{
    std::shared_ptr<TerminalSession> s;
    {
        std::lock_guard<std::mutex> lock(sessionGate_);
        s = session_;
        session_.reset();
    }
    if (s == nullptr) return;
    s->dispose();
    trace_->ws("{}: session detached", label_);
}

void StationBackend::dispose()
{
    stopping_ = true;
    detach();
    stopListener();
}

// ---- WorkstationBackend -------------------------------------------------------------

namespace {

// The read command (ESC 42 Read Input Fields, ESC 52 Read MDT Fields, ESC 62
// Read MDT Alternate, ESC F3 Write Structured Field) a Put/Get stream ends
// with, or empty.  A 5250 client transmits fields only while a read command
// is outstanding, so a client that attaches mid-read needs it repeated.
std::vector<uint8_t> trailingReadCommand(const uint8_t* data, int offset, int length)
{
    for (int i = offset + length - 4; i >= offset; i--) {
        if (data[i] != 0x04) continue;
        const uint8_t cmd = data[i + 1];
        if (cmd == 0x42 || cmd == 0x52 || cmd == 0x62)
            return std::vector<uint8_t>(data + i, data + i + 4);
        if (cmd == 0xF3) return std::vector<uint8_t>(data + i, data + offset + length);
    }
    return {};
}

}  // namespace

WorkstationBackend::~WorkstationBackend()
{
    // Close the session and wait for its reader before the queues and the
    // console it delivers into go away.
    auto s = session();
    dispose();
    if (s != nullptr) s->waitForReader();
}

void WorkstationBackend::onSessionGone(const std::shared_ptr<TerminalSession>& session)
{
    // A mirror client leaving the intrinsic console does not power the
    // console off: the console is present from power-on and the IPL cannot
    // complete without it.  Nothing the guest waits on depends on the
    // mirror for long: a Save Screen that asked it is answered now.
    if (isConsoleAttachment()) {
        {
            std::lock_guard<std::mutex> lock(gate_);
            saveDeadline_ = {};
        }
        signalMachine();
        return;
    }
    StationBackend::onSessionGone(session);
}

void WorkstationBackend::clearForPowerOff()
{
    const bool cycled = powerCycle_.exchange(false);
    {
        std::lock_guard<std::mutex> lock(gate_);
        inbound_.clear();
        saveResponses_.clear();
        clientInput_.clear();
        savedTyped_.clear();
        saveWaits_ = false;
        readScreensOutstanding_ = 0;
        readScreenResponses_.clear();
        unsolicitedRequest_ = WorkstationRecordFlags::None;
        headStatusTaken_ = false;
        inputEnabled_ = false;
        if (cycled) staleScreen_ = cycledScreen_ = true;
    }
    if (!cycled) return;
    // A client that hung up meanwhile is off; its successor raised its own
    // present edge.
    auto s = session();
    if (s == nullptr || !s->connected() || !s->ready()) return;
    const uint8_t clear[] = {0x04, 0x40};
    s->send(WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, clear, 0, 2);
    trace_->ws("{}: display powered on again", label());
    raiseAttention();
}

bool WorkstationBackend::powerCycle()
{
    if (isConsoleAttachment() || !StationBackend::attached() || !StationBackend::ready()) return false;
    trace_->ws("{}: display power cycled", label());
    powerCycle_ = true;
    latchPowerOff();
    return true;
}

bool WorkstationBackend::repaintConsole()
{
    if (!isConsoleAttachment()) return false;
    std::lock_guard<std::mutex> lock(consoleGate_);
    auto s = session();
    if (s == nullptr || !s->connected() || !s->ready()) return false;
    presentConsoleLocked(*s, "the client again");
    return true;
}

void WorkstationBackend::endSession(const std::string& why)
{
    // What a display does when the system it was talking to goes away: the
    // screen is cleared and the keyboard stays locked (Clear Unit sets the
    // X SYSTEM inhibit) until a new session writes to it.  Anything already
    // typed on the old screen is discarded, and so is anything typed before
    // the next session paints, because it answers a panel that no longer
    // exists.
    {
        std::lock_guard<std::mutex> lock(gate_);
        inbound_.clear();
        unsolicitedRequest_ = WorkstationRecordFlags::None;
        headStatusTaken_ = false;
        staleScreen_ = true;
    }
    inputEnabled_ = false;
    const uint8_t clear[] = {0x04, 0x40};
    if (isConsoleAttachment()) {
        std::lock_guard<std::mutex> lock(consoleGate_);
        lastReadCommand_.clear();
        const bool log = console_->writeLog();
        console_->setWriteLog(false);
        console_->apply(clear, 0, 2);
        console_->setWriteLog(log);
        auto s = session();
        if (s != nullptr && s->connected() && s->ready())
            s->send(WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, clear, 0, 2);
    } else {
        auto s = session();
        if (s != nullptr && s->connected() && s->ready())
            s->send(WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, clear, 0, 2);
    }
    trace_->ws("{}: session ended ({}) - display cleared, keyboard locked, stale input discarded", label(), why);
}

bool WorkstationBackend::presentHostNotice(const std::vector<std::string>& lines)
{
    if (isConsoleAttachment()) return false;
    auto s = session();
    if (s == nullptr || !s->connected() || !s->ready()) return false;
    // Clear Unit, then Write To Display with CC1/CC2 zero: the keyboard
    // stays locked because there is no panel to answer.
    std::vector<uint8_t> stream = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    int row = 2;
    for (const std::string& line : lines) {
        if (row > 24) break;
        std::string text = line.size() > 78 ? line.substr(0, 78) : line;
        if (!text.empty()) {
            stream.insert(stream.end(), {0x11, static_cast<uint8_t>(row), 0x02});
            std::vector<uint8_t> e = storage::Ebcdic::fromAscii(text);
            stream.insert(stream.end(), e.begin(), e.end());
        }
        row++;
    }
    if (!send(WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, stream.data(), 0,
              static_cast<int>(stream.size())))
        return false;
    // send() took this for guest output; it is not, so whatever the client
    // types on it answers no panel.
    {
        std::lock_guard<std::mutex> lock(gate_);
        staleScreen_ = true;
    }
    trace_->ws("{}: host notice sent to the client ({} lines)", label(), lines.size());
    return true;
}

// The console's screen image, plus the operator error line as a Write Error
// Code when one is showing: the error overlay is terminal state, not screen
// content, so it follows the image as its own command.
std::vector<uint8_t> WorkstationBackend::consoleImageLocked(bool keyboardUnlocked) const
{
    takeClientInputLocked();
    std::vector<uint8_t> image = console_->screenImage(keyboardUnlocked);
    const std::vector<uint8_t> error = console_->captureState().operatorError;
    if (!error.empty()) {
        image.push_back(0x04);
        image.push_back(0x21);
        image.insert(image.end(), error.begin(), error.end());
    }
    return image;
}

void WorkstationBackend::takeClientInputLocked() const
{
    std::deque<std::vector<uint8_t>> input;
    {
        std::lock_guard<std::mutex> lock(gate_);
        input.swap(clientInput_);
    }
    for (const std::vector<uint8_t>& record : input) {
        console_->takeTextInput(record);
        clientRow_ = record[0];
        clientCol_ = record[1];
    }
}

void WorkstationBackend::sessionAdopted()
{
    // The console was already present before the client arrived.  A second
    // present edge here is not a physical event and can reorder SSP IPL
    // processing.
    if (!isConsoleAttachment()) StationBackend::sessionAdopted();
}

bool WorkstationBackend::adoptSession(std::shared_ptr<TerminalSession> session)
{
    if (!isConsoleAttachment()) return StationBackend::adoptSession(session);

    // The selector panel replaced the client's display.  One image of the
    // console as it stands now repaints it, unlocked only when the guest
    // has a read outstanding, followed by that read command so the client
    // knows how to answer.  The session is installed and the image written
    // under the lock the guest's own console output takes, so no live
    // record can reach the client before the image or be missing from it.
    std::lock_guard<std::mutex> lock(consoleGate_);
    if (!StationBackend::adoptSession(session)) return false;
    {
        std::lock_guard<std::mutex> gate(gate_);
        asked_ = 0;
        clientAsked_ = clientAnswers_ = false;
        clientCells_.clear();
        clientNow_.clear();
    }
    console_->setWriteLog(false);
    presentConsoleLocked(*session, "the attaching client");
    return true;
}

void WorkstationBackend::presentConsoleLocked(TerminalSession& session, const char* why)
{
    const bool reading = inputEnabled_;
    std::vector<uint8_t> image = consoleImageLocked(reading);
    if (reading) image.insert(image.end(), lastReadCommand_.begin(), lastReadCommand_.end());
    const WorkstationOpcode opcode = reading ? WorkstationOpcode::PutGet : WorkstationOpcode::OutputOnly;
    session.send(opcode, WorkstationRecordFlags::None, image.data(), 0, static_cast<int>(image.size()));
    consoleImages_++;
    trace_->ws("{}: console image sent to {} ({} bytes, keyboard {})", label(), why, image.size(),
               reading ? "unlocked" : "locked");
    // The indicator is not in the image.  The A/36 host re-applies it to a
    // display it creates for a station whose active-station +0x330 is set
    // (in the work-station I/O action).
    if (messageWaiting_) {
        session.send(WorkstationOpcode::TurnOnMessageLight, WorkstationRecordFlags::None, nullptr, 0, 0);
        trace_->ws("{}: message-waiting indicator re-sent to {}", label(), why);
    }
}

WorkstationBackend::ConsoleCheckpoint WorkstationBackend::captureConsoleCheckpoint() const
{
    ConsoleCheckpoint state;
    if (!isConsoleAttachment()) return state;
    std::lock_guard<std::mutex> lock(consoleGate_);
    takeClientInputLocked();
    state.display = console_->captureState();
    state.readCommand = lastReadCommand_;
    return state;
}

void WorkstationBackend::restoreConsoleCheckpoint(const ConsoleCheckpoint& state)
{
    if (!isConsoleAttachment()) return;
    std::lock_guard<std::mutex> lock(consoleGate_);
    console_->restoreState(state.display);
    lastReadCommand_ = state.readCommand;
    {
        // The restored screen is current: what a client types on it from
        // now on answers it.
        std::lock_guard<std::mutex> gate(gate_);
        staleScreen_ = false;
        clientInput_.clear();
    }
    auto s = session();
    if (s != nullptr && s->connected() && s->ready()) presentConsoleLocked(*s, "the client after a checkpoint restore");
}

std::shared_ptr<TerminalSession> WorkstationBackend::releaseSession()
{
    std::shared_ptr<TerminalSession> session = StationBackend::releaseSession();
    if (isConsoleAttachment()) console_->setWriteLog(true);
    return session;
}

int WorkstationBackend::pendingInput() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return static_cast<int>(inbound_.size());
}

bool WorkstationBackend::unsolicitedRequestPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return unsolicitedRequest_ != WorkstationRecordFlags::None;
}

int WorkstationBackend::pendingSaveScreens() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return static_cast<int>(saveResponses_.size()) + (saveDueLocked() ? 1 : 0);
}

int WorkstationBackend::pendingReadScreens() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return static_cast<int>(readScreenResponses_.size());
}

std::vector<WorkstationBackend::DiagnosticRecord> WorkstationBackend::captureDiagnosticHistory() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return std::vector<DiagnosticRecord>(history_.begin(), history_.end());
}

void WorkstationBackend::appendDiagnosticLocked(const char* direction, const char* disposition, WorkstationOpcode opcode,
                                                WorkstationRecordFlags flags, const uint8_t* data, int offset, int length)
{
    while (static_cast<int>(history_.size()) >= kDiagnosticHistoryLimit) history_.pop_front();
    DiagnosticRecord r;
    r.sequence = ++historySequence_;
    r.direction = direction;
    r.disposition = disposition;
    r.opcode = opcode;
    r.flags = flags;
    if (length > 0) r.data.assign(data + offset, data + offset + length);
    history_.push_back(std::move(r));
}

WorkstationBackend::DiagnosticQueues WorkstationBackend::captureDiagnosticQueues() const
{
    std::lock_guard<std::mutex> lock(gate_);
    DiagnosticQueues q;
    q.input.assign(inbound_.begin(), inbound_.end());
    q.saveScreen.assign(saveResponses_.begin(), saveResponses_.end());
    q.headStatusTaken = headStatusTaken_;
    return q;
}

void WorkstationBackend::resetForMachine()
{
    // These queues complete operations issued by one guest-machine
    // lifetime.  The TCP session survives reset, but stale input and
    // Save-Screen completions must not cross into the replacement.
    {
        std::lock_guard<std::mutex> lock(gate_);
        inbound_.clear();
        saveResponses_.clear();
        clientInput_.clear();
        savedTyped_.clear();
        saveWaits_ = false;
        readScreensOutstanding_ = 0;
        readScreenResponses_.clear();
        unsolicitedRequest_ = WorkstationRecordFlags::None;
        history_.clear();
        historySequence_ = 0;
        headStatusTaken_ = false;
        inputEnabled_ = false;
        // Whatever the client still shows belongs to the previous machine.
        staleScreen_ = true;
        cycledScreen_ = false;
    }
    // A power cycle the previous machine never got to is over with it.
    if (powerCycle_.exchange(false)) takePowerOffPending();
    // The indicator belonged to the previous machine's active station.
    if (messageWaiting_) setMessageWaiting(false);
    {
        std::lock_guard<std::mutex> lock(consoleGate_);
        lastReadCommand_.clear();
    }
    // The built-in 0.0 console is an always-present controller device, not a
    // newly attached TN5250 session.  Its native configure path already
    // supplies the power-on response, so fabricating a second attention here
    // would reorder SSP IPL.
    if (isConsoleAttachment()) resetAttention(false);
    else StationBackend::resetForMachine();
}

const char* WorkstationBackend::classificationName(InboundClass c)
{
    switch (c) {
        case InboundClass::Input: return "input";
        case InboundClass::Control: return "control";
        case InboundClass::SaveResponse: return "save-response";
        case InboundClass::ReadScreenResponse: return "read-screen-response";
        case InboundClass::TypedScreen: return "typed-screen";
        case InboundClass::Immediate: return "immediate";
        case InboundClass::NegativeResponse: return "negative-response";
        case InboundClass::TestRequest: return "test-request";
        case InboundClass::HelpInError: return "help-in-error";
        case InboundClass::Acknowledgement: return "acknowledgement";
        case InboundClass::Ignored: return "ignored";
    }
    return "ignored";
}

// What one inbound record is, from its RFC 1205 opcode and flags, BEFORE it
// may go near the one-slot input park.  The order matters:
//   ERR   (flags 0x80) a negative response to the last output: four bytes
//         of sense data, never keyboard input, whatever the opcode.
//   ATN, SRQ          the Attn and System Request keys, out-of-band.
//   TRQ   (flags 0x02) the Test Request key.  A local controller handles it
//         itself and sends the system nothing (5494 Functions Reference
//         SC30-3533, 16.2.4.2: "does not send information or AID codes to
//         the AS/400 system"); SSP has no handler for it, so it is traced
//         and goes no further.
//   HLP   (flags 0x01) the Help key pressed in an operator-error state,
//         carrying the two-byte error code (lib5250 session.c).  It answers
//         an error this host never asked a help panel for; traced only.
//   opcode 04         a Save Screen response.
//   Put/Get or No-op with at least cursor(2)+AID(1): keyboard input.  Real
//         clients send ordinary AIDs as Put/Get and Print/Record Backspace
//         as No-op (lib5250 session.c), as does the monitor's `send <station> input`.
//   header-only Cancel Invite / No-op: acknowledgements, dropped.
WorkstationBackend::InboundClass WorkstationBackend::classify(const WorkstationRecord& r)
{
    if (hasFlag(r.flags, WorkstationRecordFlags::DataStreamOutputError)) return InboundClass::NegativeResponse;
    if (hasFlag(r.flags, WorkstationRecordFlags::Attention) || hasFlag(r.flags, WorkstationRecordFlags::SystemRequest))
        return InboundClass::Control;
    if (hasFlag(r.flags, WorkstationRecordFlags::TestRequest)) return InboundClass::TestRequest;
    if (hasFlag(r.flags, WorkstationRecordFlags::HelpInErrorState)) return InboundClass::HelpInError;
    if (r.opcode == WorkstationOpcode::SaveScreen) return InboundClass::SaveResponse;
    if ((r.opcode == WorkstationOpcode::PutGet || r.opcode == WorkstationOpcode::NoOperation) && r.data.size() >= 3)
        return InboundClass::Input;
    if (r.data.empty() && (r.opcode == WorkstationOpcode::CancelInvite || r.opcode == WorkstationOpcode::NoOperation))
        return InboundClass::Acknowledgement;
    return InboundClass::Ignored;
}

void WorkstationBackend::enqueue(const WorkstationRecord& r, bool fromClient)
{
    InboundClass kind = classify(r);
    const int size = static_cast<int>(r.data.size());
    bool overran = false;
    bool queued = false;
    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(gate_);
        // An outstanding Read Screen claims the next data-bearing No-op (or
        // opcode 08) record without flags: that is how lib5250 answers ESC 62,
        // and the keyboard is locked while the host reads the screen, so no
        // keystroke can arrive in between.
        if (readScreensOutstanding_ > 0 && r.flags == WorkstationRecordFlags::None && !r.data.empty() &&
            (r.opcode == WorkstationOpcode::NoOperation || r.opcode == WorkstationOpcode::ReadScreen))
            kind = InboundClass::ReadScreenResponse;
        // By its size, too: this read can be outstanding when a key comes.
        if (fromClient && asked_ > 0 && r.flags == WorkstationRecordFlags::None &&
            (r.opcode == WorkstationOpcode::ReadScreen ||
             (r.opcode == WorkstationOpcode::NoOperation && (size == 24 * 80 || size == 27 * 132))))
            kind = InboundClass::TypedScreen;
        // No key: the answer to a Read Immediate.
        if (askedNow_ && kind == InboundClass::Input && r.data[2] == 0)
            kind = InboundClass::Immediate;
        recordsReceived_++;
        bytesReceived_ += static_cast<long long>(r.data.size());
        // A client still showing the previous session's screen answers a
        // panel that no longer exists.  Monitor injection is not typed on
        // any screen and is exempt.
        stale = fromClient && staleScreen_ && (kind == InboundClass::Input || kind == InboundClass::Control);
        if (stale) {
            appendDiagnosticLocked("in", "discarded-stale", r.opcode, r.flags, r.data.data(), 0, size);
        } else if (kind == InboundClass::Control) {
            const uint8_t attentionKeys =
                flagsByte(WorkstationRecordFlags::Attention | WorkstationRecordFlags::SystemRequest);
            overran = unsolicitedRequest_ != WorkstationRecordFlags::None;
            unsolicitedRequest_ = static_cast<WorkstationRecordFlags>(flagsByte(r.flags) & attentionKeys);
            appendDiagnosticLocked("in", "accepted-control", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else if (kind == InboundClass::Input) {
            // The park slot: last writer wins, but only among input records.
            while (static_cast<int>(inbound_.size()) >= kInboundLimit) {
                inbound_.pop_front();
                headStatusTaken_ = false;
                recordsDropped_++;
                overran = true;
            }
            inbound_.push_back(r);
            answered_ = true;
            if (fromClient && isConsoleAttachment()) clientInput_.push_back(r.data);
            appendDiagnosticLocked("in", "accepted", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else if (kind == InboundClass::Immediate) {
            askedNow_ = false;
            clientNow_ = r.data;
            appendDiagnosticLocked("in", "accepted-immediate", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else if (kind == InboundClass::TypedScreen) {
            asked_--;
            clientAnswers_ = clientAnswers_ || size == 24 * 80 || size == 27 * 132;
            if (saveWaits_ && asked_ == 0) {
                if (size == 24 * 80) clientCells_ = r.data;
                else saveDeadline_ = {};
            }
            appendDiagnosticLocked("in", "accepted-typed-screen", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else if (kind == InboundClass::ReadScreenResponse) {
            readScreensOutstanding_--;
            readScreenResponses_.push_back(r.data);
            appendDiagnosticLocked("in", "accepted-read-screen", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else if (kind == InboundClass::SaveResponse && !isConsoleAttachment() && !cycledScreen_) {
            while (static_cast<int>(saveResponses_.size()) >= kSaveResponseLimit) {
                saveResponses_.pop_front();
                recordsDropped_++;
                overran = true;
            }
            saveResponses_.push_back(r);
            appendDiagnosticLocked("in", "accepted", r.opcode, r.flags, r.data.data(), 0, size);
            queued = true;
        } else {
            appendDiagnosticLocked("in", classificationName(kind), r.opcode, r.flags, r.data.data(), 0, size);
        }
    }
    trace_->ws("{}: record in  {}", label(), r.toString());
    if (stale) {
        trace_->ws("{}: {} discarded; session ended",
                   label(), r.toString());
        return;
    }
    switch (kind) {
        case InboundClass::NegativeResponse: {
            // RFC 1205 section 3 / 5250 negative response: four bytes of
            // sense, class/type/code.  The output it rejects is already
            // gone; the record is evidence, not input.
            const std::string sense = size >= 4 ? hexDash(r.data.data(), 4) : hexDash(r.data.data(), size);
            trace_->ws("{}: client negative response to the last output, sense {}", label(),
                       sense.empty() ? std::string("(none)") : sense);
            return;
        }
        case InboundClass::TestRequest:
            trace_->ws("{}: Test Request key handled at the display", label());
            return;
        case InboundClass::HelpInError:
            trace_->ws("{}: Help pressed in an operator-error state (error code {}); not queued", label(),
                       size > 0 ? hexDash(r.data.data(), std::min(size, 2)) : std::string("(none)"));
            return;
        case InboundClass::Acknowledgement:
            trace_->ws("{}: {} acknowledgement dropped", label(), opcodeName(r.opcode));
            return;
        case InboundClass::Ignored:
            trace_->ws("{}: {} is not input, a control or a Save Screen response - dropped", label(), r.toString());
            return;
        case InboundClass::SaveResponse:
            if (!queued) {
                trace_->ws("{}: unsolicited Save Screen response dropped",
                           label());
                return;
            }
            break;
        default:
            break;
    }
    if (overran && kind == InboundClass::Control)
        trace_->ws("{}: unsolicited control slot overwritten by newer {}", label(), flagsName(r.flags));
    else if (overran && kind == InboundClass::Input)
        trace_->ws("{}: park slot overwritten by a newer response",
                   label());
    // Publish the queued record/control before raising its latch.  The guest
    // thread may poll immediately at a preemption point; exposing the latch
    // first lets it observe and discard an attention whose control is not yet
    // visible.  Save-Screen responses do not raise input attention but still
    // wake their pending native operation.
    if (kind == InboundClass::SaveResponse || kind == InboundClass::ReadScreenResponse ||
        kind == InboundClass::TypedScreen || kind == InboundClass::Immediate)
        signalMachine();
    else
        raiseAttention();
    if (fromClient && kind == InboundClass::Input && isConsoleAttachment()) askClient();
}

bool WorkstationBackend::tryTakeUnsolicitedRequest(WorkstationRecordFlags& flags)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (unsolicitedRequest_ == WorkstationRecordFlags::None) {
        flags = WorkstationRecordFlags::None;
        return false;
    }
    flags = unsolicitedRequest_;
    unsolicitedRequest_ = WorkstationRecordFlags::None;
    return true;
}

bool WorkstationBackend::setInputEnabled(bool enabled)
{
    inputEnabled_ = enabled;
    return send(enabled ? WorkstationOpcode::Invite : WorkstationOpcode::CancelInvite, WorkstationRecordFlags::None, nullptr,
                0, 0);
}

bool WorkstationBackend::injectConsoleInput(uint8_t aid)
{
    if (!isConsoleAttachment()) return false;
    std::vector<uint8_t> body = console_->buildInput(aid);
    enqueue(WorkstationRecord(WorkstationOpcode::PutGet, WorkstationRecordFlags::None, std::move(body)), false);
    console_->clearPending();
    return true;
}

bool WorkstationBackend::injectConsoleControl(WorkstationRecordFlags key)
{
    if (!isConsoleAttachment()) return false;
    if (key != WorkstationRecordFlags::Attention && key != WorkstationRecordFlags::SystemRequest) return false;
    enqueue(WorkstationRecord(WorkstationOpcode::NoOperation, key, {}), false);
    return true;
}

bool WorkstationBackend::setMessageWaiting(bool on)
{
    messageWaiting_ = on;
    const WorkstationOpcode opcode = on ? WorkstationOpcode::TurnOnMessageLight : WorkstationOpcode::TurnOffMessageLight;
    if (!isConsoleAttachment()) return send(opcode, WorkstationRecordFlags::None, nullptr, 0, 0);

    // The console is the display: the indicator is terminal state on the
    // operator interface, and a mirror client is told as well.  Neither the
    // screen nor the keyboard changes.
    std::lock_guard<std::mutex> consoleLock(consoleGate_);
    console_->setMessageWaiting(on);
    auto s = session();
    const bool mirrored = s != nullptr && s->connected() && s->ready() &&
                          s->send(opcode, WorkstationRecordFlags::None, nullptr, 0, 0);
    recordsSent_++;
    {
        std::lock_guard<std::mutex> lock(gate_);
        appendDiagnosticLocked("out", mirrored ? "console+sent" : "console", opcode, WorkstationRecordFlags::None, nullptr,
                               0, 0);
    }
    trace_->ws("{}: console record out {} - message-waiting indicator {}", label(), opcodeName(opcode),
               on ? "on" : "off");
    return true;
}

bool WorkstationBackend::sendDataStream(const uint8_t* data, int offset, int length)
{
    return send(inputEnabled_ ? WorkstationOpcode::PutGet : WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, data,
                offset, length);
}

bool WorkstationBackend::sendPut(const uint8_t* data, int offset, int length, bool withInvite)
{
    inputEnabled_ = withInvite;
    return send(withInvite ? WorkstationOpcode::PutGet : WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, data,
                offset, length);
}

bool WorkstationBackend::sendSaveScreen()
{
    const uint8_t request[] = {0x04, 0x02};
    if (!isConsoleAttachment()) return send(WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None, request, 0, 2);

    // The console is the display, so the console answers: a terminal's Save
    // Screen response is ESC 12 (Restore Screen) followed by a stream that
    // repaints what it shows (lib5250 wtd.c), and the console decoder holds
    // that state but for what is typed and not sent.  An answer of the
    // terminal's own could not be put on another one, nor on the screen of a
    // restored checkpoint, so it is asked for the characters, the cursor and
    // a text screen's changed lines.
    send(WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None, request, 0, 2);
    bool answered = true;
    {
        std::lock_guard<std::mutex> lock(consoleGate_);
        const auto s = session();
        const bool here = s != nullptr && s->answersInSend();
        bool ask = s != nullptr && s->connected() && s->ready() && !console_->wideScreen();
        {
            std::lock_guard<std::mutex> gate(gate_);
            saveWaits_ = true;
            clientCells_.clear();
            clientNow_.clear();
            // An answer still to come would be taken for this one's.
            ask = ask && !staleScreen_ && asked_ == 0 && (here || (clientAsked_ && clientAnswers_));
            saveDeadline_ = std::chrono::steady_clock::now() + (ask && !here ? kSaveWait : std::chrono::milliseconds(0));
        }
        // Not of a TN5250 client: lib5250 locks its keyboard with the answer.
        if (ask && here) {
            const uint8_t immediate[] = {0x04, 0x72};
            const auto asking = [&](bool on) {
                std::lock_guard<std::mutex> gate(gate_);
                askedNow_ = on;
            };
            asking(true);
            (void)s->send(WorkstationOpcode::ReadImmediate, WorkstationRecordFlags::None, immediate, 0, 2);
            asking(false);
        }
        ask = ask && !console_->textMode() && askForScreen(*s);
        if (ask && !here) {
            answered = false;
        } else {
            finishSaveLocked();
            std::lock_guard<std::mutex> gate(gate_);
            if (here) asked_ = 0;
        }
    }
    if (answered) signalMachine();
    return true;
}

void WorkstationBackend::TypedScreen::into(ConsoleDisplay& display) const
{
    if (!now.empty()) display.takeTextInput(now);
    if (!cells.empty()) display.takeTyped(cells, row > 0 ? row : display.cursorRow(), col > 0 ? col : display.cursorCol());
}

bool WorkstationBackend::askForScreen(TerminalSession& session)
{
    const uint8_t request[] = {0x04, 0x62};
    {
        // Before the send: the answer can be there first.
        std::lock_guard<std::mutex> lock(gate_);
        asked_++;
        appendDiagnosticLocked("out", "console-client", WorkstationOpcode::ReadScreen, WorkstationRecordFlags::None,
                               request, 0, 2);
    }
    if (session.send(WorkstationOpcode::ReadScreen, WorkstationRecordFlags::None, request, 0, 2)) return true;
    std::lock_guard<std::mutex> lock(gate_);
    asked_--;
    return false;
}

// The first key locked its keyboard, so nothing typed can cross the answer.
void WorkstationBackend::askClient()
{
    // Called for a record of the client's: a send to a terminal in this program
    // takes its locks in the other order.
    const auto s = session();
    if (s == nullptr || s->local() || !s->ready()) return;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (clientAsked_) return;
        clientAsked_ = true;
    }
    (void)askForScreen(*s);
}

bool WorkstationBackend::saveDueLocked() const
{
    return saveWaits_ && (!clientCells_.empty() || std::chrono::steady_clock::now() >= saveDeadline_);
}

int WorkstationBackend::millisecondsUntilSaveAnswer() const
{
    std::lock_guard<std::mutex> lock(gate_);
    if (!saveWaits_) return -1;
    if (saveDueLocked()) return 0;
    return static_cast<int>(
        std::chrono::ceil<std::chrono::milliseconds>(saveDeadline_ - std::chrono::steady_clock::now()).count());
}

void WorkstationBackend::finishSaveLocked()
{
    TypedScreen typed;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!saveWaits_) return;
        saveWaits_ = false;
        typed.cells.swap(clientCells_);
        typed.now.swap(clientNow_);
    }
    takeClientInputLocked();
    typed.row = clientRow_;
    typed.col = clientCol_;
    if (!typed.now.empty()) {
        typed.row = typed.now[0];
        typed.col = typed.now[1];
    }
    const bool asked = !typed.cells.empty() || !typed.now.empty();
    typed.into(*console_);
    std::vector<uint8_t> body = {0x04, 0x12};
    const std::vector<uint8_t> image = consoleImageLocked(false);
    body.insert(body.end(), image.begin(), image.end());
    {
        std::lock_guard<std::mutex> lock(gate_);
        while (static_cast<int>(saveResponses_.size()) >= kSaveResponseLimit) {
            saveResponses_.pop_front();
            if (!savedTyped_.empty()) savedTyped_.pop_front();
            recordsDropped_++;
        }
        appendDiagnosticLocked("in", "console-save-image", WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None,
                               body.data(), 0, static_cast<int>(body.size()));
        saveResponses_.push_back(WorkstationRecord(WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None, body));
        savedTyped_.push_back(std::move(typed));
    }
    trace_->ws("{}: console Save Screen answered from the console display ({} bytes{})", label(), body.size(),
               asked ? ", with the terminal's characters" : "");
}

bool WorkstationBackend::sendReadScreen()
{
    const uint8_t request[] = {0x04, 0x62};
    if (isConsoleAttachment()) {
        // The console is the display: its regen buffer is the decoder's own,
        // one byte per position, attribute bytes where fields start, nulls
        // where nothing was written - what a terminal returns for ESC 62.
        std::vector<uint8_t> image;
        {
            std::lock_guard<std::mutex> lock(consoleGate_);
            takeClientInputLocked();
            image = console_->copyScreenBytes();
        }
        {
            std::lock_guard<std::mutex> lock(gate_);
            appendDiagnosticLocked("out", "console", WorkstationOpcode::ReadScreen, WorkstationRecordFlags::None, request,
                                   0, 2);
            appendDiagnosticLocked("in", "console-read-screen", WorkstationOpcode::NoOperation,
                                   WorkstationRecordFlags::None, image.data(), 0, static_cast<int>(image.size()));
            readScreenResponses_.push_back(std::move(image));
        }
        trace_->ws("{}: console Read Screen answered from the console display", label());
        signalMachine();
        return true;
    }
    {
        // Counted before the send: a fast client can answer before send()
        // returns.
        std::lock_guard<std::mutex> lock(gate_);
        readScreensOutstanding_++;
    }
    if (send(WorkstationOpcode::ReadScreen, WorkstationRecordFlags::None, request, 0, 2)) return true;
    std::lock_guard<std::mutex> lock(gate_);
    readScreensOutstanding_--;
    return false;
}

bool WorkstationBackend::sendRestoreScreen(const uint8_t* data, int offset, int length)
{
    return send(WorkstationOpcode::RestoreScreen, WorkstationRecordFlags::None, data, offset, length);
}

bool WorkstationBackend::sendSavedReadMode(uint8_t mode)
{
    std::vector<uint8_t> suffix;
    if (mode == 1)
        suffix = {0x04, 0x42, 0x00, 0x00};
    else if (mode == 0x20)
        suffix = {0x04, 0x52, 0x00, 0x00};
    else if (mode == 0x21)
        suffix = {0x04, 0xF3, 0x00, 0x08, 0xD9, 0x32, 0x00, 0x80, 0x00, 0x00};
    else
        return false;
    inputEnabled_ = true;
    return send(WorkstationOpcode::PutGet, WorkstationRecordFlags::None, suffix.data(), 0, static_cast<int>(suffix.size()));
}

bool WorkstationBackend::send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data, int offset,
                              int length)
{
    // The console attachment decodes to the operator interface.  It has no
    // session and never negotiates, so it also never drops for either reason
    // below, which is the point: the console is present from power-on
    // because the IPL cannot complete without it.
    if (isConsoleAttachment()) {
        noteOutput(opcode);
        // Held across decode and mirror so a client attaching on another
        // thread receives either an image that includes this record, or the
        // image and then this record - never a mixture.
        std::lock_guard<std::mutex> consoleLock(consoleGate_);
        // A client that attaches while this read is outstanding needs the
        // read command repeated after the image.
        if (opcode == WorkstationOpcode::PutGet) lastReadCommand_ = trailingReadCommand(data, offset, length);
        auto consoleSession = session();
        bool connected = consoleSession != nullptr && consoleSession->connected();
        // TN5250 and stdio are alternative presentations.  Keep decoding the
        // screen for monitor commands and panic dumps, but do not print every
        // operation twice while the console is on the multiplexer.
        console_->setWriteLog(!connected);
        // The screen saved is the one before this output.
        finishSaveLocked();
        takeClientInputLocked();
        console_->apply(data, offset, length);
        if (length > 0 && opcode != WorkstationOpcode::SaveScreen) clientRow_ = clientCol_ = 0;
        // Save Screen writes nothing and is answered locally
        // (sendSaveScreen); it is never put to the mirror client.
        const bool saveRequest = opcode == WorkstationOpcode::SaveScreen;
        // An Invite without data (a restored read, say) enables input just
        // as a Put/Get does; any other write leaves the keyboard locked.
        if (!saveRequest) inputEnabled_ = opcode == WorkstationOpcode::PutGet || opcode == WorkstationOpcode::Invite;
        bool mirrored = connected && !saveRequest && consoleSession->ready() &&
                        consoleSession->send(opcode, flags, data, offset, length);
        // A 27x132 screen to a client that said it is 24x80 is reported as
        // it is for any other display.
        if (mirrored) noteScreenSize(consoleSession, data, offset, length);
        recordsSent_++;
        bytesSent_ += length;
        {
            std::lock_guard<std::mutex> lock(gate_);
            appendDiagnosticLocked("out", mirrored ? "console+sent" : "console", opcode, flags, data, offset, length);
        }
        trace_->ws("{}: console record out {} flags={} {} bytes", label(), opcodeName(opcode), flagsName(flags), length);
        return true;
    }
    noteOutput(opcode);
    auto s = session();
    if (s == nullptr || !s->connected()) {
        recordsDropped_++;
        {
            std::lock_guard<std::mutex> lock(gate_);
            appendDiagnosticLocked("out", "dropped-no-session", opcode, flags, data, offset, length);
        }
        trace_->ws("{}: {} bytes dropped, no session attached", label(), length);
        return false;
    }
    if (!s->ready()) {
        recordsDropped_++;
        {
            std::lock_guard<std::mutex> lock(gate_);
            appendDiagnosticLocked("out", "dropped-not-ready", opcode, flags, data, offset, length);
        }
        trace_->ws("{}: {} bytes dropped, Telnet negotiation incomplete (needs BINARY, EOR and TERMINAL-TYPE)",
                   label(), length);
        return false;
    }
    if (!s->send(opcode, flags, data, offset, length)) {
        recordsDropped_++;
        std::lock_guard<std::mutex> lock(gate_);
        appendDiagnosticLocked("out", "send-failed", opcode, flags, data, offset, length);
        return false;
    }
    recordsSent_++;
    bytesSent_ += length;
    {
        std::lock_guard<std::mutex> lock(gate_);
        appendDiagnosticLocked("out", "sent", opcode, flags, data, offset, length);
    }
    trace_->ws("{}: record out {} flags={} {} bytes", label(), opcodeName(opcode), flagsName(flags), length);
    if (opcode != WorkstationOpcode::SaveScreen) noteScreenSize(s, data, offset, length);
    return true;
}

// Clear Unit Alternate is a command, so only a reader that takes the stream
// command by command can find it: x'04 20' is also an SBA to row 4 column
// 32, or two characters of a field.
bool WorkstationBackend::requestsWideScreen(const uint8_t* data, int offset, int length)
{
    if (data == nullptr || length < 2) return false;
    ds5250::Tokenizer tokens(data, offset, offset + length);
    ds5250::Token t;
    while (tokens.next(t))
        if (t.kind == ds5250::Kind::Command && t.code == ds5250::kClearUnitAlternate) return true;
    return false;
}

std::string WorkstationBackend::terminalDescription() const
{
    const std::string type = terminalType();
    if (type.empty()) return type;
    return type + " (" + TerminalTypes::describe(TerminalTypes::displayScreen(type)) + ")";
}

void WorkstationBackend::noteScreenSize(const std::shared_ptr<TerminalSession>& session, const uint8_t* data,
                                        int offset, int length)
{
    if (!requestsWideScreen(data, offset, length)) return;
    const std::string type = session->terminalType();
    const DisplayScreen screen = TerminalTypes::displayScreen(type);
    // A 27x132 type can show it.  A type RFC 1205 does not name may be one
    // that can, so only a type known to be 24x80 is a mismatch.
    if (!screen.known() || screen.wide()) {
        trace_->ws("{}: Clear Unit Alternate (27x132) to a {} client", label(), type);
        return;
    }
    wideToNarrow_++;
    trace_->ws("{}: Clear Unit Alternate (27x132) to {}, a {} display", label(), type, TerminalTypes::describe(screen));
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (wideWarned_.lock() == session) return;
        wideWarned_ = session;
    }
    host::print("{}: SSP set 27x132, but {} is a {} display; connect as IBM-3477-FC or use a 24x80 device code\n",
               label(), type, TerminalTypes::describe(screen));
    host::OperatorIo::current().flush();
}

// The guest has written to the display: whatever the client types from now
// on answers a current panel.
void WorkstationBackend::noteOutput(WorkstationOpcode opcode)
{
    if (opcode == WorkstationOpcode::OutputOnly || opcode == WorkstationOpcode::PutGet ||
        opcode == WorkstationOpcode::RestoreScreen || opcode == WorkstationOpcode::Invite) {
        // The guest has written since the last input: what comes next
        // answers this output, not type-ahead (awaitingInput).
        answered_ = false;
        std::lock_guard<std::mutex> lock(gate_);
        staleScreen_ = false;
        cycledScreen_ = false;
    }
}

bool WorkstationBackend::tryTakeInput(std::vector<uint8_t>& stream)
{
    WorkstationRecord r;
    if (!tryReceive(r)) {
        stream.clear();
        return false;
    }
    stream = std::move(r.data);
    return true;
}

// This must be read from the record still on the wire queue, NOT from the
// display's retained input: the event pump delivers the status BEFORE it
// completes the invite, so at status time the retained slot is still empty.
bool WorkstationBackend::pendingInputHasFields() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return !inbound_.empty() && inbound_.front().data.size() > 3;
}

// Raw 5250 response layout is cursor[0..1], AID[2], fields[3..].
bool WorkstationBackend::tryTakeInputStatus(uint16_t& cursor, uint8_t& aid)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (headStatusTaken_ || inbound_.empty() || inbound_.front().data.size() < 3) {
        cursor = 0;
        aid = 0;
        return false;
    }
    const std::vector<uint8_t>& data = inbound_.front().data;
    cursor = static_cast<uint16_t>((data[0] << 8) | data[1]);
    aid = data[2];
    headStatusTaken_ = true;
    return true;
}

bool WorkstationBackend::inputStatusPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return !headStatusTaken_ && !inbound_.empty() && inbound_.front().data.size() >= 3;
}

bool WorkstationBackend::tryReceive(WorkstationRecord& record)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (inbound_.empty()) return false;
    record = std::move(inbound_.front());
    inbound_.pop_front();
    headStatusTaken_ = false;
    return true;
}

bool WorkstationBackend::tryTakeSaveScreen(std::vector<uint8_t>& body, TypedScreen* typed)
{
    bool due;
    {
        std::lock_guard<std::mutex> lock(gate_);
        due = saveDueLocked();
    }
    if (due) {
        std::lock_guard<std::mutex> lock(consoleGate_);
        finishSaveLocked();
    }
    std::lock_guard<std::mutex> lock(gate_);
    if (saveResponses_.empty()) {
        body.clear();
        return false;
    }
    body = std::move(saveResponses_.front().data);
    saveResponses_.pop_front();
    if (!savedTyped_.empty()) {
        if (typed != nullptr) *typed = std::move(savedTyped_.front());
        savedTyped_.pop_front();
    }
    return true;
}

bool WorkstationBackend::tryTakeReadScreen(std::vector<uint8_t>& image)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (readScreenResponses_.empty()) {
        image.clear();
        return false;
    }
    image = std::move(readScreenResponses_.front());
    readScreenResponses_.pop_front();
    return true;
}

void WorkstationBackend::injectInput(const WorkstationRecord& record) { enqueue(record, false); }

// ---- PrinterBackend --------------------------------------------------------------

namespace {

// RFC 2877 section 10, figure 3, "Layout of the printer pass-through
// header".  Bytes 0-1 length including the field, 2-3 the GDS identifier,
// 4-5 the data flow record, 6 the length of the pass-through header
// including itself, 7-8 flags, 9 the printer operation code, 10..LL a
// diagnostic area zero-padded to LL.  "The print data will start in byte
// LL+1."
constexpr int kGdsIdentifier = 0x12A0;                // on every record in both directions
constexpr int kFlowStartUpConfirmation = 0x8000;     // bit 0
constexpr int kFlowDiagnosticIncluded = 0x1000;      // bit 3
constexpr int kFlowPrinterRecord = 0x0100;           // bit 7
constexpr int kFlowServerOriginated = 0x0001;        // bit 15
constexpr uint8_t kFlagLastOfChain = 0x08;
constexpr uint8_t kFlagFirstOfChain = 0x10;

const char* scsFormatControlName(uint8_t operation)
{
    switch (operation) {
        case 0xC1: return "set horizontal format";
        case 0xC2: return "set vertical format";
        case 0xC6: return "set line density";
        case 0xC8: return "set graphic error action";
        case 0xD1: return "set text orientation";
        case 0xD2: return "set presentation format";
        case 0xD4: return "begin underscore";
        case 0xFE: return "load alternate character";
        default: return nullptr;
    }
}

// The SCS (SNA Character String) subset a System/36 printer stream carries,
// rendered onto a column-addressed line buffer the way a line printer puts
// it on paper.  Control codes and their meaning follow IBM's SCS reference
// (GA27-3870, "SNA Character String" chapter, and the 5219/5225 printer
// SCS function descriptions):
//
//   CR   0D  carriage return: print position to column 1, SAME line
//   NL   15  new line: column 1 of the next line
//   LF   25  line feed: next line, column unchanged
//   BS   16  backspace: one column left
//   HT   05  horizontal tab: next tab stop
//   FF   0C  form feed: line 1 of a new page
//   SO/SI 0E/0F  enter/leave double-byte (ideographic) mode
//   34 C0 n  AHPP absolute horizontal print position: column n
//   34 C8 n  RHPP relative horizontal print position: n columns right
//   34 C4 n  AVPP absolute vertical print position: line n; a line above
//            the current one is on the next page, so the page is ejected
//   34 4C n  RVPP relative vertical print position: n lines down
//   2B xx LL ...  format controls (set horizontal/vertical format and the
//            like): they change no print position and never break a line
//
// Text is only "printed" when the paper moves past a line, so a carriage
// return followed by more characters overprints.  The buffer can hold one
// character per column; where an impact printer would strike both, a
// non-blank character replaces a blank, and of two non-blank characters
// the later wins EXCEPT that an underscore never replaces a non-blank
// character: overstriking with underscores is how SCS streams underline,
// and the text is the more useful half of that pair.
//
// Tab stops: this renderer does not track the stream's tab settings; HT
// moves to the next multiple of eight columns, the default stops.
//
// Every other byte below 40 is a control this renderer does not interpret.
// It moves nothing and does not end the line; the console lister names it.
//
// The console lister (diagnostics true) prints only lines with text and
// names each format control as it meets it; the job files (diagnostics
// false) keep every blank line the paper moved past.
// No printer carriage is this wide; a stream that positions past it (RHPP
// repeated, say) must not grow the line buffer without bound.
constexpr int kWidestCarriage = 1024;

std::vector<std::string> renderConsoleBytes(const uint8_t* data, int offset, int length,
                                            PrinterBackend::ScsRenderState& state, bool finishStream,
                                            bool diagnostics = true)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(state.pending.size() + static_cast<std::size_t>(length));
    bytes.insert(bytes.end(), state.pending.begin(), state.pending.end());
    if (length > 0) bytes.insert(bytes.end(), data + offset, data + offset + length);
    state.pending.clear();

    std::vector<std::string> lines;
    auto hasText = [&] {
        for (const std::string& cell : state.cells)
            if (!cell.empty() && cell != " ") return true;
        return false;
    };
    auto lineText = [&] {
        std::string text;
        for (const std::string& cell : state.cells) text += cell.empty() ? std::string(" ") : cell;
        while (!text.empty() && text.back() == ' ') text.pop_back();
        return text;
    };
    // The paper moves up one line: what is in the buffer is printed.
    auto advanceLine = [&] {
        if (!diagnostics || hasText()) lines.push_back(lineText());
        state.cells.clear();
        ++state.line;
    };
    auto newPage = [&] {
        if (hasText()) lines.push_back(lineText());
        state.cells.clear();
        lines.push_back("\f");
        state.line = 1;
        state.column = 0;
    };
    auto print = [&](const std::string& glyph) {
        if (state.column >= kWidestCarriage) return;
        const std::size_t at = static_cast<std::size_t>(state.column);
        if (state.cells.size() <= at) state.cells.resize(at + 1);
        std::string& cell = state.cells[at];
        const bool cellBlank = cell.empty() || cell == " ";
        if (cellBlank || (glyph != " " && glyph != "_")) cell = glyph;
        ++state.column;
    };
    auto diagnostic = [&](const std::string& text) {
        if (diagnostics) lines.push_back(text);
    };
    auto retain = [&](std::size_t at) {
        state.pending.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end());
    };

    for (std::size_t at = 0; at < bytes.size(); ++at) {
        const uint8_t byte = bytes[at];
        switch (byte) {
            case 0x0C: // FF form feed
                newPage();
                break;
            case 0x0D: // CR carriage return: column 1, the paper does not move
                state.column = 0;
                break;
            case 0x15: // NL new line
                advanceLine();
                state.column = 0;
                break;
            case 0x25: // LF line feed: the column is kept
                advanceLine();
                break;
            case 0x16: // BS backspace
                if (state.column > 0) --state.column;
                break;
            case 0x05: // HT horizontal tab, default stops every 8 columns
                state.column = std::min((state.column / 8 + 1) * 8, kWidestCarriage);
                break;
            case 0x0E: // SO: ideographic two-byte characters follow
                state.ideographic = true;
                break;
            case 0x0F: // SI
                state.ideographic = false;
                break;
            case 0x34: { // SCS presentation position: 34 operation value
                if (at + 2 >= bytes.size()) {
                    retain(at);
                    at = bytes.size();
                    break;
                }
                const uint8_t operation = bytes[++at];
                const int argument = bytes[++at];
                switch (operation) {
                    case 0xC0: // AHPP
                        state.column = argument > 0 ? argument - 1 : 0;
                        break;
                    case 0xC8: // RHPP
                        state.column = std::min(state.column + argument, kWidestCarriage);
                        break;
                    case 0xC4: { // AVPP
                        const int target = argument > 0 ? argument : 1;
                        if (target < state.line) {
                            // A line above the current one is reached on the
                            // next form.  AVPP to the current line is no
                            // movement at all.
                            const int column = state.column;
                            newPage();
                            state.column = column;
                        }
                        while (state.line < target) advanceLine();
                        break;
                    }
                    case 0x4C: // RVPP
                        for (int n = 0; n < argument; ++n) advanceLine();
                        break;
                    default:
                        diagnostic(fmt::format("[presentation position {:02X}: {:02X}]", operation, argument));
                        break;
                }
                break;
            }
            case 0x2B: { // SCS format control: operation, length, parameters
                if (at + 2 >= bytes.size()) {
                    retain(at);
                    at = bytes.size();
                    break;
                }
                const uint8_t operation = bytes[at + 1];
                const int fieldLength = bytes[at + 2]; // includes this length byte
                if (fieldLength < 1) {
                    diagnostic(fmt::format("[invalid format control {:02X}]", operation));
                    at += 2;
                    break;
                }
                if (at + 1 + static_cast<std::size_t>(fieldLength) >= bytes.size()) {
                    retain(at);
                    at = bytes.size();
                    break;
                }
                if (diagnostics) {
                    const char* name = scsFormatControlName(operation);
                    std::string rendered = name != nullptr
                        ? fmt::format("[{}", name)
                        : fmt::format("[format control {:02X}", operation);
                    for (std::size_t parameter = at + 3;
                         parameter <= at + 1 + static_cast<std::size_t>(fieldLength); ++parameter)
                        rendered += fmt::format("{}{:02X}", parameter == at + 3 ? ": " : " ", bytes[parameter]);
                    rendered += ']';
                    lines.push_back(rendered);
                }
                at += 1 + static_cast<std::size_t>(fieldLength);
                break;
            }
            case 0xFF: // SVC 26's replacement for an invalid print byte
                print("?");
                break;
            default:
                if (state.ideographic) {
                    // The console has no System/36 ideographic font.  A pair
                    // split across Output Data records remains pending.
                    if (at + 1 >= bytes.size()) {
                        retain(at);
                        at = bytes.size();
                        break;
                    }
                    ++at;
                    print("?");
                } else if (byte < 0x40) {
                    diagnostic(fmt::format("[control {:02X}]", byte));
                } else {
                    print(storage::Ebcdic::toAscii(&byte, 1));
                }
                break;
        }
    }

    if (finishStream) {
        if (!state.pending.empty()) {
            diagnostic(fmt::format("[truncated control {:02X}]", state.pending.front()));
            state.pending.clear();
        }
        if (hasText()) lines.push_back(lineText());
        state.cells.clear();
        state.column = 0;
    }
    return lines;
}

std::string renderTextBytes(const uint8_t* data, int length)
{
    PrinterBackend::ScsRenderState state;
    std::string text;
    for (const std::string& rendered : renderConsoleBytes(data, 0, length, state, true, false)) {
        if (rendered == "\f") text += "\f\n";
        else {
            text += rendered;
            text += '\n';
        }
    }
    return text;
}

}  // namespace

PrinterBackend::~PrinterBackend()
{
    // A destructor cannot throw: a job that cannot be finished is reported,
    // and the session is still closed and its reader joined below.
    try {
        bool published = false;
        if (jobOutput() && !jobBytes_.empty()) finishDirectoryJob(published);
        outputFile_.reset();
    } catch (const std::exception& e) {
        printError("{}: pending print job could not be saved: {}\n", label(), e.what());
    }
    auto s = session();
    dispose();
    if (s != nullptr) s->waitForReader();
}

// Negotiation finished, so the virtual printer power-on sequence owes the
// client its answer (RFC 2877 section 9).
void PrinterBackend::onReady()
{
    const std::shared_ptr<TerminalSession> client = session();
    std::vector<uint8_t> record = startupResponse(kResponseSessionStarted, systemName, objectName);
    if (sendRecord(record, 0, std::string("startup response ") + kResponseSessionStarted)) {
        startupResponsesSent_++;
        recordsSent_--;   // the handshake is not print traffic; do not inflate the count
        std::lock_guard<std::mutex> lock(greetedGate_);
        greeted_ = client;
    }
}

bool PrinterBackend::greeted() const
{
    const std::shared_ptr<TerminalSession> client = session();
    std::lock_guard<std::mutex> lock(greetedGate_);
    return client != nullptr && greeted_.lock() == client;
}

// The record is 73 bytes (0049), which is what the length field in both of
// the RFC's examples says.  The client reads it as o = 6 + record[6] (here
// 11) and then takes four EBCDIC bytes at o + 5, which lands on +16: that is
// why byte +6 is 05 here and 04 on a display record.
std::vector<uint8_t> PrinterBackend::startupResponse(const std::string& code, const std::string& systemName,
                                                     const std::string& objectName)
{
    std::vector<uint8_t> r(73, 0);
    r[0] = 0x00;
    r[1] = 0x49;   // length, including this field
    r[2] = 0x12;
    r[3] = 0xA0;   // GDS LU6.2 header
    // Start-Up confirmation (bit 0) | Diagnostic information included (bit 3).
    int flow = kFlowStartUpConfirmation | kFlowDiagnosticIncluded;
    r[4] = static_cast<uint8_t>(flow >> 8);
    r[5] = static_cast<uint8_t>(flow);
    r[6] = 0x05;   // pass-through header length
    r[7] = 0x60;
    r[8] = 0x06;   // flags, verbatim from figure 1
    r[9] = 0x00;   // printer operation code: none
    r[10] = 0x20;  // verbatim from figure 1
    r[11] = 0xC0;
    r[12] = 0x00;
    r[13] = 0x3D;  // verbatim from figure 1
    r[14] = 0x00;
    r[15] = 0x00;
    putEbcdic(r, 16, code, 4);
    putEbcdic(r, 20, systemName, 8);
    putEbcdic(r, 28, objectName, 10);
    // +38..72 stay zero: "diagnostic information padded with zeros".
    return r;
}

bool PrinterBackend::jobHasOutput() const
{
    if (jobOutput())
        return !renderTextBytes(jobBytes_.data(), static_cast<int>(jobBytes_.size())).empty();
    return streamPrinted_;
}

bool PrinterBackend::sendPrintRecord(const std::vector<uint8_t>& record, int payload, const std::string& what)
{
    if (StationBackend::ready() && !greeted()) {
        recordsDropped_++;
        trace_->ws("{}: {} dropped, the client has no startup response yet", label(), what);
        return false;
    }
    return sendRecord(record, payload, what);
}

bool PrinterBackend::writeOutputFile(const uint8_t* data, std::size_t length)
{
    const bool again = !refusedStream_.empty() && refusedStream_.size() == length &&
                       std::equal(refusedStream_.begin(), refusedStream_.end(), data);
    std::size_t written = again ? refusedWritten_ : 0;
    errno = 0;
    if (outputFile_ == nullptr) {
        outputFile_.reset(std::fopen(outputPath_.c_str(), "ab"));
        if (outputFile_ != nullptr) std::setvbuf(outputFile_.get(), nullptr, _IONBF, 0);
    }
    if (outputFile_ != nullptr) {
        written += std::fwrite(data + written, 1, length - written, outputFile_.get());
        if (written == length) {
            refusedStream_.clear();
            outputFailed_ = false;
            return true;
        }
    }
    const std::string reason = std::generic_category().message(errno);
    // Closed, so the next stream tries the path again.
    outputFile_.reset();
    recordsDropped_++;
    refusedStream_.assign(data, data + length);
    refusedWritten_ = written;
    trace_->ws("{}: write to printer output file {} failed: {}", label(), outputPath_, reason);
    if (!outputFailed_.exchange(true)) host::print("{}: cannot write {}: {}\n", label(), outputPath_, reason);
    return false;
}

bool PrinterBackend::sendDataStream(const uint8_t* data, int offset, int length)
{
    if (!jobOutput() && length > 0 && !streamPrinted_)
        streamPrinted_ = !renderTextBytes(data + offset, length).empty();
    if (output_ == "console") {
        for (const std::string& line : renderConsoleBytes(data, offset, length, console_, false))
            host::print("{}: {}\n", label(), line == "\f" ? "[page break]" : line);
        recordsSent_++;
        bytesSent_ += length;
        return true;
    }
    if (output_ == "file") {
        if (!writeOutputFile(data + offset, static_cast<std::size_t>(length))) return false;
        recordsSent_++;
        bytesSent_ += length;
        return true;
    }
    if (jobOutput()) {
        if (length > 0) {
            jobBytes_.insert(jobBytes_.end(), data + offset, data + offset + length);
            if (output_ == "tray") continueTrayJob(data + offset, static_cast<std::size_t>(length));
        }
        recordsSent_++;
        bytesSent_ += length;
        return true;
    }
    const std::vector<std::vector<uint8_t>> records = printRecords(data, offset, length);
    if (records.size() > 1)
        trace_->ws("{}: {}-byte data stream sent as a chain of {} print records",
                   label(), length, records.size());
    for (const std::vector<uint8_t>& record : records) {
        const int payload = static_cast<int>(record.size()) - kPrintRecordHeaderBytes;
        if (!sendPrintRecord(record, payload, fmt::format("print record, {} bytes of data stream", payload))) return false;
    }
    return true;
}

// One Output Data command is one data stream, so it is normally one record,
// first and last of chain.  The record length is a 16-bit field that counts
// the header, so a stream longer than kMaxPrintDataPerRecord is split, and
// the chain flags say which record begins and which ends it.
std::vector<std::vector<uint8_t>> PrinterBackend::printRecords(const uint8_t* data, int offset, int length)
{
    std::vector<std::vector<uint8_t>> records;
    int done = 0;
    do {
        const int part = std::min(length - done, kMaxPrintDataPerRecord);
        uint8_t flags = 0;
        if (done == 0) flags |= kFlagFirstOfChain;
        if (done + part == length) flags |= kFlagLastOfChain;
        records.push_back(printRecord(data, offset + done, part, flags));
        done += part;
    } while (done < length);
    return records;
}

std::vector<std::string> PrinterBackend::renderConsoleDataStream(const uint8_t* data, int offset, int length)
{
    ScsRenderState state;
    std::vector<std::string> rendered = renderConsoleBytes(data, offset, length, state, true);
    for (std::string& item : rendered)
        if (item == "\f") item = "[page break]";
    return rendered;
}

std::string PrinterBackend::renderTextDataStream(const uint8_t* data, int offset, int length)
{
    return renderTextBytes(data + offset, length);
}

// A job that could not be published must neither vanish nor jam the
// printer: the raw data stream is kept beside the output, named after the
// job number it would have had, and the buffer is emptied so the next job
// is a job of its own.
bool PrinterBackend::preserveFailedJob(const std::string& reason, const std::string& preferredName)
{
    namespace fs = std::filesystem;
    auto firstFree = [](const fs::path& directory, const std::string& stem) {
        for (unsigned int n = 1; n <= 9999; ++n) {
            const fs::path candidate = directory / fmt::format("{}{:04}.failed", stem, n);
            std::error_code error;
            if (!fs::exists(candidate, error) && !error) return candidate;
        }
        return fs::path();
    };
    // Beside the output first, under the number the job would have had;
    // when the directory itself is the problem, beside the directory.
    fs::path directory = fs::path(outputPath_);
    if (!directory.has_filename()) directory = directory.parent_path();
    std::vector<fs::path> candidates;
    if (!preferredName.empty()) candidates.push_back(directory / preferredName);
    candidates.push_back(firstFree(directory, "job-failed-"));
    candidates.push_back(firstFree(directory.parent_path(), directory.filename().string() + ".job-failed-"));

    std::string saved;
    for (const fs::path& candidate : candidates) {
        std::error_code error;
        if (candidate.empty() || fs::exists(candidate, error) || error) continue;
        std::ofstream out(candidate, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(jobBytes_.data()), static_cast<std::streamsize>(jobBytes_.size()));
        out.close();
        if (out) {
            saved = candidate.string();
            break;
        }
        fs::remove(candidate, error);
    }
    if (!saved.empty())
        trace_->ws("{}: printer job failed ({}); its {} raw bytes are saved as {}",
                   label(), reason, jobBytes_.size(), saved);
    else
        trace_->ws("{}: printer job failed ({}); its {} raw bytes could not be saved, the job is lost",
                   label(), reason, jobBytes_.size());
    jobBytes_.clear();
    return !saved.empty();
}

bool PrinterBackend::finishDirectoryJob(bool& published)
{
    published = false;
    if (jobBytes_.empty()) return true;
    const std::string text = renderTextBytes(jobBytes_.data(), static_cast<int>(jobBytes_.size()));
    if (output_ == "tray" && (tray_.open() || !text.empty())) return published = finishTrayJob(text);
    if (text.empty()) {
        trace_->ws("{}: end of job, {} bytes of data stream print nothing; no job file", label(),
                   jobBytes_.size());
        jobBytes_.clear();
        return true;
    }
    namespace fs = std::filesystem;
    std::error_code error;
    fs::create_directories(outputPath_, error);
    if (error) {
        recordsDropped_++;
        preserveFailedJob(fmt::format("cannot create printer output directory {}: {}", outputPath_, error.message()), "");
        return false;
    }

    fs::path finalPath;
    fs::path temporaryPath;
    fs::path reservationPath;
    std::string failedName;
    for (unsigned int sequence = 1; sequence != 0; ++sequence) {
        finalPath = fs::path(outputPath_) /
                    fmt::format("job-{:06}.{}", sequence, output_ == "pdfout" ? "pdf" : "txt");
        temporaryPath = finalPath;
        temporaryPath += ".part";
        reservationPath = finalPath;
        reservationPath += ".lock";
        failedName = fmt::format("job-{:06}.failed", sequence);
        if (fs::exists(finalPath, error) || fs::exists(temporaryPath, error)) {
            if (!error) continue;
        } else if (!error && fs::create_directory(reservationPath, error)) {
            break;
        } else if (!error) {
            continue; // another printer process reserved this number
        }
        if (error) {
            recordsDropped_++;
            preserveFailedJob(fmt::format("cannot inspect printer output directory {}: {}", outputPath_,
                                          error.message()),
                              "");
            return false;
        }
    }
    auto fail = [&](const std::string& reason) {
        recordsDropped_++;
        std::error_code ignored;
        fs::remove(temporaryPath, ignored);
        preserveFailedJob(reason, failedName);
        fs::remove(reservationPath, ignored);
        return false;
    };

    if (output_ == "pdfout") {
        std::string pdfError;
        int truncatedLines = 0;
        if (!writePrinterPdf(temporaryPath.string(), text, paper_, pdfError, truncatedLines))
            return fail(fmt::format("write to printer output file {} failed: {}", temporaryPath.string(), pdfError));
        if (truncatedLines > 0)
            trace_->ws("{}: {} lines of {} are wider than the {}-column form, cut at column {}",
                       label(), truncatedLines, finalPath.string(), kPrinterPdfColumns, kPrinterPdfColumns);
    } else {
        std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        if (!out) return fail(fmt::format("write to printer output file {} failed", temporaryPath.string()));
    }
    fs::rename(temporaryPath, finalPath, error);
    if (error)
        return fail(fmt::format("cannot publish printer output file {}: {}", finalPath.string(), error.message()));
    fs::remove(reservationPath, error);
    if (error)
        trace_->ws("{}: cannot remove completed printer job reservation {}: {}",
                   label(), reservationPath.string(), error.message());
    trace_->ws("{}: completed printer job {}", label(), finalPath.string());
    jobBytes_.clear();
    published = true;
    return true;
}

// Start the tray job with everything the guest has sent for it.
bool PrinterBackend::startTrayJob(std::string& error)
{
    return tray_.begin(outputPath_, stationId, paper_, error) &&
           tray_.append(jobBytes_.data(), jobBytes_.size(), error);
}

// jobBytes_ already has the new data.  A tray that cannot be written is
// tried once more when the job ends, and reported then.
void PrinterBackend::continueTrayJob(const uint8_t* data, std::size_t length)
{
    if (trayFailed_) return;
    std::string error;
    if (tray_.open()) trayFailed_ = !tray_.append(data, length, error);
    else if (jobHasOutput()) trayFailed_ = !startTrayJob(error);
    if (trayFailed_) trace_->ws("{}: {}; the job is written when it ends", label(), error);
}

bool PrinterBackend::finishTrayJob(const std::string& text)
{
    std::string error;
    std::filesystem::path done;
    if (!trayFailed_ && tray_.open() && tray_.finish(text, error)) done = tray_.path();
    bool kept = !done.empty();
    if (!kept) {
        // Write it whole, as a job of its own.
        PrintTrayWriter whole;
        if (whole.begin(outputPath_, stationId, paper_, error) &&
            whole.append(jobBytes_.data(), jobBytes_.size(), error) && whole.finish(text, error)) {
            done = whole.path();
            kept = true;
        } else {
            recordsDropped_++;
            kept = preserveFailedJob(error, "");
        }
        // What is left of an attempt goes only when the job is safe elsewhere.
        for (PrintTrayWriter* attempt : {&tray_, &whole}) {
            if (!attempt->open()) continue;
            attempt->abandon();
            if (kept) attempt->discard();
        }
    }
    if (!done.empty()) trace_->ws("{}: completed printer job {}", label(), done.string());
    trayFailed_ = false;
    jobBytes_.clear();
    return !done.empty();
}

void PrinterBackend::endMachineJob()
{
    if (jobOutput() && !jobBytes_.empty()) endJob();
}

void PrinterBackend::dropJob()
{
    if (tray_.open()) {
        tray_.abandon();
        tray_.discard();
    }
    trayFailed_ = false;
    jobBytes_.clear();
}

bool PrinterBackend::endJob()
{
    if (output_ == "console") {
        for (const std::string& line : renderConsoleBytes(nullptr, 0, 0, console_, true))
            host::print("{}: {}\n", label(), line == "\f" ? "[page break]" : line);
        console_.ideographic = false;
        if (!streamPrinted_) return true;
        streamPrinted_ = false;
        host::print("{}: [end of job]\n", label());
        jobsEnded_++;
        return true;
    }
    if (output_ == "file") {
        outputFile_.reset();
        streamPrinted_ = false;
        jobsEnded_++;
        return true;
    }
    if (jobOutput()) {
        bool published = false;
        if (!finishDirectoryJob(published)) return false;
        if (published) jobsEnded_++;
        return true;
    }
    if (!streamPrinted_) {
        trace_->ws("{}: end of job, nothing printed; no null print record", label());
        return true;
    }
    const uint8_t nul[] = {0x00};
    std::vector<uint8_t> record = printRecord(nul, 0, 1, kFlagLastOfChain);
    bool sent = sendPrintRecord(record, 0, "null print record, end of job");
    if (sent) {
        jobsEnded_++;
        recordsSent_--;
        streamPrinted_ = false;
    }
    return sent;
}

// One print record, RFC 2877 section 10 figure 4: LLLL 12A0 0101 0A 1800 01
// 000000000000 then the print data.
std::vector<uint8_t> PrinterBackend::printRecord(const uint8_t* data, int offset, int length, uint8_t flags)
{
    // printRecords never asks for more than one record can say in 16 bits.
    if (length > kMaxPrintDataPerRecord) throw std::length_error("print record data exceeds the 16-bit record length");
    std::vector<uint8_t> r(static_cast<std::size_t>(kPrintRecordHeaderBytes + length), 0);
    int total = static_cast<int>(r.size());
    r[0] = static_cast<uint8_t>(total >> 8);
    r[1] = static_cast<uint8_t>(total);
    r[2] = static_cast<uint8_t>(kGdsIdentifier >> 8);
    r[3] = static_cast<uint8_t>(kGdsIdentifier & 0xFF);
    int flow = kFlowPrinterRecord | kFlowServerOriginated;   // 0101: server to client
    r[4] = static_cast<uint8_t>(flow >> 8);
    r[5] = static_cast<uint8_t>(flow);
    r[6] = kPrintHeaderLength;
    r[7] = flags;
    r[8] = 0x00;
    r[9] = kOpcodePrint;
    // +10..15 stay zero: "zero pad header to LL specified".
    if (length > 0) std::copy(data + offset, data + offset + length, r.begin() + kPrintRecordHeaderBytes);
    return r;
}

// The client answered.  RFC 2877 section 10.2: a print complete record is
// ten bytes, no data, and "indicates successful completion of a print
// request".  It is counted and traced rather than fed anywhere: on the
// System/36 side a printer request completes through the IOB's event
// control mask, and the request that produced this record has already been
// completed synchronously by the time the acknowledgement arrives.
void PrinterBackend::onRecord(const WorkstationRecord& r)
{
    countReceived(r);
    signalMachine();
    uint8_t op = static_cast<uint8_t>(r.opcode);
    if (op == kOpcodePrint) {
        printCompletesReceived_++;
        trace_->ws("{}: print complete ({} so far)", label(), printCompletesReceived_.load());
        return;
    }
    if (op == kOpcodeClear) {
        trace_->ws("{}: client sent Clear Print Buffers; ignored",
                   label());
        return;
    }
    trace_->ws("{}: record in with printer operation code {:02X}, not Print ({:02X}) or Clear ({:02X})",
               label(), op, kOpcodePrint, kOpcodeClear);
}

// EBCDIC, blank-padded to a fixed width: everything in a 5250 record is
// EBCDIC, and 40 is the blank.
void PrinterBackend::putEbcdic(std::vector<uint8_t>& into, int at, const std::string& s, int width)
{
    for (int i = 0; i < width; i++)
        into[static_cast<std::size_t>(at + i)] =
            i < static_cast<int>(s.size()) ? ebcdic(s[static_cast<std::size_t>(i)]) : static_cast<uint8_t>(0x40);
}

// The subset of code page 037 the two names can contain: A-Z, 0-9 and a
// blank.  These are device and system names, and the RFC's own examples
// (TARGET, PCPRINTER) are within this subset.
uint8_t PrinterBackend::ebcdic(char c)
{
    if (c >= 'a' && c <= 'z') c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (c >= 'A' && c <= 'I') return static_cast<uint8_t>(0xC1 + (c - 'A'));
    if (c >= 'J' && c <= 'R') return static_cast<uint8_t>(0xD1 + (c - 'J'));
    if (c >= 'S' && c <= 'Z') return static_cast<uint8_t>(0xE2 + (c - 'S'));
    if (c >= '0' && c <= '9') return static_cast<uint8_t>(0xF0 + (c - '0'));
    return 0x40;
}

}  // namespace sim36::host
