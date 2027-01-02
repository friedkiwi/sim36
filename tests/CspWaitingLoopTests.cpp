// The processors sleep through the loops in which they only wait
// (docs/hardware-csp.md section 22).  The guest must not see it: each test
// runs two machines, one that sleeps and one that runs every instruction, and
// compares everything a checkpoint holds.  The programs are a few words of
// our own.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "Processors/Microcode/BusCoupler.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/ControllerProcessor.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/CspTrace.h"
#include "Processors/Microcode/ServiceProcessor.h"
#include "Processors/Microcode/TwinaxStation.h"

using namespace sim36::processors::microcode;

namespace sim36::processors::microcode {
void checkpointOf(CspArchive& a, CspState& s);
}

namespace {

using Words = std::vector<uint16_t>;

constexpr uint64_t kStep = kCspTenthNanosPerInstruction;
constexpr uint8_t kCardAddress = 0x50;
constexpr uint8_t kCoupler = 0xC0;
constexpr uint16_t kMain = 0x0100;      // the main level's program
constexpr uint16_t kFlag = 0x0020;      // what it waits for
constexpr uint16_t kScratch = 0x0021;   // what some of the loops store into
constexpr uint16_t kCount = 0x0022;     // how often it found the flag set

// ---- instruction words ---------------------------------------------------------
uint16_t op(int code, int r, bool high, unsigned low)
{
    return static_cast<uint16_t>((code << 12) | (high ? 0x0800 : 0) | (r << 8) | (low & 0xFF));
}
uint16_t li(int r, bool high, unsigned v) { return op(0xA, r, high, v); }
uint16_t testMask(int r, bool high, unsigned v) { return op(0x5, r, high, v); }
uint16_t loadDirect(int r, unsigned a) { return op(0xE, r, false, a & 0x7F); }
uint16_t storeDirect(int r, unsigned a) { return op(0xE, r, true, a & 0x7F); }
uint16_t prefix(int base, unsigned d) { return op(0x3, base, true, d); }
uint16_t addByte(int r) { return static_cast<uint16_t>(0x6000 | (r << 8)); }   // ADDN r.low,1
uint16_t addWord(int r) { return static_cast<uint16_t>(0x7000 | (r << 8)); }   // ADDN r,1
uint16_t loadControl(int r, int at, bool up) { return static_cast<uint16_t>(0x40A0 | (r << 8) | (up ? 8 : 0) | at); }
uint16_t storeControl(int r, int at, bool up) { return static_cast<uint16_t>(0x40E0 | (r << 8) | (up ? 8 : 0) | at); }
uint16_t opB(int m, int f, int r) { return static_cast<uint16_t>(0xB000 | (m << 8) | (f << 4) | r); }
uint16_t moveOut(int from, int lsr) { return static_cast<uint16_t>(0xE080 | (from << 8) | lsr); }   // MVR
uint16_t branch(uint16_t a) { return static_cast<uint16_t>(a & 0x0FFF); }
uint16_t jumpZero(uint16_t a) { return static_cast<uint16_t>(0x2600 | (a & 0xFF)); }
constexpr uint16_t kEnable = 0xBEA5;
constexpr uint16_t kDisable = 0xBEA6;
constexpr uint16_t kEndMachineCheck = 0xBFA2;

// ---- the machine -----------------------------------------------------------------
struct NoMsp final : CspMspControl {
    void resetMsp() override {}
    void startMsp() override {}
    void setStopLatch(bool) override {}
    void setTemporaryStopRequest(bool) override {}
    void setStepMode(bool) override {}
    uint8_t readRegister(uint16_t) override { return 0; }
    void writeRegister(uint16_t, uint8_t) override {}
};

struct Main final : CspMspPort {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x10000, 0);
    uint8_t readMspRegister(uint16_t) override { return 0; }
    void writeMspRegister(uint16_t, uint8_t) override {}
    uint16_t readMspRegisterPair(uint16_t) override { return 0; }
    void writeMspRegisterPair(uint16_t, uint16_t) override {}
    bool readMain(uint16_t a, uint8_t& v) override
    {
        v = bytes[a];
        return true;
    }
    bool writeMain(uint16_t a, uint8_t v) override
    {
        bytes[a] = v;
        return true;
    }
};

struct NoSteal final : CspCycleStealPort {
    bool cycleStealMain(uint16_t, uint8_t, bool, uint8_t&) override { return true; }
};

struct PolledStation final : TwinaxStation {
    uint8_t address() const override { return 0; }
    bool present() const override { return true; }
    std::vector<TwinaxFrame> receive(const std::vector<uint8_t>& f) override
    {
        if (f[0] == 0x10) return {TwinaxFrame{0x40, 0}, TwinaxFrame{0x11, 0}};
        return {};
    }
    void setPower(bool) override {}
};

// A card that does something at a set time: what, the test says.
struct EventCard final : CspAttachment {
    uint64_t due = kNever;
    std::function<void(EventCard&)> action;
    uint8_t up = 0;                 // its lines
    std::vector<uint16_t> seen;     // what it read
    CspChannelHost* host = nullptr;

    void connect(CspChannelHost& h) override { host = &h; }
    void advance(uint64_t clockTime, uint64_t) override
    {
        if (clockTime < due) return;
        due = kNever;
        action(*this);
    }
    uint64_t nextDue() const override { return due; }
    uint8_t interruptLines() const override { return up; }
    bool answers(uint8_t device) const override { return device == kCardAddress; }
    void ioLoad(uint8_t, uint8_t, uint8_t) override
    {
        for (int k = 1; k <= 4; ++k)
            if (((up >> k) & 1) != 0) host->resetInterruptRequest(k);
        up = 0;
    }
    uint8_t ioSense(uint8_t, uint8_t) override { return 0; }
    void ioControlLoad(uint8_t, uint8_t, uint8_t) override {}
    uint8_t ioControlSense(uint8_t, uint8_t) override { return 0; }
    bool ioCondition(uint8_t, uint8_t) override { return false; }
    void ioStorage(uint8_t, uint8_t, bool, uint8_t&) override {}
    uint8_t interruptStatus(uint8_t) const override { return 0; }
    void checkpoint(CspArchive& a) override
    {
        a.io(due);
        a.io(up);
        a.io(seen);
    }
};

struct Rig {
    bool sleeps;
    CspFamily family = CspFamily::forModel("5362");
    CspState s;
    ControlStore cs{0x10000};
    Main main;
    NoMsp noMsp;
    NoSteal steal;
    PanelServiceProcessor panel{family};
    Channel channel{s, family};
    CspProcessorControl control{s, family, noMsp, panel};
    CspCore core{s, cs, family, main, channel, control};
    PolledStation station;
    TwinaxCabling cabling;
    EventCard* card = nullptr;
    BusCoupler* coupler = nullptr;

    Rig(bool sleep, const Words& program, bool withCoupler = false) : sleeps(sleep)
    {
        channel.setCore(&core);
        channel.connectStorage(cs, steal);
        control.setChannel(&channel);
        auto c = std::make_unique<EventCard>();
        card = c.get();
        channel.attach(std::move(c));
        if (withCoupler) {
            BusCouplerHost host;
            host.state = &s;
            host.controlStore = &cs;
            host.family = &family;
            host.mainStorage = &main;
            host.clock = &control;
            host.machineCheck = [this](uint8_t peb) { core.machineCheck(peb); };
            host.settle = [this] { core.settle(); };
            auto b = std::make_unique<BusCoupler>(kCoupler, host, &cabling);
            coupler = b.get();
            channel.attach(std::move(b));
        }
        core.reset();
        load(s, cs, program);
        // Level 2 resets the timer, 1, 3 and 4 the card, 5 its own request.
        // Each sets the flag first and counts in a word of its own.
        const auto handler = [this](CspLevel level, uint16_t at, uint8_t device, int m) {
            const auto count = static_cast<uint16_t>(0x30 + static_cast<int>(level));
            cs.load(at, {li(0, false, device), li(1, false, 1), storeDirect(1, kFlag), loadDirect(2, count),
                         addWord(2), storeDirect(2, count), opB(m, 0x0, 1), branch(at)});
            s.lsr[core.registers().mar(level)] = at;
        };
        handler(CspLevel::L1, 0x0410, kCardAddress, 0);
        handler(CspLevel::L2, 0x0420, 0x00, 3);
        handler(CspLevel::L3, 0x0430, kCardAddress, 0);
        handler(CspLevel::L4, 0x0440, kCardAddress, 0);
        handler(CspLevel::L5, 0x0450, 0x00, 2);
        core.setSkipWaiting(sleep);
        if (coupler != nullptr) coupler->controller().core().setSkipWaiting(sleep);
        start();
    }
    static void load(CspState& state, ControlStore& store, const Words& program)
    {
        for (uint16_t a = 0; a < 0x80; ++a) store.setWord(a, 0);
        store.load(kMain, program);
        store.load(0x0700, {loadDirect(6, 0x40), addWord(6), storeDirect(6, 0x40), kEndMachineCheck, branch(0x0700)});
        state.lsr[0x08] = kMain;
        state.lsr[0x0A] = 0x0700;
        state.interruptsEnabled = true;
        state.checksEnabled = true;
        state.il5InterruptEnabled = true;
    }
    // A run of the machine's run loop begins and ends.
    void start()
    {
        core.startSkipping();
        if (coupler != nullptr) coupler->controller().core().startSkipping();
    }
    void end()
    {
        channel.bringUpCards();
        core.stopSkipping();
        if (coupler != nullptr) coupler->controller().core().stopSkipping();
    }
    // `bulk`: as the run loop does it, several steps in one where it can.
    void steps(uint64_t n, bool bulk = true)
    {
        while (n > 0) {
            const uint64_t quiet = bulk ? std::min(core.quietSteps(), n) : 0;
            if (quiet > 1) {
                core.passSteps(quiet);
                n -= quiet;
            } else {
                core.step();
                --n;
            }
        }
    }
    // `whole`: with all of control storage.
    std::vector<uint8_t> save(bool whole = true)
    {
        CspArchive a;
        core.checkpoint(a);
        channel.checkpoint(a);
        checkpointOf(a, s);
        if (whole) cs.checkpoint(a);
        return a.bytes();
    }
};

// ---- the two in step -------------------------------------------------------------
struct Pair {
    Rig asleep;
    Rig awake;
    explicit Pair(const Words& program, bool coupler = false)
        : asleep(true, program, coupler), awake(false, program, coupler)
    {
    }
    void steps(uint64_t n, bool bulk = true)
    {
        asleep.steps(n, bulk);
        awake.steps(n);
    }
    void both(const std::function<void(Rig&)>& f)
    {
        f(asleep);
        f(awake);
    }
    // What shows without waking the sleeping machine.
    bool sameTime() const
    {
        return asleep.s.instructions == awake.s.instructions && asleep.s.clockTime == awake.s.clockTime &&
               asleep.s.ioClocks == awake.s.ioClocks && asleep.s.level == awake.s.level &&
               asleep.s.levelRequests() == awake.s.levelRequests() && asleep.s.stop == awake.s.stop;
    }
    // Everything a checkpoint holds, but of control storage only the part the
    // programs here are in: all of it takes most of a test's time.
    bool same()
    {
        if (asleep.save(false) != awake.save(false)) return false;
        for (uint32_t a = 0; a < 0x0800; ++a)
            if (asleep.cs.word(a) != awake.cs.word(a) || asleep.cs.badParity(a) != awake.cs.badParity(a)) return false;
        return true;
    }
    bool sameWhole() { return asleep.save() == awake.save(); }
    // Where the two differ, for the report.
    std::string difference()
    {
        both([](Rig& r) { r.save(); });
        const CspState& a = asleep.s;
        const CspState& b = awake.s;
        std::string t = "asleep / awake: instructions " + std::to_string(a.instructions) + " / " +
                        std::to_string(b.instructions) + ", time " + std::to_string(a.clockTime) + " / " +
                        std::to_string(b.clockTime) + ", level " + std::to_string(static_cast<int>(a.level)) + " / " +
                        std::to_string(static_cast<int>(b.level)) + ", requests " +
                        std::to_string(a.levelRequests()) + " / " + std::to_string(b.levelRequests()) + ", stop " +
                        std::to_string(static_cast<int>(a.stop)) + " / " + std::to_string(static_cast<int>(b.stop));
        for (std::size_t i = 0; i < a.lsr.size(); ++i)
            if (a.lsr[i] != b.lsr[i])
                t += ", lsr " + std::to_string(i) + " " + std::to_string(a.lsr[i]) + " / " + std::to_string(b.lsr[i]);
        for (uint32_t w = 0; w < 0x10000; ++w)
            if (asleep.cs.word(w) != awake.cs.word(w))
                t += ", word " + std::to_string(w) + " " + std::to_string(asleep.cs.word(w)) + " / " +
                     std::to_string(awake.cs.word(w));
        if (asleep.coupler != nullptr) {
            const CspState& c = asleep.coupler->controller().state();
            const CspState& d = awake.coupler->controller().state();
            t += ", CSP/I instructions " + std::to_string(c.instructions) + " / " + std::to_string(d.instructions) +
                 ", time " + std::to_string(c.clockTime) + " / " + std::to_string(d.clockTime) + ", MAR " +
                 std::to_string(c.lsr[8]) + " / " + std::to_string(d.lsr[8]);
        }
        const std::vector<uint8_t> x = asleep.save();
        const std::vector<uint8_t> y = awake.save();
        t += ", sizes " + std::to_string(x.size()) + " / " + std::to_string(y.size());
        for (std::size_t i = 0; i < std::min(x.size(), y.size()); ++i)
            if (x[i] != y[i]) t += ", byte " + std::to_string(i) + " " + std::to_string(x[i]) + " / " + std::to_string(y[i]);
        return t;
    }
};

// ---- the loops ---------------------------------------------------------------------
// What each loop does when the flag is set: clear it and count.
Words with(Words loop)
{
    for (uint16_t w : {li(1, false, 0), li(1, true, 0), storeDirect(1, kFlag), loadDirect(3, kCount), addWord(3),
                       storeDirect(3, kCount), branch(kMain)})
        loop.push_back(w);
    return loop;
}

struct NamedLoop {
    std::string name;
    Words program;
};

std::vector<NamedLoop> waitingLoops()
{
    return {
        {"looks at a word", with({loadDirect(1, kFlag), testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"stores other values in a pass",
         with({li(2, false, 5), storeDirect(2, kScratch), loadDirect(1, kFlag), addByte(2), storeDirect(2, kScratch),
               testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"a prefix", with({prefix(0, kFlag), testMask(3, false, 0xFF), jumpZero(kMain)})},
        {"a register steps and is set back",
         with({li(4, true, 0), li(4, false, kFlag), loadControl(1, 4, true), testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"stores by a register",
         with({li(4, true, 0), li(4, false, kScratch), storeControl(4, 4, false), loadDirect(1, kFlag),
               testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"interrupts off for a part",
         with({kDisable, loadDirect(1, kFlag), li(2, false, 1), kEnable, testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"looks at the processor error byte",
         with({opB(0xA, 0x6, 2), loadDirect(1, kFlag), testMask(1, false, 0xFF), jumpZero(kMain)})},
        {"stores into its own code",
         with({loadDirect(1, kFlag), prefix(0, 0x00), li(3, false, 0), li(5, true, 0x01), li(5, false, 0x09),
               li(6, true, 0xA2), li(6, false, 0x07), storeControl(6, 5, false), li(6, false, 0x03),
               li(2, false, 0x03), storeControl(6, 5, false), testMask(1, false, 0xFF), jumpZero(kMain)})},
    };
}

// What can reach a sleeping processor, each from outside it and at any time.
struct NamedEvent {
    std::string name;
    std::function<void(Rig&)> happen;
};

// `action` by the card, two steps on: inside the clock tick of a step.
std::function<void(Rig&)> byCard(std::function<void(EventCard&)> action)
{
    return [action](Rig& r) {
        r.card->action = action;
        r.card->due = r.s.clockTime + 2 * kStep;
        r.channel.askAll();
    };
}

class NoTrace final : public CspTraceSink {
public:
    void instruction(const CspTraceRecord&) override {}
};
NoTrace noTrace;

std::vector<NamedEvent> events()
{
    std::vector<NamedEvent> e;
    for (int k : {1, 3, 4})
        e.push_back({k == 1 ? "a card's level 1" : k == 3 ? "a card's level 3" : "a card's level 4",
                     byCard([k](EventCard& c) { c.up = static_cast<uint8_t>(1U << k); })});
    e.push_back({"the timer", [](Rig& r) {
                     CspInterruptControls::enableTimer(r.s);
                     r.s.timerDueAt = r.s.clockTime + 3 * kStep;
                 }});
    e.push_back({"the MSP's level 5 request", [](Rig& r) { r.s.request[5] = true; }});
    e.push_back({"the level 5 latch", [](Rig& r) { r.s.cspIl5Latch = true; }});
    e.push_back({"a machine check", [](Rig& r) { r.core.machineCheck(0x10); }});
    e.push_back({"an error with checks off", [](Rig& r) {
                     r.core.settle();
                     r.s.checksEnabled = false;
                     r.core.machineCheck(0x10);
                 }});
    e.push_back({"the service processor's machine check", [](Rig& r) { r.s.machineCheckSetRequest = true; }});
    e.push_back({"a card's machine check",
                 [](Rig& r) { byCard([&r](EventCard&) { r.core.machineCheck(0x08); })(r); }});
    e.push_back({"a store into the flag", [](Rig& r) { r.cs.setWord(kFlag, 1); }});
    e.push_back({"a byte stored into the flag", [](Rig& r) { r.cs.setByte(2 * kFlag + 1, 1); }});
    e.push_back({"a load over the flag", [](Rig& r) { r.cs.load(kFlag - 1, {7, 1, 2, 0}); }});
    e.push_back({"a store into the word the loop stores into", [](Rig& r) { r.cs.setWord(kScratch, 5); }});
    e.push_back({"bad parity in the flag", [](Rig& r) { r.cs.setWord(kFlag, 0, true); }});
    e.push_back({"a store into the code", [](Rig& r) { r.cs.setWord(kMain + 1, testMask(1, false, 0x00)); }});
    e.push_back({"control storage cleared", [](Rig& r) { r.cs.clear(); }});
    e.push_back({"a cycle steal into the flag", byCard([](EventCard& c) {
                     uint16_t w = 1;
                     c.host->cycleStealControl(kFlag, true, w);
                 })});
    e.push_back({"a cycle steal out of the word the loop stores into", byCard([](EventCard& c) {
                     uint16_t w = 0;
                     c.host->cycleStealControl(kScratch, false, w);
                     c.seen.push_back(w);
                 })});
    e.push_back({"a card reads and sets registers", byCard([](EventCard& c) {
                     for (uint8_t n = 0; n < 10; ++n) c.seen.push_back(c.host->lsr(n));
                     c.host->setLsr(1, 0x0101);
                 })});
    e.push_back({"a stop", [](Rig& r) { r.s.stop = CspStop::Wait; }});
    e.push_back({"a reset", [](Rig& r) {
                     r.core.reset();
                     Rig::load(r.s, r.cs, {loadDirect(1, kFlag), testMask(1, false, 0xFF), jumpZero(kMain)});
                 }});
    e.push_back({"a checkpoint", [](Rig& r) { r.save(); }});
    e.push_back({"a trace", [](Rig& r) { r.core.setTraceSink(&noTrace); }});
    e.push_back({"the end of a run", [](Rig& r) {
                     r.end();
                     r.start();
                 }});
    return e;
}

}  // namespace

TEST_CASE("waiting loop: each loop is found, and sleeping through it shows nowhere")
{
    for (const NamedLoop& l : waitingLoops()) {
        CAPTURE(l.name);
        Pair p(l.program);
        p.steps(2000);
        CHECK(p.asleep.core.asleep());
        CHECK(p.asleep.core.skippedSteps() > 1000);
        CHECK(p.awake.core.skippedSteps() == 0);
        CHECK(p.sameTime());
        CHECK(p.same());
        CHECK_FALSE(p.asleep.core.asleep());   // a checkpoint has the real state
        p.steps(100);
        CHECK(p.asleep.core.asleep());
        CHECK(p.sameWhole());
    }
}

TEST_CASE("waiting loop: whatever reaches the processor reaches it at the same instruction")
{
    for (const NamedLoop& l : waitingLoops()) {
        for (const NamedEvent& e : events()) {
            for (int position = 0; position < 15; ++position) {
                CAPTURE(l.name);
                CAPTURE(e.name);
                CAPTURE(position);
                Pair p(l.program);
                p.steps(600);
                p.steps(static_cast<uint64_t>(position));
                REQUIRE(p.asleep.core.asleep());
                p.both(e.happen);
                for (int i = 0; i < 40; ++i) {
                    p.steps(1, false);
                    REQUIRE_MESSAGE(p.sameTime(), p.difference());
                }
                REQUIRE_MESSAGE(p.same(), p.difference());
                p.steps(700);
                REQUIRE_MESSAGE(p.sameTime(), p.difference());
                REQUIRE_MESSAGE(p.same(), p.difference());
            }
        }
    }
}

TEST_CASE("waiting loop: a register changed from outside while a loop is being found")
{
    // Register 2 decides the way through the loop, which sets it back: either
    // way ends with everything as it was, but one is longer.
    const Words program = {testMask(2, false, 1), jumpZero(kMain + 5), li(5, false, 0), li(2, false, 0),
                           branch(kMain + 6), li(6, false, 0), branch(kMain)};
    for (const bool byHandler : {false, true}) {
        for (uint64_t at = 1; at < 120; ++at) {
            CAPTURE(byHandler);
            CAPTURE(at);
            Pair p(program);
            // Level 3 sets the main level's register 2 from its own 3.
            p.both([](Rig& r) {
                r.cs.load(0x0430, {li(0, false, kCardAddress), li(3, true, 0), li(3, false, 1), moveOut(3, 2),
                                   opB(0, 0x0, 1), branch(0x0430)});
            });
            p.steps(at);
            p.both([byHandler](Rig& r) {
                if (byHandler)
                    byCard([](EventCard& c) { c.up = 0x08; })(r);
                else
                    byCard([](EventCard& c) { c.host->setLsr(2, 1); })(r);
            });
            for (int i = 0; i < 8; ++i) {
                p.steps(30 + i);
                REQUIRE_MESSAGE(p.same(), p.difference());
            }
        }
    }
}

TEST_CASE("waiting loop: what happens in the middle of a pass meets the values of that place")
{
    struct Case {
        std::string name;
        Words program;
        std::function<void(Rig&)> happen;
    };
    const Case cases[] = {
        // The sleeping machine's word still has the value of the loop's home,
        // one of these two.
        {"one value of the word, while the other is in it", waitingLoops()[1].program,
         [](Rig& r) { r.cs.setWord(kScratch, 5); }},
        {"the other value", waitingLoops()[1].program, [](Rig& r) { r.cs.setWord(kScratch, 6); }},
        // Checks are off, so the error only shows in the byte the loop reads.
        {"an error after the loop read the error byte", waitingLoops()[6].program,
         [](Rig& r) { r.core.machineCheck(0x10); }},
    };
    for (const Case& c : cases) {
        for (int position = 0; position < 15; ++position) {
            CAPTURE(c.name);
            CAPTURE(position);
            Pair p(c.program);
            p.both([](Rig& r) { r.s.checksEnabled = false; });
            p.steps(static_cast<uint64_t>(600 + position));
            REQUIRE(p.asleep.core.asleep());
            p.both(c.happen);
            REQUIRE_MESSAGE(p.same(), p.difference());
            p.steps(1);
            REQUIRE_MESSAGE(p.same(), p.difference());
        }
    }
}

TEST_CASE("waiting loop: events during steps passed in one")
{
    for (const NamedLoop& l : waitingLoops()) {
        for (uint64_t due = 1; due < 40; ++due) {
            CAPTURE(l.name);
            CAPTURE(due);
            Pair p(l.program);
            p.steps(600);
            p.both([due](Rig& r) {
                r.card->action = [](EventCard& c) { c.up = 0x08; };
                r.card->due = r.s.clockTime + due * 501;   // not a whole number of steps
                r.channel.askAll();
                CspInterruptControls::enableTimer(r.s);
                r.s.timerDueAt = r.s.clockTime + due * kStep + 90000;
            });
            p.steps(1000);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            REQUIRE_MESSAGE(p.same(), p.difference());
            CHECK(p.asleep.cs.word(kCount) >= 1);
        }
    }
}

TEST_CASE("waiting loop: whatever happens, steps passed in one stop for it")
{
    for (const NamedLoop& l : waitingLoops()) {
        for (const NamedEvent& e : events()) {
            CAPTURE(l.name);
            CAPTURE(e.name);
            Pair p(l.program);
            p.steps(605);
            REQUIRE(p.asleep.core.asleep());
            p.both(e.happen);
            for (int i = 0; i < 30; ++i) {
                p.steps(9);
                REQUIRE_MESSAGE(p.sameTime(), p.difference());
            }
            REQUIRE_MESSAGE(p.same(), p.difference());
        }
    }
}

TEST_CASE("waiting loop: one that does more than wait is not slept through")
{
    const std::vector<NamedLoop> loops = {
        {"counts in a register", {addWord(2), branch(kMain)}},
        {"counts in storage", {loadDirect(1, kScratch), addWord(1), storeDirect(1, kScratch), branch(kMain)}},
        {"reads main storage", {li(4, false, 0), loadDirect(1, kFlag), 0x4182, branch(kMain)}},
        {"talks to a card", {li(0, false, kCardAddress), opB(1, 0x4, 1), branch(kMain)}},
        {"reads the I/O clocks", {opB(0x8, 0x6, 1), li(1, false, 0), branch(kMain)}},
        {"resets its timer", {li(0, false, 0), opB(3, 0x0, 1), branch(kMain)}},
    };
    for (const NamedLoop& l : loops) {
        CAPTURE(l.name);
        Pair p(l.program);
        p.steps(30000);
        CHECK(p.asleep.core.skippedSteps() == 0);
        CHECK(p.asleep.s.stop == CspStop::None);
        CHECK(p.same());
    }
}

TEST_CASE("waiting loop: a breakpoint, an event condition and a watch see every instruction")
{
    for (int kind = 0; kind < 3; ++kind) {
        CAPTURE(kind);
        for (int position = 0; position < 6; ++position) {
            Pair p(waitingLoops()[1].program);
            p.steps(static_cast<uint64_t>(600 + position));
            REQUIRE(p.asleep.core.asleep());
            p.both([kind](Rig& r) {
                // As the monitor does it: between two runs.
                r.end();
                if (kind == 0) r.core.setBreakpoint(kMain + 3, "here");
                if (kind == 1) r.cs.addWatch(kScratch, kScratch);
                if (kind == 2) r.core.setTraceSink(&noTrace);
                r.start();
            });
            const uint64_t before = p.asleep.core.skippedSteps();
            p.steps(50, false);
            CHECK(p.asleep.core.skippedSteps() == before);
            CHECK(p.asleep.s.stop == (kind == 0 ? CspStop::Breakpoint : CspStop::None));
            CHECK(p.asleep.s.stopAddress == p.awake.s.stopAddress);
            CHECK(p.same());
        }
    }
}

TEST_CASE("waiting loop: a checkpoint taken while the processor sleeps goes on the same")
{
    for (const NamedLoop& l : waitingLoops()) {
        for (int position = 0; position < 15; ++position) {
            CAPTURE(l.name);
            CAPTURE(position);
            Rig first(true, l.program);
            first.steps(static_cast<uint64_t>(600 + position));
            REQUIRE(first.core.asleep());
            CspArchive saved;
            first.core.checkpoint(saved);
            first.channel.checkpoint(saved);
            checkpointOf(saved, first.s);
            first.cs.checkpoint(saved);
            Rig second(true, {branch(kMain)});
            second.steps(500);   // asleep in another loop
            second.end();
            CspArchive back(saved.bytes());
            second.core.checkpoint(back);
            second.channel.checkpoint(back);
            checkpointOf(back, second.s);
            second.cs.checkpoint(back);
            second.start();
            for (Rig* r : {&first, &second}) {
                r->steps(50);
                r->s.request[5] = true;
                r->steps(400);
            }
            CHECK(first.save() == second.save());
        }
    }
}

// ---- both processors ---------------------------------------------------------------

namespace {

// The CSP/I: looks at its side of the coupler, answers a new command with a
// condition for the CSP/S, and counts what its level 5 brings.
std::unique_ptr<Pair> couplerPair(bool ahead = false)
{
    auto pair = std::make_unique<Pair>(waitingLoops()[1].program, true);
    Pair& p = *pair;
    p.both([ahead](Rig& r) {
        CspState& s = r.coupler->controller().state();
        ControlStore& cs = r.coupler->controller().controlStore();
        r.channel.ioControlLoad(kCoupler, 1, 0x80);   // reset and held
        const auto seen = static_cast<uint16_t>(kMain + 9);
        Rig::load(s, cs, {li(0, false, 0xF0), opB(2, 0x4, 2), li(5, false, 1), storeDirect(5, kScratch), addByte(5),
                          storeDirect(5, kScratch), testMask(2, false, 0x18), jumpZero(kMain), branch(seen),
                          // seen:
                          opB(6, 0x8, 4), li(4, false, 0x1F), loadDirect(3, kCount), addWord(3),
                          storeDirect(3, kCount), opB(5, 0x8, 4), branch(kMain)});
        s.lsr[4] = 0x001F;
        cs.load(0x0450, {li(0, false, 0xF0), li(4, false, 0x1F), loadDirect(2, 0x35), addWord(2),
                         storeDirect(2, 0x35), opB(6, 0x8, 4), li(0, false, 0), opB(2, 0x0, 4), branch(0x0450)});
        s.lsr[0x2E] = 0x0450;
        if (ahead) r.channel.ioControlLoad(kCoupler, 1, 0x20);   // started: it runs ahead
        else r.coupler->controller().release();
        r.channel.askAll();
        r.start();
    });
    return pair;
}

std::vector<NamedEvent> couplerEvents()
{
    const auto load = [](uint8_t m, uint8_t v) { return [m, v](Rig& r) { r.channel.ioLoad(kCoupler, m, v); }; };
    const auto control = [](uint8_t m, uint8_t v) {
        return [m, v](Rig& r) { r.channel.ioControlLoad(kCoupler, m, v); };
    };
    const auto block = [](uint8_t tag, uint8_t high, uint8_t count) {
        return [tag, high, count](Rig& r) {
            r.s.lsr[0x34] = 0x0200;
            r.coupler->controller().state().lsr[ControllerProcessor::kLoadAddressLsr] = kFlag;
            r.channel.ioLoad(kCoupler, 0, tag);
            r.channel.ioLoad(kCoupler, 5, high);
            r.channel.ioControlLoad(kCoupler, 2, count);
        };
    };
    return {
        {"a new command", control(7, 0x02)},
        {"another condition", control(7, 0x04)},
        {"a data buffer", load(1, 0x55)},
        {"a request toggled", control(6, 0x02)},
        {"op end reset", control(6, 0x80)},
        {"a block to the CSP/I", block(0x08, 0x80, 8)},
        {"a block from the CSP/I", block(0x08, 0xC0, 8)},
        {"a block to main storage", block(0x00, 0xC0, 8)},
        {"held and reset", control(1, 0x80)},
        {"its level 5", [](Rig& r) {
             CspState& s = r.coupler->controller().state();
             r.channel.bringUpCards();
             r.coupler->controller().core().settle();
             CspInterruptControls::enableExternalIl5(s);
             r.coupler->askAll();
             s.request[5] = true;
         }},
        {"the CSP/S's level 5", [](Rig& r) { r.s.request[5] = true; }},
        {"a slow op end", [block](Rig& r) {
             r.channel.ioLoad(kCoupler, 4, 0x01);
             block(0x08, 0x80, 64)(r);
         }},
    };
}

}  // namespace

TEST_CASE("waiting loop: both processors of the coupler sleep, and each command finds them right")
{
    for (const NamedEvent& e : couplerEvents()) {
        for (int position = 0; position < 24; ++position) {
            CAPTURE(e.name);
            CAPTURE(position);
            const std::unique_ptr<Pair> pair = couplerPair();
            Pair& p = *pair;
            p.steps(static_cast<uint64_t>(3000 + position));
            REQUIRE(p.asleep.core.asleep());
            REQUIRE(p.asleep.coupler->controller().core().asleep());
            p.both(e.happen);
            for (int i = 0; i < 40; ++i) {
                p.steps(1, false);
                REQUIRE_MESSAGE(p.sameTime(), p.difference());
            }
            REQUIRE_MESSAGE(p.same(), p.difference());
            p.steps(5000);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            REQUIRE_MESSAGE(p.same(), p.difference());
        }
    }
}

TEST_CASE("waiting loop: a CSP/I that ran ahead at its start is caught up with")
{
    for (const NamedEvent& e : couplerEvents()) {
        CAPTURE(e.name);
        const std::unique_ptr<Pair> pair = couplerPair(true);
        Pair& p = *pair;
        p.steps(BusCoupler::kStartBudget - 20);
        for (int i = 0; i < 60; ++i) {
            p.steps(1);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
        }
        REQUIRE_MESSAGE(p.same(), p.difference());
        p.both(e.happen);
        p.steps(3000);
        REQUIRE_MESSAGE(p.sameTime(), p.difference());
        REQUIRE_MESSAGE(p.same(), p.difference());
    }
}

TEST_CASE("waiting loop: what an awake CSP/I does reaches a sleeping CSP/S at the same instruction")
{
    for (int position = 0; position < 24; ++position) {
        CAPTURE(position);
        const std::unique_ptr<Pair> pair = couplerPair();
        Pair& p = *pair;
        p.both([](Rig& r) {
            // On a command the CSP/I takes four words of the CSP/S's control
            // storage, one of them the word its loop stores into, and then
            // raises a condition, which interrupts the CSP/S.
            ControlStore& cs = r.coupler->controller().controlStore();
            CspState& s = r.coupler->controller().state();
            cs.load(kMain + 9, {opB(6, 0x8, 4), li(5, false, 0x08), opB(0, 0x0, 5), li(5, false, 0), opB(5, 0x0, 5),
                                li(5, false, 8), opB(2, 0x8, 5), li(4, false, 0x1F), opB(5, 0x8, 4), branch(kMain)});
            s.lsr[ControllerProcessor::kLoadAddressLsr] = 0x0060;
            r.s.lsr[0x34] = kFlag;
            r.cs.load(0x0440, {li(0, false, kCoupler), li(1, false, 0x8C), loadDirect(2, 0x34), addWord(2),
                               storeDirect(2, 0x34), opB(6, 0x8, 1), opB(3, 0x0, 1), branch(0x0440)});
            r.channel.ioLoad(kCoupler, 6, 0xFF);   // every enable
        });
        p.steps(static_cast<uint64_t>(3000 + position));
        REQUIRE(p.asleep.core.asleep());
        REQUIRE(p.asleep.coupler->controller().core().asleep());
        const uint16_t before = p.awake.cs.word(0x34);
        p.both([](Rig& r) { r.channel.ioControlLoad(kCoupler, 7, 0x02); });
        for (int i = 0; i < 60; ++i) {
            p.steps(20);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
        }
        REQUIRE_MESSAGE(p.same(), p.difference());
        CHECK(p.awake.cs.word(0x34) > before);
        CHECK(p.awake.coupler->controller().controlStore().word(0x61) != 0);
    }
}

TEST_CASE("waiting loop: a request that waited for the level 5 enable comes when that is on")
{
    // The two machines share the code that asks the cards again, so this one
    // counts steps instead of comparing.
    for (const bool external : {false, true}) {
        CAPTURE(external);
        const std::unique_ptr<Pair> pair = couplerPair();
        for (Rig* r : {&pair->asleep, &pair->awake}) {
            ControllerProcessor& c = r->coupler->controller();
            CspState& s = c.state();
            ControlStore& cs = c.controlStore();
            r->steps(3000);
            r->channel.bringUpCards();
            c.core().settle();
            // The CSP/I: request a level 5 while external ones are off, wait a
            // while, enable them, and stay in a loop.
            cs.load(0x0200, {li(0, false, 0xF0), li(1, false, 0x01), opB(6, 0x0, 1), li(1, false, 0x20), opB(7, 0x8, 1),
                             opB(0xA, 0x6, 2), opB(0xA, 0x6, 2), opB(0xA, 0x6, 2),
                             static_cast<uint16_t>(external ? 0xBDA5 : 0xBDA1),
                             branch(0x0209)});
            cs.load(0x0450, {li(0, false, 0xF0), loadDirect(2, 0x35), addWord(2), storeDirect(2, 0x35), opB(3, 0x0, 4),
                             li(0, false, 0), opB(2, 0x0, 4), branch(0x0450)});
            (external ? s.externalIl5Enabled : s.il5InterruptEnabled) = false;
            (external ? s.il5InterruptEnabled : s.externalIl5Enabled) = true;
            s.lsr[0x08] = 0x0200;
            r->channel.askAll();
            const uint16_t before = cs.word(0x35);
            r->steps(8);
            CHECK_FALSE((s.externalIl5Enabled && s.il5InterruptEnabled));
            CHECK(cs.word(0x35) == before);
            r->steps(8);
            CHECK(s.externalIl5Enabled);
            CHECK(s.il5InterruptEnabled);
            CHECK(cs.word(0x35) == before + 1);
        }
    }
}

// ---- programs and events by chance ----------------------------------------------------

namespace {

// SIM36_WAITING_LOOPS asks for more, by hand.
unsigned roundsByChance(unsigned usual)
{
    const char* const rounds = std::getenv("SIM36_WAITING_LOOPS");
    return rounds != nullptr ? static_cast<unsigned>(std::strtoul(rounds, nullptr, 10)) : usual;
}

Words randomLoop(std::mt19937& g)
{
    const auto pick = [&g](unsigned n) { return static_cast<unsigned>(g() % n); };
    const auto word = [&] { return 0x20 + pick(4); };
    Words w;
    const unsigned parts = 1 + pick(8);
    for (unsigned i = 0; i < parts; ++i) {
        const int r = static_cast<int>(1 + pick(6));
        switch (pick(14)) {
        case 0:
        case 1: w.push_back(li(r, pick(2) != 0, pick(4))); break;
        case 2:
        case 3: w.push_back(loadDirect(r, word())); break;
        case 4: w.push_back(storeDirect(r, word())); break;
        case 5: w.push_back(addByte(r)); break;
        case 6:
            w.push_back(prefix(0, word()));
            w.push_back(testMask(3, false, pick(256)));
            break;
        case 7:
            w.push_back(prefix(0, word()));
            w.push_back(pick(2) != 0 ? li(3, false, pick(4)) : op(0x9, 3, false, 1U << pick(8)));
            break;
        case 8: {   // jump over the next
            w.push_back(testMask(r, false, 1U << pick(8)));
            w.push_back(jumpZero(static_cast<uint16_t>(kMain + w.size() + 2)));
            w.push_back(li(r, false, pick(4)));
            break;
        }
        case 9:
            w.push_back(li(r, true, 0));
            w.push_back(li(r, false, word()));
            w.push_back(pick(2) != 0 ? loadControl(r, r, false) : storeControl(r, r, false));
            break;
        case 10: w.push_back(pick(2) != 0 ? kEnable : kDisable); break;
        case 11: w.push_back(opB(static_cast<int>(pick(16)), 0x6, r)); break;   // any processor sense
        case 12: w.push_back(op(0x8, r, pick(2) != 0, 1U << pick(8))); break;
        default: w.push_back(op(0xC, r, false, pick(8))); break;
        }
    }
    w.push_back(branch(kMain));
    return w;
}

}  // namespace

TEST_CASE("waiting loop: loops and events by chance")
{
    const unsigned count = roundsByChance(400);
    const std::vector<NamedEvent> all = events();
    uint64_t slept = 0;
    for (unsigned seed = 0; seed < count; ++seed) {
        CAPTURE(seed);
        std::mt19937 g(seed);
        Pair p(randomLoop(g));
        p.steps(300 + g() % 600);
        for (int i = 0; i < 6; ++i) {
            const NamedEvent& e = all[g() % all.size()];
            CAPTURE(e.name);
            p.both(e.happen);
            p.steps(1 + g() % 30, false);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            if (g() % 3 == 0) REQUIRE_MESSAGE(p.same(), p.difference());
            p.steps(g() % 900);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            REQUIRE_MESSAGE(p.same(), p.difference());
        }
        REQUIRE_MESSAGE(p.sameWhole(), p.difference());
        slept += p.asleep.core.skippedSteps();
    }
    CHECK(slept > count * 100);
}

TEST_CASE("waiting loop: coupler commands by chance")
{
    const std::vector<NamedEvent> ofCoupler = couplerEvents();
    const std::vector<NamedEvent> ofHost = events();
    const unsigned count = roundsByChance(60);
    for (unsigned seed = 0; seed < count; ++seed) {
        CAPTURE(seed);
        std::mt19937 g(seed);
        const std::unique_ptr<Pair> pair = couplerPair();
        Pair& p = *pair;
        p.steps(g() % 3000);
        for (int i = 0; i < 12; ++i) {
            const NamedEvent& e = g() % 3 != 0 ? ofCoupler[g() % ofCoupler.size()] : ofHost[g() % ofHost.size()];
            CAPTURE(e.name);
            p.both(e.happen);
            p.steps(g() % 40, false);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            if (g() % 3 == 0) REQUIRE_MESSAGE(p.same(), p.difference());
            p.steps(g() % 2500);
            REQUIRE_MESSAGE(p.sameTime(), p.difference());
            REQUIRE_MESSAGE(p.same(), p.difference());
        }
    }
}
