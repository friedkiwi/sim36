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

#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"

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

// One CSP with its stand-ins.  Control storage starts zeroed, as the
// vectors assume, unless `zero` is false (the BEA3 fill stays).
struct Rig {
    CspFamily family;
    CspState state;
    ControlStore cs;
    FakeMsp msp;
    FakeIo io{state};
    FakeProcessor processor{state};
    CspCore core{state, cs, family, msp, io, processor};

    explicit Rig(uint32_t installed = 0x10000, bool zero = true, CspConvention convention = CspConvention::P3)
        : family(familyOf(convention, installed)), cs(installed)
    {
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
std::string runVector(const Vector& vec, CspConvention convention = CspConvention::P3)
{
    Rig rig(installedOf(vec), true, convention);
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

void runAll(const std::vector<Vector>& table, CspConvention convention = CspConvention::P3)
{
    for (const Vector& v : table) {
        const std::string bad = runVector(v, convention);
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
    {"ST-17", 0x0100, {0x49F2}, "r1=5678 r2=1000", 1, "ms1000=56 ms1001=78 r2=1002", "STMH"},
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
    {"PFX-10", 0x0100, {0x3210, 0xE4EB}, "r2=1000 ms100f=12 ms1010=34", 1, "r4=1234",
     "main storage word at EA is bytes EA - 1, EA (INFERRED)"},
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

// needs CspProcessorControl (track C): processor load/sense of the PCR and the ILBB
TEST_CASE("csp: processor load and sense vectors (IO-01..IO-06)" * doctest::skip()) { runAll(kIoProcessorControl); }
// needs Channel (track C): the channel register at device 00
TEST_CASE("csp: channel register vector (IO-08)" * doctest::skip()) { runAll(kIoChannel); }
// needs CspProcessorControl and Channel (track C): E,5 and the level 5 controls at device 00
TEST_CASE("csp: level 5 vectors (IO-09..IO-11)" * doctest::skip()) { runAll(kIoLevels); }
// needs the Stage 3 register file (a later family than milestone 2's 5362)
TEST_CASE("csp: Stage 3 register file vectors (MVR-07, S3-01, S3-02)" * doctest::skip())
{
    runAll(kStage3, CspConvention::S3);
}

// The level 5 vectors' sequences with this file's stand-ins for E,5 and the
// device 00 level 5 controls: what the core itself must do for them.
TEST_CASE("csp: level 5 vectors on stand-in processor control (IO-09..IO-11)") { runAll(kIoLevels); }
