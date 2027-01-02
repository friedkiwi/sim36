// Tests of the microcode CSP: the instruction set and the core (track A).
//
// The instruction vectors are synthetic: each is an encoding built from one
// rule of the research notes' instruction set chapter (rule ids I-nn,
// processor state P-nn), with a starting state and the state it must leave.
// They run on CspCore with small stand-ins for the MSP, the channel and
// processor control.  Vectors whose expected result belongs to processor
// control, the channel or the bridge are skipped here until the lead wires
// those parts to them ("needs <part>").  No IBM code.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/ServiceProcessor.h"

using namespace sim36::processors::microcode;

namespace {

std::string hx(unsigned v)
{
    std::ostringstream o;
    o << std::hex << v;
    return o.str();
}

// ---- stand-ins for the parts outside the core ----------------------------------

// Main storage as a flat 64K of bytes and the MSP register space as plain
// cells.  Addresses in `refuse` fail, as a protected ATR would.
class FakeMsp : public CspMspPort {
public:
    std::vector<uint8_t> main = std::vector<uint8_t>(0x10000, 0);
    std::map<uint16_t, uint8_t> registers;
    std::set<uint16_t> refuse;

    void mainStorageDataParityCheck(uint16_t a) override { parityChecks.push_back(a); }
    std::vector<uint16_t> parityChecks;   // the bytes stored with bad parity, in order
    uint8_t readMspRegister(uint16_t a) override { return registers[a]; }
    void writeMspRegister(uint16_t a, uint8_t v) override { registers[a] = v; }
    // A pair is (a, a - 1), the high byte at a.
    uint16_t readMspRegisterPair(uint16_t a) override
    {
        return static_cast<uint16_t>((registers[a] << 8) | registers[static_cast<uint16_t>(a - 1)]);
    }
    void writeMspRegisterPair(uint16_t a, uint16_t v) override
    {
        registers[a] = static_cast<uint8_t>(v >> 8);
        registers[static_cast<uint16_t>(a - 1)] = static_cast<uint8_t>(v);
    }
    bool readMain(uint16_t a, uint8_t& v) override
    {
        if (refuse.count(a) != 0) return false;
        v = main[a];
        return true;
    }
    bool writeMain(uint16_t a, uint8_t v) override
    {
        if (refuse.count(a) != 0) return false;
        main[a] = v;
        return true;
    }
};

// The channel: records every call.  Device 00 load modifier 7 / 2 set and
// reset the level 5 request, as the P3 channel does (P-23); the level tests
// need nothing more of it.  With `useSensed` the detail senses answer
// `sensed`.
class FakeIo : public CspIoPort {
public:
    explicit FakeIo(CspState& s) : s_(s) {}
    std::vector<std::string> log;
    uint8_t senseValue = 0;
    CspSensed sensed;
    bool useSensed = false;
    bool condition = false;
    uint8_t storageByte = 0;   // what a device supplies to storage
    bool transfers = true;     // false: leaves the byte alone, as the channel itself does

    void ioLoad(uint8_t d, uint8_t m, uint8_t v) override
    {
        log.push_back("IOL " + hx(d) + " " + hx(m) + " " + hx(v));
        if (d == 0 && m == 7) s_.request[5] = true;
        if (d == 0 && m == 2) s_.request[5] = false;
    }
    uint8_t ioSense(uint8_t d, uint8_t m) override
    {
        log.push_back("IOS " + hx(d) + " " + hx(m));
        return senseValue;
    }
    void ioControlLoad(uint8_t d, uint8_t m, uint8_t v) override
    {
        log.push_back("IOCL " + hx(d) + " " + hx(m) + " " + hx(v));
    }
    uint8_t ioControlSense(uint8_t d, uint8_t m) override
    {
        log.push_back("IOCS " + hx(d) + " " + hx(m));
        return senseValue;
    }
    uint8_t senseInterruptLevelStatus(uint8_t a) override
    {
        log.push_back("SILSB " + hx(a));
        return senseValue;
    }
    bool ioCondition(uint8_t d, uint8_t m) override
    {
        log.push_back("COND " + hx(d) + " " + hx(m));
        return condition;
    }
    void ioStorage(uint8_t d, uint8_t m, bool toStorage, uint8_t& v) override
    {
        log.push_back(std::string(toStorage ? "IN " : "OUT ") + hx(d) + " " + hx(m) + " " + hx(v));
        if (toStorage && transfers) v = storageByte;
    }
    CspSensed ioSenseDetail(uint8_t d, uint8_t m) override
    {
        if (!useSensed) return CspIoPort::ioSenseDetail(d, m);
        log.push_back("IOSD " + hx(d) + " " + hx(m));
        return sensed;
    }
    CspSensed ioControlSenseDetail(uint8_t d, uint8_t m) override
    {
        if (!useSensed) return CspIoPort::ioControlSenseDetail(d, m);
        log.push_back("IOCSD " + hx(d) + " " + hx(m));
        return sensed;
    }

private:
    CspState& s_;
};

// Processor control: records loads and senses, and stands in for the few
// rows the level tests drive (E,5 / E,6 interrupts, F,9 / F,2 the
// machine-check latch, E,4 / E,7 checks, F,B, F,E wait).
class FakeProcessor : public CspProcessorPort {
public:
    explicit FakeProcessor(CspState& s) : s_(s) {}
    std::vector<std::string> log;
    uint8_t senseValue = 0;
    CspSensed sensed;
    bool useSensed = false;
    uint64_t advanced = 0;
    uint64_t raiseTimerAt = 0;   // raise the timer's interrupt at this tick

    void processorLoad(uint8_t m, uint8_t operand) override
    {
        log.push_back("MPLF " + hx(m) + " " + hx(operand));
        if (m == 0xE && operand == 0x5) {
            s_.enablePending = !s_.interruptsEnabled;
            s_.interruptsEnabled = true;
        }
        if (m == 0xE && operand == 0x6) s_.interruptsEnabled = false;
        if (m == 0xE && operand == 0x4) s_.checksEnabled = false;
        if (m == 0xE && operand == 0x7) s_.checksEnabled = true;
        if (m == 0xF && operand == 0x9) s_.machineCheckSetRequest = true;
        if (m == 0xF && operand == 0x2) s_.machineCheckResetRequest = true;
        if (m == 0xF && operand == 0xB) s_.baseDisplacementDisabled = true;
        if (m == 0xF && operand == 0xE) s_.stop = CspStop::Wait;
    }
    uint8_t processorSense(uint8_t m) override
    {
        log.push_back("MPS " + hx(m));
        return senseValue;
    }
    CspSensed processorSenseDetail(uint8_t m) override
    {
        if (!useSensed) return CspProcessorPort::processorSenseDetail(m);
        log.push_back("MPSD " + hx(m));
        return sensed;
    }
    void advance(uint64_t n) override
    {
        advanced += n;
        if (raiseTimerAt != 0 && advanced == raiseTimerAt) s_.timerLatch = true;
    }

private:
    CspState& s_;
};

// The MSP's run controls and register space as processor control sees
// them; the vectors never reach them.
class StubMspControl final : public CspMspControl {
public:
    uint8_t regs[0x200] = {};
    void resetMsp() override {}
    void startMsp() override {}
    void setStopLatch(bool) override {}
    void setTemporaryStopRequest(bool) override {}
    void setStepMode(bool) override {}
    uint8_t readRegister(uint16_t a) override { return regs[a & 0x1FF]; }
    void writeRegister(uint16_t a, uint8_t v) override { regs[a & 0x1FF] = v; }
};

class Recorder : public CspTraceSink {
public:
    std::vector<CspTraceRecord> records;
    void instruction(const CspTraceRecord& r) override { records.push_back(r); }
};

CspFamily familyOf(CspConvention convention, uint32_t installed)
{
    CspFamily f;
    f.model = convention == CspConvention::P3 ? "5362" : "5360";
    f.convention = convention;
    f.installedControlStoreWords = installed;
    return f;
}

// Which processor control and channel a rig's core is wired to.
enum class Parts { StandIns, Real };

// One CSP with its stand-ins, or with the real processor control and
// channel (track C) and only the MSP stood in.  Control storage starts
// zeroed, as the vectors assume, unless `zero` is false (the BEA3 fill stays).
struct Rig {
    CspFamily family;
    CspState state;
    ControlStore cs;
    FakeMsp msp;
    FakeIo io{state};
    FakeProcessor processor{state};
    StubMspControl mspControl;
    PanelServiceProcessor panel{family};
    CspProcessorControl realProcessor{state, family, mspControl, panel};
    Channel channel{state, family};
    CspCore core;

    explicit Rig(uint32_t installed = 0x10000, bool zero = true, CspConvention convention = CspConvention::P3,
                 Parts parts = Parts::StandIns)
        : family(familyOf(convention, installed)), cs(installed),
          core(state, cs, family, msp, parts == Parts::Real ? static_cast<CspIoPort&>(channel) : io,
               parts == Parts::Real ? static_cast<CspProcessorPort&>(realProcessor) : processor)
    {
        channel.setCore(&core);
        if (zero)
            for (uint32_t a = 0; a < 0x10000; ++a) cs.setWord(a, 0);
        core.reset();
    }

    CspRegisterFile& regs() { return core.registers(); }
    void load(uint16_t at, const std::vector<uint16_t>& words)
    {
        for (size_t i = 0; i < words.size(); ++i) cs.setWord(static_cast<uint16_t>(at + i), words[i]);
    }
    CspConditions& pcr() { return state.conditions[static_cast<int>(state.level)]; }
    void setPcr(uint8_t v)
    {
        CspConditions& p = pcr();
        p.flag = v & 0x80;
        p.positive = v & 0x40;
        p.negative = v & 0x20;
        p.zero = v & 0x10;
        p.carry = v & 0x08;
        p.equal = v & 0x01;
    }
    // The PCR as processor sense B reads it: High and Low decoded (I-71).
    uint8_t sensedPcr()
    {
        const CspConditions& p = pcr();
        uint8_t v = static_cast<uint8_t>((p.flag ? 0x80 : 0) | (p.positive ? 0x40 : 0) | (p.negative ? 0x20 : 0) |
                                         (p.zero ? 0x10 : 0) | (p.carry ? 0x08 : 0) | (p.equal ? 0x01 : 0));
        if (!p.equal) v |= p.carry ? 0x04 : 0x02;
        return v;
    }
    void setLevel(CspLevel l)
    {
        state.level = l;
        state.levelEntered[static_cast<int>(l)] = true;
    }
};

// ---- the vector tables ----------------------------------------------------------------

struct Vector {
    const char* id;
    uint16_t at;                    // the first instruction word's address
    std::vector<uint16_t> words;    // stored from `at`
    const char* init;               // key=value pairs, see apply()
    int steps;                      // a prefix and its instruction are one step
    const char* expect;
    const char* rule;               // what it checks
};

// Keys: r0-r7 the running level's work registers; pcr the six latches as a
// byte (Flag Pos Neg Zero Carry - - Equal) in, the sensed byte out; mar /
// mab the running level's; lsrNN; csXXXX a control storage word; msXXXX a
// main storage byte; level 0-5 (in) or mc (out); bar; csinstalled; halt=1
// the CSP must have stopped.
std::vector<std::pair<std::string, std::string>> pairsOf(const char* text)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::istringstream in(text);
    std::string item;
    while (in >> item) {
        if (item == "-") continue;
        const auto eq = item.find('=');
        out.emplace_back(item.substr(0, eq), item.substr(eq + 1));
    }
    return out;
}

uint32_t hexValue(const std::string& s) { return static_cast<uint32_t>(std::stoul(s, nullptr, 16)); }

uint32_t installedOf(const Vector& v)
{
    for (const auto& [k, val] : pairsOf(v.init))
        if (k == "csinstalled") return hexValue(val);
    return 0x10000;
}

void apply(Rig& rig, const std::string& k, const std::string& val)
{
    const uint32_t v = hexValue(val);
    if (k.size() == 2 && k[0] == 'r') {
        rig.regs().setWr(k[1] - '0', static_cast<uint16_t>(v));
    } else if (k == "pcr") {
        rig.setPcr(static_cast<uint8_t>(v));
    } else if (k == "mar") {
        rig.regs().setMarValue(static_cast<uint16_t>(v));
    } else if (k == "mab") {
        rig.regs().setMabValue(static_cast<uint16_t>(v));
    } else if (k.rfind("lsr", 0) == 0) {
        rig.regs().setLsr(static_cast<uint8_t>(hexValue(k.substr(3))), static_cast<uint16_t>(v));
    } else if (k == "csinstalled") {
        // given to the rig's constructor
    } else if (k.rfind("cs", 0) == 0) {
        rig.cs.setWord(hexValue(k.substr(2)), static_cast<uint16_t>(v));
    } else if (k.rfind("ms", 0) == 0) {
        rig.msp.main[hexValue(k.substr(2)) & 0xFFFF] = static_cast<uint8_t>(v);
    } else if (k == "bar") {
        rig.state.bankAddress = v != 0;
    } else if (k == "level") {
        rig.setLevel(static_cast<CspLevel>(v));
    } else {
        FAIL("unknown key " << k);
    }
}

// Run one vector; the empty string when it passes, else what differs.
std::string runVector(const Vector& vec, CspConvention convention = CspConvention::P3, Parts parts = Parts::StandIns)
{
    Rig rig(installedOf(vec), true, convention, parts);
    rig.setPcr(0x00);   // the vectors start from clear latches, not the reset's Equal
    rig.load(vec.at, vec.words);
    const auto init = pairsOf(vec.init);
    for (const auto& [k, v] : init)
        if (k == "level") apply(rig, k, v);
    bool marGiven = false;
    for (const auto& [k, v] : init) {
        if (k == "level") continue;
        if (k == "mar") marGiven = true;
        apply(rig, k, v);
    }
    if (!marGiven) rig.regs().setMarValue(vec.at);
    for (int i = 0; i < vec.steps; ++i)
        if (!rig.core.step()) break;

    std::ostringstream bad;
    bool expectHalt = false;
    for (const auto& [k, val] : pairsOf(vec.expect)) {
        uint32_t got = 0;
        uint32_t want = 0;
        if (k == "halt") {
            expectHalt = true;
            got = rig.state.stop != CspStop::None ? 1 : 0;
            want = hexValue(val);
        } else if (k == "level") {
            got = static_cast<uint32_t>(rig.state.level);
            want = val == "mc" ? static_cast<uint32_t>(CspLevel::MachineCheck) : hexValue(val);
        } else if (k.size() == 2 && k[0] == 'r') {
            got = rig.regs().wr(k[1] - '0');
            want = hexValue(val);
        } else if (k == "pcr") {
            got = rig.sensedPcr();
            want = hexValue(val);
        } else if (k == "mar") {
            got = rig.regs().marValue();
            want = hexValue(val);
        } else if (k == "mab") {
            got = rig.regs().mabValue();
            want = hexValue(val);
        } else if (k.rfind("lsr", 0) == 0) {
            got = rig.regs().lsr(static_cast<uint8_t>(hexValue(k.substr(3))));
            want = hexValue(val);
        } else if (k.rfind("cs", 0) == 0) {
            got = rig.cs.word(hexValue(k.substr(2)));
            want = hexValue(val);
        } else if (k.rfind("ms", 0) == 0) {
            got = rig.msp.main[hexValue(k.substr(2)) & 0xFFFF];
            want = hexValue(val);
        } else if (k == "bar") {
            got = rig.state.bankAddress ? 1 : 0;
            want = hexValue(val);
        } else {
            bad << "unknown key " << k << "; ";
            continue;
        }
        if (got != want) bad << k << "=" << std::hex << got << " (want " << want << "); ";
    }
    if (!expectHalt && rig.state.stop != CspStop::None) bad << "stopped: " << rig.state.stopDetail;
    return bad.str();
}

void runAll(const std::vector<Vector>& table, CspConvention convention = CspConvention::P3,
            Parts parts = Parts::StandIns)
{
    for (const Vector& v : table) {
        const std::string bad = runVector(v, convention, parts);
        const std::string what = std::string(v.id) + " (" + v.rule + "): " + bad;
        INFO(what);
        CHECK(bad.empty());
    }
}

// ---- control transfer: I-11..I-21 ------------------------------------------------------

const std::vector<Vector> kBranches = {
    {"BR-01", 0x0100, {0x0234}, "-", 1, "mar=0234", "B takes a 12-bit target in its own 4K block"},
    {"BR-02", 0x1FFF, {0x0123}, "-", 1, "mar=2123", "B in a block's last word: the block of MAR + 1"},
    {"BR-03", 0x0100, {0x1456}, "-", 1, "mar=0456 mab=0101", "BAL leaves the return address in MAB"},
    {"BR-04", 0x0100, {0x2F00}, "mab=0345", 1, "mar=0345", "RETRN goes through MAB"},
    {"BR-05", 0x0100, {0x2F80, 0x1234}, "-", 1, "mar=1234", "BX takes a full address word"},
    {"BR-06", 0x0100, {0x2FC0, 0x1234}, "-", 1, "mar=1234 mab=0102", "BALX links past its address word"},
    {"BR-07", 0x0100, {0x2345}, "pcr=01", 1, "mar=0145", "JE with Equal on jumps"},
    {"BR-08", 0x0100, {0x2345}, "pcr=00", 1, "mar=0101", "JE with Equal off falls through"},
    {"BR-09", 0x09FF, {0x2201}, "pcr=00", 1, "mar=0a01", "a jump's page is that of MAR + 1; Low is decoded"},
    {"BR-10", 0x0100, {0x2110}, "pcr=08", 1, "mar=0110", "JH: High is Carry without Equal"},
    {"BR-11", 0x0100, {0x2910}, "pcr=09", 1, "mar=0110", "JNH: Equal hides High"},
    {"BR-12", 0x0100, {0x2720}, "pcr=80", 1, "mar=0120", "JFLG"},
    {"BR-13", 0x0100, {0x2630}, "pcr=10", 1, "mar=0130", "JZ"},
    {"BR-14", 0x0100, {0x2E30}, "pcr=10", 1, "mar=0101", "JNZ with Zero on falls through"},
    {"BR-15", 0x0100, {0x2040}, "pcr=08", 1, "mar=0140", "JCY"},
    {"BR-16", 0x0100, {0x2450}, "pcr=40", 1, "mar=0150", "JP"},
    {"BR-17", 0x0100, {0x2550}, "pcr=20", 1, "mar=0150", "JN"},
    {"BR-18", 0x0500, {0xF1A0}, "r1=00a5", 1, "mar=05a5", "HBN takes the numeric nibble of r1.low"},
    {"BR-19", 0x0500, {0xF1A1}, "r1=00a5", 1, "mar=05aa", "HBZ takes the zone nibble"},
    {"BR-20", 0x0500, {0xF9A0}, "r1=3700", 1, "mar=05a7", "HBN on the high byte (X = 1)"},
    {"BR-21", 0x05FF, {0xF1A0}, "r1=0003", 1, "mar=06a3", "a hex branch at a page end uses the page of MAR + 1"},
};

// ---- ops 6, 7 and F: I-54..I-60, I-71..I-74 --------------------------------------------

const std::vector<Vector> kAlu = {
    {"ALU-01", 0x0100, {0x6103}, "r1=00fe pcr=01", 1, "r1=0002 pcr=4c", "byte ADDN 4 carries out: Positive, Equal off"},
    {"ALU-02", 0x0100, {0x7103}, "r1=fffe", 1, "r1=0002 pcr=4c", "word ADDN carries out"},
    {"ALU-03", 0x0100, {0x6100}, "r1=1234 pcr=01", 1, "r1=1235 pcr=22", "an add without carry out is Negative"},
    {"ALU-04", 0x0100, {0x6180}, "r1=0001 pcr=01", 1, "r1=0000 pcr=19", "DEC to zero: no borrow is Carry, Equal stays"},
    {"ALU-05", 0x0100, {0x6180}, "r1=0000", 1, "r1=00ff pcr=22", "a byte DEC borrows within the byte only"},
    {"ALU-06", 0x0100, {0x7111}, "r1=1234 pcr=09", 1, "r1=0000 pcr=19", "XR changes Positive/Negative/Zero only"},
    {"ALU-07", 0x0100, {0x6132}, "r2=0081", 1, "r1=0081 pcr=22", "OR: some operand-2 ones missing from R1 is Negative"},
    {"ALU-08", 0x0100, {0x7162}, "r1=ffff r2=0f0f pcr=01", 1, "r1=0f0f pcr=41", "NR: every operand-2 one in R1 is Positive"},
    {"ALU-09", 0x0100, {0x7221}, "r1=0055 r2=1234 pcr=01", 1, "r2=0055 pcr=21", "ZAR leaves Carry and Equal"},
    {"ALU-10", 0x0100, {0x7442}, "r4=0005 r2=0003", 1, "r4=0005 pcr=4c", "CR stores nothing"},
    {"ALU-11", 0x0100, {0x7442}, "r4=0007 r2=0007 pcr=01", 1, "pcr=19", "CR of equal values keeps a preset Equal"},
    {"ALU-12", 0x0100, {0x7442}, "r4=0007 r2=0007", 1, "pcr=1c", "CR of equal values without Equal reads High"},
    {"ALU-13", 0x0100, {0x7192}, "r1=ffff r2=0001 pcr=08", 1, "r1=0001 pcr=4c", "ACYR adds the carry in"},
    {"ALU-14", 0x0100, {0x71C2}, "r1=0005 r2=0007", 1, "r1=fffe pcr=22", "a word SR borrows"},
    {"ALU-15", 0x0100, {0x71E2}, "r1=0005 r2=0003", 1, "r1=0001 pcr=4c", "SCYR borrows one more with Carry off"},
    {"ALU-16", 0x0100, {0x71D2}, "r1=12ff r2=0001", 1, "r1=1300 pcr=22", "op 7 fn D adds a byte to a word"},
    {"ALU-17", 0x0100, {0x71A2}, "r1=1300 r2=0001", 1, "r1=12ff pcr=4c", "op 7 fn A subtracts a byte from a word"},
    {"ALU-18", 0x0100, {0x61B1}, "r1=0081", 1, "r1=0002 pcr=4c", "a byte AR to itself shifts left"},
    {"ALU-19", 0x0100, {0x71F0}, "r1=00ff", 1, "r1=0100 pcr=22", "INC adds one, CC as an add"},
    {"ALU-20", 0x0100, {0x7172}, "r2=ffff", 1, "r1=0000 pcr=12", "OCR"},
    {"ALU-21", 0x0100, {0x7152}, "r1=ffff r2=00ff", 1, "r1=ff00 pcr=42", "NCR"},
    {"ALU-22", 0x0100, {0x69BA}, "r1=0100 r2=0200", 1, "r1=0300 pcr=22", "op 6 selects both high bytes (X and Y)"},
    {"ALU-23", 0x0100, {0xF108}, "r1=1281", 1, "r1=1240", "SRL shifts one byte"},
    {"ALU-24", 0x0100, {0xF128}, "r1=1281", 1, "r1=0940", "SRLD shifts the word"},
    {"ALU-25", 0x0100, {0xF96A}, "r1=1234 r2=5678", 1, "r1=7234", "move zone: Y picks R2's byte, Z the direction"},
};

// ---- immediates: I-62..I-65 --------------------------------------------------------------

const std::vector<Vector> kImmediates = {
    {"IMM-01", 0x0100, {0xA155}, "r1=1234 pcr=41", 1, "r1=1255 pcr=41", "LI low byte leaves the PCR"},
    {"IMM-02", 0x0100, {0xA9AB}, "r1=1234", 1, "r1=ab34", "LI high byte"},
    {"IMM-03", 0x0100, {0x8170}, "r1=00ff pcr=41", 1, "r1=008f pcr=41", "SBF leaves the PCR"},
    {"IMM-04", 0x0100, {0x9107}, "r1=0010", 1, "r1=0017", "SBN"},
    {"IMM-05", 0x0100, {0x5108}, "r1=0008", 1, "pcr=42", "TM with every tested bit on is Positive"},
    {"IMM-06", 0x0100, {0x510C}, "r1=0008", 1, "pcr=22", "TM with some tested bits on is Negative"},
    {"IMM-07", 0x0100, {0x5101}, "r1=0008", 1, "pcr=12", "TM with no tested bit on is Zero"},
    {"IMM-08", 0x0100, {0x5980}, "r1=8000", 1, "pcr=42", "TM on the high byte"},
    {"IMM-09", 0x0100, {0xC155}, "r1=0055", 1, "pcr=12", "CI reports equality on Zero, not Equal"},
    {"IMM-10", 0x0100, {0xC155}, "r1=0060", 1, "pcr=42", "CI compares unsigned"},
    {"IMM-11", 0x0100, {0xD1FF}, "r1=0000", 1, "r1=0001 pcr=22", "SI 00 - ff is 01, Negative, no carry"},
    {"IMM-12", 0x0100, {0xD1FE}, "r1=00ff", 1, "r1=0001 pcr=42", "SI ff - fe is Positive"},
    {"IMM-13", 0x0100, {0xD177}, "r1=1233", 1, "r1=12bc pcr=22", "SI does not borrow from the high byte"},
};

// ---- op 4 storage forms: I-26..I-30 -------------------------------------------------------

const std::vector<Vector> kStorage = {
    {"ST-01", 0x0100, {0x41A4}, "r4=0300 cs0300=beef", 1, "r1=beef r4=0300", "LCS with C = 0 leaves R2"},
    {"ST-02", 0x0100, {0x41AC}, "r4=0300 cs0300=beef", 1, "r1=beef r4=0301", "LCS with C = 1 steps R2 up"},
    {"ST-03", 0x0100, {0x41BC}, "r4=0300 cs0300=beef", 1, "r1=beef r4=02ff", "fn B with C = 1 is LCS stepping down"},
    {"ST-04", 0x0100, {0x41E2}, "r1=cafe r2=0300", 1, "cs0300=cafe r2=0300", "STCS with C = 0"},
    {"ST-05", 0x0100, {0x41EA}, "r1=cafe r2=0300", 1, "cs0300=cafe r2=0301", "STCS with C = 1 steps up"},
    {"ST-06", 0x0100, {0x41FA}, "r1=cafe r2=0300", 1, "cs0300=cafe r2=02ff", "fn F with C = 1 is STCS stepping down"},
    {"ST-07", 0x0100, {0x49A4}, "r4=0600 cs0300=beef", 1, "r1=be00", "LCSH: an even byte address is the high byte"},
    {"ST-08", 0x0100, {0x49A4}, "r4=0601 cs0300=beef", 1, "r1=ef00", "LCSH: an odd byte address is the low byte"},
    {"ST-09", 0x0100, {0x49E2}, "r1=ab00 r2=0601 cs0300=beef", 1, "cs0300=beab", "STCSH stores R1's high byte"},
    {"ST-10", 0x0100, {0x4182}, "r2=1000 ms1000=5a", 1, "r1=005a r2=1000", "LM into the low byte"},
    {"ST-11", 0x0100, {0x4982}, "r2=1000 ms1000=5a", 1, "r1=5a00", "LM into the high byte"},
    {"ST-12", 0x0100, {0x418A}, "r2=1000 ms1000=5a", 1, "r1=005a r2=1001", "LM with C = 1 steps up"},
    {"ST-13", 0x0100, {0x419A}, "r2=1000 ms1000=5a", 1, "r1=005a r2=0fff", "fn 9 with C = 1 is LM stepping down"},
    {"ST-14", 0x0100, {0x41C2}, "r1=00a5 r2=1000", 1, "ms1000=a5", "STM"},
    {"ST-15", 0x0100, {0x41DA}, "r1=00a5 r2=1000", 1, "ms1000=a5 r2=0fff", "fn D with C = 1 is STM stepping down"},
    {"ST-16", 0x0100, {0x49B2}, "r2=1000 ms1000=12 ms1001=34", 1, "r1=1234 r2=1002",
     "LMH: high byte at the lower address, R2 + 2"},
    {"ST-16b", 0x0100, {0x49B1}, "r1=1000 ms1000=12 ms1001=34", 1, "r1=1234",
     "LMH with R1 = R2 keeps the loaded halfword, not R2 + 2 (18.4, INFERRED)"},
    {"ST-16e", 0x0100, {0x49B2}, "r2=1001 ms1000=12 ms1001=34 ms1002=56", 1, "r1=1234 r2=1003",
     "LMH at an odd address: the aligned halfword holding it (18.4, HIGH); R2 + 2 stays odd (ASSUMED)"},
    {"ST-16f", 0x0100, {0x49B1}, "r1=1001 ms1000=12 ms1001=34 ms1002=56", 1, "r1=1234",
     "LMH at an odd address with R1 = R2 keeps the loaded halfword"},
    {"ST-16c", 0x0100, {0x4989}, "r1=1000 ms1000=5a", 1, "r1=5a01",
     "LM high with R1 = R2 and C = 1: R2 steps, then the byte takes its half (18.4)"},
    {"ST-16d", 0x0100, {0x4189}, "r1=1000 ms1000=5a", 1, "r1=105a",
     "LM low with R1 = R2 and C = 1: the byte takes the low half of the stepped address"},
    {"ST-17", 0x0100, {0x49F2}, "r1=5678 r2=1000", 1, "ms1000=56 ms1001=78 r2=1002", "STMH"},
    {"ST-17b", 0x0100, {0x49F2}, "r1=5678 r2=1001 ms1002=9a", 1, "ms1000=56 ms1001=78 ms1002=9a r2=1003",
     "STMH at an odd address: the aligned halfword, as LMH (18.4, INFERRED)"},
    {"ST-18", 0x0100, {0x4282}, "r2=1000 ms1000=77", 1, "r2=1077", "C = 0 does not write R2, so R1 = R2 keeps the data"},
    {"ST-19", 0x0100, {0x41A4}, "csinstalled=8000 lsr0a=0700 r4=9000", 1, "level=mc mar=0700",
     "control storage beyond the installed size is a machine check"},
    {"ST-20", 0x0100, {0x49E2}, "r1=ab00 r2=0018 bar=1", 1, "cs800c=ab00", "the BAR is bit 16 of a byte address"},
};

// ---- direct load/store and MVR: I-34..I-40 --------------------------------------------------

const std::vector<Vector> kDirectAndMvr = {
    {"DIR-01", 0x0100, {0xE10B}, "cs000b=1111 cs100b=2222", 1, "r1=1111", "direct word of block 0"},
    {"DIR-02", 0x1100, {0xE10B}, "cs000b=1111 cs100b=2222", 1, "r1=2222", "direct word of the running block"},
    {"DIR-03", 0x2100, {0xE909}, "r1=4321", 1, "cs2009=4321", "direct store"},
    {"MVR-01", 0x0100, {0xE1CE}, "lsr0e=abcd", 1, "r1=abcd", "MVR S = 1 loads R1 from the LSR"},
    {"MVR-02", 0x0100, {0xE18E}, "r1=1357", 1, "lsr0e=1357", "MVR S = 0 stores R1 into the LSR"},
    {"MVR-03", 0x0100, {0xE8C2}, "r2=0456", 1, "mar=0456", "MVR into R1 = 8, the running MAR, jumps"},
    {"MVR-04", 0x0100, {0xE6C9}, "mab=0777", 1, "r6=0777", "MVR from the main level's MAB"},
    {"MVR-05", 0x0100, {0xE78B}, "r7=e085", 1, "lsr0b=e085", "MVR into LSR 0B, the reference code"},
    {"MVR-06", 0x0100, {0xE1C2}, "level=1 lsr02=0222 r2=0bbb", 1, "lsr11=0222",
     "P3: R2 is absolute, level 1 reads the main level's r2"},
};

// ---- the prefix: I-43..I-50 ---------------------------------------------------------------------

const std::vector<Vector> kPrefix = {
    {"PFX-01", 0x0100, {0x3A05, 0x46E2}, "r2=0100 r6=cafe", 1, "cs0105=cafe", "control storage EA = r2 + 05, STCS there"},
    {"PFX-02", 0x0100, {0x3A05, 0xE6EA}, "r2=0100", 1, "r6=0105", "LA: R1 from LSR 2A, the EA"},
    {"PFX-03", 0x0100, {0x3A05, 0xE4EB}, "r2=0100 cs0105=1234", 1, "r4=1234", "LH: R1 from LSR 2B, the word at EA"},
    {"PFX-04", 0x0100, {0x3AC8, 0xD3A6}, "r2=0100 cs01c8=ee00", 1, "cs01c8=ee5a",
     "SIS on the word's low byte goes back to storage"},
    {"PFX-05", 0x0100, {0x3A00, 0x5BF0}, "r2=0300 cs0300=f000", 1, "pcr=42", "TMS on the high byte of the word at EA"},
    {"PFX-06", 0x0100, {0x3A00, 0xAB12}, "r2=0300 cs0300=0034", 1, "cs0300=1234", "LIS on the high byte, written back"},
    {"PFX-07", 0x0100, {0x385D, 0x44E2}, "r0=129d r4=4444", 1, "cs005d=4444", "base register 0 means no base"},
    {"PFX-08", 0x0100, {0x3A00, 0x45A3}, "r2=0300 cs0300=0200 cs0200=abcd", 1, "r5=abcd",
     "op 4 with R2 = 3 goes through the word at EA"},
    {"PFX-09", 0x0100, {0x3210, 0x4182}, "r2=1000 ms1010=99", 1, "r1=0099", "main storage prefix, byte load"},
    {"PFX-10", 0x0100, {0x3210, 0xE4EB}, "r2=1000 ms1010=12 ms1011=34", 1, "r4=1234",
     "main storage word at an even EA is bytes EA, EA + 1 (18.4, INFERRED)"},
    {"PFX-10d", 0x0100, {0x3211, 0x49B2}, "r2=1000 ms1010=12 ms1011=34 ms1012=56", 1, "r1=1234 r2=1000 lsr2a=1012",
     "MS prefix, LMH at an odd EA: the aligned halfword, and the EA register steps from its address"},
    {"PFX-10b", 0x0100, {0x3211, 0xE4EB}, "r2=1000 ms1010=12 ms1011=34", 1, "r4=1234",
     "main storage word at an odd EA is bytes EA - 1, EA (18.4, INFERRED)"},
    {"PFX-11", 0x0100, {0x3A00, 0x6113}, "r2=0300 r1=000f cs0300=00ff", 1, "r1=00f0",
     "prefixed op 6 takes the storage byte as operand 2 (INFERRED)"},
};

// ---- op B -------------------------------------------------------------------------------------------

const std::vector<Vector> kIoCore = {
    {"IO-07", 0x0100, {0xBEA3}, "-", 1, "halt=1", "BEA3 stops the CSP"},
};
const std::vector<Vector> kIoProcessorControl = {
    {"IO-01", 0x0100, {0xB0A1, 0xBB62}, "r1=00ff", 2, "r2=00f9", "load PCR ff, sense it back as f9"},
    {"IO-02", 0x0100, {0xB0A1, 0xBB62}, "r1=0000", 2, "r2=0002", "load PCR 00, sense it back as 02 (Low)"},
    {"IO-03", 0x0100, {0xB1AF}, "pcr=08", 1, "pcr=01", "reset Carry, set Equal"},
    {"IO-04", 0x0100, {0xB8AF}, "pcr=01", 1, "pcr=81", "set the Flag"},
    {"IO-05", 0x0100, {0xBBAF}, "pcr=81", 1, "pcr=01", "reset the Flag"},
    {"IO-06", 0x0100, {0xB362}, "-", 1, "r2=0007", "ILBB on the main level is 07"},
};
const std::vector<Vector> kIoChannel = {
    {"IO-08", 0x0100, {0xB181, 0xB042}, "r0=0000 r1=005a", 2, "r2=005a", "load and sense the channel register"},
};
const std::vector<Vector> kIoLevels = {
    {"IO-09", 0x0100, {0xBEA5, 0xB700}, "r0=0000 lsr2e=0200 cs0200=a000", 3, "level=5 mar=0201 lsr08=0102",
     "a level 5 request is taken right after the instruction that raised it"},
    {"IO-10", 0x0100, {0xBEA5, 0xB700}, "r0=0000 lsr2e=0200 cs0200=b200", 3, "level=0 mar=0102 lsr2e=0201",
     "a level ends right after it resets its own request"},
    {"IO-11", 0x0100, {0xB700, 0xBEA5, 0xA000, 0xA000}, "r0=0000 lsr2e=0200 cs0200=a000", 4, "level=5 lsr08=0103",
     "a request pending at enable is taken one instruction late"},
};

// ---- the 5360 Stage 3 register file (PARKED working rule G7) ----------------------------------

const std::vector<Vector> kStage3 = {
    {"MVR-07", 0x0100, {0xE1C2}, "level=1 lsr02=0222 r2=0bbb", 1, "lsr11=0bbb",
     "Stage 3: R2 00-0B are the executing level's"},
    {"S3-01", 0x0100, {0x41E2}, "r1=4242 r2=ff21", 1, "lsr10=4242", "Stage 3: FF21 is level 1's WR0"},
    {"S3-02", 0x0100, {0x41E2}, "r1=4242 r2=ff01", 1, "csff01=4242 r0=0000",
     "Stage 3: the running level's own block is plain storage"},
};

}  // namespace

// ==== the instruction vectors ===================================================================

TEST_CASE("csp: branch vectors (BR, I-11..I-21)") { runAll(kBranches); }
TEST_CASE("csp: arithmetic and logic vectors (ALU, I-54..I-60, I-71..I-74)") { runAll(kAlu); }
TEST_CASE("csp: immediate vectors (IMM, I-62..I-65)") { runAll(kImmediates); }
TEST_CASE("csp: storage vectors (ST, I-26..I-30)") { runAll(kStorage); }
TEST_CASE("csp: direct and move-register vectors (DIR, MVR, I-34..I-40)") { runAll(kDirectAndMvr); }
TEST_CASE("csp: prefix vectors (PFX, I-43..I-50)") { runAll(kPrefix); }
TEST_CASE("csp: processor check halt vector (IO-07, I-05)") { runAll(kIoCore); }

// These run on the real processor control and channel: the expected
// results are theirs as much as the core's.
TEST_CASE("csp: processor load and sense vectors on the real processor control (IO-01..IO-06)")
{
    runAll(kIoProcessorControl, CspConvention::P3, Parts::Real);
}
TEST_CASE("csp: channel register vector on the real channel (IO-08)")
{
    runAll(kIoChannel, CspConvention::P3, Parts::Real);
}
TEST_CASE("csp: level 5 vectors on the real processor control and channel (IO-09..IO-11)")
{
    runAll(kIoLevels, CspConvention::P3, Parts::Real);
}
TEST_CASE("csp: the other vectors also hold with the real processor control and channel")
{
    for (const auto* table : {&kBranches, &kAlu, &kImmediates, &kStorage, &kDirectAndMvr, &kPrefix, &kIoCore})
        runAll(*table, CspConvention::P3, Parts::Real);
}
// needs the Stage 3 register file (a later family than milestone 2's 5362)
TEST_CASE("csp: Stage 3 register file vectors (MVR-07, S3-01, S3-02)" * doctest::skip())
{
    runAll(kStage3, CspConvention::S3);
}

// The level 5 vectors' sequences with this file's stand-ins for E,5 and the
// device 00 level 5 controls: what the core itself must do for them.
TEST_CASE("csp: level 5 vectors on stand-in processor control (IO-09..IO-11)") { runAll(kIoLevels); }

// ==== the decoder (01 §10.2) =================================================================

namespace {

struct DecodeCase {
    std::vector<uint16_t> words;   // a sequence as it lies in storage
    std::vector<int> lengths;      // the instructions it holds, in words
    std::vector<const char*> mnemonics;
    std::vector<bool> defined;
};

// Walk a sequence as the core fetches it: each word's predecessor decides
// op 3, a prefix makes the next instruction prefixed.
void checkSequence(const DecodeCase& c)
{
    size_t at = 0;
    size_t n = 0;
    bool prefixed = false;
    while (at < c.words.size() && n < c.lengths.size()) {
        const uint16_t next = at + 1 < c.words.size() ? c.words[at + 1] : 0;
        const uint16_t previous = at > 0 ? c.words[at - 1] : 0;
        const CspInstruction in = CspInstructionSet::decode(c.words[at], next, CspConvention::P3, previous, prefixed);
        INFO("word " << hx(c.words[at]));
        CHECK(in.length == c.lengths[n]);
        CHECK(CspInstructionSet::mnemonic(in) == c.mnemonics[n]);
        CHECK(in.defined == c.defined[n]);
        if (in.defined) CHECK(CspInstructionSet::lengthOf(c.words[at]) == in.length);
        prefixed = in.operation == CspOperation::Prefix;
        at += static_cast<size_t>(in.length);
        ++n;
    }
    CHECK(n == c.lengths.size());
}

}  // namespace

TEST_CASE("csp: decode vectors (01 §10.2)")
{
    const std::vector<DecodeCase> cases = {
        {{0x2F80, 0x1234}, {2}, {"BX"}, {true}},                          // I-17
        {{0x2FC0, 0x0000}, {2}, {"BALX"}, {true}},                        // I-17
        {{0x2F80, 0xB0D0, 0xA101}, {2, 1}, {"BX", "LI"}, {true, true}},   // I-03: no IOBOC inside BX
        {{0xB0D0, 0x0123}, {2}, {"IOBOC"}, {true}},                       // I-25
        {{0x3611, 0xE4EB}, {1, 1}, {"PFX", "LH"}, {true, true}},          // I-43, I-48
        {{0xBFAB, 0x3505}, {1, 1}, {"MPLF", "JIO"}, {true, true}},        // I-22
        {{0x3505, 0x0000}, {1}, {"DC"}, {false}},                         // I-53
        {{0xE909}, {1}, {"ST"}, {true}},                                  // I-34
        {{0xE00B}, {1}, {"L"}, {true}},
        {{0xE18E}, {1}, {"MVR"}, {true}},                                 // I-37
        {{0xE6C9}, {1}, {"MVR"}, {true}},
        {{0x7DA7}, {1}, {"WMPR"}, {true}},                                // I-57
        {{0x7111}, {1}, {"XR"}, {true}},                                  // I-54
        {{0x5908}, {1}, {"TM"}, {true}},                                  // I-62
        {{0xBEA3}, {1}, {"MPLF"}, {true}},                                // I-05
        {{0xB6A9}, {1}, {"MPLF"}, {true}},                                // 02 §6.1
        {{0x41EA}, {1}, {"STCS"}, {true}},                                // I-26
        {{0x49EA}, {1}, {"STCSH"}, {true}},                               // I-28
        {{0x41A4}, {1}, {"LCS"}, {true}},
        {{0x49B2}, {1}, {"LMH"}, {true}},
        {{0xF1A0}, {1}, {"HBN"}, {true}},                                 // I-19
        {{0xF96A}, {1}, {"MZZ"}, {true}},                                 // I-59
        {{0x2810}, {1}, {"DC"}, {false}},                                 // I-14
        {{0x61A2}, {1}, {"DC"}, {false}},                                 // I-54
    };
    for (const DecodeCase& c : cases) checkSequence(c);
}

TEST_CASE("csp: the decode table and the decoder agree on every instruction word")
{
    const CspDecodeTable& table = CspDecodeTable::instance();
    // The word after: nothing, a two-word form, two that can follow a
    // prefix, one that cannot.  The word before: nothing, or F,B (I-22).
    const std::vector<uint16_t> nextWords = {0x0000, 0x2F80, 0x4123, 0xE4EB, 0xBFAB};
    const std::vector<uint16_t> previousWords = {0x0000, CspInstructionSet::kDisableBaseDisplacement};
    std::vector<std::string> differ;
    for (uint32_t w = 0; w < 0x10000; ++w)
        for (const uint16_t next : nextWords)
            for (const uint16_t previous : previousWords)
                for (const bool prefixed : {false, true}) {
                    const auto word = static_cast<uint16_t>(w);
                    const CspInstruction a = CspInstructionSet::decode(word, next, CspConvention::P3, previous, prefixed);
                    const CspInstruction b = table.decode(word, next, CspConvention::P3, previous, prefixed);
                    if (a.word != b.word || a.secondWord != b.secondWord || a.op != b.op || a.length != b.length ||
                        a.defined != b.defined || a.operation != b.operation || a.prefixed != b.prefixed)
                        differ.push_back(hx(w) + " before " + hx(next) + " after " + hx(previous) +
                                         (prefixed ? " prefixed" : ""));
                }
    CHECK(differ == std::vector<std::string>{});
}

TEST_CASE("csp: the register file of a family that is not written yet is refused")
{
    CspState state;
    CspFamily family = CspFamily::forModel("5362");
    family.convention = CspConvention::S3;
    CHECK_THROWS_AS(CspRegisterFile(state, family), std::logic_error);
}

TEST_CASE("csp: disassembly operands")
{
    const auto dis = [](uint16_t w, uint16_t second = 0, uint16_t previous = 0, bool prefixed = false) {
        return CspInstructionSet::disassemble(
            CspInstructionSet::decode(w, second, CspConvention::P3, previous, prefixed), CspConvention::P3);
    };
    CHECK(dis(0x2F80, 0x1234) == "BX 1234");
    CHECK(dis(0x2FC0, 0x0000) == "BALX 0000");
    CHECK(dis(0xB0D0, 0x0123) == "IOBOC 0,123");
    CHECK(dis(0x3611, 0xE4EB) == "PFX ms[r6+11]");
    CHECK(dis(0xE4EB, 0, 0x3611, true) == "LH r4");
    CHECK(dis(0xE6EA, 0, 0x3A05, true) == "LA r6");
    CHECK(dis(0x3505, 0, 0xBFAB) == "JIO 5,05");
    CHECK(dis(0xE909) == "ST r1,[09]");
    CHECK(dis(0xE00B) == "L r0,[0b]");
    CHECK(dis(0xE18E) == "MVR r1->lsr0e");
    CHECK(dis(0xE6C9) == "MVR r6<-lsr09");
    CHECK(dis(0xE8C2) == "MVR MAR<-lsr02");
    CHECK(dis(0x7DA7) == "WMPR mspa7,r1.low");
    CHECK(dis(0x7111) == "XR r1,r1");
    CHECK(dis(0x5908) == "TM r1.high,08");
    CHECK(dis(0xBEA3) == "MPLF e,3 ; processor check halt");
    CHECK(dis(0xB6A9) == "MPLF 6,r1.high");
    CHECK(dis(0xB1AF) == "MPLF 1,f");
    CHECK(dis(0x41EA) == "STCS r1,(r2)+1");
    CHECK(dis(0x49EA) == "STCSH r1.high,(r2)+1");
    CHECK(dis(0x41A4) == "LCS r1,(r4)");
    CHECK(dis(0x49B2) == "LMH r1,(r2)+2");
    CHECK(dis(0x41BC) == "LCS r1,(r4)-1");
    CHECK(dis(0x4192) == "RMPRB r1.low,(r2)-1");
    CHECK(dis(0x41F2) == "WMPR2 r1,(r2)-1");
    CHECK(dis(0x4132) == "RDSC r1,(r2)-1");
    CHECK(dis(0xF1A0) == "HBN r1.low,a");
    CHECK(dis(0xF96A) == "MZZ r1.high,r2.low");
    CHECK(dis(0xF108) == "SRL r1.low");
    CHECK(dis(0xF128) == "SRLD r1");
    CHECK(dis(0x6103) == "ADDN r1.low,4");
    CHECK(dis(0x71D2) == "AR.b r1,r2.low");
    CHECK(dis(0x71F0) == "INC r1");
    CHECK(dis(0x0234) == "B 234");
    CHECK(dis(0x2345) == "JE 45");
    CHECK(dis(0x2F00) == "RETRN");
    CHECK(dis(0xD3A6, 0, 0x3AC8, true) == "SIS (ea).low,a6");
    CHECK(dis(0x2810) == "DC 2810 ; undefined");
    CHECK(dis(0x61A2) == "DC 61a2 ; undefined");
}

TEST_CASE("csp: the op-4 I/O storage forms decode by their own layout (I-31, I-33)")
{
    // 4 M 0 W C D V R2: functions 0-7 are I/O storage, except 3 / 7 with
    // X = 0 and C = 0, the storage control register.
    const auto op = [](uint16_t w) { return CspInstructionSet::decode(w, 0, CspConvention::P3).operation; };
    const auto name = [](uint16_t w) { return CspInstructionSet::mnemonic(CspInstructionSet::decode(w, 0, CspConvention::P3)); };
    CHECK(op(0x4342) == CspOperation::IoStorage);
    CHECK(name(0x4342) == "RDM");
    CHECK(name(0x4362) == "RDCS");
    CHECK(name(0x4302) == "WTM");
    CHECK(op(0x4132) == CspOperation::ReadStorageControl);
    CHECK(op(0x4172) == CspOperation::WriteStorageControl);
    CHECK(op(0x413A) == CspOperation::IoStorage);   // C = 1
    CHECK(op(0x4932) == CspOperation::IoStorage);   // X = 1
}

TEST_CASE("csp: undefined encodings (I-14, I-18, I-43, I-54, I-61, I-69)")
{
    const auto undefined = [](uint16_t w, uint16_t next = 0xA000, bool prefixed = false) {
        return !CspInstructionSet::decode(w, next, CspConvention::P3, 0, prefixed).defined;
    };
    CHECK(undefined(0x2800));          // condition 8
    CHECK(undefined(0x2F01));          // condition F, other low bytes
    CHECK(undefined(0x2F81));
    CHECK(undefined(0x66A0));          // op 6 fn A
    CHECK(undefined(0x60D0));          // op 6 fn D
    CHECK(undefined(0xF102));          // op F, other forms
    for (uint16_t f : std::initializer_list<uint16_t>{0x1, 0x2, 0x3, 0x7, 0x9, 0xB, 0xE, 0xF})   // op B functions not defined
        CHECK(undefined(static_cast<uint16_t>(0xB000 | (f << 4))));
    CHECK(undefined(0xB0D1));          // IOBOC carries 0 in bits 12-15
    CHECK(undefined(0x3A00, 0x0123));  // a prefix before op 0
    CHECK(undefined(0x3A00, 0xB0A1));  // ... op B
    CHECK(undefined(0x3A00, 0xF108));  // ... op F
    CHECK(undefined(0x3A00, 0x3A00));  // ... another op 3
    CHECK(undefined(0x0123, 0, true)); // the word after a prefix must be prefixable
    CHECK_FALSE(undefined(0x3A00, 0xE4EB));
    CHECK_FALSE(undefined(0x71A2));    // op 7 fn A is defined
}

// ==== the core: fetch, stops, counting, trace =================================================

TEST_CASE("csp: the MAR moves past the instruction before it executes (I-01)")
{
    Rig rig;
    rig.load(0x0200, {0xE6C8});   // MVR r6 <- LSR 08, the running MAR
    rig.regs().setMarValue(0x0200);
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(6) == 0x0201);
}

TEST_CASE("csp: reset puts the main level at 0000 with only Equal on (P-39, I-76, 02 §11)")
{
    Rig rig;
    rig.state.level = CspLevel::L3;
    rig.state.interruptsEnabled = true;
    rig.state.request[2] = true;
    rig.state.stop = CspStop::Wait;
    rig.state.bankAddress = true;
    rig.state.timerEnabled = true;
    rig.state.timerLevelCode = 3;
    rig.regs().setLsr(0x08, 0x1234);
    rig.regs().setLsr(0x20, 0x5555);
    rig.core.reset();
    CHECK(rig.state.level == CspLevel::Main);
    CHECK(rig.regs().marValue() == 0x0000);
    CHECK(rig.sensedPcr() == 0x01);
    CHECK_FALSE(rig.state.interruptsEnabled);
    CHECK_FALSE(rig.state.request[2]);
    CHECK(rig.state.checksEnabled);
    CHECK_FALSE(rig.state.bankAddress);
    CHECK_FALSE(rig.state.timerEnabled);
    CHECK(rig.state.timerLevelCode == 0);
    CHECK(rig.state.externalIl5Enabled);          // ASSUMED, as the research model
    CHECK_FALSE(rig.state.il5InterruptEnabled);
    CHECK(rig.state.stop == CspStop::None);
    CHECK(rig.regs().lsr(0x20) == 0x5555);        // the LSRs are left alone
}

TEST_CASE("csp: BEA3 and undefined encodings stop with the address (I-05, 01 §9)")
{
    SUBCASE("the BEA3 fill of unused control storage")
    {
        Rig rig(0x10000, false);
        Recorder rec;
        rig.core.setTraceSink(&rec);
        rig.regs().setMarValue(0x0400);
        CHECK_FALSE(rig.core.step());
        CHECK(rig.state.stop == CspStop::ProcessorCheckHalt);
        CHECK(rig.state.stopAddress == 0x0400);
        CHECK(rig.state.instructions == 0);
        REQUIRE(rec.records.size() == 1);   // the stopping instruction has its record
        CHECK(rec.records[0].word == 0xBEA3);
        CHECK_FALSE(rig.core.step());       // stays stopped
        CHECK(rec.records.size() == 1);
    }
    SUBCASE("an undefined op")
    {
        Rig rig;
        rig.load(0x0300, {0xA155, 0x61A2});
        rig.regs().setMarValue(0x0300);
        CHECK(rig.core.run(10) == 1);
        CHECK(rig.state.stop == CspStop::UndefinedOperation);
        CHECK(rig.state.stopAddress == 0x0301);
        CHECK(rig.regs().marValue() == 0x0301);
    }
    SUBCASE("an instruction undefined under a prefix")
    {
        Rig rig;
        rig.load(0x0300, {0x3A00, 0x66A0});   // op 6 fn A after a prefix
        rig.regs().setMarValue(0x0300);
        CHECK_FALSE(rig.core.step());
        CHECK(rig.state.stop == CspStop::UndefinedOperation);
        CHECK(rig.state.stopAddress == 0x0301);
    }
}

TEST_CASE("csp: a store into a watched word is reported, and the CSP runs on")
{
    Rig rig;
    rig.load(0x0100, {0xA812, 0xA034, 0xE810, 0xA155});   // LI; LI; ST r0,[10]; LI
    rig.regs().setMarValue(0x0100);
    rig.cs.addWatch(0x0010, 0x0010);
    std::vector<uint16_t> stores;
    rig.core.onWatchStore = [&](uint16_t address, uint16_t, uint16_t after, uint16_t at) {
        stores.push_back(address);
        stores.push_back(after);
        stores.push_back(at);
    };
    // The step that stores returns true like any other, and the run counts it.
    CHECK(rig.core.run(4) == 4);
    CHECK(rig.state.stop == CspStop::None);
    CHECK(rig.state.instructions == 4);
    CHECK(stores == std::vector<uint16_t>{0x0010, 0x1234, 0x0102});
}

TEST_CASE("csp: instructions are counted and traced, a prefix pair as two records")
{
    Rig rig;
    Recorder rec;
    rig.core.setTraceSink(&rec);
    rig.load(0x0100, {0xA155, 0x3A05, 0xE6EA, 0x2F80, 0x0200});
    rig.load(0x0200, {0xA70B, 0xE78B});   // LI r7.low,0b; MVR r7 -> LSR 0B
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(5) == 5);
    CHECK(rig.state.instructions == 6);
    CHECK(rig.processor.advanced == 5);   // one clock tick per step: the pair is one
    REQUIRE(rec.records.size() == 6);
    for (size_t i = 0; i < rec.records.size(); ++i) CHECK(rec.records[i].instruction == i);
    CHECK(rec.records[1].address == 0x0101);
    CHECK(rec.records[1].word == 0x3A05);
    CHECK(rec.records[1].secondWord == 0x0000);
    CHECK(rec.records[2].address == 0x0102);
    CHECK(rec.records[2].word == 0xE6EA);
    CHECK(rec.records[3].address == 0x0103);
    CHECK(rec.records[3].secondWord == 0x0200);
    CHECK(rec.records[5].src == 0x000B);
}

TEST_CASE("csp: a trace turned on between instructions has whole records from there on")
{
    Rig rig;
    Recorder rec;
    rig.load(0x0100, {0x3A05, 0xE6EA, 0x3A05, 0xE6EA, 0xA155, 0x3A05, 0xB000});
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(1) == 1);
    rig.core.setTraceSink(&rec);
    CHECK(rig.core.run(1) == 1);
    rig.core.setTraceSink(nullptr);
    CHECK(rig.core.run(1) == 1);
    REQUIRE(rec.records.size() == 2);
    CHECK(rec.records[0].instruction == 2);
    CHECK(rec.records[0].address == 0x0102);
    CHECK(rec.records[0].word == 0x3A05);
    CHECK(rec.records[1].instruction == 3);
    CHECK(rec.records[1].address == 0x0103);
    CHECK(rec.records[1].word == 0xE6EA);
    // An instruction that stops the CSP is the last record.
    rec.records.clear();
    rig.core.setTraceSink(&rec);
    CHECK(rig.core.run(5) == 0);
    CHECK(rig.state.stop == CspStop::UndefinedOperation);
    CHECK(rig.state.stopAddress == 0x0105);
    REQUIRE(rec.records.size() == 1);
    CHECK(rec.records[0].instruction == 5);
    CHECK(rec.records[0].word == 0x3A05);
}

TEST_CASE("csp: the trace record's reference code follows a level entry it caused")
{
    Rig rig;
    Recorder rec;
    rig.core.setTraceSink(&rec);
    rig.regs().setLsr(0x0A, 0x0700);
    rig.regs().setLsr(0x0B, 0x1111);   // the machine-check MAB is the SRC
    rig.load(0x0100, {0xBFA9});
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    REQUIRE(rec.records.size() == 1);
    CHECK(rec.records[0].level == CspLevel::Main);
    CHECK(rec.records[0].src == 0x1111);
}

// ==== op 4 and op 7 against the stand-in ports ======================================================

TEST_CASE("csp: op-4 MSP register forms reach the MSP port, R2 - 1 (I-32)")
{
    Rig rig;
    rig.msp.registers[0x65] = 0x12;
    rig.msp.registers[0x64] = 0x34;
    rig.load(0x0100, {0x41B2, 0x4992, 0x43D2, 0x46F5});
    rig.regs().setWr(2, 0x0065);
    rig.regs().setWr(3, 0xABCD);
    rig.regs().setWr(5, 0x00A7);
    rig.regs().setWr(6, 0x8001);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());   // RMPR2 r1,(r2)-1
    CHECK(rig.regs().wr(1) == 0x1234);
    CHECK(rig.regs().wr(2) == 0x0064);
    REQUIRE(rig.core.step());   // RMPRB r1.high,(r2)-1
    CHECK(rig.regs().wr(1) == 0x3434);
    CHECK(rig.regs().wr(2) == 0x0063);
    REQUIRE(rig.core.step());   // WMPRB r3.low,(r2)-1
    CHECK(rig.msp.registers[0x63] == 0xCD);
    CHECK(rig.regs().wr(2) == 0x0062);
    REQUIRE(rig.core.step());   // WMPR2 r6,(r5)-1
    CHECK(rig.msp.registers[0xA7] == 0x80);
    CHECK(rig.msp.registers[0xA6] == 0x01);
    CHECK(rig.regs().wr(5) == 0x00A6);
}

TEST_CASE("csp: an MSP register read with R1 = R2 decrements what was read")
{
    // LI r2.low,6f; RMPRB r2.high,(r2)-1: R2 is the loaded value less one.
    Rig rig;
    rig.msp.registers[0x6F] = 0x02;
    rig.load(0x0100, {0xA26F, 0x4A92});
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(2) == 2);
    CHECK(rig.regs().wr(2) == 0x026E);
}

TEST_CASE("csp: a 2-byte MSP register read with R1 = R2 leaves the pair read")
{
    // LI r1.low,69; RMPR2 r1,(r1)-1: R1 is the pair 69:68, not one less.
    Rig rig;
    rig.msp.registers[0x69] = 0x12;
    rig.msp.registers[0x68] = 0x35;
    rig.load(0x0100, {0xA169, 0x41B1});
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(2) == 2);
    CHECK(rig.regs().wr(1) == 0x1235);
    // With R1 and R2 apart, R2 steps down as usual.
    Rig other;
    other.msp.registers[0x69] = 0x12;
    other.msp.registers[0x68] = 0x35;
    other.load(0x0100, {0xA169, 0x42B1});
    other.regs().setMarValue(0x0100);
    CHECK(other.core.run(2) == 2);
    CHECK(other.regs().wr(2) == 0x1235);
    CHECK(other.regs().wr(1) == 0x0068);
}

TEST_CASE("csp: an MSP register write with R1 = R2 writes R2 as it is after the decrement")
{
    // WMPRB r2.low,(r2)-1 and WMPR2 r2,(r2)-1 (section 18.4).
    Rig rig;
    rig.load(0x0100, {0x42D2, 0x42F2});
    rig.regs().setWr(2, 0x0066);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.registers[0x66] == 0x65);
    CHECK(rig.regs().wr(2) == 0x0065);
    rig.regs().setWr(2, 0x0077);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.registers[0x77] == 0x00);
    CHECK(rig.msp.registers[0x76] == 0x76);
    CHECK(rig.regs().wr(2) == 0x0076);
}

TEST_CASE("csp: an MSP register address with bad parity is an MSP check, no access")
{
    // IOS 3,r2.low senses a bad-parity byte; WMPRB r3.low,(r2)-1 then
    // addresses the MSP with it (section 18.4): PEB 01 alone.
    Rig rig;
    rig.io.useSensed = true;
    rig.io.sensed = CspSensed{0x0044, false, false, true};
    rig.msp.registers[0x44] = 0x11;
    rig.load(0x0100, {0xB342, 0x43D2});
    rig.regs().setWr(2, 0x0000);
    rig.regs().setWr(3, 0x00EE);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    REQUIRE(rig.core.step());
    CHECK(rig.state.processorErrorByte == 0x01);
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.msp.registers[0x44] == 0x11);
    CHECK(rig.state.lsr[2] == 0x0044);   // the main level's WR2, not stepped
}

TEST_CASE("csp: op 7 MSP register immediate reads and writes one byte (I-57)")
{
    Rig rig;
    rig.msp.registers[0x40] = 0x5A;
    rig.load(0x0100, {0x7DA7, 0x7A40});   // WMPR mspa7,r1.low; RMPR r0.high,msp40
    rig.regs().setWr(1, 0x1281);
    rig.setPcr(0x41);
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(2) == 2);
    CHECK(rig.msp.registers[0xA7] == 0x81);
    CHECK(rig.regs().wr(0) == 0x5A00);
    CHECK(rig.sensedPcr() == 0x41);   // CC unchanged
}

TEST_CASE("csp: the storage control register (I-31)")
{
    Rig rig;
    rig.load(0x0100, {0x4132, 0x4372, 0x4532});   // RDSC r1; WTSC r3; RDSC r5, all (r2)-1
    rig.regs().setWr(1, 0xFFFF);
    rig.regs().setWr(2, 0x0000);
    rig.regs().setWr(3, 0x1077);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(1) == 0x0000);   // never written: 0000
    CHECK(rig.regs().wr(2) == 0xFFFF);
    rig.regs().setWr(2, 0x0000);
    REQUIRE(rig.core.step());
    rig.regs().setWr(2, 0x0000);
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(5) == 0x1077);
}

TEST_CASE("csp: op-4 I/O storage moves one byte through the channel port (I-33)")
{
    Rig rig;
    rig.io.storageByte = 0x9C;
    rig.cs.setWord(0x0300, 0xAABB);
    rig.load(0x0100, {0x434A, 0x453C, 0x4342});   // RDM 3,(r2)+1; WTCS 5,(r4)-1; RDM 3,(r2)
    rig.regs().setWr(0, 0x0040);
    rig.regs().setWr(2, 0x1000);
    rig.regs().setWr(4, 0x0601);   // CS byte address: word 0300, low byte
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.main[0x1000] == 0x9C);
    CHECK(rig.regs().wr(2) == 0x1001);
    REQUIRE(rig.core.step());
    CHECK(rig.io.log.back() == "OUT 40 5 bb");
    CHECK(rig.regs().wr(4) == 0x0600);
    // a device that moves nothing leaves storage as it was: the byte it is
    // handed is the storage byte
    rig.io.transfers = false;
    rig.msp.main[0x1001] = 0x77;
    REQUIRE(rig.core.step());
    CHECK(rig.io.log.back() == "IN 40 3 77");
    CHECK(rig.msp.main[0x1001] == 0x77);
}

TEST_CASE("csp: a refused main storage access is a machine check, nothing stored (I-06)")
{
    Rig rig;
    rig.msp.refuse.insert(0x2000);
    rig.load(0x0100, {0x41C2});   // STM r1.low,(r2)
    rig.regs().setLsr(0x0A, 0x0700);
    rig.regs().setWr(1, 0x0077);
    rig.regs().setWr(2, 0x2000);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.regs().marValue() == 0x0700);
    CHECK(rig.msp.main[0x2000] == 0x00);
    CHECK(rig.regs().lsr(0x08) == 0x0101);   // the main level's MAR points past it
}

TEST_CASE("csp: a main storage prefix writes register 3 back to the aligned halfword (I-46, 18.4)")
{
    Rig rig;
    rig.msp.main[0x1010] = 0x00;
    rig.msp.main[0x1011] = 0x34;
    rig.load(0x0100, {0x3211, 0xAB12});   // PFX ms[r2+11]; LIS (ea).high,12
    rig.regs().setWr(2, 0x1000);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.main[0x1010] == 0x12);
    CHECK(rig.msp.main[0x1011] == 0x34);
    CHECK(rig.regs().marValue() == 0x0102);
    CHECK_FALSE(rig.state.prefixPending);
}

TEST_CASE("csp: a prefixed op-4 data register 2 / 3 is the level's own (I-45)")
{
    Rig rig;
    rig.cs.setWord(0x0305, 0x4444);
    rig.load(0x0100, {0x3A05, 0x43A2});   // PFX cs[r2+05]; LCS r3,(ea)
    rig.regs().setWr(2, 0x0300);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(3) == 0x4444);
    CHECK(rig.cs.word(0x0305) == 0x4444);
}

// ==== op B through the ports =====================================================================

TEST_CASE("csp: op B reaches the device in WR0 low and processor control (I-66..I-68)")
{
    Rig rig;
    rig.io.senseValue = 0x5A;
    rig.processor.senseValue = 0x3C;
    rig.load(0x0100, {0xB30B, 0xB24A, 0xB453, 0xB58C, 0xB76D, 0xBAAE, 0xB1AF, 0xB6A9, 0xB3C3});
    rig.regs().setWr(0, 0x0040);
    rig.regs().setWr(1, 0x8100);
    rig.regs().setWr(3, 0x0000);
    rig.regs().setWr(5, 0x00FF);
    rig.regs().setWr(6, 0xFF00);
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(9) == 9);
    REQUIRE(rig.io.log.size() == 5);
    REQUIRE(rig.processor.log.size() == 4);
    CHECK(rig.io.log[0] == "IOL 40 3 0");         // IOL 3,r3.high
    CHECK(rig.io.log[1] == "IOS 40 2");           // IOS 2,r2.high
    CHECK(rig.regs().wr(2) == 0x5A00);
    CHECK(rig.io.log[2] == "SILSB 40");           // SILSB 4,r3.low
    CHECK(rig.io.log[3] == "IOCL 40 5 0");        // IOCL 5,r4.high
    CHECK(rig.processor.log[0] == "MPS 7");       // MPS 7,r5.high
    CHECK(rig.regs().wr(5) == 0x3CFF);
    CHECK(rig.processor.log[1] == "MPLF a ff");   // MPLF a,r6.high: a register form
    CHECK(rig.processor.log[2] == "MPLF 1 f");    // b1af: a sub-code form
    CHECK(rig.processor.log[3] == "MPLF 6 81");   // MPLF 6,r1.high
    CHECK(rig.io.log[4] == "IOCS 40 3");          // IOCS 3,r3.low
}

TEST_CASE("csp: sense answers: a word, nothing, bad parity (P-31, P-37)")
{
    Rig rig;
    rig.regs().setLsr(0x0A, 0x0700);
    rig.processor.useSensed = true;
    rig.io.useSensed = true;
    rig.load(0x0100, {0xB666, 0xB34A, 0xB345});   // MPS 6,r6; IOS 3,r2.high; IOS 3,r5.low
    rig.regs().setWr(2, 0x1111);
    rig.regs().setWr(5, 0x2222);
    rig.regs().setMarValue(0x0100);
    rig.processor.sensed = CspSensed{0xBEEF, true, false, false};
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(6) == 0xBEEF);           // the whole register, whatever the byte select
    rig.io.sensed = CspSensed{0x0055, false, true, false};
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(2) == 0x1111);           // nothing loaded
    rig.io.sensed = CspSensed{0x0033, false, false, true};
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(5) == 0x2233);
    CHECK(rig.state.level == CspLevel::Main);    // sensing it is no check (536x)
    rig.load(0x0103, {0x6515});                  // XR r5.low,r5.low reads the bad byte
    REQUIRE(rig.core.step());
    CHECK(rig.state.processorErrorByte == 0x10); // a data flow parity check
    CHECK(rig.state.level == CspLevel::MachineCheck);
}

TEST_CASE("csp: JIO after F,B and IOBOC with its target word (I-22..I-25)")
{
    Rig rig;
    rig.io.condition = true;
    rig.load(0x0100, {0xBFAB, 0x3540});
    rig.regs().setWr(0, 0x00A0);
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(2) == 2);
    CHECK(rig.io.log.back() == "COND a0 5");
    CHECK(rig.regs().marValue() == 0x0140);
    CHECK_FALSE(rig.state.baseDisplacementDisabled);   // the op 3 consumed it

    rig.load(0x0140, {0xB2D0, 0x0567});
    REQUIRE(rig.core.step());
    CHECK(rig.regs().marValue() == 0x0567);
    rig.io.condition = false;
    rig.load(0x0567, {0xB2D0, 0x0123});
    REQUIRE(rig.core.step());
    CHECK(rig.regs().marValue() == 0x0569);
}

TEST_CASE("csp: an op 3 reached by a branch after F,B is a JIO (the latch)")
{
    Rig rig;
    rig.io.condition = true;
    rig.load(0x0100, {0xBFAB, 0x0200});
    rig.load(0x0200, {0x3540});   // the word before it is not BFAB
    rig.regs().setWr(0, 0x00A0);
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(3) == 3);
    CHECK(rig.regs().marValue() == 0x0240);
}

// ==== control storage: installed size, parity, BAR =============================================

TEST_CASE("csp: a bad-parity control storage word read is a storage check (P-34)")
{
    Rig rig;
    rig.cs.setWord(0x0300, 0x1111, true);
    rig.load(0x0100, {0x41A2});   // LCS r1,(r2)
    rig.regs().setLsr(0x0A, 0x0700);
    rig.regs().setWr(2, 0x0300);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.processorErrorByte == 0x80);
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.regs().wr(1) == 0x1111);
}

TEST_CASE("csp: with checks disabled an error sets the PEB but enters no level (P-35)")
{
    Rig rig(0x8000);
    rig.state.checksEnabled = false;
    rig.load(0x0100, {0x41A4});
    rig.regs().setLsr(0x0A, 0x0700);
    rig.regs().setWr(1, 0x2222);
    rig.regs().setWr(4, 0x9000);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    CHECK(rig.state.processorErrorByte == 0x08);
    CHECK(rig.regs().wr(1) == 0x2222);   // nothing loaded
    CHECK(rig.regs().marValue() == 0x0101);
}

TEST_CASE("csp: word forms ignore the BAR (I-28)")
{
    Rig rig;
    rig.state.bankAddress = true;
    rig.load(0x0100, {0x41E2});   // STCS r1,(r2)
    rig.regs().setWr(1, 0x4321);
    rig.regs().setWr(2, 0x0018);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.cs.word(0x0018) == 0x4321);
}

// ==== levels and interrupts (02 §3, §5.1, §6.4) ===================================================

TEST_CASE("csp: an interrupt enters the requesting level of the highest priority, 1 before 5, at its MAR (P-08, P-09, P-20)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.regs().setLsr(0x0C, 0x0400);   // level 1's MAR
    rig.regs().setLsr(0x2C, 0x0500);   // level 4's MAR
    rig.load(0x0100, {0xA000});
    rig.load(0x0400, {0xA101});
    rig.load(0x0500, {0xA102});
    rig.state.request[1] = true;
    rig.state.request[4] = true;
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L1);
    CHECK(rig.regs().lsr(0x0C) == 0x0401);
    CHECK(rig.regs().lsr(0x2C) == 0x0500);   // level 4 waits
    CHECK(rig.regs().lsr(0x08) == 0x0100);   // main did not run
    CHECK(rig.regs().lsr(0x11) == 0x0001);   // level 1's r1 is LSR 11
}

TEST_CASE("csp: of every two levels the lower number interrupts the other, and never the reverse (P-08)")
{
    const uint8_t mar[] = {0x08, 0x0C, 0x0E, 0x28, 0x2C, 0x2E};
    for (int running = 1; running <= 5; ++running) {
        for (int asking = 1; asking <= 5; ++asking) {
            if (asking == running) continue;
            CAPTURE(running);
            CAPTURE(asking);
            Rig rig;
            rig.state.interruptsEnabled = true;
            rig.setLevel(static_cast<CspLevel>(running));
            rig.state.request[running] = true;
            rig.state.request[asking] = true;
            rig.regs().setLsr(mar[running], 0x0100);
            rig.regs().setLsr(mar[asking], 0x0200);
            rig.load(0x0100, {0xA000});
            rig.load(0x0200, {0xA000});
            REQUIRE(rig.core.step());
            CHECK(rig.state.level == static_cast<CspLevel>(std::min(running, asking)));
        }
    }
}

TEST_CASE("csp: a supervisor call waits for the timer's handler, which reads a pointer in two steps (P-08)")
{
    // Level 2 loads two words that level 5 rewrites.  It must get both old
    // or both new.
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.regs().setLsr(0x0E, 0x0300);                       // level 2
    rig.regs().setLsr(0x2E, 0x0400);                       // level 5
    rig.cs.setWord(0x0015, 0x1111);
    rig.cs.setWord(0x0016, 0x2222);
    rig.load(0x0100, {0xA000, 0xA000, 0xA000});
    rig.load(0x0300, {0xE215, 0xE316, 0xA000});            // L r2,[15]; L r3,[16]
    rig.load(0x0400, {0xE815, 0xE816, 0xB200});            // ST r0,[15]; ST r0,[16]; reset level 5
    rig.regs().setMarValue(0x0100);
    rig.state.request[2] = true;
    REQUIRE(rig.core.step());
    REQUIRE(rig.state.level == CspLevel::L2);
    rig.state.request[5] = true;                           // the supervisor call, between the two loads
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L2);
    CHECK(rig.regs().lsr(0x1A) == 0x1111);
    CHECK(rig.regs().lsr(0x1B) == 0x2222);
    rig.state.request[2] = false;                          // as level 2's own reset would
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    REQUIRE(rig.core.step());                              // now level 5
    CHECK(rig.state.level == CspLevel::L5);
}

TEST_CASE("csp: a checkpoint of 0.6.0 with level 5 running over level 2 goes on, and level 2 is entered once")
{
    // 0.6.0 let level 5 interrupt level 2.
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.setLevel(CspLevel::L5);
    rig.state.request[2] = true;
    rig.state.request[5] = true;
    rig.state.returnLevel[5] = CspLevel::L2;
    rig.state.returnLevel[2] = CspLevel::Main;
    rig.regs().setLsr(0x0E, 0x0300);
    rig.regs().setLsr(0x2E, 0x0400);
    rig.load(0x0300, {0xA000, 0xA000});
    rig.load(0x0400, {0xA000, 0xA000});
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L5);
    CHECK(rig.state.returnLevel[2] == CspLevel::Main);
    rig.state.request[5] = false;
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L2);
    rig.state.request[2] = false;
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
}

TEST_CASE("csp: the timer's interrupt raised by the clock tick is seen at that sample (P-26, P-30)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.state.timerLevelCode = 0;      // level 2
    rig.processor.raiseTimerAt = 2;
    rig.regs().setLsr(0x0E, 0x0300);
    rig.load(0x0100, {0xA000, 0xA000});
    rig.load(0x0300, {0xA000});
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L2);
    CHECK(rig.regs().lsr(0x0E) == 0x0301);
    rig.state.timerLatch = false;   // the timer's reset
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
}

TEST_CASE("csp: no interrupt between a prefix and its instruction, nor from a lower level (P-20, I-51)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.setLevel(CspLevel::L3);
    rig.state.request[3] = true;
    rig.state.request[4] = true;   // lower priority: waits
    rig.regs().setLsr(0x28, 0x0100);
    rig.load(0x0100, {0x3A05, 0xE6EA});
    rig.regs().setWr(2, 0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L3);
    CHECK(rig.regs().wr(6) == 0x0105);
}

TEST_CASE("csp: a level ends after resetting its own request and returns (P-10)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.regs().setLsr(0x2E, 0x0200);
    rig.load(0x0100, {0xA000, 0xA001});
    rig.load(0x0200, {0xA1FF, 0xB200});   // level 5: LI, then IOL 2 at device 00 resets the request
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    rig.state.request[5] = true;
    REQUIRE(rig.core.step());   // taken right away
    CHECK(rig.state.level == CspLevel::L5);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    CHECK(rig.regs().lsr(0x2E) == 0x0202);   // the next entry resumes after the reset
    REQUIRE(rig.core.step());
    CHECK(rig.regs().lsr(0x08) == 0x0102);
}

TEST_CASE("csp: a nested level returns to the level it interrupted (P-08, P-10)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.regs().setLsr(0x0E, 0x0300);   // level 2
    rig.regs().setLsr(0x2E, 0x0400);   // level 5
    rig.load(0x0100, {0xA000});
    rig.load(0x0300, {0xA000, 0xA000});
    rig.load(0x0400, {0xA000, 0xA000});
    rig.regs().setMarValue(0x0100);
    rig.state.request[5] = true;
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L5);
    rig.state.request[2] = true;
    REQUIRE(rig.core.step());   // level 2 interrupts level 5
    CHECK(rig.state.level == CspLevel::L2);
    CHECK(rig.regs().lsr(0x2E) == 0x0401);
    rig.state.request[2] = false;   // as level 2's own reset would
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::L5);
    rig.state.request[5] = false;
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
}

TEST_CASE("csp: each level has its own condition latches (P-09a)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.regs().setLsr(0x2C, 0x0300);
    rig.load(0x0100, {0xA000, 0x2630});           // main: LI; JZ 30
    rig.load(0x0300, {0xC1FF, 0xC100, 0xA000});   // level 4: CI ff (Negative), CI 00 (Zero)
    rig.setPcr(0x40);                             // main: Positive
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    rig.state.request[4] = true;
    rig.regs().setWr(1, 0x0000);
    REQUIRE(rig.core.step());   // level 4 starts with main's latches and changes them
    CHECK(rig.state.level == CspLevel::L4);
    CHECK(rig.sensedPcr() == 0x22);
    rig.state.request[4] = false;
    rig.regs().setWr(1, 0x0000);
    REQUIRE(rig.core.step());   // level 4's CI 00, then the level ends
    CHECK(rig.state.level == CspLevel::Main);
    CHECK(rig.sensedPcr() == 0x42);   // main's own Positive
    rig.state.request[4] = true;
    REQUIRE(rig.core.step());         // level 4 again, with its own latches: Zero
    CHECK(rig.state.level == CspLevel::L4);
    CHECK(rig.sensedPcr() == 0x12);
}

TEST_CASE("csp: a machine check enters after the instruction and F,2 returns (P-33, P-03)")
{
    Rig rig(0x8000);
    rig.regs().setLsr(0x0A, 0x0700);
    rig.load(0x0100, {0x41A4, 0xA0EE});
    rig.load(0x0700, {0xA211, 0xBFA2});   // handler: LI r2.low,11; MPLF f,2
    rig.regs().setWr(4, 0x9000);
    rig.setPcr(0x40);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.state.interruptedLevel == CspLevel::Main);
    CHECK(rig.state.processorErrorByte == 0x08);
    REQUIRE(rig.core.step());
    CHECK(rig.regs().lsr(0x02) == 0x0011);   // the machine-check level runs on main's WRs
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    CHECK(rig.sensedPcr() == 0x42);          // main's latches kept (Positive, Low decoded)
    REQUIRE(rig.core.step());
    CHECK(rig.regs().wr(0) == 0x00EE);
}

TEST_CASE("csp: F,2 off the machine-check level changes no level")
{
    Rig rig;
    rig.load(0x0100, {0xBFA2, 0xA000});
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::Main);
    CHECK_FALSE(rig.state.machineCheckResetRequest);
}

TEST_CASE("csp: F,9 enters the machine-check level even with checks disabled (P-35)")
{
    Rig rig;
    rig.state.checksEnabled = false;
    rig.regs().setLsr(0x0A, 0x0700);
    rig.load(0x0100, {0xBFA9});
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.regs().lsr(0x08) == 0x0101);
    CHECK_FALSE(rig.state.machineCheckSetRequest);
}

TEST_CASE("csp: machineCheck() from outside is taken before the next instruction")
{
    Rig rig;
    rig.regs().setLsr(0x0A, 0x0700);
    rig.load(0x0100, {0xA000});
    rig.load(0x0700, {0xA001});
    rig.regs().setMarValue(0x0100);
    rig.core.machineCheck(0x02);
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::MachineCheck);
    CHECK(rig.regs().wr(0) == 0x0001);
    CHECK(rig.state.processorErrorByte == 0x02);
    CHECK(rig.regs().lsr(0x08) == 0x0100);
}

TEST_CASE("csp: a machine check on the machine-check level stops the CSP (P-36)")
{
    Rig rig(0x8000);
    rig.setLevel(CspLevel::MachineCheck);
    rig.regs().setLsr(0x0A, 0x0700);
    rig.load(0x0700, {0x41A4});
    rig.regs().setWr(4, 0x9000);
    REQUIRE(rig.core.step());
    CHECK(rig.state.stop == CspStop::NestedMachineCheck);
    CHECK(rig.state.stopAddress == 0x0700);
    CHECK_FALSE(rig.core.step());
}

TEST_CASE("csp: no interrupt is taken on the machine-check level (P-08)")
{
    Rig rig;
    rig.state.interruptsEnabled = true;
    rig.setLevel(CspLevel::MachineCheck);
    rig.regs().setLsr(0x0A, 0x0700);
    rig.load(0x0700, {0xA000});
    rig.state.request[5] = true;
    REQUIRE(rig.core.step());
    CHECK(rig.state.level == CspLevel::MachineCheck);
}

TEST_CASE("csp: a stop processor control raises is reported at the instruction")
{
    Rig rig;
    rig.load(0x0100, {0xA000, 0xBFAE, 0xA000});
    rig.regs().setMarValue(0x0100);
    CHECK(rig.core.run(10) == 2);
    CHECK(rig.state.stop == CspStop::Wait);
    CHECK(rig.state.stopAddress == 0x0101);
}

// ==== the register file (P-01..P-04) ===============================================================

TEST_CASE("csp: the P3 local storage register map (P-01, P-03)")
{
    Rig rig;
    CspRegisterFile& r = rig.regs();
    const struct {
        CspLevel level;
        uint8_t wr0, mar, mab;
    } map[] = {
        {CspLevel::Main, 0x00, 0x08, 0x09}, {CspLevel::L1, 0x10, 0x0C, 0x0D}, {CspLevel::L2, 0x18, 0x0E, 0x0F},
        {CspLevel::L3, 0x20, 0x28, 0x29},   {CspLevel::L4, 0x30, 0x2C, 0x2D}, {CspLevel::L5, 0x38, 0x2E, 0x2F},
        {CspLevel::MachineCheck, 0x00, 0x0A, 0x0B},
    };
    for (const auto& m : map) {
        CHECK(r.workRegister(m.level, 0) == m.wr0);
        CHECK(r.workRegister(m.level, 7) == m.wr0 + 7);
        CHECK(r.mar(m.level) == m.mar);
        CHECK(r.mab(m.level) == m.mab);
    }
    rig.setLevel(CspLevel::L4);
    r.setWr(3, 0x1234);
    CHECK(r.lsr(0x33) == 0x1234);
    r.setWrByte(3, true, 0xAB);
    CHECK(r.wr(3) == 0xAB34);
    CHECK(r.wrByte(3, false) == 0x34);
    r.setMarValue(0x0777);
    CHECK(r.lsr(0x2C) == 0x0777);
    r.setLsr(0x0B, 0xE085);
    CHECK(r.src() == 0xE085);
}

TEST_CASE("csp: under a main storage prefix a byte operation on the low byte works on the byte at EA (18.4)")
{
    // Even EA: the low byte is the byte at EA, the halfword's high byte.
    Rig rig;
    rig.msp.main[0x1010] = 0x00;
    rig.msp.main[0x1011] = 0x00;
    rig.load(0x0100, {0x3210, 0x93F0, 0x3211, 0x930F});   // PFX ms[r2+10]; SBNS (ea).low,f0; PFX ms[r2+11]; SBNS (ea).low,0f
    rig.regs().setWr(2, 0x1000);
    rig.regs().setMarValue(0x0100);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.main[0x1010] == 0xF0);
    CHECK(rig.msp.main[0x1011] == 0x00);
    REQUIRE(rig.core.step());
    CHECK(rig.msp.main[0x1010] == 0xF0);
    CHECK(rig.msp.main[0x1011] == 0x0F);
}

TEST_CASE("csp: a main storage load or store takes one CSP cycle more; the instruction count does not change (18.4)")
{
    Rig rig;
    rig.load(0x0100, {0x4182, 0x41C2, 0x49F2, 0x49B2, 0x7111});   // LM; STM; STMH; LMH; XR
    rig.regs().setWr(2, 0x1000);
    rig.regs().setMarValue(0x0100);
    uint64_t t = rig.state.clockTime;
    const uint64_t n = rig.state.instructions;
    for (int i = 0; i < 4; ++i) {
        REQUIRE(rig.core.step());
        CHECK(rig.state.clockTime - t == kCspMainStorageExtraTenthNanos);
        t = rig.state.clockTime;
    }
    REQUIRE(rig.core.step());
    CHECK(rig.state.clockTime == t);
    CHECK(rig.state.instructions == n + 5);
}

TEST_CASE("csp: STMH at an odd address reports a bad-parity byte at the byte it was stored in (18.4)")
{
    for (const uint8_t bad : {uint8_t{2}, uint8_t{1}}) {
        CAPTURE(int{bad});
        Rig rig;
        rig.load(0x0100, {0x49F2});   // STMH r1,(r2)+2
        rig.regs().setWr(1, 0x5678);
        rig.regs().setWr(2, 0x1001);
        rig.regs().setMarValue(0x0100);
        rig.state.lsrBadParity[1] = bad;   // main level: WR1 is LSR 01
        rig.core.step();
        CHECK(rig.msp.main[0x1000] == 0x56);
        CHECK(rig.msp.main[0x1001] == 0x78);
        CHECK(rig.msp.parityChecks == std::vector<uint16_t>{static_cast<uint16_t>(bad == 2 ? 0x1000 : 0x1001)});
    }
}
