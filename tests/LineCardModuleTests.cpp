// The line card against IBM's own microcode: the wrap tests ($SEWR and its
// parts) and the SDLC primary and secondary ($SECP, $SECS), read from the
// user's DSKT02 diskette (SIM36_DSKT02, the 5362's, release 5.10).  Skipped
// without it; nothing of IBM's is in the repository.
//
// The modules run on the real CSP core, channel and MSP, without the nucleus:
// this harness stands in for its two services they use, "post my main level"
// and "exit".  Main level work starts at the module's word 2, interrupt
// level 2 at word 1.  The nucleus ends level 2 with IOL 0 20 to the card, and
// so does the stand-in.  The module keeps its direct area apart from its text
// here: linked at 0, as the diskette holds it, the two would overlap.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Devices/FakeCommLink.h"
#include "Devices/SdlcLine.h"
#include "Devices/SdlcLineStation.h"
#include "Machine/MachineState.h"
#include "Monitor/MediaInspection.h"
#include "Monitor/Tracer.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Storage/DisketteBackend.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

constexpr uint64_t kMs = 1000 * LineCard::kMicrosecond;

storage::DisketteBackend* dskt02()
{
    static std::unique_ptr<storage::DisketteBackend> diskette = [] {
        const char* path = std::getenv("SIM36_DSKT02");
        std::string why;
        if (path == nullptr || !std::filesystem::is_regular_file(path))
            return std::unique_ptr<storage::DisketteBackend>();
        return storage::DisketteBackend::open(path, true, why);
    }();
    if (!diskette) MESSAGE("skipped: set SIM36_DSKT02 to the 5362's diskette 2, release 5.10");
    return diskette.get();
}

class ModuleRig {
public:
    ModuleRig(const std::string& module, std::unique_ptr<devices::SdlcLine> line)
    {
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.cspAttachments = "none";
        m = std::make_unique<machine::MachineState>(cfg.maxMainStorageKb() * 1024);
        csp = std::make_unique<MicrocodeControlProcessor>(*m, cfg, tracer);
        csp->mainStorage().reset();
        auto owned = std::make_unique<LineCard>(LineCard::kSlcaEAddress, std::move(line));
        card = owned.get();
        csp->channel().attach(std::move(owned));
        const monitor::media::MediaModule text = monitor::media::findModule(dskt02(), nullptr, module);
        csp->controlStore().load(0, text.words);
        csp->controlStore().load(kDirect, std::vector<uint16_t>(0x80, 0));
        csp->controlStore().load(kIdle, {static_cast<uint16_t>(kIdle & 0x0FFF)});           // B here
        csp->controlStore().load(kExit, {0xA920, 0xB009, 0x2F80, 0x0001});   // LI r1.high,20; IOL 0; BX 0001
        CspState& s = state();
        s.lsr[0x0E] = 0x0001;
        s.interruptsEnabled = true;
        core().registers().setWr(0, 0x0040);
        core().registers().setMarValue(kIdle);
    }

    CspState& state() { return csp->state(); }
    CspCore& core() { return csp->core(); }
    uint16_t word(uint16_t a) { return csp->controlStore().word(a); }
    bool atMain(uint16_t a) { return state().level == CspLevel::Main && core().registers().marValue() == a; }
    void start(uint16_t at)
    {
        idle = false;
        core().registers().setMarValue(at);
    }
    // One instruction, or one service of the stand-in.
    void step()
    {
        if (idle && posted && state().level == CspLevel::Main) {
            posted = false;
            start(0x0002);
            core().registers().setWr(0, 0x0040);
        }
        const uint16_t at = core().registers().marValue();
        const uint16_t w = word(at);
        if ((w == 0x2FC0 || w == 0x2F80) && word(static_cast<uint16_t>(at + 1)) == 0) {
            if (w == 0x2FC0) {
                if (posts(at)) posted = true;
                core().registers().setMarValue(static_cast<uint16_t>(at + 2));
            } else if (state().level == CspLevel::Main) {
                idle = true;
                core().registers().setMarValue(kIdle);
            } else {
                core().registers().setMarValue(kExit);
            }
            return;
        }
        if ((w & 0xF080) == 0xE000 && at < kDirect) {   // L and ST of the direct area
            const auto a = static_cast<uint16_t>(kDirect | (w & 0x7F));
            const int r = (w >> 8) & 7;
            if ((w & 0x0800) != 0)
                csp->controlStore().setWord(a, core().registers().wr(r));
            else
                core().registers().setWr(r, word(a));
            core().registers().setMarValue(static_cast<uint16_t>(at + 1));
            state().clockTime += kCspTenthNanosPerInstruction;
            return;
        }
        core().step();
    }
    void run(uint64_t ms)
    {
        for (const uint64_t end = state().clockTime + ms * kMs; state().clockTime < end;) {
            if (state().stop != CspStop::None) FAIL("stop at ", state().stopAddress, ": ", state().stopDetail);
            step();
        }
    }
    template <typename Done>
    bool runUntil(uint64_t ms, Done done)
    {
        for (const uint64_t end = state().clockTime + ms * kMs; state().clockTime < end;) {
            if (done()) return true;
            if (state().stop != CspStop::None) FAIL("stop at ", state().stopAddress, ": ", state().stopDetail);
            step();
        }
        return done();
    }

    static constexpr uint16_t kDirect = 0x7000;
    static constexpr uint16_t kIdle = 0x7F00;
    static constexpr uint16_t kExit = 0x7F10;

    configuration::EmulatorConfig cfg;
    monitor::Tracer tracer;
    std::unique_ptr<machine::MachineState> m;
    std::unique_ptr<MicrocodeControlProcessor> csp;
    LineCard* card = nullptr;
    bool idle = true;
    bool posted = false;
    std::function<bool(uint16_t)> posts = [](uint16_t) { return true; };
};

struct WrapTest {
    const char* number;
    const char* module;
    uint16_t start, end, error;
};

// One wrap test, from its first word to its end or its error exit.
std::string run(const WrapTest& t, bool modem, bool damageChecks = false)
{
    ModuleRig rig(t.module, modem ? std::make_unique<devices::SdlcLine>() : nullptr);
    rig.card->damageChecks(damageChecks);
    // The modules' routine between two tests leaves the card's request enabled.
    rig.card->ioControlLoad(LineCard::kSlcaEAddress, 0x0, 0x20);
    rig.start(t.start);
    while (rig.state().clockTime < 60'000 * kMs) {
        if (rig.atMain(t.end)) return "pass";
        if (rig.atMain(t.error)) return fmt::format("error {:02X}", rig.core().registers().wr(2) & 0xFF);
        if (rig.state().stop != CspStop::None)
            return fmt::format("stop at {:04X}: {}", rig.state().stopAddress, rig.state().stopDetail);
        rig.step();
    }
    return "no end within a minute of guest time";
}

// 0A starts at 09, which loads the wrap mode for both.  The rest of $SEWR5
// needs a wrap connector on the cable or a modem.
constexpr WrapTest kWrapTests[] = {
    {"01", "$SEWR", 0x066, 0x0A1, 0x5B2},  {"03", "$SEWR", 0x100, 0x191, 0x5B2},  {"04", "$SEWR", 0x1D0, 0x24E, 0x5B2},
    {"05", "$SEWR", 0x250, 0x2F6, 0x5B2},  {"20", "$SEWR", 0x2F7, 0x64E, 0x5B2},  {"11", "$SEWR", 0x64F, 0x6B2, 0x5B2},
    {"13", "$SEWR4", 0x24B, 0x27D, 0x68D}, {"14", "$SEWR4", 0x27F, 0x2C6, 0x68D}, {"15", "$SEWR4", 0x2C8, 0x341, 0x68D},
    {"16", "$SEWR4", 0x343, 0x379, 0x68D}, {"17", "$SEWR4", 0x37B, 0x3E8, 0x68D}, {"18", "$SEWR4", 0x3EA, 0x467, 0x68D},
    {"19", "$SEWR4", 0x469, 0x496, 0x68D}, {"1A", "$SEWR4", 0x498, 0x4C9, 0x68D}, {"09", "$SEWR3", 0x24B, 0x2C6, 0x692},
    {"1F", "$SEWR2", 0x6A2, 0x6E8, 0x664}, {"08", "$SEWR2", 0x24A, 0x2A5, 0x664}, {"0C", "$SEWR2", 0x543, 0x5F5, 0x664},
    {"0B", "$SEWR2", 0x607, 0x653, 0x664}, {"0A", "$SEWR3", 0x24B, 0x46F, 0x692}, {"0D", "$SEWR3", 0x46F, 0x497, 0x692},
    {"0E", "$SEWR3", 0x499, 0x4E1, 0x692}, {"0F", "$SEWR3", 0x500, 0x55A, 0x692}, {"10", "$SEWR3", 0x55C, 0x57F, 0x692},
    {"1E", "$SEWR3", 0x581, 0x603, 0x692}, {"1B", "$SEWR4", 0x500, 0x532, 0x68D}, {"1C", "$SEWR4", 0x53B, 0x5AC, 0x68D},
    {"1D", "$SEWR4", 0x5AE, 0x5F2, 0x68D}, {"12", "$SEWR5", 0x600, 0x6EA, 0x574},
};

}  // namespace

TEST_CASE("line card modules: IBM's wrap tests pass (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    for (const WrapTest& t : kWrapTests) {
        INFO("wrap test ", std::string(t.number));
        CHECK(run(t, false) == "pass");
        CHECK(run(t, true) == "pass");
    }
}

TEST_CASE("line card modules: a wrong frame check fails the wrap tests that look at it (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    for (const WrapTest& t : kWrapTests) {
        const std::string n = t.number;
        if (n != "14" && n != "20" && n != "09") continue;
        INFO("wrap test ", n);
        CHECK(run(t, false, true) != "pass");
    }
}

// ---- $SECP and $SECS on the line --------------------------------------------------

namespace {

using Bytes = std::vector<uint8_t>;
using Op = devices::FakeCommLink::Op;
using Kind = devices::CommLinkEventKind;
using Fault = devices::SdlcLine::Fault;

constexpr uint8_t kStation = 0xC1;

Bytes counting(std::size_t n, int step = 1)
{
    Bytes b(n);
    for (std::size_t i = 0; i < n; i++) b[i] = static_cast<uint8_t>(i * static_cast<std::size_t>(step));
    return b;
}

// The far end of a test: the station under test, or answers written out here,
// with every frame of the line noted.
class Recorder final : public devices::SdlcFarEnd {
public:
    explicit Recorder(std::unique_ptr<devices::SdlcFarEnd> station) : station_(std::move(station)) {}
    void lineOpened() override { if (station_) station_->lineOpened(); }
    void lineClosed() override { if (station_) station_->lineClosed(); }
    void guestAddress(int address) override { if (station_) station_->guestAddress(address); }
    void frameFromGuest(const Bytes& frame, long long now) override
    {
        fromGuest.push_back(frame);
        if (station_) station_->frameFromGuest(frame, now);
    }
    bool nextFrame(Bytes& frame, long long now) override
    {
        if (!script.empty()) {
            frame = script.front();
            script.erase(script.begin());
        } else if (!station_ || !station_->nextFrame(frame, now)) {
            return false;
        }
        toGuest.push_back(frame);
        return true;
    }
    std::vector<Bytes> fromGuest, toGuest, script;

private:
    std::unique_ptr<devices::SdlcFarEnd> station_;
};

// $SECP or $SECS with IOBs in main storage, a receive queue of six, and the
// SDLC station with a scripted partner behind it.
class SdlcRig : public ModuleRig {
public:
    static constexpr int kEnable = 0x200, kReceive = 0x500, kSend = 0xE00, kData = 0x3000, kBuffers = 0x11000;

    explicit SdlcRig(bool guestPrimary, bool withStation = true, uint8_t address = kStation)
        : SdlcRig(guestPrimary, std::make_unique<devices::SdlcLine>(), withStation)
    {
        // The queue's header, then elements 20 apart, each naming its IOB.
        put(0xB59, {0x00, 0x04, 0x00});
        for (int i = 0; i < 6; i++) {
            const int next = i < 5 ? 0x400 + 0x20 * (i + 1) : 0;
            put(0x400 + 0x20 * i + 3, {static_cast<uint8_t>(next >> 8), static_cast<uint8_t>(next & 0xFF)});
            put(0x400 + 0x20 * i + 0xD, {0x00, static_cast<uint8_t>(5 + i), 0x00});
        }
        iob(kEnable, 0x80, 0xC0, guestPrimary ? kStation : address, 0, 0);
        put(kEnable + 0x19, {0x00, 0x00, 0xEC, 0x00, 0x0C});
        call(kEnable);
        run(300);
        for (int i = 0; i < 6; i++) receive(i, address);
    }

    uint8_t at(int a) const { return m->raw()[a]; }
    void put(int a, const Bytes& b) { std::copy(b.begin(), b.end(), m->raw() + a); }
    Bytes get(int a, int n) const { return Bytes(m->raw() + a, m->raw() + a + n); }

    void iob(int a, uint8_t command, uint8_t modifier, uint8_t address, int buffer, int length, int control = -1)
    {
        put(a, Bytes(0x60, 0));
        const auto b = [](int v, int shift) { return static_cast<uint8_t>(v >> shift); };
        put(a + 7, {0x01});
        put(a + 0xA, {command, modifier, address, b(buffer, 16), b(buffer, 8), b(buffer, 0), b(length, 8), b(length, 0)});
        if (control >= 0) put(a + 0x3F, {0x01, static_cast<uint8_t>(control)});
    }
    // The module's entry, as the nucleus calls it for an IOB.
    void call(int a)
    {
        core().registers().setWr(0, 0x0040);
        core().registers().setWr(1, 0x0000);
        core().registers().setWr(5, 0x0100);
        core().registers().setWr(6, static_cast<uint16_t>(a));
        start(0x0000);
        REQUIRE(runUntil(1000, [&] { return idle; }));
    }
    void receive(int i, uint8_t address)
    {
        iob(kReceive + 0x100 * i, 0x87, 0, primary ? 0 : address, kBuffers + 0x200 * i, 0x110);
        call(kReceive + 0x100 * i);
    }
    void send(uint8_t command, uint8_t control, const Bytes& data = {}, uint8_t address = kStation)
    {
        put(kData, data);
        iob(kSend, command, 0, address, kData, static_cast<int>(data.size()), control);
        call(kSend);
    }
    bool done(int a) const { return (at(a + 6) & 0x80) == 0; }   // a pending IOB shows 80
    int receiveIob(int i) const { return kReceive + 0x100 * i; }
    // The control byte and the data a receive IOB took.
    Bytes received(int i) const
    {
        const int a = receiveIob(i);
        return get(kBuffers + 0x200 * i, at(a + 0x14) << 8 | at(a + 0x15));
    }
    void event(Kind kind, Bytes data = {}, bool response = false)
    {
        link->inject(devices::CommLinkEvent{kind, std::move(data), response, true, "test"});
    }
    std::vector<Bytes> pius() const
    {
        std::vector<Bytes> out;
        for (const devices::FakeCommLink::Call& c : link->sent())
            if (c.op == Op::Piu) out.push_back(c.data);
        return out;
    }

    bool primary;
    devices::SdlcLine* line = nullptr;
    Recorder* wire = nullptr;
    devices::FakeCommLink* link = nullptr;

private:
    SdlcRig(bool guestPrimary, std::unique_ptr<devices::SdlcLine> owned, bool withStation)
        : ModuleRig(guestPrimary ? "$SECP" : "$SECS", (line_ = owned.get(), std::move(owned))), primary(guestPrimary), line(line_)
    {
        std::unique_ptr<devices::SdlcFarEnd> station;
        if (withStation) {
            auto fake = std::make_unique<devices::FakeCommLink>("test link");
            link = fake.get();
            station = std::make_unique<devices::SdlcLineStation>(std::move(fake), guestPrimary);
        }
        auto recorder = std::make_unique<Recorder>(std::move(station));
        wire = recorder.get();
        line->setFarEnd(std::move(recorder));
        posts = [guestPrimary](uint16_t a) {
            static const std::vector<uint16_t> kPrimary{0xF6, 0x239, 0x2D5, 0x46F, 0x652, 0x674};
            static const std::vector<uint16_t> kSecondary{0xEB, 0x19C, 0x422, 0x437, 0x4B9, 0x553, 0x56D, 0x593};
            const std::vector<uint16_t>& list = guestPrimary ? kPrimary : kSecondary;
            return std::find(list.begin(), list.end(), a) != list.end();
        };
    }
    static inline devices::SdlcLine* line_ = nullptr;
};

Bytes frameOf(uint8_t control, const Bytes& data = {}, bool address = true)
{
    Bytes f;
    if (address) f.push_back(kStation);
    f.push_back(control);
    f.insert(f.end(), data.begin(), data.end());
    return f;
}

// $SECP and a partner that answers at once.
class SecpLink : public SdlcRig {
public:
    SecpLink() : SdlcRig(true)
    {
        link->setResponder([](const devices::FakeCommLink::Call& c, devices::FakeCommLink& l) {
            if (c.op == Op::Xid) l.inject({Kind::XidReceived, counting(20), true, true, ""});
            if (c.op == Op::Contact) l.inject({Kind::ContactReceived, {}, false, false, ""});
        });
    }
    // Sends a frame with P and waits for the receive IOB of its answer.
    void exchange(uint8_t control, const Bytes& data = {})
    {
        REQUIRE(next < 6);
        send(0x86, control, data);
        answer = receiveIob(next);
        REQUIRE(runUntil(20'000, [&] { return done(answer); }));
        next++;
        run(50);
    }
    // What the last answer's control byte was.
    uint8_t control() const { return at(kBuffers + 0x200 * (next - 1)); }
    int next = 0;     // the receive IOB of the next answer
    int answer = 0;   // and of the last one
};

}  // namespace

TEST_CASE("line card modules: $SECP's commands and answers over the line (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    SecpLink r;
    // XID both ways, then SNRM and UA.
    r.exchange(0xBF, counting(16));
    CHECK(r.wire->fromGuest.back() == frameOf(0xBF, counting(16)));
    CHECK(r.at(r.answer + 0x12) == 0x00);
    CHECK(r.control() == 0xBF);
    CHECK(r.received(0) == frameOf(0xBF, counting(20), false));
    r.exchange(0x93);
    CHECK(r.control() == 0x73);
    CHECK(r.wire->toGuest.back() == frameOf(0x73));

    // An I-frame of more than one segment, whole at the partner.
    r.exchange(0x10, counting(265, 7));
    REQUIRE(r.pius().size() == 1);
    CHECK(r.pius()[0] == counting(265, 7));
    CHECK(r.control() == 0x31);

    SUBCASE("a frame the guest sent is damaged: no answer, and nothing for the partner")
    {
        r.line->injectFault(false, Fault::Damage, 1);
        r.exchange(0x12, counting(30));
        CHECK(r.at(r.answer + 0x12) == 0x01);
        CHECK(r.pius().size() == 1);
        // The guest sends it again, as its access method does.
        r.exchange(0x12, counting(30));
        CHECK(r.control() == 0x51);
        REQUIRE(r.pius().size() == 2);
        CHECK(r.pius()[1] == counting(30));
    }
    SUBCASE("the answer is lost: the frame sent again is not a second PIU")
    {
        r.line->injectFault(true, Fault::Lose, 1);
        r.exchange(0x12, counting(30));
        CHECK(r.at(r.answer + 0x12) == 0x01);
        r.exchange(0x12, counting(30));
        CHECK(r.control() == 0x51);
        CHECK(r.pius().size() == 2);
    }
    SUBCASE("the answer is damaged")
    {
        r.line->injectFault(true, Fault::Damage, 1);
        r.exchange(0x11);
        CHECK(r.at(r.answer + 0x12) != 0x00);
        r.run(8000);
        while (r.next < 5 && r.done(r.receiveIob(r.next))) r.next++;
        r.exchange(0x11);
        CHECK(r.control() == 0x31);
    }
    SUBCASE("a full send queue is RNR until there is room")
    {
        // The refused frame is not acknowledged, and the guest sends it again.
        r.link->setSendLimit(1);
        r.exchange(0x12, counting(30));
        CHECK(r.control() == 0x35);
        CHECK(r.pius().size() == 1);
        r.link->acknowledgeSent(1);
        r.exchange(0x11);
        CHECK(r.control() == 0x31);
        r.exchange(0x12, counting(30));
        CHECK(r.control() == 0x51);
        CHECK(r.pius().size() == 2);
    }
}

TEST_CASE("line card modules: $SECP hears nothing (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    SdlcRig r(true, false);
    const uint64_t from = r.state().clockTime;
    r.send(0x86, 0x93);
    REQUIRE(r.runUntil(20'000, [&] { return r.done(r.receiveIob(0)); }));
    CHECK(r.at(r.receiveIob(0) + 0x12) == 0x01);
    const uint64_t ms = (r.state().clockTime - from) / kMs;
    CHECK(ms > 6'000);
    CHECK(ms < 7'500);
    CHECK(r.wire->fromGuest == std::vector<Bytes>{frameOf(0x93)});
}

TEST_CASE("line card modules: $SECP polls by itself (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    for (const int fault : {0, 1, 2}) {
        CAPTURE(fault);
        SecpLink r;
        r.exchange(0xBF, counting(16));
        r.exchange(0x93);
        r.put(0x2000, Bytes(0x60, 0));
        r.put(0x2018, {kStation, 0, 8, 0x80});
        r.put(0x2030, {0, 0, 0x30, 0, 0x20, 0});
        const auto poll = [&] {
            r.iob(SdlcRig::kSend, 0x88, 0, 0, 0x2000, 0);
            r.call(SdlcRig::kSend);
        };
        poll();
        r.wire->fromGuest.clear();
        r.run(2000);
        // One command of the guest's, and a poll after every RR.
        CHECK(r.wire->fromGuest.size() > 20);
        CHECK(std::count(r.wire->fromGuest.begin(), r.wire->fromGuest.end(), frameOf(0x11)) ==
              static_cast<long>(r.wire->fromGuest.size()));
        CHECK_FALSE(r.done(r.receiveIob(r.next)));

        if (fault == 1) r.line->injectFault(true, Fault::Lose, 1);
        if (fault == 2) r.line->injectFault(true, Fault::Damage, 1);
        r.event(Kind::PiuReceived, counting(50));
        REQUIRE(r.runUntil(20'000, [&] { return r.done(r.receiveIob(r.next)); }));
        r.run(8000);
        if (fault != 0) {
            // The poll ends with an error, once; the next one brings the frame.
            CHECK(r.at(r.receiveIob(r.next) + 0x12) == (fault == 1 ? 0x01 : 0x40));
            while (r.next < 5 && r.done(r.receiveIob(r.next))) r.next++;
            poll();
            REQUIRE(r.runUntil(20'000, [&] { return r.done(r.receiveIob(r.next)); }));
        }
        CHECK(r.at(r.receiveIob(r.next) + 0x12) == 0x00);
        CHECK(r.received(r.next) == frameOf(0x10, counting(50), false));
    }
}

namespace {

// $SECS, called by the station's SNRM and answered with UA.
class SecsLink : public SdlcRig {
public:
    static constexpr int kInitial = 0x300, kPolls = 0xF00, kInitialBuffer = 0x10800;

    SecsLink() : SdlcRig(false)
    {
        iob(kInitial, 0x83, 0, kStation, kInitialBuffer, 0x110);
        call(kInitial);
        run(100);
        // A frame for another station is not this one's.
        wire->script.push_back({0xC2, 0x93});
        run(500);
        CHECK(at(kInitial + 0x15) == 0);
        event(Kind::ContactReceived);
        REQUIRE(runUntil(5'000, [&] { return at(kInitial + 0x15) != 0; }));
        CHECK(at(kInitialBuffer) == 0x93);
        run(50);
        answer(0x73);
    }
    // The guest's own frame, with F: its turn ends.
    void answer(uint8_t control, const Bytes& data = {})
    {
        send(0x82, control, data);
        run(400);
    }
    // What the next receive IOB takes from the station.
    Bytes take()
    {
        REQUIRE(next < 6);
        REQUIRE(runUntil(30'000, [&] { return done(receiveIob(next)); }));
        run(50);
        status = at(receiveIob(next) + 0x12);
        return received(next++);
    }
    int next = 0;
    uint8_t status = 0;
};

const Bytes kRrPoll{0x11};

}  // namespace

TEST_CASE("line card modules: $SECS answers the station's polls and moves data (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    SecsLink r;
    REQUIRE_FALSE(r.wire->fromGuest.empty());
    CHECK(r.wire->fromGuest.back() == frameOf(0x73));
    CHECK(r.take() == kRrPoll);

    // The module's own answers to polls, until there is something to receive.
    r.put(0x2000, Bytes(0x60, 0));
    r.iob(SecsLink::kPolls, 0x88, 0, kStation, 0x2000, 0, 0x11);
    r.call(SecsLink::kPolls);
    r.wire->fromGuest.clear();
    r.run(2'000);
    CHECK(r.wire->fromGuest.size() >= 6);
    CHECK(std::count(r.wire->fromGuest.begin(), r.wire->fromGuest.end(), frameOf(0x11)) ==
          static_cast<long>(r.wire->fromGuest.size()));
    r.event(Kind::PiuReceived, counting(50));
    CHECK(r.take() == frameOf(0x10, counting(50), false));

    // The guest's data: one frame with F, longer than a segment.
    r.answer(0x30, counting(265, 7));
    CHECK(r.take() == Bytes{0x31});
    REQUIRE(r.pius().size() == 1);
    CHECK(r.pius()[0] == counting(265, 7));

    r.event(Kind::Disconnected);
    r.answer(0x31);
    CHECK(r.take() == Bytes{0x53});
    r.answer(0x73);
    r.run(1'000);
    CHECK(r.wire->toGuest.back() == frameOf(0x53));
}

TEST_CASE("line card modules: $SECS and lost or damaged frames (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    for (const Fault fault : {Fault::Lose, Fault::Damage}) {
        CAPTURE(fault == Fault::Lose);
        {
            // The guest's I-frame: it is polled again and sends it again.
            SecsLink r;
            REQUIRE(r.take() == kRrPoll);
            r.line->injectFault(false, fault, 1);
            r.answer(0x10, counting(30));
            CHECK(r.take() == kRrPoll);
            CHECK(r.pius().empty());
            r.answer(0x10, counting(30));
            CHECK(r.take() == Bytes{0x31});
            CHECK(r.pius() == std::vector<Bytes>{counting(30)});
        }
        {
            // The station's I-frame: the guest's N(R) asks for it again.
            SecsLink r;
            REQUIRE(r.take() == kRrPoll);
            r.line->injectFault(true, fault, 1);
            r.event(Kind::PiuReceived, counting(50));
            r.answer(0x11);
            Bytes got = r.take();
            if (r.status != 0) got = r.take();   // the damaged one
            CHECK(got == kRrPoll);
            r.answer(0x11);
            CHECK(r.take() == frameOf(0x10, counting(50), false));
            r.answer(0x31);
            CHECK(r.take() == kRrPoll);
        }
    }
}

TEST_CASE("line card modules: $SECS and a full send queue (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    SecsLink r;
    REQUIRE(r.take() == kRrPoll);
    r.link->setSendLimit(1);
    r.answer(0x10, counting(30));
    CHECK(r.take() == Bytes{0x31});
    r.answer(0x12, counting(30, 3));
    CHECK(r.take() == Bytes{0x35});
    CHECK(r.pius().size() == 1);
    r.link->acknowledgeSent(1);
    r.answer(0x11);
    CHECK(r.take() == Bytes{0x31});
    r.answer(0x12, counting(30, 3));
    CHECK(r.take() == Bytes{0x51});
    CHECK(r.pius().size() == 2);
}

TEST_CASE("line card modules: $SECS stops answering and the call ends (needs SIM36_DSKT02)")
{
    if (dskt02() == nullptr) return;
    SecsLink r;
    REQUIRE(r.take() == kRrPoll);
    r.wire->toGuest.clear();
    r.run(30'000);
    CHECK(r.wire->toGuest.size() == 7);
    CHECK(r.link->sent().back().op == Op::Disconnect);
}
