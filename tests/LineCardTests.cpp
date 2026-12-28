// The communications line card, rule by rule: section 18.12 of
// docs/hardware-csp.md grades them.
#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <vector>

#include "Devices/SdlcFraming.h"
#include "Devices/SdlcLine.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/Microcode/CspArchive.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

constexpr uint64_t kMs = 1000 * LineCard::kMicrosecond;
constexpr uint8_t kCard = LineCard::kSlcaEAddress;

struct FakeChannel : CspChannelHost {
    uint64_t clockTime() const override { return time; }
    void resetInterruptRequest(int level) override { resets[level]++; }
    uint16_t lsr(uint8_t a) const override { return lsrs.count(a) != 0 ? lsrs.at(a) : 0; }
    void setLsr(uint8_t a, uint16_t v) override { lsrs[a] = v; }
    bool cycleStealControl(uint16_t a, bool write, uint16_t& v) override
    {
        if (write) control[a] = v;
        else v = control[a];
        return true;
    }
    bool cycleStealMain(uint16_t a, uint8_t, bool write, uint8_t& v) override
    {
        if (write) main[a] = v;
        else v = main[a];
        return true;
    }
    uint64_t time = 0;
    std::map<int, int> resets;
    std::map<uint8_t, uint16_t> lsrs;
    std::map<uint16_t, uint16_t> control;
    std::map<uint16_t, uint8_t> main;
};

struct Bench {
    explicit Bench(std::unique_ptr<devices::SdlcLine> line = nullptr) : card(kCard, std::move(line))
    {
        card.connect(channel);
    }
    void iol(uint8_t m, uint8_t v) { card.ioLoad(kCard, m, v); }
    void iocl(uint8_t m, uint8_t v) { card.ioControlLoad(kCard, m, v); }
    uint8_t ios(uint8_t m) { return card.ioSense(kCard, m); }
    uint8_t iocs(uint8_t m) { return card.ioControlSense(kCard, m); }
    void pass(uint64_t tenthNanos)
    {
        // In steps, as the CSP's instructions do.
        for (uint64_t left = tenthNanos; left != 0;) {
            const uint64_t step = left < kMs / 10 ? left : kMs / 10;
            channel.time += step;
            left -= step;
            card.advance(channel.time, 0);
        }
    }
    bool request() { return card.interruptLine(2); }
    // Wrap on the card's own clock, SDLC, main storage, address 21.
    void wrapSdlc(uint8_t transmitter = 0x90, uint8_t receiver = 0x92)
    {
        iocl(0x4, 0x80);
        iocl(0xF, 0x8B);
        iocl(0xB, 0xC0);
        iocl(0xC, 0x81);
        iocl(0x9, 0x21);
        iocl(0xA, 0x21);
        iocl(0x2, 0xFF);
        iocl(0xD, transmitter);
        iocl(0xE, receiver);
        channel.lsrs[0x37] = 0x100;
        channel.lsrs[0x34] = 0x200;
    }
    void put(std::vector<uint8_t> bytes)
    {
        for (std::size_t i = 0; i < bytes.size(); i++)
            channel.main[static_cast<uint16_t>(0x100 + i)] = bytes[i];
    }
    FakeChannel channel;
    LineCard card;
};

}  // namespace

TEST_CASE("line card: type, address and level")
{
    Bench b;
    CHECK(b.card.answers(0x40));
    CHECK_FALSE(b.card.answers(0x50));
    CHECK(b.ios(1) == 0x30);
    b.iocl(0xA, 0x55);
    CHECK(b.ios(0xA) == 0x55);   // the compare address, until a frame comes
    CHECK_FALSE(b.request());
    CHECK(b.card.interruptStatus(0x20) == 0x00);
    b.iocl(0x3, 0x02);
    b.iocl(0x5, 1);
    b.pass(132 * kMs);
    CHECK(b.request());
    CHECK_FALSE(b.card.interruptLine(3));
    CHECK(b.card.interruptStatus(0x20) == 0x80);
    CHECK(b.card.interruptStatus(0x21) == 0x00);
}

TEST_CASE("line card: timers")
{
    Bench b;
    SUBCASE("timer 2 counts units of 131 ms")
    {
        b.iocl(0x5, 3);
        CHECK(b.iocs(0xF) == 3);
        b.pass(390 * kMs);
        CHECK((b.iocs(3) & 0x02) == 0);
        CHECK(b.iocs(0xF) == 1);
        b.pass(4 * kMs);
        CHECK((b.iocs(3) & 0x02) != 0);
        CHECK_FALSE(b.request());   // not enabled by IOCL 3
    }
    SUBCASE("timer 1, fast range")
    {
        b.iocl(0x7, 5 << 1 | 1);
        b.pass(5 * kMs);
        CHECK((b.iocs(3) & 0x01) == 0);
        b.pass(kMs);
        CHECK((b.iocs(3) & 0x01) != 0);
        CHECK(b.iocs(7) == 0x01);
        b.iol(3, 0x01);
        CHECK((b.iocs(3) & 0x01) == 0);
    }
    SUBCASE("timer 1, slow range")
    {
        b.iocl(0x7, 2 << 1);
        b.pass(520 * kMs);
        CHECK((b.iocs(3) & 0x01) == 0);
        b.pass(6 * kMs);
        CHECK((b.iocs(3) & 0x01) != 0);
    }
    SUBCASE("a load of zero stops a timer")
    {
        b.iocl(0x7, 5 << 1 | 1);
        b.iocl(0x7, 0);
        b.pass(20 * kMs);
        CHECK((b.iocs(3) & 0x01) == 0);
    }
}

TEST_CASE("line card: the interrupt request")
{
    Bench b;
    b.iocl(0x3, 0x03);
    b.iocl(0x7, 2 << 1 | 1);
    b.pass(3 * kMs);
    REQUIRE(b.request());
    SUBCASE("IOL 0 20 resets it, and a condition left up does not ask again")
    {
        CHECK((b.iocs(0) & 0x21) == 0x21);
        b.iol(0, 0x20);
        CHECK_FALSE(b.request());
        CHECK(b.channel.resets[2] > 0);
        CHECK((b.iocs(0) & 0x21) == 0x01);
        b.pass(50 * kMs);
        CHECK_FALSE(b.request());
    }
    SUBCASE("clearing the condition leaves the request")
    {
        b.iol(3, 0x01);
        CHECK(b.request());
        b.iol(0, 0xDF);
        CHECK(b.request());
    }
    SUBCASE("a condition that came up unread under the request asks again")
    {
        b.iocs(0);
        b.iocl(0x0, 0x80);
        b.wrapSdlc();
        b.iocl(0x3, 0x01);
        b.iocl(0x7, 2 << 1 | 1);
        b.pass(3 * kMs);
        REQUIRE(b.request());
        b.iocs(0);
        b.iol(4, 0xFF);
        b.iol(8, 1);
        b.put({0x73});
        b.iol(0xD, 0x90);
        b.pass(100 * kMs);
        b.iol(0, 0x20);
        CHECK(b.request());
    }
}

TEST_CASE("line card: a frame in wrap")
{
    Bench b;
    b.wrapSdlc();
    b.iol(4, 0xFF);
    b.put({0x10, 0xFF, 0xFF, 0x7E, 0x1F});
    SUBCASE("arrives with its check, and the receiver sees its end")
    {
        b.iol(8, 5);
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        CHECK(b.iocs(1) == 0x01);
        CHECK((b.iocs(2) & 0xDF) == 0x81);
        CHECK(b.ios(0xA) == 0x21);
        CHECK(b.channel.lsrs[0x34] == 0x207);   // five bytes and the check
        const std::vector<uint8_t> want{0x10, 0xFF, 0xFF, 0x7E, 0x1F};
        for (std::size_t i = 0; i < want.size(); i++)
            CHECK(b.channel.main[static_cast<uint16_t>(0x200 + i)] == want[i]);
        CHECK(b.request());
    }
    SUBCASE("with a wrong check shows a check error")
    {
        b.card.damageChecks(true);
        b.iol(8, 5);
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        CHECK((b.iocs(2) & 0xDF) == 0x83);
    }
    SUBCASE("to another address is not taken")
    {
        b.iocl(0xA, 0x22);
        b.iol(8, 5);
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        CHECK((b.iocs(2) & 0xDF) == 0x00);
        CHECK(b.channel.lsrs[0x34] == 0x200);
    }
    SUBCASE("to all stations is taken, unless IOCL E 04")
    {
        b.iocl(0x9, 0xFF);
        b.iol(8, 5);
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        CHECK((b.iocs(2) & 0xDF) == 0x81);
        CHECK(b.ios(0xA) == 0xFF);

        Bench c;
        c.wrapSdlc(0x90, 0x96);
        c.iocl(0x9, 0xFF);
        c.iol(4, 0xFF);
        c.put({0x10, 0x11});
        c.iol(8, 2);
        c.iol(0xD, 0x90);
        c.pass(200 * kMs);
        CHECK((c.iocs(2) & 0xDF) == 0x00);
    }
    SUBCASE("in two segments: the first asks for the next")
    {
        b.iocl(0x0, 0x40);
        b.iol(8, 2);
        b.iol(0xD, 0x80);
        for (int i = 0; i < 1000 && (b.iocs(0) & 0x40) == 0; i++) b.pass(kMs / 10);
        REQUIRE((b.iocs(0) & 0x40) != 0);
        b.iol(8, 3);
        b.iol(0xD, 0x10);
        b.iol(0, 0x40);
        CHECK((b.iocs(0) & 0x40) == 0);
        b.pass(200 * kMs);
        CHECK((b.iocs(2) & 0xDF) == 0x81);
        CHECK(b.channel.lsrs[0x34] == 0x207);
    }
    SUBCASE("without its next segment underruns and is aborted")
    {
        b.iol(8, 2);
        b.iol(0xD, 0x80);
        b.pass(200 * kMs);
        CHECK(b.iocs(1) == 0x48);
        CHECK((b.iocs(2) & 0x01) == 0);
    }
    SUBCASE("beyond the receive count fills the segment, then overruns")
    {
        b.iol(4, 3);
        for (int i = 0; i < 30; i++) b.channel.main[static_cast<uint16_t>(0x100 + i)] = static_cast<uint8_t>(i);
        b.iol(8, 30);
        b.iol(0xD, 0x90);
        b.pass(400 * kMs);
        CHECK((b.iocs(0) & 0x80) != 0);
        CHECK((b.iocs(2) & 0x40) != 0);
        CHECK(b.channel.lsrs[0x34] == 0x203);
    }
}

TEST_CASE("line card: control storage addresses count words")
{
    Bench b;
    b.wrapSdlc();
    b.iocl(0xC, 0xB1);
    b.iocl(0x4, 0x08);   // the transmit data starts at the odd byte
    b.channel.control[0x100] = 0xAA11;
    b.channel.control[0x101] = 0x2233;
    b.iol(4, 0xFF);
    b.iol(8, 3);
    b.iol(0xD, 0x90);
    b.pass(200 * kMs);
    CHECK(b.channel.control[0x200] == 0x1122);
    CHECK((b.channel.control[0x201] >> 8) == 0x33);
    CHECK(b.channel.lsrs[0x37] == 0x102);
}

TEST_CASE("line card: NRZI must match at both ends")
{
    Bench b;
    b.wrapSdlc(0xB0, 0xB2);
    b.iol(4, 0xFF);
    b.put({0x10, 0x00, 0xFF});
    b.iol(8, 3);
    b.iol(0xD, 0x90);
    b.pass(200 * kMs);
    CHECK((b.iocs(2) & 0xDF) == 0x81);

    Bench c;
    c.wrapSdlc(0xB0, 0x92);
    c.iol(4, 0xFF);
    c.put({0x10, 0x00, 0xFF});
    c.iol(8, 3);
    c.iol(0xD, 0x90);
    c.pass(200 * kMs);
    CHECK((c.iocs(2) & 0xDF) != 0x81);
}

TEST_CASE("line card: modem leads without a modem and with one")
{
    Bench none;
    none.iocl(0xB, 0xC0);
    none.pass(200 * kMs);
    CHECK((none.iocs(3) & 0xF0) == 0x60);   // no data set ready; request to send shows
    CHECK((none.iocs(0xB) & 0x80) == 0);

    Bench b(std::make_unique<devices::SdlcLine>());
    b.iocl(0xB, 0x80);
    b.pass(200 * kMs);
    CHECK((b.iocs(3) & 0xC0) == 0x80);
    CHECK((b.iocs(0xB) & 0x90) == 0x80);   // no far end: no carrier
    b.iocl(0xB, 0x00);
    CHECK((b.iocs(3) & 0xC0) == 0x40);
}

TEST_CASE("line card: a checkpoint in the middle of a frame")
{
    auto start = [](Bench& b) {
        b.wrapSdlc();
        b.iocl(0x3, 0x01);
        b.iocl(0x7, 60 << 1 | 1);
        b.iol(4, 0xFF);
        b.put({0x10, 0x11, 0x12, 0x13, 0x14});
        b.iol(8, 5);
        b.iol(0xD, 0x90);
        b.pass(40 * kMs);
    };
    Bench one;
    start(one);
    CspArchive written;
    one.card.checkpoint(written);
    Bench two;
    two.channel = one.channel;
    CspArchive read(written.bytes());
    two.card.checkpoint(read);
    CHECK(read.atEnd());
    one.pass(200 * kMs);
    two.pass(200 * kMs);
    CHECK(two.channel.main == one.channel.main);
    CHECK(two.channel.lsrs == one.channel.lsrs);
    for (uint8_t m = 0; m < 16; m++) CHECK(two.iocs(m) == one.iocs(m));
    CHECK((two.iocs(2) & 0xDF) == 0x81);
}
