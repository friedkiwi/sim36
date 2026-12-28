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

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Devices/SdlcLine.h"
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
            REQUIRE(state().stop == CspStop::None);
            step();
        }
    }
    template <typename Done>
    bool runUntil(uint64_t ms, Done done)
    {
        for (const uint64_t end = state().clockTime + ms * kMs; state().clockTime < end;) {
            if (done()) return true;
            REQUIRE(state().stop == CspStop::None);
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

// Not in the list: 1E needs character mode's block check; 08, 0A to 0D, 10
// and 1B to 1D test character and start-stop lines.
constexpr WrapTest kWrapTests[] = {
    {"01", "$SEWR", 0x066, 0x0A1, 0x5B2},  {"03", "$SEWR", 0x100, 0x191, 0x5B2},  {"04", "$SEWR", 0x1D0, 0x24E, 0x5B2},
    {"05", "$SEWR", 0x250, 0x2F6, 0x5B2},  {"20", "$SEWR", 0x2F7, 0x64E, 0x5B2},  {"11", "$SEWR", 0x64F, 0x6B2, 0x5B2},
    {"13", "$SEWR4", 0x24B, 0x27D, 0x68D}, {"14", "$SEWR4", 0x27F, 0x2C6, 0x68D}, {"15", "$SEWR4", 0x2C8, 0x341, 0x68D},
    {"16", "$SEWR4", 0x343, 0x379, 0x68D}, {"17", "$SEWR4", 0x37B, 0x3E8, 0x68D}, {"18", "$SEWR4", 0x3EA, 0x467, 0x68D},
    {"19", "$SEWR4", 0x469, 0x496, 0x68D}, {"1A", "$SEWR4", 0x498, 0x4C9, 0x68D}, {"09", "$SEWR3", 0x24B, 0x2C6, 0x692},
    {"1F", "$SEWR2", 0x6A2, 0x6E8, 0x664},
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
