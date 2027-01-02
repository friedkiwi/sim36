// The channel asks a card only when it is due, around its I/O, and when told
// to (docs/hardware-csp.md section 18).  The guest must not see the
// difference from a channel that asks every card at every instruction.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

#include "Devices/SdlcLine.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControllerProcessor.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

constexpr uint64_t kStep = kCspTenthNanosPerInstruction;
constexpr uint8_t kCard = LineCard::kSlcaEAddress;

// A card whose line goes up at a set time and down by IOL 0.
struct TimedCard final : CspAttachment {
    uint8_t address;
    uint8_t line;   // the mask it raises
    uint64_t due = kNever;
    bool up = false;
    int asked = 0;
    CspChannelHost* host = nullptr;
    TimedCard(uint8_t a, int level) : address(a), line(static_cast<uint8_t>(1U << level)) {}

    void connect(CspChannelHost& h) override { host = &h; }
    void advance(uint64_t clockTime, uint64_t) override
    {
        ++asked;
        if (clockTime < due) return;
        due = kNever;
        up = true;
    }
    uint64_t nextDue() const override { return due; }
    uint8_t interruptLines() const override { return up ? line : 0; }
    bool answers(uint8_t device) const override { return device == address; }
    // IOL 0 drops the line, IOL 1 v sets the next time, v instructions on.
    void ioLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        if (m == 1) {
            due = host->clockTime() + v * kStep;
            return;
        }
        up = false;
        for (int k = 1; k <= 4; ++k)
            if ((line >> k) & 1) host->resetInterruptRequest(k);
    }
    uint8_t ioSense(uint8_t, uint8_t) override { return 0; }
    void ioControlLoad(uint8_t, uint8_t, uint8_t) override {}
    uint8_t ioControlSense(uint8_t, uint8_t) override { return 0; }
    bool ioCondition(uint8_t, uint8_t) override { return false; }
    void ioStorage(uint8_t, uint8_t, bool, uint8_t&) override {}
    uint8_t interruptStatus(uint8_t) const override { return 0; }
};

// A card that resets its level's request in advance(), as a card whose line
// falls by itself does.
struct FallingCard final : CspAttachment {
    uint64_t falls = kNever;
    CspChannelHost* host = nullptr;
    void connect(CspChannelHost& h) override { host = &h; }
    void advance(uint64_t clockTime, uint64_t) override
    {
        if (clockTime < falls) return;
        falls = kNever;
        host->resetInterruptRequest(4);
    }
    uint64_t nextDue() const override { return falls; }
    bool answers(uint8_t) const override { return false; }
    void ioLoad(uint8_t, uint8_t, uint8_t) override {}
    uint8_t ioSense(uint8_t, uint8_t) override { return 0; }
    void ioControlLoad(uint8_t, uint8_t, uint8_t) override {}
    uint8_t ioControlSense(uint8_t, uint8_t) override { return 0; }
    bool ioCondition(uint8_t, uint8_t) override { return false; }
    void ioStorage(uint8_t, uint8_t, bool, uint8_t&) override {}
    uint8_t interruptStatus(uint8_t) const override { return 0; }
};

struct Rig {
    CspFamily family = CspFamily::forModel("5362");
    CspState s;
    Channel channel{s, family};

    template <typename Card, typename... Args>
    Card& add(Args&&... args)
    {
        auto card = std::make_unique<Card>(std::forward<Args>(args)...);
        Card& c = *card;
        channel.attach(std::move(card));
        return c;
    }
    void step()
    {
        s.clockTime += kStep;
        channel.advance(1);
    }
    void steps(int n)
    {
        for (int i = 0; i < n; ++i) step();
    }
    std::vector<uint8_t> save()
    {
        CspArchive a;
        channel.checkpoint(a);
        return a.bytes();
    }
};

}  // namespace

TEST_CASE("channel: a card is asked at the instruction it is due, and not before")
{
    Rig r;
    TimedCard& card = r.add<TimedCard>(uint8_t{0x50}, 3);
    r.step();
    CHECK(card.asked == 1);   // once when it is new
    r.channel.ioLoad(0x50, 1, 10);
    CHECK(r.channel.nextDue() == 0);   // asked after an I/O
    r.step();
    CHECK(card.asked == 2);
    CHECK(r.channel.nextDue() == card.due);
    r.steps(8);
    CHECK(card.asked == 2);
    CHECK_FALSE(r.s.request[3]);
    r.step();   // the tenth after the I/O
    CHECK(card.asked == 3);
    CHECK(r.s.request[3]);
    CHECK(r.channel.nextDue() == CspAttachment::kNever);
}

TEST_CASE("channel: a line that stays up sets its latch at each sample, without the card being asked")
{
    Rig r;
    TimedCard& card = r.add<TimedCard>(uint8_t{0x50}, 2);
    card.due = 3 * kStep;
    r.steps(3);
    REQUIRE(r.s.request[2]);
    CHECK(r.channel.interruptLines() == 0x04);
    const int asked = card.asked;
    r.s.request[2] = false;   // the level's latch goes, the line does not
    r.step();
    CHECK(r.s.request[2]);
    CHECK(card.asked == asked);
    // The card's own reset drops the line with the latch.
    r.channel.ioLoad(0x50, 0, 0);
    CHECK_FALSE(r.s.request[2]);
    r.steps(5);
    CHECK_FALSE(r.s.request[2]);
    CHECK(r.channel.interruptLines() == 0x00);
    // And up again later.
    r.channel.ioLoad(0x50, 1, 4);
    r.steps(3);
    CHECK_FALSE(r.s.request[2]);
    r.step();
    CHECK(r.s.request[2]);
}

TEST_CASE("channel: a latch one card resets is set again in card order")
{
    // The level 4 line of a card before the one that resets the latch sets
    // it at the next sample, the line of a card after it at the same one.
    for (const bool before : {true, false}) {
        CAPTURE(before);
        Rig r;
        TimedCard* up = before ? &r.add<TimedCard>(uint8_t{0x50}, 4) : nullptr;
        FallingCard& falling = r.add<FallingCard>();
        if (up == nullptr) up = &r.add<TimedCard>(uint8_t{0x50}, 4);
        up->due = kStep;
        falling.falls = 5 * kStep;
        r.steps(4);
        REQUIRE(r.s.request[4]);
        r.step();
        CHECK(r.s.request[4] == !before);
        r.step();
        CHECK(r.s.request[4]);
    }
}

TEST_CASE("channel: askAll asks a card that is not due")
{
    Rig r;
    TimedCard& card = r.add<TimedCard>(uint8_t{0x50}, 1);
    r.steps(3);
    REQUIRE(card.asked == 1);
    card.up = true;   // changed from outside
    r.step();
    CHECK_FALSE(r.s.request[1]);
    r.channel.askAll();
    r.step();
    CHECK(card.asked == 2);
    CHECK(r.s.request[1]);
}

TEST_CASE("channel: a line card that was skipped saves and loads as one asked at every instruction")
{
    const auto build = [](Rig& r) { r.add<LineCard>(kCard, std::make_unique<devices::SdlcLine>()); };
    const auto start = [](Rig& r) {
        r.channel.ioControlLoad(kCard, 0x0, 0x20);   // the request goes out
        r.channel.ioControlLoad(kCard, 0xF, 0x03);   // wrap, no clock: only the timers run
        r.channel.ioControlLoad(kCard, 0x3, 0x01);   // timer 1 asks for an interrupt
        r.channel.ioControlLoad(kCard, 0x7, 5 << 1 | 1);
    };
    Rig skipped;
    Rig always;
    build(skipped);
    build(always);
    start(skipped);
    start(always);
    for (int i = 0; i < 1000; ++i) {
        skipped.step();
        always.channel.askAll();
        always.step();
    }
    REQUIRE(skipped.channel.nextDue() > skipped.s.clockTime);
    // An instruction's storage access moved the clock on after the card was
    // last told: the card does not know of it.
    skipped.s.clockTime += kStep;
    always.s.clockTime += kStep;
    const std::vector<uint8_t> saved = skipped.save();
    CHECK(saved == always.save());

    // A restored card is asked at once, and its timer runs out at the same
    // instruction.
    Rig loaded;
    build(loaded);
    loaded.steps(3);
    loaded.s.clockTime = skipped.s.clockTime;
    CspArchive in(saved);
    loaded.channel.checkpoint(in);
    CHECK(in.atEnd());
    CHECK(loaded.channel.nextDue() == 0);
    CHECK(loaded.save() == saved);
    int instructions = 0;
    while (!always.s.request[2] && instructions < 100000) {
        REQUIRE_FALSE(skipped.s.request[2]);
        REQUIRE_FALSE(loaded.s.request[2]);
        always.channel.askAll();
        always.step();
        skipped.step();
        loaded.step();
        ++instructions;
    }
    CHECK(instructions > 1000);
    CHECK(instructions < 100000);
    CHECK(skipped.s.request[2]);
    CHECK(loaded.s.request[2]);
    CHECK(loaded.save() == always.save());
    CHECK(skipped.save() == always.save());
}

TEST_CASE("csp state: the requests as a mask, the timer's included, and as flags in a checkpoint")
{
    CspState s;
    CHECK(s.levelRequests() == 0x00);
    s.request[5] = true;
    s.timerLatch = true;   // code 0: level 2
    CHECK(s.levelRequests() == 0x24);
    s.timerLevelCode = 2;
    CHECK(s.levelRequests() == 0x22);
    CHECK(s.levelRequest(1));
    CHECK_FALSE(s.levelRequest(0));
    CHECK_FALSE(s.levelRequest(6));
    s.request[1] = true;
    s.timerLatch = false;
    CHECK(s.levelRequests() == 0x22);

    ControllerProcessor processor;
    processor.state().request = s.request;
    CspArchive out;
    processor.checkpoint(out);
    ControllerProcessor loaded;
    loaded.state().request[3] = true;
    CspArchive in(out.bytes());
    loaded.checkpoint(in);
    CHECK(in.atEnd());
    CHECK(loaded.state().levelRequests() == 0x22);
    // The record has the latches as an array of six flags.
    CspArchive flags;
    std::array<bool, 6> array{false, true, false, false, false, true};
    flags.io(array);
    const std::vector<uint8_t>& record = out.bytes();
    CHECK(std::search(record.begin(), record.end(), flags.bytes().begin(), flags.bytes().end()) != record.end());
}
