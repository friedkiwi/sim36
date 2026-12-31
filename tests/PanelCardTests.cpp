// The 5362 control-panel card running its own program (PanelCard, section
// 18.10 of docs/hardware-csp.md), against the modelled panel (OperatorPanel,
// section 18.9) on the same machine state.  Both need the user's files: the
// card's program 2462239.bin and the ROS 8264791.bin (docs/firmware.md).
// SIM36_FIRMWARE_5362_PANEL names the program; else it is looked for beside
// SIM36_FIRMWARE_5362.  Without them the tests say so and pass.
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "Configuration/EmulatorConfig.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/OperatorPanel.h"
#include "Processors/Microcode/PanelCard.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

const char* env(const char* name)
{
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? v : nullptr;
}

struct Files {
    std::string ros, program;
    bool ok() const { return !ros.empty() && !program.empty(); }
};

Files files()
{
    Files f;
    const char* ros = env("SIM36_FIRMWARE_5362");
    if (ros == nullptr || !std::filesystem::is_regular_file(ros)) return f;
    f.ros = ros;
    std::filesystem::path program;
    if (const char* p = env("SIM36_FIRMWARE_5362_PANEL")) program = p;
    else program = std::filesystem::path(ros).parent_path() / "2462239.bin";
    if (std::filesystem::is_regular_file(program)) f.program = program.string();
    return f;
}

struct Machine {
    configuration::EmulatorConfig cfg;
    std::unique_ptr<machine::MachineState> m;
    monitor::Tracer tracer;
    std::unique_ptr<MicrocodeControlProcessor> csp;

    Machine(const Files& f, bool card, uint32_t option = 0)
    {
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.cspAttachments = "none";
        cfg.iplOption = option;
        cfg.firmwarePaths["5362"] = f.ros;
        // A path that is not there keeps the card out (the program is optional).
        cfg.firmwarePaths["5362-panel"] = card ? f.program : f.program + ".absent";
        m = std::make_unique<machine::MachineState>(cfg.maxMainStorageKb() * 1024);
        csp = std::make_unique<MicrocodeControlProcessor>(*m, cfg, tracer);
        csp->mainStorage().reset();
        csp->bringUpControlProcessor();
    }

    void runToStop(uint64_t limit = 20'000'000)
    {
        uint64_t ran = 0;
        while (ran < limit && csp->state().stop == CspStop::None) {
            const uint64_t n = csp->run(100'000);
            ran += n;
            if (n == 0) break;
        }
    }
};

// The modelled panel's view of the same machine, for the cross-check.
class Access final : public PanelAccess {
public:
    explicit Access(MicrocodeControlProcessor& c) : c_(c) {}
    bool cspStopped() const override { return c_.state().stop != CspStop::None; }
    void stepCsp() override { c_.core().step(); }
    uint16_t marValue() override { return c_.core().registers().marValue(); }
    uint16_t readLsr(uint8_t i) override { return c_.core().registers().lsr(i); }
    void writeLsr(uint8_t i, uint16_t v) override { c_.core().registers().setLsr(i, v); }
    uint32_t controlStoreWords() const override { return 0x10000; }
    uint16_t readControlStore(uint16_t a) override { return c_.controlStore().word(a); }
    void writeControlStore(uint16_t a, uint16_t v) override { c_.controlStore().load(a, {v}); }
    void setAddressCompare(uint16_t a) override { c_.core().setBreakpoint(a, "address-compare"); }
    std::string cspStatusLine() override { return {}; }
    bool programCheckLight() const override { return false; }
    bool systemInUseLight() const override { return false; }
    bool consoleCheckLight() const override { return false; }
    bool powerOffRequested() const override { return false; }
    std::string iplSourceText() const override { return "disk"; }
    uint16_t iplOption() const override { return 0; }

private:
    MicrocodeControlProcessor& c_;
};

bool skip(const Files& f)
{
    if (f.ok()) return false;
    MESSAGE("skipped: set SIM36_FIRMWARE_5362 (and SIM36_FIRMWARE_5362_PANEL, or put 2462239.bin beside it)");
    return true;
}

}  // namespace

TEST_CASE("panel card: without its program the panel is modelled")
{
    configuration::EmulatorConfig cfg;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.cspAttachments = "none";
    cfg.firmwarePaths["5362-panel"] = "/nonexistent/2462239.bin";
    machine::MachineState m(cfg.maxMainStorageKb() * 1024);
    monitor::Tracer tracer;
    MicrocodeControlProcessor csp(m, cfg, tracer);
    CHECK(csp.panelCard() == nullptr);
}

TEST_CASE("panel card: its IPL loads the ROS and the ROS stops where it stops without the card")
{
    const Files f = files();
    if (skip(f)) return;
    Machine card(f, true, 0x0010), model(f, false, 0x0010);
    REQUIRE(card.csp->panelCard() != nullptr);
    MESSAGE("after the IPL the panel shows " << card.csp->panelCard()->describe());
    CHECK(card.csp->operatorPanel().function() == 1);
    // The card's IPL put the ROS into control storage and started the CSP.
    for (uint16_t a = 0; a < 0x1000; ++a)
        if (card.csp->controlStore().word(a) != model.csp->controlStore().word(a)) {
            FAIL_CHECK("control storage " << a << " differs after the card's IPL");
            break;
        }
    CHECK(card.csp->state().stop == CspStop::None);
    // The card answers the panel senses with the keyed option and function 1.
    CHECK(card.csp->panel().displayHigh() == model.csp->panel().displayHigh());
    CHECK(card.csp->panel().displayLow() == model.csp->panel().displayLow());
    CHECK(card.csp->panel().iplStatusByte() == model.csp->panel().iplStatusByte());

    card.runToStop();
    model.runToStop();
    MESSAGE("with the card: stop " << static_cast<int>(card.csp->state().stop) << " at "
                                   << card.csp->state().stopAddress << ", LSR 0B " << card.csp->state().lsr[0x0B]);
    CHECK(card.csp->state().stopAddress == model.csp->state().stopAddress);
    CHECK(card.csp->state().lsr[0x0B] == model.csp->state().lsr[0x0B]);
}

TEST_CASE("panel card: display/alter control storage and LSR agree with the modelled panel")
{
    const Files f = files();
    if (skip(f)) return;
    Machine card(f, true), model(f, false);
    PanelCard& p = *card.csp->panelCard();
    // The modelled panel alters only a stopped CSP; the card stops it itself.
    model.csp->state().stop = CspStop::Wait;
    p.setServiceSwitch(true);
    p.settle(50);
    // Both machines get the same words; then each panel reads and alters them.
    for (Machine* m : {&card, &model}) {
        m->csp->controlStore().load(0x0123, {0xA55A});
        m->csp->controlStore().load(0x0124, {0x0F0F});
    }

    // Function D: the address, Start shows the word.
    REQUIRE(p.selectFunction(0xD));
    REQUIRE(p.keyDigits(0x0123));
    p.press(PanelCard::StartFunction);
    CHECK(p.display() == "A55A");
    OperatorPanel op;
    Access access(*model.csp);
    op.setKey(OperatorPanel::Key::Service);
    op.setFunction(0xD);
    op.enterHex("0123");
    CHECK(op.press(OperatorPanel::Press::Enter, access).find("= A55A") != std::string::npos);

    // Alter: key the new value and Start writes it and moves to the next word.
    REQUIRE(p.keyDigits(0x1234));
    p.press(PanelCard::StartFunction);
    CHECK(card.csp->controlStore().word(0x0123) == 0x1234);
    CHECK(p.display() == "0F0F");
    op.enterHex("1234");
    CHECK(op.press(OperatorPanel::Press::Enter, access).find("0124 = 0F0F") != std::string::npos);
    CHECK(model.csp->controlStore().word(0x0123) == 0x1234);

    // Function C: LSR 05.
    card.csp->core().registers().setLsr(0x05, 0xBEEF);
    model.csp->core().registers().setLsr(0x05, 0xBEEF);
    REQUIRE(p.selectFunction(0xC));
    REQUIRE(p.keyDigits(0x0005));
    p.press(PanelCard::StartFunction);
    CHECK(p.display() == "BEEF");
    op.setFunction(0xC);
    op.enterHex("05");
    CHECK(op.press(OperatorPanel::Press::Enter, access).find("LSR 05 = BEEF") != std::string::npos);
}

TEST_CASE("panel card: the leftmost Input key raises the leftmost digit")
{
    const Files f = files();
    if (skip(f)) return;
    Machine card(f, true);
    PanelCard& p = *card.csp->panelCard();
    p.setServiceSwitch(true);
    p.settle(50);
    REQUIRE(p.selectFunction(0xD));
    REQUIRE(p.keyDigits(0));
    p.press(PanelCard::Input3);
    CHECK(p.display() == "1000");
    p.press(PanelCard::Input0);
    CHECK(p.display() == "1001");
}

TEST_CASE("panel card: power on at Service waits for the operator, at Normal the panel is blank")
{
    const Files f = files();
    if (skip(f)) return;
    Machine mm(f, true);
    PanelCard& card = *mm.csp->panelCard();
    card.powerOn(true);
    CHECK(card.functionDigit() == '1');
    CHECK(card.display() == "0000");
    // What the GUI's own panel copies: which functions show digits, and round.
    const std::string digits = "2:0000 3:0000 4:     5:     6:     7:0000 8:     9:     ";
    std::string seen;
    for (int i = 0; i < 8; ++i) {
        card.press(PanelCard::SelectFunction);
        seen += std::string(1, card.functionDigit()) + ":" + card.display() + " ";
    }
    CHECK(seen == digits);
    card.selectFunction(0xE);
    card.press(PanelCard::SelectFunction);
    CHECK(card.functionDigit() == '1');
    card.powerOn(false);
    CHECK(card.functionDigit() == ' ');
    CHECK(card.display() == "    ");
    card.press(PanelCard::SelectFunction);
    card.press(PanelCard::SelectFunction);
    CHECK(card.functionDigit() == '1');
    CHECK(card.display() == "    ");
}

TEST_CASE("panel card: the display does not follow the reference code of a running CSP")
{
    const Files f = files();
    if (skip(f)) return;
    for (const uint32_t option : {0x0000u, 0x1000u}) {
        Machine a(f, true, option);
        PanelCard* card = a.csp->panelCard();
        REQUIRE(card != nullptr);
        REQUIRE(a.csp->state().stop == CspStop::None);
        // Option 0000 ends at Normal, blank; 1000 at Service, where it stays.
        CHECK(card->serviceSwitch() == (option != 0));
        const std::string shown = option != 0 ? "1000" : "    ";
        const char function = option != 0 ? '1' : ' ';
        // The program runs for four seconds while the code changes.
        for (uint16_t i = 0; i < 80; ++i) {
            a.csp->core().registers().setLsr(0x0B, static_cast<uint16_t>(0xCF00 + i));
            card->settle(50);
            REQUIRE(card->display() == shown);
            REQUIRE(card->functionDigit() == function);
            REQUIRE_FALSE(card->outputDisplayLight());
        }
        CHECK(a.csp->state().stop == CspStop::None);
        // The CSP stops with a code: now it shows.
        CHECK_FALSE(card->serviceRequest(0xBFAE).resumed);
        CHECK(card->display() == "CF4F");
        CHECK(card->outputDisplayLight());
    }
}

TEST_CASE("panel card: a checkpoint mid-run holds the card, and the run goes on the same")
{
    const Files f = files();
    if (skip(f)) return;
    Machine a(f, true, 0x0010);
    // Mid-run: the ROS has asked the card for its senses and is on its way.
    a.csp->run(300'000);
    REQUIRE(a.csp->panelCard() != nullptr);
    const std::vector<uint8_t> record = a.csp->saveCheckpoint();

    Machine b(f, true, 0x0010);
    b.csp->run(12'345);   // somewhere else entirely
    b.csp->restoreCheckpoint(record);
    REQUIRE(b.csp->panelCard() != nullptr);
    CHECK(b.csp->panelCard()->cpu().pc() == a.csp->panelCard()->cpu().pc());
    CHECK(b.csp->panelCard()->cpu().cycles() == a.csp->panelCard()->cpu().cycles());

    // Both go on: the CSP, and the card through a key press, end alike.
    a.runToStop();
    b.runToStop();
    CHECK(b.csp->state().instructions == a.csp->state().instructions);
    CHECK(b.csp->state().stopAddress == a.csp->state().stopAddress);
    for (Machine* m : {&a, &b}) {
        m->csp->panelCard()->setServiceSwitch(true);
        m->csp->panelCard()->press(PanelCard::SelectFunction);
    }
    CHECK(b.csp->panelCard()->describe() == a.csp->panelCard()->describe());
    CHECK(b.csp->panelCard()->cpu().pc() == a.csp->panelCard()->cpu().pc());
    CHECK(b.csp->saveCheckpoint() == a.csp->saveCheckpoint());

    // A session without the program refuses the record rather than drop the card.
    Machine c(f, false, 0x0010);
    CHECK_THROWS(c.csp->restoreCheckpoint(record));
}

TEST_CASE("panel card: a reset in place with function 2 selected IPLs with Reload")
{
    const Files f = files();
    if (skip(f)) return;
    Machine a(f, true);
    a.csp->run(100'000);
    // What `set panel function 2` then `press panel load` do: the selected
    // function, then the machine's power-on reset; the card IPLs with it.
    // At Normal the panel keeps function 1: Reload is selected at Service.
    CHECK_FALSE(a.csp->panelCard()->selectFunction(2));
    a.csp->operatorPanel().setKey(OperatorPanel::Key::Service);
    a.csp->panelCard()->setServiceSwitch(true);
    a.csp->panelCard()->settle(50);
    REQUIRE(a.csp->panelCard()->selectFunction(2));
    a.csp->operatorPanel().setFunction(2);
    a.csp->powerOnReset([] {});
    REQUIRE(a.csp->panelCard() != nullptr);
    CHECK(a.csp->panelCard()->function() == 2);
    CHECK(a.csp->panel().iplStatusByte() == 0x10);
    CHECK(a.csp->state().stop == CspStop::None);
}
