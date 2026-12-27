#include "Processors/Microcode/PanelCard.h"

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

// About one millisecond of the card's processor (machine cycles).
constexpr uint64_t kMs = 1000;

bool oddOnes(uint8_t v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (v & 1) != 0;
}

// The interface carries odd parity: the parity bit is set for a byte with
// an even number of ones.
uint8_t parityBits(uint8_t low, uint8_t high)
{
    return static_cast<uint8_t>((oddOnes(low) ? 0 : 1) | (oddOnes(high) ? 0 : 2));
}

// External addresses of the card's registers.
constexpr uint16_t kDataLow = 0x6000, kDataHigh = 0x6001, kParity = 0x6002, kCommand = 0x6003, kStrobe = 0x6004,
                   kLights = 0x6005, kReset = 0x6006, kPower = 0x6007, kSegments = 0x6008;

// Service interface commands (written to the command register, executed by
// a write to the strobe register).
enum : uint8_t {
    kIdle = 0x30, kStart = 0x31, kQuiesce = 0x33, kResetCsp = 0x34, kStop = 0x35, kSenseChannelError = 0x36,
    kSenseCondition = 0x37, kSetMachineCheck = 0x38, kStep = 0x39, kSenseRunControl = 0x2A,
    kLoadData = 0x2B, kLoadOperation = 0x2C, kLoadAddress = 0x2D, kExecuteWithData = 0x2E,
    kExecuteResult = 0x3C, kExecute = 0x3E, kSenseData = 0x3F, kWrap = 0x0B,
};

}  // namespace

PanelCard::PanelCard(PanelCardHost& host, std::vector<uint8_t> program, std::vector<uint8_t> ros)
    : host_(host), program_(std::move(program)), ros_(std::move(ros)), cpu_(*this)
{
    program_.resize(0x2000, 0xFF);
    ros_.resize(0x2000, 0xFF);
}

// ---- the processor's buses -----------------------------------------------------

uint8_t PanelCard::code(uint16_t addr)
{
    addr &= 0x3FFF;
    return addr < 0x2000 ? program_[addr] : ros_[addr - 0x2000];
}

uint8_t PanelCard::readExternal(uint16_t addr)
{
    const bool wrap = cmd_ == kWrap;
    switch (addr) {
    case kDataLow: return wrap ? out_[0] : in_[0];
    case kDataHigh: return wrap ? out_[1] : in_[1];
    case kParity: return wrap ? static_cast<uint8_t>(out_[2] & 0x03) : in_[2];
    case kCommand: {
        const uint8_t level = interfaceCheck_ ? 1 : static_cast<uint8_t>(host_.levelCode() & 7);
        const bool check = interfaceCheck_ || host_.hardwareCheck();
        return static_cast<uint8_t>(level | 0x08 | (check ? 0x20 : 0));
    }
    case kStrobe: return static_cast<uint8_t>(0x01 | (parityError_ ? 0 : 0x02));
    case kLights:
        // Bit 7 reads the segment latch's top bit back, inverted; bits 0-6
        // are the communications lines' status (no lines here).
        return static_cast<uint8_t>((segmentLatch_ & 0x80) ? 0x00 : 0x80);
    default: return 0xFF;
    }
}

void PanelCard::writeExternal(uint16_t addr, uint8_t value)
{
    switch (addr) {
    case kDataLow: out_[0] = value; break;
    case kDataHigh: out_[1] = value; break;
    case kParity: out_[2] = value; break;
    case kCommand:
        // A command written while the strobe is still up runs at once.
        cmd_ = value;
        if (strobe_ != 0 && (cmd_ & 0x20) != 0) command(cmd_);
        break;
    case kStrobe:
        strobe_ = value;
        if (value != 0 && (cmd_ & 0x20) != 0) command(cmd_);
        break;
    case kLights: lights_ = value & 0x07; break;
    case kReset:
        if (value & 0x01) parityError_ = false;
        break;
    case kPower: {
        const uint8_t rising = static_cast<uint8_t>(value & ~powerControl_);
        powerControl_ = value;
        if (rising & 0x02) {   // system reset
            lastActivity_ = cpu_.cycles();
            host_.resetCsp();
            interfaceCheck_ = false;
            compareOccurred_ = false;
            serviceStop_ = false;
            latch2A_.reset();
            stop();
        }
        if (rising & 0x01) {   // power off
            powerOff_ = true;
            stop();
        }
        break;
    }
    case kSegments: segmentLatch_ = value; break;
    default: break;
    }
}

uint8_t PanelCard::portPins(int port)
{
    if (port != 3) return 0xFF;
    uint8_t pins = 0xFF;
    if (!stopped_) pins &= static_cast<uint8_t>(~0x04);   // P3.2: the CSP is stopped
    if (service_) pins &= static_cast<uint8_t>(~0x08);    // P3.3: the security switch in Service
    if (heldKey_ >= 0 && heldKey_ == ((p1_ >> 3) & 0x07)) pins &= static_cast<uint8_t>(~0x10);   // P3.4: key line
    return pins;
}

void PanelCard::portWritten(int port, uint8_t latch)
{
    if (port != 1) return;
    p1_ = latch;
    const int digit = latch & 0x07;
    if (digit <= 4) segments_[static_cast<std::size_t>(digit)] = segmentLatch_;
}

// ---- the service interface -------------------------------------------------------

bool PanelCard::parityGood() const { return (out_[2] & 0x03) == parityBits(out_[0], out_[1]); }

void PanelCard::setDataIn(uint16_t v)
{
    in_[0] = static_cast<uint8_t>(v);
    in_[1] = static_cast<uint8_t>(v >> 8);
    in_[2] = parityBits(in_[0], in_[1]);
}

uint16_t PanelCard::readLsr(uint8_t n)
{
    n &= 0x3F;
    if (n == 0x2A && latch2A_) return *latch2A_;
    return host_.lsr(n);
}

void PanelCard::stop()
{
    stopped_ = true;
    if (!busy_) host_.hold();
}

void PanelCard::start()
{
    stopped_ = false;
    serviceStop_ = false;
    latch2A_.reset();
    started_ = true;
    if (!busy_) host_.release();
}

void PanelCard::command(uint8_t c)
{
    lastActivity_ = cpu_.cycles();
    auto both = [](uint8_t b) { return static_cast<uint16_t>(b << 8 | b); };
    switch (c) {
    case kIdle: break;
    case kStart: start(); break;
    case kStop: stop(); break;
    case kResetCsp:
        host_.resetCsp();
        interfaceCheck_ = false;
        compareOccurred_ = false;
        serviceStop_ = false;
        latch2A_.reset();
        stop();
        break;
    case kQuiesce: {
        uint8_t peb = host_.processorErrorByte();
        if (interfaceCheck_) peb |= 0x08;
        setDataIn(both(peb));
        break;
    }
    case kSenseChannelError: setDataIn(both(host_.channelErrorByte())); break;
    case kSenseCondition: setDataIn(both(host_.conditionRegister())); break;
    case kSetMachineCheck: host_.setMachineCheck(); break;
    case kStep:
        if (stopped_ && !busy_) {
            busy_ = true;
            host_.stepCsp();
            busy_ = false;
        }
        break;
    case kSenseRunControl: {
        const uint8_t rcb = static_cast<uint8_t>(rcbControl_ | (compareOccurred_ ? 0x10 : 0) | (serviceStop_ ? 0x02 : 0));
        setDataIn(both(rcb));
        break;
    }
    case kLoadData:
    case kLoadOperation:
    case kLoadAddress:
    case kExecuteWithData:
        if (!parityGood()) {
            // Bad parity on data written to the CSP: refused, the parity
            // latch set and the interface's check raised.
            parityError_ = true;
            interfaceCheck_ = true;
            break;
        }
        if (c == kLoadData) sdr_ = dataOut();
        else if (c == kLoadOperation) mor_ = dataOut();
        else if (c == kLoadAddress) sar_ = dataOut();
        else {
            sdr_ = dataOut();
            executeMor(false);
        }
        break;
    case kExecute: executeMor(false); break;
    case kExecuteResult:
        executeMor(true);
        break;
    case kSenseData: setDataIn(sdr_); break;
    default: break;
    }
}

// The maintenance operation the operation register names, on the storage
// data register (and the storage address register).  These are the
// operations the panel program uses (docs/hardware-csp.md section 18.10).
void PanelCard::executeMor(bool withResult)
{
    lastActivity_ = cpu_.cycles();
    const uint8_t hi = static_cast<uint8_t>(mor_ >> 8);
    const uint8_t lo = static_cast<uint8_t>(mor_);
    const uint8_t n = lo & 0x3F;
    const bool read = (lo & 0x40) != 0;
    const bool reg = (lo & 0x80) != 0;
    auto both = [](uint8_t b) { return static_cast<uint16_t>(b << 8 | b); };
    switch (hi) {
    case 0x03:
        if (reg) {
            if (read) sdr_ = readLsr(n);
            else host_.setLsr(n, sdr_);
        } else {
            // Control storage at the address in LSR n, which steps on.
            const uint16_t at = host_.lsr(n);
            if (read) sdr_ = host_.controlStore(at);
            else host_.setControlStore(at, sdr_);
            host_.setLsr(n, static_cast<uint16_t>(at + 1));
        }
        break;
    case 0x02:
    case 0x0A: {
        // One byte of an LSR: 02 the high byte, 0A the low byte.  This is
        // how the program answers a processor sense.
        const uint8_t b = static_cast<uint8_t>(sdr_ & 0xFF);
        if (busy_ && serviceStop_ && !captured_) {
            captured_ = b;
            break;
        }
        const uint16_t v = host_.lsr(n);
        host_.setLsr(n, hi == 0x02 ? static_cast<uint16_t>((v & 0x00FF) | (b << 8))
                                   : static_cast<uint16_t>((v & 0xFF00) | b));
        break;
    }
    case 0x07:
        if (read) sdr_ = host_.controlStore(sar_);
        else host_.setControlStore(sar_, sdr_);
        break;
    case 0x0B:
        if (lo == 0x81) {
            rcbControl_ = static_cast<uint8_t>(sdr_ & 0xE0);
            compareOccurred_ = false;
            host_.setAddressCompare((rcbControl_ & 0x40) != 0, compare_);
        } else if (lo == 0x82) {
            compare_ = sdr_;
            if (rcbControl_ & 0x40) host_.setAddressCompare(true, compare_);
        } else if (lo == 0xC2) {
            latch2A_ = both(host_.interruptLevelBackup());
        }
        break;
    case 0x0F:
        if (lo == 0x41) sdr_ = both(host_.storageErrorByte());
        break;
    case 0x05:
        if (read) sdr_ = both(host_.mspRegister(sar_));
        break;
    default: break;
    }
    if (withResult) setDataIn(sdr_);
}

// ---- running the program ----------------------------------------------------------

void PanelCard::runFor(uint64_t cycles) { cpu_.run(cycles); }

void PanelCard::runUntilQuiet(uint64_t minCycles, uint64_t quietCycles, uint64_t cap)
{
    const uint64_t begin = cpu_.cycles();
    while (true) {
        cpu_.run(kMs);
        const uint64_t now = cpu_.cycles();
        if (now - begin >= cap) return;
        if (now - begin >= minCycles && now - lastActivity_ >= quietCycles) return;
    }
}

void PanelCard::powerOn(bool serviceSwitch)
{
    service_ = serviceSwitch;
    heldKey_ = -1;
    stopped_ = true;
    powerOff_ = false;
    cpu_.reset();
    lastActivity_ = 0;
    // The self test, the ROS check and, with the switch at Normal, the
    // power-on IPL: up to a few seconds of the card's time.
    runUntilQuiet(500 * kMs, 100 * kMs, 6000 * kMs);
}

void PanelCard::setServiceSwitch(bool service)
{
    service_ = service;
    runUntilQuiet(40 * kMs, 30 * kMs, 3000 * kMs);
}

void PanelCard::press(Key key)
{
    // Held for 50 ms, as a finger would; after the release the program
    // ignores the keys while it shows the function digit's acknowledgement,
    // so the next key waits at least 150 ms.
    heldKey_ = key;
    runFor(50 * kMs);
    heldKey_ = -1;
    runUntilQuiet(150 * kMs, 30 * kMs, 6000 * kMs);
}

void PanelCard::settle(int ms) { runUntilQuiet(static_cast<uint64_t>(ms) * kMs, 30 * kMs, 6000 * kMs); }

PanelCard::Answer PanelCard::serviceRequest(uint16_t instruction)
{
    Answer a;
    stopped_ = true;
    serviceStop_ = true;
    latch2A_ = instruction;
    if (busy_) return a;   // answered after the card's own step
    busy_ = true;
    started_ = false;
    captured_.reset();
    lastActivity_ = cpu_.cycles();
    const uint64_t begin = cpu_.cycles();
    while (!started_) {
        cpu_.run(200);
        const uint64_t now = cpu_.cycles();
        if (now - begin >= 1000 * kMs || now - lastActivity_ >= 30 * kMs) break;
    }
    busy_ = false;
    a.resumed = started_;
    a.value = captured_;
    captured_.reset();
    return a;
}

bool PanelCard::cspStopped(int breakAt, bool checkHalt)
{
    bool mine = false;
    if (breakAt >= 0 && (rcbControl_ & 0x40) && static_cast<uint16_t>(breakAt) == compare_) {
        stopped_ = true;
        compareOccurred_ = true;
        mine = true;
        settle(10);
    }
    if (checkHalt && !haltNoticed_) {
        haltNoticed_ = true;
        stopped_ = true;
        serviceStop_ = true;
        latch2A_ = 0xBEA3;   // processor load E,3: the processor check halt
        settle(10);
    }
    return mine;
}

std::optional<uint16_t> PanelCard::addressCompare() const
{
    if (rcbControl_ & 0x40) return compare_;
    return std::nullopt;
}

// ---- the display ------------------------------------------------------------------

char PanelCard::decode(uint8_t s)
{
    // Segments a-g on bits 0-6, lit when the bit is 0.
    const uint8_t lit = static_cast<uint8_t>(~s & 0x7F);
    switch (lit) {
    case 0x00: return ' ';
    case 0x3F: return '0';
    case 0x06: return '1';
    case 0x5B: return '2';
    case 0x4F: return '3';
    case 0x66: return '4';
    case 0x6D: return '5';
    case 0x7D: return '6';
    case 0x07: return '7';
    case 0x7F: return '8';
    case 0x6F: return '9';
    case 0x77: return 'A';
    case 0x7C: return 'B';
    case 0x39: return 'C';
    case 0x5E: return 'D';
    case 0x79: return 'E';
    case 0x71: return 'F';
    case 0x08: return '_';
    case 0x01: return '~';
    case 0x09: return '=';
    case 0x40: return '-';
    default: return '?';
    }
}

std::string PanelCard::display() const
{
    std::string s;
    for (int i = 3; i >= 0; --i) s.push_back(decode(segments_[static_cast<std::size_t>(i)]));
    return s;
}

int PanelCard::function() const
{
    const char c = functionDigit();
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string PanelCard::describe() const
{
    std::string out = fmt::format("panel (card program running): function display {}  4-character display [{}]  "
                                  "Output Display light {}\n",
                                  functionDigit(), display(), outputDisplayLight() ? "on" : "off");
    out += fmt::format("security switch {}  lights: console={} program={} processor={}  CSP {}",
                       service_ ? "Service" : "Normal", consoleLight() ? "on" : "off", programLight() ? "on" : "off",
                       processorLight() ? "on" : "off", stopped_ ? "stopped by the panel" : "running");
    if (auto ac = addressCompare()) out += fmt::format("  address compare at {:04X}", *ac);
    if (powerOff_) out += "  power off requested";
    return out;
}

// ---- checkpoint --------------------------------------------------------------------

void PanelCard::checkpoint(CspArchive& a)
{
    a.section("panel card");
    a.io(cpu_.internalRam());
    a.io(cpu_.sfrSpace());
    uint16_t pc = cpu_.pc();
    a.io(pc);
    cpu_.setPc(pc);
    uint64_t cycles = cpu_.cycles();
    a.io(cycles);
    cpu_.setCycles(cycles);
    a.io(lastActivity_);
    a.io(heldKey_);
    Mcs51Core::Hidden& h = cpu_.hidden();
    a.io(h.inService);
    a.io(h.blockOne);
    a.io(h.txData);
    a.io(h.txNinth);
    a.io(h.txRemaining);
    a.io(h.baudAccum);
    a.io(h.lastInt0);
    a.io(h.lastInt1);
    a.io(h.lastT0);
    a.io(h.lastT1);
    a.io(service_);
    a.io(p1_);
    a.io(segmentLatch_);
    a.io(segments_);
    a.io(lights_);
    a.io(powerControl_);
    a.io(powerOff_);
    a.io(out_);
    a.io(in_);
    a.io(cmd_);
    a.io(strobe_);
    a.io(mor_);
    a.io(sar_);
    a.io(sdr_);
    a.io(rcbControl_);
    a.io(compareOccurred_);
    a.io(serviceStop_);
    a.io(compare_);
    a.io(stopped_);
    a.io(parityError_);
    a.io(interfaceCheck_);
    bool has2A = latch2A_.has_value();
    uint16_t v2A = latch2A_.value_or(0);
    a.io(has2A);
    a.io(v2A);
    if (a.loading()) latch2A_ = has2A ? std::optional<uint16_t>(v2A) : std::nullopt;
    a.io(haltNoticed_);
}

bool PanelCard::selectFunction(int fn)
{
    for (int i = 0; i < 16 && function() != fn; ++i) press(SelectFunction);
    return function() == fn;
}

bool PanelCard::keyDigits(uint16_t value)
{
    auto digit = [this](int d) {
        const char c = display()[static_cast<std::size_t>(3 - d)];
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    bool ok = true;
    for (int d = 0; d < 4; ++d) {
        const int want = (value >> (4 * d)) & 0xF;
        // A digit the function does not show (C keys two) can only be zero.
        if (digit(d) < 0 && want == 0) continue;
        for (int i = 0; i < 17 && digit(d) != want; ++i) press(static_cast<Key>(Input0 + d));
        ok = ok && digit(d) == want;
    }
    return ok;
}

}  // namespace sim36::processors::microcode
