#include "Devices/CommLines.h"

#include <algorithm>

#include <fmt/format.h>

#include "Devices/IoBlock.h"

namespace sim36::devices {

// ---- operator messages ---------------------------------------------------

void OperatorLog::report(const std::string& state, const std::string& message, long long nowNs)
{
    if (!sink_) return;
    if (state != state_) {
        if (held_ > 0)
            sink_(fmt::format("{} (the previous state repeated {} more time(s))", message, held_));
        else
            sink_(message);
        state_ = state;
        held_ = 0;
        lastPrintedNs_ = nowNs;
        return;
    }
    // The same state again: a reconnect loop.  Hold it back, and say how
    // often it happened at most once a minute.
    held_++;
    if (nowNs - lastPrintedNs_ >= kRepeatIntervalNs) {
        sink_(fmt::format("{} (repeated {} time(s) in the last minute or more)", message, held_));
        held_ = 0;
        lastPrintedNs_ = nowNs;
    }
}

// ---- the line set ----------------------------------------------------------

CommLines::CommLines(machine::MachineState& m, monitor::Tracer& trace) : m_(m), trace_(trace)
{
    now_ = [this] { return m_.clock.machineNanoseconds(); };
    rung_ = std::make_shared<std::atomic<bool>>(false);
}

CommLines::~CommLines()
{
    for (auto& [number, l] : lines_)
        if (l->backend) l->backend->terminate();
}

long long CommLines::now() const { return now_(); }

void CommLines::configure(const std::vector<int>& lines)
{
    lines_.clear();
    for (int n : lines) {
        auto l = std::make_unique<Line>();
        l->number = n;
        l->log.setSink(operatorSink_);
        lines_[n] = std::move(l);
    }
}

void CommLines::setOperatorSink(OperatorLog::Sink sink)
{
    operatorSink_ = std::move(sink);
    for (auto& [number, l] : lines_) l->log.setSink(operatorSink_);
}

void CommLines::attachBackend(int number, std::unique_ptr<CommLinkBackend> backend, std::function<void()> doorbell)
{
    Line* l = line(number);
    if (l == nullptr || !backend) return;
    std::shared_ptr<std::atomic<bool>> rung = rung_;
    backend->setDoorbell([rung, doorbell] {
        rung->store(true);
        if (doorbell) doorbell();
    });
    l->backend = std::move(backend);
    mlcaConnectPeer(*l);
}

void CommLines::announce(Line& l, const std::string& state, const std::string& message)
{
    l.log.report(state, fmt::format("line{}: {}", l.number, message), now());
}

bool CommLines::hasLine(int number) const { return line(number) != nullptr; }

CommLines::Line* CommLines::line(int number)
{
    auto it = lines_.find(number);
    return it == lines_.end() ? nullptr : it->second.get();
}

const CommLines::Line* CommLines::line(int number) const
{
    auto it = lines_.find(number);
    return it == lines_.end() ? nullptr : it->second.get();
}

std::string CommLines::hex(const std::vector<uint8_t>& bytes)
{
    std::string s;
    for (std::size_t i = 0; i < bytes.size(); i++) {
        if (i != 0) s += (i % 16 == 0) ? " | " : " ";
        s += fmt::format("{:02X}", bytes[i]);
    }
    return s;
}

const char* CommLines::opName(uint8_t op)
{
    switch (op) {
    case kOpReturnRead: return "return read block";
    case kOpWrite: return "write";
    case kOpDisconnect: return "disconnect";
    case kOpXid: return "send XID";
    case kOpSnrm: return "SNRM (contact)";
    case kOpTest: return "TEST";
    case kOpOpenStation: return "open station";
    case kOpChangeXid: return "change XID";
    case kOpEnable: return "enable";
    case kOpTerminateDetach: return "terminate and detach";
    case kOpTerminate: return "terminate";
    case 0x14: case 0x18: return "switched-line operation";
    case 0xA0: return "token-ring manager write";
    default: return "unknown operation";
    }
}

const char* CommLines::statusName(uint8_t status)
{
    switch (status) {
    case kGood: return "good";
    case kXidNull: return "XID received";
    case kTestResponse: return "TEST response";
    case kRequestDisconnect: return "RD received";
    case kDisc: return "DISC received";
    case kSnrmReceived: return "SNRM received";
    case kXidFormat: return "XID received";
    case kTimeout: return "timeout";
    case kStationInUse: return "station already in use";
    case kRejected: return "rejected";
    case kLineNotAvailable: return "line not available";
    case kPermanentError: return "permanent error";
    case kAbnormalTermination: return "abnormal termination";
    default: return "status";
    }
}

// ---- requests -------------------------------------------------------------

CommLines::Outcome CommLines::complete(int iob, int status, int code, const std::string& why)
{
    if (status >= 0) m_.writeByte(iob + kOffStatus, static_cast<uint8_t>(status));
    IoBlock::complete(m_, iob, code);
    if (status >= 0)
        trace_.comm("SVC 44 iob={:06X} complete: status +39={:02X} ({}), code {} - {}", iob, status,
                    statusName(static_cast<uint8_t>(status)), code, why);
    else
        trace_.comm("SVC 44 iob={:06X} complete: code {} - {}", iob, code, why);
    return Outcome::Completed;
}

CommLines::Outcome CommLines::request(int iob, uint8_t q, const std::string& source,
                                      const std::function<bool(int, int&)>& resolve)
{
    const uint16_t eye = m_.readHalf(iob);
    if (eye == kEyeRequest) {
        trace_.comm("SVC 44 iob={:06X} Q={:02X} from {}: IS op +38={:02X} ({}) line +42={} type +7={:02X} station "
                    "+12={:02X} task +44={:04X} buffer +13={:06X} length +16={} prefix +63={} flags +5={:02X}",
                    iob, q, source, m_.readByte(iob + kOffOperation), opName(m_.readByte(iob + kOffOperation)),
                    m_.readByte(iob + kOffLine), m_.readByte(iob + kOffLineType), m_.readByte(iob + kOffStation),
                    m_.readHalf(iob + kOffTask), m_.readAddr24(iob + kOffBuffer), m_.readHalf(iob + kOffBufferLength),
                    m_.readByte(iob + kOffPrefixLength), m_.readByte(iob + 5));
    } else if (eye == kEyeLineOpen) {
        trace_.comm("SVC 44 iob={:06X} Q={:02X} from {}: PL line open, line +9={} kind +7={:02X} params +10..16={:02X} "
                    "{:02X} {:02X} {:02X} {:02X} {:02X} {:02X} node +19={:04X} station +24={:02X} data +25={:06X} length +28={}",
                    iob, q, source, m_.readByte(iob + kOffLineOpenLine), m_.readByte(iob + kOffLineType),
                    m_.readByte(iob + 10), m_.readByte(iob + 11), m_.readByte(iob + 12), m_.readByte(iob + 13),
                    m_.readByte(iob + 14), m_.readByte(iob + 15), m_.readByte(iob + 16), m_.readHalf(iob + 19),
                    m_.readByte(iob + 24), m_.readAddr24(iob + 25), m_.readHalf(iob + 28));
    } else {
        trace_.comm("SVC 44 iob={:06X} Q={:02X} from {}: eyecatcher {:04X}", iob, q, source, eye);
    }

    // The SVC handler completes line type 6 at once with code 0.
    if (eye != kEyeLineOpen && m_.readByte(iob + kOffLineType) == 0x06)
        return complete(iob, -1, 0, "+7 = 06 completes at once");
    if (adapter_ == Adapter::Mlca && eye == kEyeRequest) return mlcaRequest(iob, resolve);
    if (eye == kEyeLineOpen) return lineOpen(iob, resolve);
    if (eye == kEyeRequest) return sdlcRequest(iob, resolve);
    if (eye == kEyeX25) return complete(iob, -1, 0, "X.25 block, completed");
    return complete(iob, -1, 4, "unknown eyecatcher, completion code 4");
}

// The PL: the SNA communications I/O action's PL path and the SDLC line
// allocation.  PL+8: 00 good, 10 no line / failed, 11 already
// active, 22 #CARW failed.  A PL that passes the checks
// waits for #CARW (the request is scheduled, then the #CARW request runs);
// finishCarw carries it out.
CommLines::Outcome CommLines::lineOpen(int iob, const std::function<bool(int, int&)>& resolve)
{
    const int number = m_.readByte(iob + kOffLineOpenLine);
    const uint8_t kind = m_.readByte(iob + kOffLineType);
    const uint8_t interfaceCode = m_.readByte(iob + 12);
    Line* l = line(number);
    uint8_t result = 0x00;
    std::string why;
    if (trace_.on(monitor::TraceCommData)) {
        const int field = m_.readAddr24(iob + 25);
        const int length = std::min<int>(m_.readHalf(iob + 28), 256);
        int data = 0;
        if (field != 0 && length > 0 && resolve(field, data)) {
            std::vector<uint8_t> bytes;
            for (int i = 0; i < length; i++) bytes.push_back(m_.readByte(data + i));
            trace_.commData("SVC 44 iob={:06X} PL data block {:06X}, {} byte(s): {}", iob, field, length, hex(bytes));
        }
    }
    if (l == nullptr) {
        result = 0x10;
        why = fmt::format("line {} is not one of this machine's lines: no line object", number);
    } else if (kind == 0xC0 || (kind == 0xA0 && interfaceCode == 0x75)) {
        result = 0x10;
        why = "a token-ring line open: this machine's lines are 2609 SDLC ports";
    } else if (kind != 0x90 && kind != 0xA0) {
        result = 0x10;
        why = fmt::format("line kind {:02X} is not allocated (the SDLC line allocation takes 90/A0/C0)", kind);
    } else if (l->open || l->carwLineOpen != 0) {
        result = 0x11;
        why = l->open ? "the line is already open" : "the line is already being opened";
    } else {
        // The PL's data block is read now, while its requester is the
        // current task.  The SDLC line code keeps PL+24 in the line's
        // control block for an SDLC PL, and enable makes it the secondary
        // station's address, which every read completion carries at +12
        // (the XID and SNRM read posts).
        std::vector<uint8_t> xid = lineOpenXid(iob, resolve);
        const uint8_t station = kind == 0x90 ? m_.readByte(iob + 24) : 0;
        bool waiting = false;
        if (l->carwRelease != 0) {
            // The last detach's release still runs: this open's #CARW
            // follows it, as a new open finds the old protocol quiesced.
            l->carwLineOpen = iob;
            l->carwBlock = 0;
            l->carwReturned = false;
            trace_.comm("SVC 44 iob={:06X}: line {} open waits for the release of its last descriptor", iob, number);
            waiting = true;
        } else {
            waiting = startCarw(*l, iob, why);
            if (!waiting) result = 0x10;
        }
        if (waiting) {
            l->localXid = std::move(xid);
            l->stationAddress = station;
            return Outcome::Retained;
        }
    }
    m_.writeByte(iob + kOffLineOpenResult, result);
    IoBlock::complete(m_, iob, 0);
    trace_.comm("SVC 44 iob={:06X} complete: PL+8={:02X}, code 0 - {}", iob, result, why);
    return Outcome::Completed;
}

// The SSP call request for #CARW, for the line open `iob`: true when the
// call is posted and the PL waits for it; otherwise `why` says what failed.
bool CommLines::startCarw(Line& l, int iob, std::string& why)
{
    const int block = buildCarwBlock(iob, l.number);
    if (block == 0) {
        why = "no system queue space for #CARW's parameter block";
        return false;
    }
    if (!host_.callSsp || !host_.callSsp("#CARW", block, carwToken(l.number))) {
        if (host_.freeSystemStorage) host_.freeSystemStorage(block, kCarwBlockBytes);
        why = "the native call of #CARW could not be posted";
        return false;
    }
    l.carwLineOpen = iob;
    l.carwBlock = block;
    l.carwReturned = false;
    trace_.comm("SVC 44 iob={:06X}: line {} open waits for #CARW, parameter block {:06X}", iob,
                l.number, block);
    return true;
}

// The line open's protocol byte: 4 for token ring; otherwise 1 or 2
// for a PL+7 of 21 or A0, and 0 or 3 for the rest, the higher when a station
// role is present - PL+16 is 1, 2 or 4, or, for node 00B5, an element on
// system queue header 5A has PL+15 at +63 and both bits 0C of +54 set.
int CommLines::lineOpenProtocol(int iob) const
{
    constexpr int kRoleQueueHead = 0x0C69;   // queue header 5A: guest 0B00 + 361
    if (m_.readByte(iob + 12) == 0x75) return 4;
    const uint8_t role = m_.readByte(iob + 16);
    bool present = role == 1 || role == 2 || role == 4;
    if (!present && m_.readHalf(iob + 19) == 0x00B5) {
        int element = m_.readAddr24(kRoleQueueHead);
        for (int guard = 0; element != 0 && guard < 4096; guard++) {
            if (m_.readByte(element + 63) == m_.readByte(iob + 15)) {
                present = ((m_.readByte(element + 54) >> 2) & 3) == 3;
                break;
            }
            element = m_.readAddr24(element + 2);
        }
    }
    const uint8_t kind = m_.readByte(iob + kOffLineType);
    if (kind == 0x21 || kind == 0xA0) return present ? 2 : 1;
    return present ? 3 : 0;
}

// The #CARW request's parameter block, for a PL: 'PL', 80, the line,
// the line descriptor type for the protocol (84 SDLC secondary, 83 primary,
// 88 token ring), PL+10..14, a node bit for PL+19..20 and the role bit.
int CommLines::buildCarwBlock(int iob, int number)
{
    if (!host_.assignSystemStorage) return 0;
    const int block = host_.assignSystemStorage(kCarwBlockBytes);
    if (block == 0) return 0;
    for (int i = 0; i < kCarwBlockBytes; i++) m_.writeByte(block + i, 0);
    m_.writeHalf(block + 0, kEyeLineOpen);
    m_.writeByte(block + 2, 0x80);
    m_.writeByte(block + 4, static_cast<uint8_t>(number));
    for (int i = 0; i < 5; i++) m_.writeByte(block + 7 + i, m_.readByte(iob + 10 + i));
    const int protocol = lineOpenProtocol(iob);
    uint8_t type = 0, roleBit = 0;
    switch (protocol) {
    case 0: type = 0x84; break;
    case 1: type = 0x83; roleBit = (m_.readByte(block + 10) & 0x40) != 0 ? 0 : 0x80; break;
    case 2: type = 0x83; break;
    case 3: type = 0x84; break;
    case 4: type = 0x88; roleBit = 0x80; break;
    default: break;
    }
    m_.writeByte(block + 5, type);
    m_.writeByte(block + 16, roleBit);
    uint8_t node = 0x08;
    switch (m_.readHalf(iob + 19)) {
    case 0xB3: node = 0x80; break;
    case 0xB5: node = 0x40; break;
    case 0xBD: node = 0x20; break;
    case 0xDB: node = 0x10; break;
    case 0xF7: node = 0x02; break;
    case 0xD9: node = 0x01; break;
    default: break;
    }
    m_.writeByte(block + 15, node);
    if (trace_.on(monitor::TraceCommData)) {
        std::vector<uint8_t> bytes;
        for (int i = 0; i < kCarwBlockBytes; i++) bytes.push_back(m_.readByte(block + i));
        trace_.commData("SVC 44 iob={:06X}: #CARW parameter block {:06X} (protocol {}): {}", iob, block, protocol,
                        hex(bytes));
    }
    return block;
}

bool CommLines::sspCallReturned(uint64_t token)
{
    if ((token >> 8) == kCarwReleaseTokenTag) {
        Line* l = line(static_cast<int>(token & 0xFF));
        if (l == nullptr || l->carwRelease == 0 || l->carwReleaseReturned) return false;
        l->carwReleaseReturned = true;
        rung_->store(true);
        return true;
    }
    if ((token >> 8) != kCarwTokenTag) return false;
    Line* l = line(static_cast<int>(token & 0xFF));
    if (l == nullptr || l->carwLineOpen == 0 || l->carwBlock == 0 || l->carwReturned) return false;
    // The SSP call request schedules the #CARW request; its completion runs
    // on the line's side, at the next service.
    l->carwReturned = true;
    rung_->store(true);
    return true;
}

// The #CARW request's completion: the
// block's +3 bit 10 is success; otherwise PL+8 is 22 for bit 01, else 11
// for bit 02, else 10, and the PL completes with code 0.  On success a PL
// asking for $MALAM (PL+13 bit 40) is refused here, as this
// machine does not run it; any other is carried out.
bool CommLines::finishCarw(Line& l)
{
    const int iob = l.carwLineOpen;
    const int block = l.carwBlock;
    const uint8_t outcome = m_.readByte(block + kOffCarwResult);
    const int descriptor = m_.readAddr24(block + kOffCarwDescriptor);
    l.carwLineOpen = 0;
    l.carwBlock = 0;
    l.carwReturned = false;
    if (host_.freeSystemStorage) host_.freeSystemStorage(block, kCarwBlockBytes);   // the #CARW request frees its block

    uint8_t result = 0x00;
    std::string why;
    if ((outcome & 0x10) == 0) {
        result = (outcome & 0x01) != 0 ? 0x22 : (outcome & 0x02) != 0 ? 0x11 : 0x10;
        why = fmt::format("#CARW failed, +3={:02X}", outcome);
    } else if ((m_.readByte(iob + 13) & 0x40) != 0) {
        result = 0x10;
        why = "PL+13 bit 40 asks for the $MALAM path, which this machine does not run";
    } else {
        // On success the link manager keeps the descriptor.
        l.descriptor = descriptor;
        why = openLine(l);
    }
    trace_.comm("SVC 44 iob={:06X}: #CARW returned +3={:02X}, line descriptor {:06X}", iob, outcome, descriptor);
    m_.writeByte(iob + kOffLineOpenResult, result);
    IoBlock::complete(m_, iob, 0);
    trace_.comm("SVC 44 iob={:06X} complete: PL+8={:02X}, code 0 - {}", iob, result, why);
    if (!host_.completeRetained || !host_.completeRetained(iob)) {
        trace_.comm("SVC 44 iob={:06X}: the requester's ACE could not be posted", iob);
        return false;
    }
    return true;
}

// After a detach: the SDLC line code deactivates the protocol (from the
// line deallocate response), and the device's SNA quiesce action builds the
// #CARW request's release form from the descriptor the link manager kept,
// runs #CARW and forgets the descriptor.  The release block:
// 'PL', +2 = 00, +4..5 the descriptor's +5..6 (line, descriptor type),
// +7..11 its +0B..0F (the PL's +10..14), +15 its +10 (the nodes holding the
// line).  #CARW (13A5..13D5) clears those nodes' bits and, with none left,
// takes the descriptor off queue 5F.  Without it the next open of the line
// finds the old node bit and fails (+3 = 80).
void CommLines::releaseDescriptor(Line& l)
{
    const int descriptor = l.descriptor;
    if (descriptor == 0) return;
    l.descriptor = 0;
    const int block = host_.assignSystemStorage ? host_.assignSystemStorage(kCarwBlockBytes) : 0;
    if (block == 0) {
        trace_.comm("line {}: no system queue space to release line descriptor {:06X}", l.number, descriptor);
        return;
    }
    for (int i = 0; i < kCarwBlockBytes; i++) m_.writeByte(block + i, 0);
    m_.writeHalf(block + 0, kEyeLineOpen);
    m_.writeByte(block + 4, m_.readByte(descriptor + 5));
    m_.writeByte(block + 5, m_.readByte(descriptor + 6));
    for (int i = 0; i < 5; i++) m_.writeByte(block + 7 + i, m_.readByte(descriptor + 0x0B + i));
    m_.writeByte(block + 15, m_.readByte(descriptor + 0x10));
    if (!host_.callSsp || !host_.callSsp("#CARW", block, carwReleaseToken(l.number))) {
        if (host_.freeSystemStorage) host_.freeSystemStorage(block, kCarwBlockBytes);
        trace_.comm("line {}: the native call of #CARW to release line descriptor {:06X} could not be posted",
                    l.number, descriptor);
        return;
    }
    l.carwRelease = block;
    l.carwReleaseReturned = false;
    if (trace_.on(monitor::TraceCommData)) {
        std::vector<uint8_t> bytes;
        for (int i = 0; i < kCarwBlockBytes; i++) bytes.push_back(m_.readByte(block + i));
        trace_.commData("line {}: #CARW release block {:06X}: {}", l.number, block, hex(bytes));
    }
    trace_.comm("line {}: detached; #CARW releases line descriptor {:06X}, parameter block {:06X} "
                "(the SNA quiesce action)",
                l.number, descriptor, block);
}

// The release's worker ended.  An open that waited for it runs its own
// #CARW now.
bool CommLines::finishCarwRelease(Line& l)
{
    const int block = l.carwRelease;
    const uint8_t outcome = m_.readByte(block + kOffCarwResult);
    l.carwRelease = 0;
    l.carwReleaseReturned = false;
    if (host_.freeSystemStorage) host_.freeSystemStorage(block, kCarwBlockBytes);
    trace_.comm("line {}: #CARW released the line descriptor, +3={:02X}", l.number, outcome);
    if (l.carwLineOpen == 0 || l.carwBlock != 0) return false;
    const int iob = l.carwLineOpen;
    std::string why;
    if (startCarw(l, iob, why)) return false;
    l.carwLineOpen = 0;
    m_.writeByte(iob + kOffLineOpenResult, 0x10);
    IoBlock::complete(m_, iob, 0);
    trace_.comm("SVC 44 iob={:06X} complete: PL+8=10, code 0 - {}", iob, why);
    if (!host_.completeRetained || !host_.completeRetained(iob)) {
        trace_.comm("SVC 44 iob={:06X}: the requester's ACE could not be posted", iob);
        return false;
    }
    return true;
}

// The station's own XID, from the PL's data block (+25 address, +28..29
// length).  The secondary line task's PL handler points the line's XID
// buffer at the block when PL+7 is 90, and keeps its length; enable
// copies it into the activate-station message, which keeps at most 222
// bytes, and the IOP answers a primary's XID commands with it.  Change
// XID (op 0A) replaces it.  The block is read here, while the PL's
// requester is the current task, rather than at enable.  Any other PL+7
// leaves a null XID.
std::vector<uint8_t> CommLines::lineOpenXid(int iob, const std::function<bool(int, int&)>& resolve)
{
    std::vector<uint8_t> xid;
    if (m_.readByte(iob + kOffLineType) != 0x90) return xid;
    const int field = m_.readAddr24(iob + 25);
    const int length = std::min<int>(m_.readHalf(iob + 28), 222);
    if (field != 0 && length > 0 && !guestBytes(iob, field, length, resolve, xid)) xid.clear();
    return xid;
}

// The SDLC line allocation: the port is allocated.  A link connects now,
// as a modem comes ready, and stays up until the line is detached; calls
// (XID, contact) wait for the guest's enable.
std::string CommLines::openLine(Line& l)
{
    l.open = true;
    const std::string attached = l.backend ? "carried by " + l.backend->name() : std::string("nothing connected");
    announce(l, "attached", fmt::format("SDLC line opened by the system (2609 CMN{:02d}), {}", l.number, attached));
    if (l.backend) {
        l.linkReady = false;
        l.peer.setPartnerReady(false);
        l.backend->enable();
    }
    return fmt::format("line {} open (SDLC line allocated); {}", l.number, attached);
}

std::vector<uint8_t> CommLines::outboundData(int iob, const std::function<bool(int, int&)>& resolve, bool withPrefix)
{
    std::vector<uint8_t> data;
    // The prefix carried inside the block at +65 goes first.
    if (withPrefix) {
        const int prefix = m_.readByte(iob + kOffPrefixLength);
        for (int i = 0; i < prefix; i++) data.push_back(m_.readByte(iob + kOffPrefix + i));
    }
    const int field = m_.readAddr24(iob + kOffBuffer);
    const int length = m_.readHalf(iob + kOffBufferLength);
    if (field != 0 && length > 0 && !guestBytes(iob, field, length, resolve, data))
        trace_.comm("SVC 44 iob={:06X}: buffer {:06X} is not mapped; {} byte(s) not sent", iob, field, length);
    return data;
}

// The bytes a block's buffer field names, as the SNA communications I/O
// action's constructor finds them.  With +5 bit 40 set the
// field is a byte offset into the task work area behind the storage block
// whose address an SVC 44 block carries at +56..58: the data is at
// (the work area of the storage block at block+24..26) + (field & 7FFFFF)
// - block+12 * 2048.  Otherwise
// the field is real below 800000 and task-translated above.
bool CommLines::guestBytes(int iob, int field, int length, const std::function<bool(int, int&)>& resolve,
                           std::vector<uint8_t>& out)
{
    if ((m_.readByte(iob + 5) & 0x40) == 0) {
        int real = 0;
        if (!resolve(field, real)) return false;
        for (int i = 0; i < length; i++) out.push_back(m_.readByte(real + i));
        return true;
    }
    constexpr int kPage = machine::MachineState::kPageBytes;
    const int block = m_.readAddr24(iob + 56);
    const int offset = (field & 0x7FFFFF) - m_.readByte(block + 12) * kPage;
    trace_.comm("SVC 44 iob={:06X}: buffer {:06X} is relative (+5 bit 40) to storage block {:06X} at +56: work area "
                "offset {:X}",
                iob, field, block, offset);
    if (block == 0 || offset < 0 || !host_.workAreaPage) return false;
    for (int at = offset; at < offset + length;) {
        int real = 0;
        if (!host_.workAreaPage(block, at / kPage, real)) return false;
        const int n = std::min(kPage - at % kPage, offset + length - at);
        for (int i = 0; i < n; i++) out.push_back(m_.readByte(real + at % kPage + i));
        at += n;
    }
    return true;
}

void CommLines::retain(Line& l, int iob, uint8_t op, long long deadline, bool forever)
{
    removePending(l, iob);
    l.pending.push_back(Pending{iob, op, deadline, forever, -1, {}});
}

CommLines::Pending* CommLines::findPending(Line& l, uint8_t op)
{
    for (Pending& p : l.pending)
        if (p.op == op && !p.waitsForever) return &p;
    return nullptr;
}

void CommLines::removePending(Line& l, int iob)
{
    l.pending.erase(std::remove_if(l.pending.begin(), l.pending.end(), [iob](const Pending& p) { return p.iob == iob; }),
                    l.pending.end());
}

void CommLines::completeLater(Line& l, int iob, uint8_t status, const std::string& why)
{
    removePending(l, iob);
    m_.writeByte(iob + kOffStatus, status);
    if (status == kPermanentError) m_.writeByte(iob + kOffException, 0xFF);
    // The SDLC line code's return: code 1 when IOB+18 is set, else 0.
    const int code = m_.readByte(iob + kOffException) != 0 ? 1 : 0;
    IoBlock::complete(m_, iob, code);
    trace_.comm("SVC 44 iob={:06X} complete (line {}): status +39={:02X} ({}), code {} - {}", iob, l.number, status,
                statusName(status), code, why);
    if (!host_.completeRetained || !host_.completeRetained(iob))
        trace_.comm("SVC 44 iob={:06X}: the requester's ACE could not be posted", iob);
}

CommLines::Outcome CommLines::sdlcRequest(int iob, const std::function<bool(int, int&)>& resolve)
{
    const uint8_t op = m_.readByte(iob + kOffOperation);
    const int number = m_.readByte(iob + kOffLine);
    const uint8_t type = m_.readByte(iob + kOffLineType);
    Line* l = line(number);

    if (op == kOpReturnRead) {
        // The SVC handler frees this request's ACE: it never completes.
        if (l != nullptr) returnRead(*l, iob);
        else trace_.comm("SVC 44 iob={:06X}: read block returned on line {}, which this machine does not have", iob,
                         number);
        return Outcome::NoCompletion;
    }
    if (l == nullptr || !l->open) {
        // As the request is scheduled.
        if (op == kOpTerminateDetach)
            return complete(iob, kGood, 0, "detach of a line that is not open");
        return complete(iob, kLineNotAvailable, 0,
                        l == nullptr ? "no such line" : "the line is not open");
    }
    // The request's protocol byte and the compatibility test made as the
    // request is scheduled: an SDLC line takes types 2 and 3.
    if (type != 2 && type != 3)
        return complete(iob, kLineNotAvailable, 0,
                        fmt::format("line type {:02X} is not SDLC: protocol mismatch", type));
    const bool primary = type == 3;

    switch (op) {
    case kOpEnable: {
        // Enable, on either line task: the read blocks are built on the
        // first enable, then the line task activates the line and, for a
        // secondary, asks the IOP to activate the station.  The enable is
        // good as soon as the line is up: the cable and modem are.
        if (!l->enabled) {
            l->owner = m_.readHalf(iob + kOffTask);
            // A primary's station is the one op 07 opens; a secondary's is
            // the line open's (above).
            if (primary) l->stationAddress = m_.readByte(iob + kOffStation);
            l->primary = primary;
            l->templateBytes = {m_.readByte(iob + 7),  m_.readByte(iob + 25), m_.readByte(iob + 26),
                                m_.readByte(iob + 27), m_.readByte(iob + 28), m_.readByte(iob + 29)};
            if (l->pool.empty()) buildPool(*l, iob);
            l->enabled = true;
            l->station = Station::AwaitingContact;
        } else if (!primary && l->station == Station::Inactive) {
            // An enable on an active secondary line gives the station
            // machine its enable, and an inactive secondary station
            // (after a DISC, an inop, or its own disconnect) is activated
            // again; the enable is good.
            l->station = Station::AwaitingContact;
        }
        return complete(iob, kGood, 0,
                        fmt::format("line {} enabled as {} station {:02X}, read blocks posted to task {:04X}; {}", number,
                                    primary ? "primary" : "secondary", l->stationAddress, l->owner,
                                    l->backend ? "carried by " + l->backend->name()
                                               : std::string("nothing connected: no remote station will answer")));
    }
    case kOpTerminate:
        terminate(*l, false);
        return complete(iob, kGood, 0, "line terminated");
    case kOpTerminateDetach: {
        terminate(*l, true);
        const Outcome done = complete(iob, kGood, 0, "line terminated and detached");
        releaseDescriptor(*l);
        return done;
    }
    case kOpWrite: {
        if (!l->enabled) return complete(iob, kRejected, 0, "write on a line that is not enabled");
        if (l->station == Station::AwaitingDisconnect)
            return complete(iob, kRejected, 0,
                            "write after the call ended; the station waits for disconnect");
        if (l->station != Station::Contacted)
            return complete(iob, kLineNotAvailable, 0,
                            "write before the station is contacted");
        if (m_.readByte(iob + kOffStation) != l->stationAddress || m_.readHalf(iob + kOffTask) != l->owner)
            return complete(iob, kRejected, 0, "no station for {+44, +12}");
        std::vector<uint8_t> piu = outboundData(iob, resolve, true);
        trace_.commData("SVC 44 iob={:06X} PIU out, {} byte(s): {}", iob, piu.size(), hex(piu));
        const CommLinkSend sent = l->backend ? l->backend->sendPiu(piu) : CommLinkSend::NoCircuit;
        switch (sent) {
        case CommLinkSend::Accepted:
            return complete(iob, kGood, 0, fmt::format("PIU of {} byte(s) sent", piu.size()));
        case CommLinkSend::Busy:
            l->peer.setWriteBlocked(true);
            retain(*l, iob, op, -1);
            trace_.comm("SVC 44 iob={:06X}: the link's send queue is full; the write waits for room", iob);
            return Outcome::Retained;
        case CommLinkSend::Invalid:
            return complete(iob, kRejected, 0, "PIU empty or larger than the link carries");
        case CommLinkSend::NoCircuit:
            if (l->silentUntil >= 0)
                // The IOP takes the frame; it is never acknowledged, and
                // the station's retries end it (silentUntil).
                return complete(iob, kGood, 0,
                                fmt::format("PIU of {} byte(s) taken; the line is silent, it is never acknowledged", piu.size()));
            if (l->primary) {
                // The write is the request the primary's station machine
                // is waiting on when the station goes inoperative: it ends
                // with the timeout (21), and no timeout read follows.
                stationLost(*l, "the circuit is gone", false, true);
                return complete(iob, kTimeout, 0, "no circuit to the partner: the station is inoperative");
            }
            stationLost(*l, "the circuit is gone");
            return complete(iob, kLineNotAvailable, 0, "no circuit to the partner");
        }
        return complete(iob, kRejected, 0, "write refused");
    }
    case kOpDisconnect:
        if (l->station == Station::AwaitingDisconnect) {
            // The partner ended the call (RD) or the station went
            // inoperative: the A/36 host's station machine waits for the
            // disconnect, and the guest's disconnect completes at once, good,
            // and frees the station (the station is made inactive and
            // forgotten).  The next open station is good again.
            l->station = Station::AwaitingContact;
            l->silentUntil = -1;
            return complete(iob, kGood, 0, "station disconnected after the call ended");
        }
        if (!primary && l->enabled && l->station == Station::Inactive)
            // A secondary whose station a DISC (or an inop) made inactive:
            // a request disconnect on an inactive station is rejected.
            return complete(iob, kRejected, 0, "request disconnect on an inactive station");
        if (l->station != Station::Contacted)
            return complete(iob, kLineNotAvailable, 0,
                            "disconnect before the station is contacted");
        if (l->backend) l->backend->disconnect();
        l->silentUntil = -1;
        // A disconnect in data state, on either station machine: the
        // disconnect (or request disconnect) is held and the IOP is asked to
        // deactivate the station; its deactivate-station response completes
        // it good, ends the pending writes with 41, and makes the station
        // inactive.  A primary's station is then gone (open it again before
        // the next XID); a secondary's is inactive until the next enable.
        l->station = l->primary ? Station::AwaitingContact : Station::Inactive;
        l->peer.setPartnerReady(false);
        l->xidSent = false;
        l->receivedXid.clear();
        {
            std::vector<Pending> pending = l->pending;
            for (const Pending& p : pending)
                if (p.op == kOpWrite) completeLater(*l, p.iob, kRejected, "station disconnected");
        }
        return complete(iob, kGood, 0, "station disconnected");
    case kOpChangeXid:
        if (primary) break;   // the primary line task ignores 0A
        l->localXid = outboundData(iob, resolve, false);
        trace_.commData("SVC 44 iob={:06X} local XID, {} byte(s): {}", iob, l->localXid.size(), hex(l->localXid));
        return complete(iob, kGood, 0, fmt::format("station XID set, {} byte(s)", l->localXid.size()));
    case kOpOpenStation:
        if (!primary) break;   // the secondary line task ignores 07
        if (!l->enabled) return complete(iob, kRejected, 0, "open station on a line that is not enabled");
        // The SDLC open station: 23 when the line already has its
        // stations (counted in the line's control block); a station that waits for its disconnect
        // still counts.
        if (l->station == Station::Open || l->station == Station::Contacted ||
            l->station == Station::AwaitingDisconnect)
            return complete(iob, kStationInUse, 0, "station already open");
        l->station = Station::Open;
        l->stationAddress = m_.readByte(iob + kOffStation);
        return complete(iob, kGood, 0, fmt::format("station {:02X} opened", l->stationAddress));
    case kOpXid:
    case kOpSnrm:
    case kOpTest: {
        if (!primary) break;   // the secondary line task ignores 04/05/06
        if (!l->enabled) return complete(iob, kRejected, 0, "request on a line that is not enabled");
        const long long deadline = now() + kNoResponseNs;
        if (op == kOpXid) {
            // The first XID: the XID is copied into the activate-station
            // message, the IOP is asked to activate the station, and the
            // XID is held.  The block completes with the activate-station
            // response: 10 on an answer, 21 when none came.
            l->localXid = outboundData(iob, resolve, false);
            trace_.commData("SVC 44 iob={:06X} XID out, {} byte(s): {}", iob, l->localXid.size(), hex(l->localXid));
            // A partner XID command the link already answered is this
            // XID's answer (service() completes it); nothing goes out.
            if (l->backend && l->receivedXid.empty()) {
                l->backend->sendXid(l->localXid, false, true);
                l->xidSent = true;
            }
        } else if (op == kOpSnrm) {
            // SNRM: it is held and the IOP is asked to put the station
            // into data state (the IOP sends the SNRM and waits for the
            // UA); the SNRM completes when the IOP reports data state
            // entered.  No UA makes the station inoperative: 21.
            //
            // Over a link the SDLC station at the other end of the cable is
            // the link's adapter, not the partner: it answers the SNRM with
            // UA as soon as a circuit is open, and tells the partner its
            // link is ready, as a snusnu router answers a SABME from its
            // own station.  The partner does not answer that in turn.
            // Without a circuit nothing answers, and the IOP's retries run
            // out (21).
            const bool circuit = l->backend && l->backend->status().circuitOpen;
            if (l->backend) l->backend->contact();
            if (circuit || l->peer.partnerReady()) {
                l->station = Station::Contacted;
                l->receivedXid.clear();   // no XID exchange after contact
                l->xidSent = false;
                return complete(iob, kGood, 0,
                                circuit ? "SNRM answered: UA from the link, link ready sent to the partner (station "
                                          "contacted)"
                                        : "SNRM answered: the partner's link is ready (station contacted)");
            }
        } else {
            // TEST: it is held and the IOP sends the TEST command.
            // A failed TEST response is 21.
            std::vector<uint8_t> info = outboundData(iob, resolve, false);
            trace_.commData("SVC 44 iob={:06X} TEST out, {} byte(s): {}", iob, info.size(), hex(info));
            if (l->backend) l->backend->sendTest(info, false, true);
            retain(*l, iob, op, deadline);
            l->pending.back().data = std::move(info);
            trace_.comm("SVC 44 iob={:06X}: {} sent; the IOP retries {} time(s) at {} ms before reporting no response",
                        iob, opName(op), kRetries, kReplyTimerNs / 1000000);
            return Outcome::Retained;
        }
        retain(*l, iob, op, deadline);
        trace_.comm("SVC 44 iob={:06X}: {} sent; the IOP retries {} time(s) at {} ms before reporting no response", iob,
                    opName(op), kRetries, kReplyTimerNs / 1000000);
        return Outcome::Retained;
    }
    default:
        break;
    }
    // The primary and secondary line tasks: an operation the line task does not take
    // is dropped without a completion.  The requester waits for ever.
    retain(*l, iob, op, -1, true);
    trace_.comm("SVC 44 iob={:06X}: operation {:02X} ({}) is not taken by the {} line task and is never completed",
                iob, op, opName(op), primary ? "primary" : "secondary");
    return Outcome::Retained;
}

bool CommLines::isRetained(int iob) const
{
    for (const auto& [number, l] : lines_) {
        if (l->carwLineOpen == iob) return true;
        for (const MlcaHeld& h : l->mlcaQueue)
            if (h.iob == iob) return true;
        for (const Pending& p : l->pending)
            if (p.iob == iob) return true;
    }
    return false;
}

bool CommLines::cancel(int iob)
{
    for (auto& [number, l] : lines_) {
        // The PL's requester ended while #CARW runs: the A/36 host still finishes
        // the open, and only the completion goes nowhere.
        if (l->carwLineOpen == iob) {
            trace_.comm("SVC 44 iob={:06X}: requester ended while #CARW runs for line {}", iob, number);
            return false;
        }
    }
    for (auto& [number, l] : lines_)
        for (const MlcaHeld& h : l->mlcaQueue)
            if (h.iob == iob) {
                l->mlcaQueue.erase(std::remove_if(l->mlcaQueue.begin(), l->mlcaQueue.end(),
                                                  [iob](const MlcaHeld& x) { return x.iob == iob; }),
                                   l->mlcaQueue.end());
                trace_.comm("SVC 44 iob={:06X}: requester ended; the MLCA forgets the IOB", iob);
                return true;
            }
    for (auto& [number, l] : lines_)
        for (const Pending& p : l->pending)
            if (p.iob == iob) {
                removePending(*l, iob);
                trace_.comm("SVC 44 iob={:06X}: requester ended; the retained request is dropped", iob);
                return true;
            }
    return false;
}

// ---- read blocks ------------------------------------------------------------

bool CommLines::buildPool(Line& l, int enableIob)
{
    if (!host_.assignSystemStorage) {
        trace_.comm("line {}: no system storage service; no read blocks built", l.number);
        return false;
    }
    // Line type 12 gets 24 data buffers of 2048, others 12 of
    // 512; then 4 XID buffers of 256, 4 with no buffer and 6 TEST buffers of
    // the data size (count + 14 in all).
    const bool large = m_.readByte(enableIob + 7) == 12;
    const int count = large ? 24 : 12;
    const int size = large ? 2048 : 512;
    struct Kind { uint8_t cls; int n; int bytes; };
    const Kind kinds[] = {{kData, count, size}, {kXidBuffer, 4, 256}, {kNoBuffer, 4, 0}, {kTestBuffer, 6, size}};
    int built = 0, bytes = 0;
    for (const Kind& k : kinds)
        for (int i = 0; i < k.n; i++) {
            const int total = kReadBlockHeader + k.bytes;
            const int at = host_.assignSystemStorage(total);
            if (at == 0) {
                trace_.comm("line {}: system storage has no room for a {}-byte read block; {} built", l.number, total,
                            built);
                return false;
            }
            // The read block the line code builds: its own header,
            // the enable block's +7, +25..29, +42 and +44, op 01, the class.
            for (int b = 0; b < total; b++) m_.writeByte(at + b, 0);
            m_.writeHalf(at, kEyeRequest);
            m_.writeByte(at + 7, m_.readByte(enableIob + 7));
            for (int b = 25; b <= 29; b++) m_.writeByte(at + b, m_.readByte(enableIob + b));
            m_.writeAddr24(at + kOffBuffer, at + kOffPrefix);
            m_.writeHalf(at + kOffBufferLength, static_cast<uint16_t>(k.bytes));
            m_.writeByte(at + kOffOperation, kOpReturnRead);
            m_.writeByte(at + kOffStatus, k.cls);
            m_.writeByte(at + kOffLine, static_cast<uint8_t>(l.number));
            m_.writeHalf(at + kOffTask, m_.readHalf(enableIob + kOffTask));
            m_.writeByte(at + 49, 0x40);
            if (k.cls == kTestBuffer) m_.writeByte(at + 64, 0x80);
            l.pool.push_back(ReadBlock{at, k.bytes, k.cls, false});
            built++;
            bytes += total;
        }
    trace_.comm("line {}: {} read blocks built in system storage, {} bytes ({} data x {}, 4 XID x 256, 4 status, 6 "
                "TEST)",
                l.number, built, bytes, count, size);
    return true;
}

void CommLines::freePool(Line& l)
{
    std::vector<ReadBlock> kept;
    for (const ReadBlock& r : l.pool) {
        if (r.held) {
            kept.push_back(r);   // the guest has it; freed when it is returned
            continue;
        }
        if (host_.freeSystemStorage) host_.freeSystemStorage(r.iob, kReadBlockHeader + r.bufferBytes);
    }
    l.pool = kept;
}

void CommLines::returnRead(Line& l, int iob)
{
    for (auto it = l.pool.begin(); it != l.pool.end(); ++it) {
        if (it->iob != iob) continue;
        it->held = false;
        if (!l.open) {
            // With the line closed the block and its buffer go.
            if (host_.freeSystemStorage) host_.freeSystemStorage(iob, kReadBlockHeader + it->bufferBytes);
            l.pool.erase(it);
            trace_.comm("SVC 44 iob={:06X}: read block returned on closed line {}; freed", iob, l.number);
            return;
        }
        trace_.comm("SVC 44 iob={:06X}: read block returned to line {}'s pool", iob, l.number);
        deliverInbound(l);
        return;
    }
    trace_.comm("SVC 44 iob={:06X}: returned as a read block, but line {} did not build it", iob, l.number);
}

void CommLines::queueInbound(Line& l, uint8_t cls, uint8_t status, std::vector<uint8_t> data, uint8_t exception)
{
    l.inbound.push_back(Inbound{cls, status, exception, std::move(data)});
}

bool CommLines::deliverInbound(Line& l)
{
    bool posted = false;
    while (!l.inbound.empty()) {
        Inbound& in = l.inbound.front();
        ReadBlock* block = nullptr;
        for (ReadBlock& r : l.pool)
            if (!r.held && r.cls == in.cls) {
                block = &r;
                break;
            }
        if (block == nullptr) {
            trace_.comm("line {}: no free class-{} read block; {} inbound item(s) wait for the guest to return one",
                        l.number, in.cls, l.inbound.size());
            break;
        }
        const int at = block->iob;
        const int length = std::min<int>(static_cast<int>(in.data.size()), block->bufferBytes);
        if (static_cast<int>(in.data.size()) > block->bufferBytes)
            trace_.comm("line {}: {} byte(s) inbound for a {}-byte buffer; truncated", l.number, in.data.size(),
                        block->bufferBytes);
        // The fields a filled read block carries (data, SNRM or XID
        // received).
        for (int i = 0; i < length; i++) m_.writeByte(at + kOffPrefix + i, in.data[static_cast<std::size_t>(i)]);
        m_.writeByte(at + kOffStation, l.stationAddress);
        m_.writeAddr24(at + kOffBuffer, in.cls == kNoBuffer ? 0 : at + kOffPrefix);
        m_.writeHalf(at + kOffException, 0);
        m_.writeByte(at + kOffException, in.exception);
        m_.writeHalf(at + kOffReceived, static_cast<uint16_t>(length));
        m_.writeByte(at + 37, 0);
        m_.writeByte(at + kOffOperation, kOpReturnRead);
        m_.writeByte(at + kOffStatus, in.status);
        m_.writeByte(at + kOffLine, static_cast<uint8_t>(l.number));
        m_.writeHalf(at + kOffTask, static_cast<uint16_t>(l.owner));
        block->held = true;
        trace_.comm("line {}: read block {:06X} -> task {:04X}: status +39={:02X} ({}), {} byte(s) (posted as a comm "
                    "read completion, event 0800, flags 68)",
                    l.number, at, l.owner, in.status, statusName(in.status), length);
        if (length > 0) {
            std::vector<uint8_t> shown(in.data.begin(), in.data.begin() + length);
            trace_.commData("line {}: read block {:06X} data: {}", l.number, at, hex(shown));
        }
        const bool ok = host_.postToTask && host_.postToTask(l.owner, at);
        if (!ok) {
            // The post finds no task with the id: error stop 105.
            block->held = false;
            trace_.comm("line {}: no task {:04X} to post read block {:06X} to (error stop 105); the item is "
                        "dropped",
                        l.number, l.owner, at);
        }
        posted = posted || ok;
        l.inbound.pop_front();
    }
    return posted;
}

// ---- line and station events -----------------------------------------------

void CommLines::terminate(Line& l, bool detach)
{
    // Pending requests end with the line, terminated abnormally.
    std::vector<Pending> pending = l.pending;
    for (const Pending& p : pending)
        if (!p.waitsForever) completeLater(l, p.iob, kAbnormalTermination, "the line was terminated");
    if (l.backend) {
        // A call in progress ends with the line; the link itself goes with
        // the detach.
        if (detach) l.backend->terminate();
        else if (l.station == Station::Contacted) l.backend->disconnect();
    }
    l.enabled = false;
    if (detach) l.linkReady = false;
    l.silentUntil = -1;
    l.peer.setPartnerReady(false);
    l.peer.setWriteBlocked(false);
    l.station = Station::Inactive;
    l.inbound.clear();
    l.receivedXid.clear();
    l.xidSent = false;
    if (detach) {
        l.open = false;
        freePool(l);
    }
}

void CommLines::carrierLost(Line& l, const std::string& why)
{
    l.peer.setPartnerReady(false);
    l.receivedXid.clear();
    l.xidSent = false;
    // The MLCA form's own model handles the silence (CommLinesMlca.cpp).
    if (adapter_ == Adapter::Mlca || l.station != Station::Contacted || l.silentUntil >= 0) return;
    // A modem or line drop under a contacted station: no DISC arrives, the
    // frames simply stop.  A primary's polls go unanswered until the IOP's
    // retries run out; a secondary stops being polled until its inactivity
    // timer runs out.  Either way the station is then inoperative
    // (stationLost), and SSP's own recovery takes over.
    const long long wait = l.primary ? kNoResponseNs : kInactivityNs;
    l.silentUntil = now() + wait;
    trace_.comm("line {}: station {:02X} hears nothing more ({}); inoperative in {} ms unless the line task ends it first",
                l.number, l.stationAddress, why, wait / 1000000);
}

void CommLines::stationLost(Line& l, const std::string& why, bool lineDown, bool writeInFlight)
{
    l.silentUntil = -1;
    if (l.station != Station::Contacted) return;
    // A contacted station whose partner is gone is an inop station:
    // on a secondary the line code reports it as a permanent error read
    // (81, +18 = FF), and the pending writes get 81.  On a primary the
    // pending writes end with 21 (timeout), and only when no write is
    // pending is a timeout read (21) posted: the line task learns of the
    // inop from whichever request it is waiting on, never from both.
    // `writeInFlight` is a write the caller is completing itself (21) when
    // it finds the station gone; it counts as a pending write.
    // The station machines' next states: a primary's station inop in
    // data state waits for the guest's disconnect, a line inop frees it;
    // a secondary's station is inactive either way, until the next
    // enable.
    if (l.primary) l.station = lineDown ? Station::AwaitingContact : Station::AwaitingDisconnect;
    else l.station = Station::Inactive;
    l.peer.setPartnerReady(false);
    l.xidSent = false;
    l.receivedXid.clear();
    trace_.comm("line {}: station {:02X} inoperative: {}", l.number, l.stationAddress, why);
    if (lineDown) {
        // The line itself failed under the station (the modem's carrier is
        // gone), not just the station: a permanent error read (81, +18 = FF) on either
        // role, which SSP answers with SYS-8457 "Connection failure" (0
        // retry, 2 cancel), the line terminated but still allocated and
        // the subsystem enabled.  A secondary's inop is reported so by
        // the SDLC line code itself; a primary's line inop reaches the
        // A/36 host's station machine instead (the pending writes end with
        // the IOP's code and the station is made inactive), which no SIM/36 request
        // is waiting on, so it is posted as a read here [inferred].
        std::vector<Pending> pending = l.pending;
        for (const Pending& p : pending)
            if (p.op == kOpWrite) completeLater(l, p.iob, kPermanentError, "line inoperative");
        queueInbound(l, kNoBuffer, kPermanentError, {}, 0xFF);
    } else if (l.primary) {
        bool writes = writeInFlight;
        std::vector<Pending> pending = l.pending;
        for (const Pending& p : pending)
            if (p.op == kOpWrite) {
                completeLater(l, p.iob, kTimeout, "station inoperative");
                writes = true;
            }
        if (writes)
            trace_.comm("line {}: station {:02X}: the timeout went to the pending write(s); no read is posted",
                        l.number, l.stationAddress);
        else
            queueInbound(l, kNoBuffer, kTimeout, {});
    } else {
        std::vector<Pending> pending = l.pending;
        for (const Pending& p : pending)
            if (p.op == kOpWrite) completeLater(l, p.iob, kPermanentError, "station inoperative");
        queueInbound(l, kNoBuffer, kPermanentError, {}, 0xFF);
    }
}

void CommLines::takeEvent(Line& l, const CommLinkEvent& e, bool& posted)
{
    trace_.snusnu("line{}: event {}{}{} {} byte(s){}", l.number, commLinkEventName(e.kind),
                  e.response ? " response" : "", e.pollFinal ? " P/F" : "", e.data.size(),
                  e.detail.empty() ? std::string() : " - " + e.detail);
    if (!e.data.empty())
        trace_.commData("line {}: {} data: {}", l.number, commLinkEventName(e.kind), hex(e.data));
    switch (e.kind) {
    case CommLinkEventKind::LineReady:
        l.linkReady = true;
        announce(l, "up", "link up (" + l.backend->name() + ")");
        return;
    case CommLinkEventKind::LineUnusable:
        l.linkReady = false;
        announce(l, "down:" + e.detail, "link down: " + e.detail + "; reconnecting");
        carrierLost(l, "the link to the concentrator is down");
        return;
    case CommLinkEventKind::PermanentError:
        l.linkReady = false;
        announce(l, "refused:" + e.detail, "link refused: " + e.detail);
        carrierLost(l, "the concentrator refused the link");
        return;
    case CommLinkEventKind::CircuitUp:
        // A new call while the old one is still silent: the old station is
        // inoperative now, and the new call starts from the beginning.
        if (l.silentUntil >= 0) stationLost(l, "a new call replaced the lost one", true);
        announce(l, "circuit", "call connected" + (e.detail.empty() ? std::string() : " to " + e.detail));
        return;
    case CommLinkEventKind::CarrierLost:
        announce(l, "lost", "call lost" + (e.detail.empty() ? std::string() : ": " + e.detail) +
                                "; the station hears nothing more");
        carrierLost(l, e.detail);
        return;
    case CommLinkEventKind::Timeout:
        // The command went nowhere (the link is down, the partner has no
        // route, or it refused the call): to the guest it is unanswered.
        // The IOP sends it again after its reply timer, until its retries
        // run out (expireTimers), so a link that comes back within them
        // carries the retry: the call is placed again.
        for (Pending& p : l.pending)
            if ((p.op == kOpXid || p.op == kOpTest) && !p.waitsForever && p.retryAt < 0 && p.deadline > now())
                p.retryAt = std::min(now() + kReplyTimerNs, p.deadline);
        return;
    case CommLinkEventKind::Writable: {
        l.peer.setWriteBlocked(false);
        std::vector<Pending> pending = l.pending;
        for (const Pending& p : pending) {
            if (p.op != kOpWrite) continue;
            // Re-send the held write.
            std::vector<uint8_t> piu;
            const int prefix = m_.readByte(p.iob + kOffPrefixLength);
            for (int i = 0; i < prefix; i++) piu.push_back(m_.readByte(p.iob + kOffPrefix + i));
            int real = 0;
            const int field = m_.readAddr24(p.iob + kOffBuffer);
            const int length = m_.readHalf(p.iob + kOffBufferLength);
            if (field != 0 && m_.resolveGuest24(field, false, real))
                for (int i = 0; i < length; i++) piu.push_back(m_.readByte(real + i));
            const CommLinkSend sent = l.backend->sendPiu(piu);
            if (sent == CommLinkSend::Busy) {
                l.peer.setWriteBlocked(true);
                break;
            }
            completeLater(l, p.iob, sent == CommLinkSend::Accepted ? kGood : kLineNotAvailable,
                          fmt::format("held PIU of {} byte(s): {}", piu.size(), commLinkSendName(sent)));
            posted = true;
        }
        return;
    }
    default:
        break;
    }
    if (!l.enabled) return;
    switch (e.kind) {
    case CommLinkEventKind::XidReceived:
        if (l.primary) {
            // A good activate-station response: the pending XID completes
            // (10), and the XID is posted as a read.
            if (Pending* p = findPending(l, kOpXid)) {
                completeLater(l, p->iob, kGood, "XID answered");
                l.receivedXid.clear();   // a newer XID answers it
                posted = true;
            } else if (!e.response && l.xidSent && l.station != Station::Contacted) {
                // An SDLC secondary only ever answers, but a partner on a
                // combined (LLC) station sends its own XID command too,
                // after it has answered the guest's.  The link answers it
                // with the station's XID, as it does for a secondary, and
                // keeps it as the answer to the guest's next XID: one read
                // per XID the guest sends, and no second XID command on
                // the circuit that the partner has no reason to answer.
                // A partner that speaks first has not had the station's
                // XID yet: its command reaches the guest, whose XID then
                // goes out.
                l.backend->sendXid(l.localXid, true, e.pollFinal);
                l.receivedXid = e.data;
                trace_.comm("line {}: the partner's XID command answered by the link; held for the next send XID",
                            l.number);
                break;
            }
            queueInbound(l, kXidBuffer, kXidNull, e.data);
        } else if (l.station == Station::AwaitingContact) {
            // The IOP answers a primary's XID commands with the station's
            // own XID, without the guest.  The guest sees the primary's
            // last XID only once contact completes (below).
            if (!e.response) l.backend->sendXid(l.localXid, true, e.pollFinal);
            l.receivedXid = e.data;
        }
        break;
    case CommLinkEventKind::TestReceived:
        if (!e.response) {
            // The IOP answers a TEST command itself.
            l.backend->sendTest(e.data, true, e.pollFinal);
            return;
        }
        if (Pending* p = findPending(l, kOpTest)) {
            // A TEST response while TEST is pending: the TEST completes (10),
            // and the response is posted as a read.
            completeLater(l, p->iob, kGood, "TEST answered");
            posted = true;
            queueInbound(l, kTestBuffer, kTestResponse, e.data);
        }
        break;
    case CommLinkEventKind::ContactReceived:
        l.peer.setPartnerReady(true);
        if (l.primary) {
            if (Pending* p = findPending(l, kOpSnrm)) {
                l.station = Station::Contacted;
                completeLater(l, p->iob, kGood, "SNRM answered: the partner's link is ready (data state)");
                posted = true;
            }
        } else if (l.station == Station::AwaitingContact) {
            // The activate-station response comes after contact, carrying
            // the primary's XID: the secondary station machine copies the
            // received XID and posts it (an XID read block, 18 on a type-2
            // line), then the SNRM (16).
            // The IOP answers UA.
            l.backend->contact();
            l.station = Station::Contacted;
            queueInbound(l, kXidBuffer, kXidFormat, l.receivedXid);
            l.receivedXid.clear();
            queueInbound(l, kNoBuffer, kSnrmReceived, {});
        }
        break;
    case CommLinkEventKind::PiuReceived:
        if (l.station == Station::Contacted) queueInbound(l, kData, kGood, e.data);
        else trace_.comm("line {}: PIU from the partner before contact; discarded", l.number);
        break;
    case CommLinkEventKind::Disconnected:
        l.receivedXid.clear();
        l.xidSent = false;
        if (l.station == Station::Contacted) {
            // The partner ended the call.  A primary posts the RD
            // (14) and the station waits for the guest's disconnect,
            // which is then good at once.  A secondary posts the DISC
            // (15), ends the pending writes with 41, cleans the station
            // up and makes it inactive until the next enable.
            l.peer.setPartnerReady(false);
            if (l.primary) {
                l.station = Station::AwaitingDisconnect;
                queueInbound(l, kNoBuffer, kRequestDisconnect, {});
            } else {
                l.station = Station::Inactive;
                std::vector<Pending> pending = l.pending;
                for (const Pending& p : pending)
                    if (p.op == kOpWrite) completeLater(l, p.iob, kRejected, "DISC received");
                queueInbound(l, kNoBuffer, kDisc, {});
            }
        }
        l.peer.setPartnerReady(false);
        announce(l, "ended", "call ended" + (e.detail.empty() ? std::string() : ": " + e.detail));
        break;
    default:
        break;
    }
}

bool CommLines::expireTimers(Line& l)
{
    const long long t = now();
    bool posted = false;
    for (Pending& p : l.pending) {
        if (p.retryAt < 0 || p.retryAt > t || p.deadline <= t || !l.backend) continue;
        p.retryAt = -1;
        if (p.op == kOpXid && l.receivedXid.empty()) {
            trace_.comm("line {}: XID not delivered; the IOP sends it again", l.number);
            l.backend->sendXid(l.localXid, false, true);
            l.xidSent = true;
        } else if (p.op == kOpTest) {
            trace_.comm("line {}: TEST not delivered; the IOP sends it again", l.number);
            l.backend->sendTest(p.data, false, true);
        }
    }
    if (l.silentUntil >= 0 && l.silentUntil <= t) {
        stationLost(l, l.primary ? "no answer to the polls after the IOP's retries: the line or modem is gone"
                                 : "not polled within the inactivity timer: the line or modem is gone",
                    true);
        posted = true;
    }
    std::vector<Pending> pending = l.pending;
    for (const Pending& p : pending) {
        if (p.waitsForever || p.deadline < 0 || p.deadline > t) continue;
        if (l.backend && !l.linkReady) {
            // The retries ran out with no connection to the concentrator at
            // all: the line, not the partner, is down, as with a modem
            // that has no carrier.  A line inop while the station is being
            // activated completes the XID or SNRM with the IOP's line-inop
            // code, not 21 (the primary station machine, on a line inop
            // while the station is being activated, completes the SNRM or
            // XID with the message's +91, then makes the station inactive).
            // That code is taken to be 81, as the permanent error read's
            // [inferred]; SSP answers it with SYS-8457, "Connection
            // failure", and may be told to retry.
            const char* frame = "TEST";
            if (p.op == kOpXid)
                frame = "XID";
            else if (p.op == kOpSnrm)
                frame = "SNRM";
            completeLater(l, p.iob, kPermanentError,
                          fmt::format("no {} delivered: the link to the concentrator is down; line inoperative",
                                      frame));
            posted = true;
            continue;
        }
        const char* why = "no TEST response after the IOP's retries";
        if (p.op == kOpXid)
            why = "no XID response after the IOP's retries";
        else if (p.op == kOpSnrm)
            why = "no UA after the IOP's retries";
        completeLater(l, p.iob, kTimeout, why);
        posted = true;
    }
    return posted;
}

bool CommLines::service()
{
    rung_->store(false);
    bool posted = false;
    for (auto& [number, lp] : lines_) {
        Line& l = *lp;
        if (adapter_ == Adapter::Mlca) {
            if (l.backend) {
                for (;;) {
                    // Hold the partner's PIUs off while no receive IOB is
                    // free for them.
                    // A primary guest takes them when it polls.
                    const bool room = l.primary ? l.peer.waitingPius() < 8
                                                : mlcaFreeReceives(l) > static_cast<int>(l.peer.toGuest().size());
                    CommLinkEvent e;
                    if (!l.backend->pollEvent(e, room)) break;
                    if (!mlcaTakeEvent(l, e)) takeEvent(l, e, posted);
                }
            }
            posted = mlcaService(l) || posted;
            continue;
        }
        if (l.backend) {
            for (;;) {
                // Hold the partner's PIUs off while no data block is free
                // for them.
                int freeData = 0, queuedData = 0;
                for (const ReadBlock& r : l.pool)
                    if (!r.held && r.cls == kData) freeData++;
                for (const Inbound& in : l.inbound)
                    if (in.cls == kData) queuedData++;
                CommLinkEvent e;
                if (!l.backend->pollEvent(e, freeData > queuedData)) break;
                takeEvent(l, e, posted);
            }
        }
        if (l.primary && !l.receivedXid.empty())
            if (Pending* p = findPending(l, kOpXid)) {
                completeLater(l, p->iob, kGood, "XID answered by the partner's held XID command");
                queueInbound(l, kXidBuffer, kXidNull, l.receivedXid);
                l.receivedXid.clear();
                posted = true;
            }
        if (l.carwReleaseReturned) posted = finishCarwRelease(l) || posted;
        if (l.carwReturned) posted = finishCarw(l) || posted;
        posted = expireTimers(l) || posted;
        posted = deliverInbound(l) || posted;
    }
    return posted;
}

bool CommLines::workPending() const
{
    if (rung_->load()) return true;
    const long long t = now();
    for (const auto& [number, l] : lines_) {
        if (l->carwReturned || l->carwReleaseReturned) return true;
        const long long m = mlcaNextDeadline(*l);
        if (m >= 0 && m <= t) return true;
        for (const MlcaHeld& h : l->mlcaQueue)
            if (h.due >= 0 && h.due <= t) return true;
        for (const Pending& p : l->pending)
            if (!p.waitsForever && p.deadline >= 0 && p.deadline <= t) return true;
        if (l->silentUntil >= 0 && l->silentUntil <= t) return true;
        for (const Pending& p : l->pending)
            if (p.retryAt >= 0 && p.retryAt <= t) return true;
    }
    return false;
}

int CommLines::millisecondsUntilNextTimer() const
{
    long long next = -1;
    for (const auto& [number, l] : lines_) {
        for (const Pending& p : l->pending)
            if (!p.waitsForever && p.deadline >= 0 && (next < 0 || p.deadline < next)) next = p.deadline;
        if (l->silentUntil >= 0 && (next < 0 || l->silentUntil < next)) next = l->silentUntil;
        for (const Pending& p : l->pending)
            if (p.retryAt >= 0 && (next < 0 || p.retryAt < next)) next = p.retryAt;
        const long long m = mlcaNextDeadline(*l);
        if (m >= 0 && (next < 0 || m < next)) next = m;
        for (const MlcaHeld& h : l->mlcaQueue)
            if (h.due >= 0 && (next < 0 || h.due < next)) next = h.due;
    }
    if (next < 0) return -1;
    const long long t = now();
    if (next <= t) return 0;
    return static_cast<int>(std::min<long long>((next - t + 999999) / 1000000, 1LL << 30));
}

std::string CommLines::describe() const
{
    std::string s;
    if (lines_.empty()) return "communications: no lines\n";
    const auto stationName = [](const auto& line) -> const char* {
        switch (line.station) {
        case Station::Inactive: return "inactive";
        case Station::AwaitingContact: return line.primary ? "not opened" : "awaiting contact";
        case Station::Open: return "open, not contacted";
        case Station::AwaitingDisconnect: return "waiting for disconnect";
        case Station::Contacted: break;
        }
        return "contacted";
    };
    for (const auto& [number, l] : lines_) {
        const char* station = stationName(*l);
        int held = 0;
        for (const ReadBlock& r : l->pool) held += r.held ? 1 : 0;
        if (adapter_ == Adapter::Mlca) {
            s += mlcaDescribe(*l);
        } else {
            s += fmt::format("line{}: {}, {}, {} station {:02X} {}, owner task {:04X}, {} read block(s) ({} with the "
                             "guest), {} request(s) pending, {} inbound queued\n",
                             number, l->open ? "open" : "not open", l->enabled ? "enabled" : "not enabled",
                             l->primary ? "primary" : "secondary", l->stationAddress, station, l->owner,
                             l->pool.size(), held, l->pending.size(), l->inbound.size());
        }
        if (l->carwRelease != 0)
            s += fmt::format("  closing: #CARW {} releasing the line descriptor (parameter block {:06X})\n",
                             l->carwReleaseReturned ? "returned" : "running", l->carwRelease);
        if (l->carwLineOpen != 0 && l->carwBlock == 0)
            s += fmt::format("  opening: PL {:06X} waits for the release\n", l->carwLineOpen);
        else if (l->carwLineOpen != 0)
            s += fmt::format("  opening: #CARW {} (PL {:06X}, parameter block {:06X})\n",
                             l->carwReturned ? "returned" : "running", l->carwLineOpen, l->carwBlock);
        if (l->descriptor != 0) s += fmt::format("  line descriptor {:06X}\n", l->descriptor);
        if (l->backend) {
            const CommLinkStatus st = l->backend->status();
            s += fmt::format("  {}: {}{}{}; PIUs out {} in {}, bytes out {} in {}\n", l->backend->name(), st.state,
                             st.localCp.empty() ? std::string() : ", CP " + st.localCp,
                             st.partner.empty() ? std::string() : ", partner " + st.partner, st.piusSent,
                             st.piusReceived, st.bytesSent, st.bytesReceived);
        } else {
            s += "  nothing connected\n";
        }
    }
    return s;
}

// ---- snapshots ---------------------------------------------------------------

std::vector<int> CommLines::capture() const
{
    std::vector<int> v;
    const long long t = now();
    v.push_back(static_cast<int>(lines_.size()));
    for (const auto& [number, l] : lines_) {
        v.push_back(number);
        v.push_back(l->open ? 1 : 0);
        v.push_back(l->enabled ? 1 : 0);
        v.push_back(l->primary ? 1 : 0);
        v.push_back(static_cast<int>(l->station));
        v.push_back(l->stationAddress);
        v.push_back(l->owner);
        v.push_back(l->carwLineOpen);
        v.push_back(l->carwBlock);
        v.push_back(l->carwReturned ? 1 : 0);
        // Snapshot version 39: the descriptor and a release in progress.
        v.push_back(l->descriptor);
        v.push_back(l->carwRelease);
        v.push_back(l->carwReleaseReturned ? 1 : 0);
        v.push_back(static_cast<int>(l->templateBytes.size()));
        for (uint8_t b : l->templateBytes) v.push_back(b);
        v.push_back(static_cast<int>(l->pool.size()));
        for (const ReadBlock& r : l->pool) {
            v.push_back(r.iob);
            v.push_back(r.bufferBytes);
            v.push_back(r.cls);
            v.push_back(r.held ? 1 : 0);
        }
        v.push_back(static_cast<int>(l->localXid.size()));
        for (uint8_t b : l->localXid) v.push_back(b);
        v.push_back(static_cast<int>(l->pending.size()));
        for (const Pending& p : l->pending) {
            v.push_back(p.iob);
            v.push_back(p.op);
            v.push_back(p.deadline < 0 ? -1 : static_cast<int>(std::max<long long>(0, (p.deadline - t) / 1000000)));
            v.push_back(p.waitsForever ? 1 : 0);
        }
        v.push_back(static_cast<int>(l->inbound.size()));
        for (const Inbound& in : l->inbound) {
            v.push_back(in.cls);
            v.push_back(in.status);
            v.push_back(in.exception);
            v.push_back(static_cast<int>(in.data.size()));
            for (uint8_t b : in.data) v.push_back(b);
        }
    }
    // The MLCA form's state follows (snapshot version 38).
    mlcaCapture(v);
    return v;
}

bool CommLines::restore(const std::vector<int>& v, std::string& failure)
{
    std::size_t at = 0;
    auto next = [&](int lo, int hi, int& out) {
        if (at >= v.size() || v[at] < lo || v[at] > hi) return false;
        out = v[at++];
        return true;
    };
    auto bytes = [&](std::vector<uint8_t>& out, int max) {
        int n = 0;
        if (!next(0, max, n)) return false;
        out.clear();
        for (int i = 0; i < n; i++) {
            int b = 0;
            if (!next(0, 255, b)) return false;
            out.push_back(static_cast<uint8_t>(b));
        }
        return true;
    };
    failure = "malformed communications line state";
    if (v.empty()) {
        // A snapshot of a machine whose lines were never used.
        for (auto& [number, l] : lines_) terminate(*l, true);
        failure.clear();
        return true;
    }
    int count = 0;
    if (!next(0, 64, count)) return false;
    const long long t = now();
    for (int i = 0; i < count; i++) {
        int number = 0, open = 0, enabled = 0, primary = 0, station = 0, address = 0, owner = 0, n = 0;
        int carwLineOpen = 0, carwBlock = 0, carwReturned = 0, descriptor = 0, carwRelease = 0, releaseReturned = 0;
        if (!next(1, 15, number) || !next(0, 1, open) || !next(0, 1, enabled) || !next(0, 1, primary) ||
            !next(0, 4, station) || !next(0, 255, address) || !next(0, 0xFFFF, owner) ||
            !next(0, m_.backingBytes() - 1, carwLineOpen) || !next(0, m_.backingBytes() - 1, carwBlock) ||
            !next(0, 1, carwReturned) || !next(0, m_.backingBytes() - 1, descriptor) ||
            !next(0, m_.backingBytes() - 1, carwRelease) || !next(0, 1, releaseReturned))
            return false;
        Line* l = line(number);
        if (l == nullptr) {
            failure = fmt::format("the snapshot has communications line {}, which this machine does not", number);
            return false;
        }
        l->open = open != 0;
        l->enabled = enabled != 0;
        l->primary = primary != 0;
        l->station = static_cast<Station>(station);
        l->stationAddress = static_cast<uint8_t>(address);
        l->owner = owner;
        l->carwLineOpen = carwLineOpen;
        l->carwBlock = carwBlock;
        l->carwReturned = carwReturned != 0;
        l->descriptor = descriptor;
        l->carwRelease = carwRelease;
        l->carwReleaseReturned = releaseReturned != 0;
        if (!bytes(l->templateBytes, 64)) return false;
        if (!next(0, 4096, n)) return false;
        l->pool.clear();
        for (int k = 0; k < n; k++) {
            ReadBlock r;
            int cls = 0, held = 0;
            if (!next(1, m_.backingBytes() - 1, r.iob) || !next(0, 65536, r.bufferBytes) || !next(1, 4, cls) ||
                !next(0, 1, held))
                return false;
            r.cls = static_cast<uint8_t>(cls);
            r.held = held != 0;
            l->pool.push_back(r);
        }
        if (!bytes(l->localXid, 65536)) return false;
        if (!next(0, 4096, n)) return false;
        l->pending.clear();
        for (int k = 0; k < n; k++) {
            Pending p;
            int op = 0, ms = 0, forever = 0;
            if (!next(1, m_.backingBytes() - 1, p.iob) || !next(0, 255, op) || !next(-1, 1 << 30, ms) ||
                !next(0, 1, forever))
                return false;
            p.op = static_cast<uint8_t>(op);
            p.deadline = ms < 0 ? -1 : t + static_cast<long long>(ms) * 1000000;
            p.waitsForever = forever != 0;
            l->pending.push_back(p);
        }
        if (!next(0, 4096, n)) return false;
        l->inbound.clear();
        for (int k = 0; k < n; k++) {
            Inbound in;
            int cls = 0, status = 0, exception = 0;
            if (!next(1, 4, cls) || !next(0, 255, status) || !next(0, 255, exception) || !bytes(in.data, 65536))
                return false;
            in.cls = static_cast<uint8_t>(cls);
            in.status = static_cast<uint8_t>(status);
            in.exception = static_cast<uint8_t>(exception);
            l->inbound.push_back(std::move(in));
        }
        // A link is host state: it starts afresh, and a call that was up
        // when the snapshot was taken is not resumed.
        if (l->backend && l->open) {
            l->linkReady = false;
            l->peer.setPartnerReady(false);
            l->backend->enable();
            stationLost(*l, "restored from a snapshot; calls are not resumed");
        }
    }
    if (at < v.size() && !mlcaRestore(v, at, failure)) return false;
    if (at != v.size()) return false;
    failure.clear();
    return true;
}

}  // namespace sim36::devices
