// The MSP takes an operand as one piece of storage when it can, and byte by
// byte otherwise.  Both must leave the same machine.  A watch anywhere in
// storage sends every operand down the byte path, so these tests run each
// instruction on a machine without one and on a machine with one and compare
// the two.  The cases are random, from fixed seeds.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/InstructionSet.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/MspHardwareControl.h"
#include "Processors/MspServiceHost.h"

using namespace sim36;
using namespace sim36::processors;
using machine::MachineState;

namespace {

constexpr int kPage = MachineState::kPageBytes;
constexpr int kPages = 16;
constexpr int kStorage = kPages * kPage;
// The byte path's watch is on the last page, which no ATR names and no
// untranslated address of these tests reaches.
constexpr int kUsedPages = kPages - 1;

// Remembers the last storage exception, which carries the failing address.
class Host : public MspServiceHost {
public:
    std::string modelName() const override { return "test"; }
    controlstorage::DispatchClass classify(uint8_t) const override { return controlstorage::DispatchClass::Immediate; }
    bool svc(controlstorage::SvcRequest&) override { return true; }
    std::string lastRefusal() const override { return ""; }
    bool raiseStorageProtection(uint16_t logical, bool forWrite, StorageExceptionCause) override
    {
        protection = logical | (forWrite ? 0x10000 : 0);
        return false;
    }
    bool consumeInvalidOpcodeCheck(uint16_t) override { return true; }
    bool extendedControlStore(uint8_t, uint8_t, uint16_t) override { return true; }
    MspEventOutcome onHardwareStop(MspStopCause cause) override
    {
        stop = cause;
        return MspEventOutcome::Level5Pending;
    }
    int protection = -1;
    MspStopCause stop = MspStopCause::None;
};

struct Machine {
    MachineState m{kStorage};
    monitor::Tracer t;
    Host host;
    MainStorageProcessor msp{m, host, t};

    Machine(bool hardware, bool byteByByte)
    {
        msp.reset();
        if (hardware) msp.enableHardwareSurfaces(MspCardGeneration::Stage3);
        if (!byteByByte) return;
        m.onWatchWrite = [](int, int, const std::vector<uint8_t>&, const std::vector<uint8_t>&) {};
        m.addWatch(kStorage - 1, kStorage - 1);
    }
    void load(const MachineState& from)
    {
        m.msp = from.msp;
        std::copy(std::begin(from.atr), std::end(from.atr), std::begin(m.atr));
        std::memcpy(m.raw(), from.raw(), kStorage);
    }
    bool step()
    {
        host.protection = -1;
        host.stop = MspStopCause::None;
        msp.start();
        return msp.step();
    }
};

std::string registers(const machine::MspRegisters& r)
{
    return fmt::format("iar={:04X} arr={:04X} xr={:04X},{:04X} psr={:02X} pmr={:02X} pact={:02X},{:02X},{:02X},{:02X} wr={:04X}",
                       r.iar, r.arr, r.xr1, r.xr2, r.psr(), r.pmr(), r.pactDir, r.pactXr1, r.pactXr2, r.pactIar,
                       fmt::join(r.wr, ","));
}

std::string outcome(Machine& x, bool ran)
{
    return fmt::format("{} {} stop={} n={} preempt={} loop={} protection={:05X} cause={} checks={}", registers(x.m.msp),
                       ran ? "ran" : "stopped", x.msp.stopReason(), x.msp.instructionsExecuted(),
                       x.msp.atPreemptionPoint(), x.msp.atSelfLoop(), x.host.protection, static_cast<int>(x.host.stop),
                       x.m.copyCheckHistory().size());
}

class Random {
public:
    explicit Random(uint32_t seed) : g_(seed) {}
    // The engine's own sequence, which is the same with every library.
    int below(int n) { return static_cast<int>(g_() % static_cast<uint32_t>(n)); }
    bool oneIn(int n) { return below(n) == 0; }
    uint8_t byte() { return static_cast<uint8_t>(g_() >> 7); }

private:
    std::mt19937 g_;
};

struct Count {
    int ran = 0, protection = 0, addressing = 0, crossed = 0, overlapped = 0;
};

// Zoned digits, blanks for ED, and anything.
void fill(Random& r, MachineState& m)
{
    for (int i = 0; i < kUsedPages * kPage; ++i) {
        const int kind = r.below(8);
        const uint8_t b = r.byte();
        m.raw()[i] = kind < 2 ? uint8_t{0x20} : kind < 5 ? static_cast<uint8_t>(0xF0 | (b % 10))
                     : kind == 5 ? static_cast<uint8_t>(0xD0 | (b % 10)) : kind == 6 ? uint8_t{0xF0} : b;
    }
}

// Random registers, and `opcode` at 0100 with operand 1 through XR1 and
// operand 2, if there is one, through XR2.
void prepare(Random& r, MachineState& m, uint8_t opcode, Count& count)
{
    // Logical pages in any frame, two of them often in the same one; one in
    // ten protected or beyond main storage.
    for (int i = 0; i < 32; ++i) {
        const int kind = r.below(20);
        m.atr[MachineState::kAtrTaskGroup0 + i] =
            kind == 0 ? MachineState::kAtrProtect : kind == 1 ? uint16_t{0x200} : static_cast<uint16_t>(r.below(kUsedPages));
    }
    machine::MspRegisters& s = m.msp;
    s.reset();
    const bool translated = !r.oneIn(4);
    s.pactXr1 = translated ? 0x80 : 0;
    s.pactXr2 = translated && !r.oneIn(8) ? 0x80 : 0;
    s.arr = static_cast<uint16_t>(r.below(0x10000));
    s.loadPsr(static_cast<uint8_t>(r.below(0x40)));
    for (uint16_t& w : s.wr) w = static_cast<uint16_t>(r.below(0x10000));

    // Short fields, the three-byte register forms, and any Q-byte.
    const uint8_t q = r.oneIn(3) ? static_cast<uint8_t>(r.below(8))
                      : r.oneIn(6) ? static_cast<uint8_t>(0xA0 + r.below(4)) : r.byte();
    const int displacement = r.below(8);
    const auto place = [&] {
        const int page = r.below(kUsedPages) * kPage;
        // Half of them around the start of a page, where a field crosses.
        return static_cast<uint16_t>(page + (r.oneIn(2) ? r.below(10) - 4 : r.below(kPage)));
    };
    s.xr1 = place();
    const bool overlap = r.oneIn(2);
    s.xr2 = overlap ? static_cast<uint16_t>(s.xr1 + r.below(64) - 32) : place();
    if ((s.xr1 + displacement) % kPage < 4) ++count.crossed;
    if (overlap) ++count.overlapped;

    s.iar = 0x0100;
    const uint8_t code[] = {opcode, q, static_cast<uint8_t>(displacement), static_cast<uint8_t>(r.below(8))};
    std::memcpy(m.raw() + 0x0100, code, sizeof code);
}

// Opcodes with operand 1 through XR1, and operand 2 through XR2.
uint8_t twoAddress(int operation) { return static_cast<uint8_t>(0x60 | operation); }
uint8_t oneAddress(int operation) { return static_cast<uint8_t>(0x70 | operation); }

void compare(const std::string& name, uint8_t opcode, bool hardware, uint32_t seed)
{
    CAPTURE(name);
    CAPTURE(hardware);
    Random random(seed);
    Machine whole(hardware, false), bytes(hardware, true);
    Count count;
    for (int i = 0; i < 1500; ++i) {
        if (i % 50 == 0) fill(random, whole.m);
        prepare(random, whole.m, opcode, count);
        bytes.load(whole.m);
        const bool ran1 = whole.step(), ran2 = bytes.step();
        const std::string one = outcome(whole, ran1), two = outcome(bytes, ran2);
        const bool sameStorage = std::memcmp(whole.m.raw(), bytes.m.raw(), kStorage) == 0;
        if (one != two || !sameStorage) {
            CAPTURE(i);
            CHECK(one == two);
            REQUIRE(sameStorage);
            return;
        }
        if (ran1) ++count.ran;
        else if (whole.host.protection >= 0 || whole.host.stop == MspStopCause::StorageException) ++count.protection;
        else if (one.find("outside") != std::string::npos) ++count.addressing;
    }
    // The cases reach what they are for.
    CHECK(count.ran > 500);
    CHECK(count.protection > 10);
    CHECK(count.addressing > 10);
    CHECK(count.crossed > 100);
    CHECK(count.overlapped > 100);
}

struct Case {
    const char* name;
    uint8_t opcode;
};

}  // namespace

TEST_CASE("msp paths: an operand in one piece and byte by byte leave the same machine")
{
    const Case cases[] = {
        {"ZAZ", twoAddress(0x4)}, {"AZ", twoAddress(0x6)},  {"SZ", twoAddress(0x7)},  {"MVX", twoAddress(0x8)},
        {"ED", twoAddress(0xA)},  {"ITC", twoAddress(0xB)}, {"MVC", twoAddress(0xC)}, {"CLC", twoAddress(0xD)},
        {"ALC", twoAddress(0xE)}, {"SLC", twoAddress(0xF)}, {"ST", oneAddress(0x4)},  {"L", oneAddress(0x5)},
        {"A", oneAddress(0x6)},   {"S", oneAddress(0x7)},   {"TBN", oneAddress(0x8)}, {"TBF", oneAddress(0x9)},
        {"SBN", oneAddress(0xA)}, {"SBF", oneAddress(0xB)}, {"MVI", oneAddress(0xC)}, {"CLI", oneAddress(0xD)},
        {"SRC", oneAddress(0xE)}, {"SLI", oneAddress(0xF)},
    };
    uint32_t seed = 1;
    for (const Case& c : cases) {
        compare(c.name, c.opcode, false, seed++);
        compare(c.name, c.opcode, true, seed++);
    }
}

TEST_CASE("msp paths: an observer and a watch see every byte of a move, rightmost first")
{
    Machine x(false, false);
    const uint8_t mvc[] = {0x0C, 0x03, 0x10, 0x13, 0x10, 0x14};   // the field fill: four bytes, one to the left
    std::memcpy(x.m.raw() + 0x0100, mvc, sizeof mvc);
    x.m.raw()[0x1014] = 0x40;
    std::vector<int> observed, watched;
    SUBCASE("observer")
    {
        x.m.onObservedWrite = [&](int at, int length, const std::vector<uint8_t>& before, const std::vector<uint8_t>& after) {
            CHECK(length == 1);
            CHECK(before == std::vector<uint8_t>{0x00});
            CHECK(after == std::vector<uint8_t>{0x40});
            observed.push_back(at);
        };
        x.m.msp.iar = 0x0100;
        REQUIRE(x.step());
        CHECK(observed == std::vector<int>{0x1013, 0x1012, 0x1011, 0x1010});
    }
    SUBCASE("watch")
    {
        x.m.onWatchWrite = [&](int at, int, const std::vector<uint8_t>&, const std::vector<uint8_t>&) { watched.push_back(at); };
        x.m.addWatch(0x1011, 0x1012);
        x.m.msp.iar = 0x0100;
        REQUIRE(x.step());
        CHECK(watched == std::vector<int>{0x1012, 0x1011});
    }
    CHECK(x.m.readHalf(0x1010) == 0x4040);
    CHECK(x.m.readHalf(0x1012) == 0x4040);
}

TEST_CASE("msp paths: every opcode is fetched as it is decoded")
{
    // In the middle of a page the fetch decodes straight from storage, at a
    // page's end byte by byte; decode() always does the latter.
    Machine x(false, false);
    x.t.flags |= monitor::TraceHistory;
    Random random(99);
    int wrong = 0;
    for (int i = 0; i < 256 * 256; ++i) {
        uint8_t code[InstructionSet::kMaxLength];
        for (uint8_t& b : code) b = random.byte();
        code[0] = static_cast<uint8_t>(i >> 8);
        code[2] = static_cast<uint8_t>(i);   // an SVC's length follows from its R byte
        const int at = i % 2 == 0 ? 0x1100 : 0x1800 - i % 7;
        std::memcpy(x.m.raw() + at, code, sizeof code);
        x.m.msp.reset();
        x.m.msp.iar = static_cast<uint16_t>(at);
        const Instruction expected = x.msp.decode(at);
        x.step();
        const MainStorageProcessor::HistoryEntry fetched = x.msp.history(1).at(0);
        const int rByte = InstructionSet::isSvc(code[0]) ? code[2] : -1;
        if (fetched.iar != at || fetched.length != expected.length || fetched.raw != expected.raw ||
            expected.length != InstructionSet::length(code[0], rByte) ||
            expected.operation != InstructionSet::operation(code[0]) ||
            !std::equal(code, code + expected.length, fetched.raw.begin()))
            ++wrong;
    }
    CHECK(wrong == 0);
}

TEST_CASE("msp paths: only a taken backward jump to itself is a self loop")
{
    struct Step {
        const char* name;
        std::vector<uint8_t> code;
        bool loop;
    };
    const Step steps[] = {
        {"JC to itself", {0xF1, 0x00, 0x03}, true},
        {"JC to itself, not taken", {0xF1, 0x80, 0x03}, false},
        {"JC backwards past itself", {0xF1, 0x00, 0x04}, false},
        {"JC forwards", {0xF2, 0x00, 0x03}, false},
        {"MVI", {0x3C, 0x00, 0x20, 0x00}, false},
        {"MVC", {0x0C, 0x03, 0x20, 0x03, 0x20, 0x13}, false},
    };
    for (bool hardware : {false, true}) {
        // Decoded from storage, decoded across a page's end, and byte by byte.
        for (int at : {0x0100, 0x07FE}) {
            for (bool byteByByte : {false, true}) {
                Machine x(hardware, byteByByte);
                for (const Step& s : steps) {
                    // Each follows a self loop, so nothing may be left of it.
                    const std::string name = s.name;
                    CAPTURE(name);
                    CAPTURE(hardware);
                    CAPTURE(at);
                    const uint8_t loop[] = {0xF1, 0x00, 0x03};
                    std::memcpy(x.m.raw() + at, loop, sizeof loop);
                    x.m.msp.iar = static_cast<uint16_t>(at);
                    REQUIRE(x.step());
                    CHECK(x.msp.atSelfLoop());
                    std::copy(s.code.begin(), s.code.end(), x.m.raw() + at);
                    REQUIRE(x.step());
                    CHECK(x.msp.atSelfLoop() == s.loop);
                }
            }
        }
    }
}

// The two paths share the translation of a single byte and the decimal
// arithmetic, so these are checked against a model of their own.

TEST_CASE("msp paths: every byte of a field goes through its own page's translation")
{
    Random random(7);
    Machine x(false, false);
    std::vector<uint8_t> expected(kStorage);
    Count count;
    int wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        if (i % 1000 == 0) fill(random, x.m);
        prepare(random, x.m, twoAddress(0xC), count);
        std::memcpy(expected.data(), x.m.raw(), kStorage);
        const machine::MspRegisters& r = x.m.msp;
        const uint8_t* code = x.m.raw() + 0x0100;
        bool completes = true;
        for (int k = 0; k <= code[1] && completes; ++k) {
            int to = 0, from = 0;
            completes = x.m.resolve(static_cast<uint16_t>(r.xr2 + code[3] - k), r.pactXr2, x.msp.taskAtrBase(), false, from) &&
                        x.m.inRange(from, 1) &&
                        x.m.resolve(static_cast<uint16_t>(r.xr1 + code[2] - k), r.pactXr1, x.msp.taskAtrBase(), true, to) &&
                        x.m.inRange(to, 1);
            if (completes) expected[static_cast<std::size_t>(to)] = expected[static_cast<std::size_t>(from)];
        }
        if (x.step() != completes || std::memcmp(x.m.raw(), expected.data(), kStorage) != 0) ++wrong;
        if (completes) ++count.ran;
    }
    CHECK(wrong == 0);
    CHECK(count.ran > 5000);
    CHECK(count.ran < 19000);
}

TEST_CASE("msp paths: AZ and SZ of any length against plain decimal arithmetic")
{
    Random random(8);
    Machine x(false, false);
    const auto minus = [](uint8_t b) { return (b & 0xF0) == 0xB0 || (b & 0xF0) == 0xD0; };
    int wrong = 0, overflows = 0;
    for (int i = 0; i < 20000; ++i) {
        const bool subtract = random.oneIn(2);
        const uint8_t q = random.byte();
        const int length2 = (q & 0x0F) + 1, length1 = (q >> 4) + length2;
        // Both fields inside a page, or both across a page's end.
        const int right1 = random.oneIn(2) ? 0x1100 : 0x1000, right2 = right1 + 0x1000;
        uint8_t* field1 = x.m.raw() + right1;
        uint8_t* field2 = x.m.raw() + right2;
        const int top = random.oneIn(2) ? 16 : 10;   // digits as any nibble, or decimal
        const int low = random.oneIn(3) ? top - 1 : 0;
        for (int k = 0; k < length1; ++k) field1[-k] = static_cast<uint8_t>(0xF0 | (low + random.below(top - low)));
        for (int k = 0; k < length2; ++k) field2[-k] = static_cast<uint8_t>(0xF0 | (low + random.below(top - low)));
        static const uint8_t zones[] = {0xF0, 0xD0, 0xB0, 0xC0};
        field1[0] = static_cast<uint8_t>(zones[random.below(4)] | (field1[0] & 0x0F));
        field2[0] = static_cast<uint8_t>(zones[random.below(4)] | (field2[0] & 0x0F));

        // Signed digit sums by position, then the carries.
        std::array<int, 40> total{};
        for (int k = 0; k < length1; ++k) total[static_cast<std::size_t>(k)] += (minus(field1[0]) ? -1 : 1) * (field1[-k] & 0x0F);
        for (int k = 0; k < length2; ++k)
            total[static_cast<std::size_t>(k)] += (minus(field2[0]) != subtract ? -1 : 1) * (field2[-k] & 0x0F);
        const auto carryThrough = [](std::array<int, 40> digits, int sign, int& carry) {
            carry = 0;
            for (int& digit : digits) {
                const int v = sign * digit + carry;
                carry = v >= 0 ? v / 10 : -((9 - v) / 10);
                digit = v - carry * 10;
            }
            return digits;
        };
        int carry = 0;
        std::array<int, 40> digits = carryThrough(total, 1, carry);
        bool negative = carry < 0;
        if (negative) digits = carryThrough(total, -1, carry);
        bool zero = true, overflow = false;
        for (int k = 0; k < 40; ++k) {
            if (digits[static_cast<std::size_t>(k)] == 0) continue;
            if (k < length1) zero = false;
            else overflow = true;
        }
        if (zero) negative = false;

        machine::MspRegisters& r = x.m.msp;
        r.reset();
        const uint8_t code[] = {static_cast<uint8_t>(subtract ? 0x07 : 0x06), q, static_cast<uint8_t>(right1 >> 8),
                                static_cast<uint8_t>(right1), static_cast<uint8_t>(right2 >> 8), static_cast<uint8_t>(right2)};
        std::memcpy(x.m.raw() + 0x0100, code, sizeof code);
        r.iar = 0x0100;
        bool right = x.step() && r.arr == right1;
        for (int k = 0; k < length1; ++k)
            right = right && field1[-k] == ((k == 0 && negative ? 0xD0 : 0xF0) | digits[static_cast<std::size_t>(k)]);
        right = right && r.psr() == ((zero ? 0x01 : negative ? 0x02 : 0x04) | (overflow ? 0x08 : 0));
        if (!right) ++wrong;
        if (overflow) ++overflows;
    }
    CHECK(wrong == 0);
    CHECK(overflows > 100);
}
