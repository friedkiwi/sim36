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
        iocl(0x0, 0x20);   // the request goes out, as every IBM module sets it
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
        iocl(0x0, 0x20);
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
    b.iocl(0x5, 1 << 1);
    b.pass(132 * kMs);
    CHECK(b.request());
    CHECK_FALSE(b.card.interruptLine(3));
    CHECK(b.card.interruptStatus(0x20) == 0x80);
    CHECK(b.card.interruptStatus(0x21) == 0x00);
    b.iocl(0x0, 0x00);
    CHECK_FALSE(b.request());
    b.iocl(0x0, 0x20);
    CHECK(b.request());
}

TEST_CASE("line card: timers")
{
    Bench b;
    SUBCASE("timer 2 counts units of 131 ms, and starts again")
    {
        b.iocl(0x5, 3 << 1);
        CHECK(b.iocs(0xF) == 3 << 1);
        b.pass(390 * kMs);
        CHECK((b.iocs(3) & 0x02) == 0);
        CHECK(b.iocs(0xF) == 1 << 1);
        b.pass(4 * kMs);
        CHECK((b.iocs(3) & 0x02) != 0);
        CHECK_FALSE(b.request());   // not enabled by IOCL 3
        CHECK(b.iocs(0xF) == 3 << 1);
        b.iol(3, 0x02);
        b.pass(394 * kMs);
        CHECK((b.iocs(3) & 0x02) != 0);
        b.iol(3, 0x02);
        b.iocl(0x5, 0);
        b.pass(800 * kMs);
        CHECK((b.iocs(3) & 0x02) == 0);
    }
    SUBCASE("timer 2, long range")
    {
        b.iocl(0x5, 1 << 1 | 1);
        b.pass(1048 * kMs);
        CHECK((b.iocs(3) & 0x02) == 0);
        b.pass(kMs);
        CHECK((b.iocs(3) & 0x02) != 0);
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
        b.pass(262 * kMs);
        CHECK((b.iocs(3) & 0x01) == 0);
        b.pass(1 * kMs);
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

TEST_CASE("line card: the second set of lines in wrap")
{
    Bench b;
    b.iocl(0xF, 0xC3);
    CHECK(b.iocs(0xB) == 0x00);
    const int back[][2] = {{0x80, 0x80}, {0x40, 0x40}, {0x20, 0x20}, {0x10, 0x01},
                           {0x08, 0x10}, {0x04, 0x08}, {0x02, 0x04}, {0x01, 0x02}};
    for (const auto& line : back) {
        b.iocl(0xB, static_cast<uint8_t>(line[0]));
        CHECK(b.iocs(0xB) == line[1]);
    }
    const int status[][2] = {{0x00, 0x54}, {0x40, 0x64}, {0x20, 0x58}, {0x08, 0x56}, {0x04, 0x14}};
    for (const auto& line : status) {
        b.iocl(0xB, static_cast<uint8_t>(line[0]));
        CHECK(b.iocs(0x3) == line[1]);
    }
    b.iocl(0xB, 0x80);
    b.pass(62 * kMs);
    CHECK(b.iocs(0x3) == 0xD4);
    // With the card's own clock two of them show it running.
    b.iocl(0xB, 0x00);
    b.iocl(0xF, 0x4B);
    int seen = 0;
    for (int i = 0; i < 16; i++) {
        seen |= 1 << (b.iocs(0xB) & 0x03);
        CHECK((b.iocs(0xB) & 0xFC) == 0);
        b.pass(kMs / 5);
    }
    CHECK(seen == 0b1001);
}

TEST_CASE("line card: the ends of a sequence in character mode")
{
    struct Sequence {
        std::vector<uint8_t> sent;
        uint8_t status;
    };
    const auto run = [](uint8_t mode, const std::vector<Sequence>& sequences) {
        for (const Sequence& q : sequences) {
            CAPTURE(q.sent[0]);
            CAPTURE(q.sent.back());
            Bench b;
            b.wrapSdlc(static_cast<uint8_t>(0x80 | mode), static_cast<uint8_t>(0x80 | mode));
            b.iol(4, 0xFE);
            b.put(q.sent);
            b.iol(8, static_cast<uint8_t>(q.sent.size()));
            b.iol(0xD, 0x90);
            b.pass(200 * kMs);
            CHECK(b.iocs(1) == 0x01);
            CHECK(b.iocs(2) == q.status);
            if (q.status != 0) CHECK(b.channel.lsrs[0x34] == 0x200 + q.sent.size());
            for (std::size_t i = 0; i < q.sent.size(); i++)
                CHECK(b.channel.main[static_cast<uint16_t>(0x200 + i)] == q.sent[i]);
        }
    };
    SUBCASE("EBCDIC")
    {
        run(0x00, {{{0x02, 0xC1, 0x03}, 0x01}, {{0x01, 0xC1, 0x02, 0xC2, 0x26}, 0x01}, {{0x02, 0xC1, 0x2D}, 0x08},
                   {{0x02, 0x2D}, 0x08}, {{0x3D}, 0x01}, {{0x2D}, 0x08}, {{0x37}, 0x01}, {{0x10, 0x70}, 0x01},
                   {{0x10, 0x61}, 0x01}, {{0x10, 0x37}, 0x01}, {{0x02, 0xC1, 0x3D}, 0x00}});
    }
    SUBCASE("ASCII")
    {
        run(0x08, {{{0x02, 0x41, 0x03}, 0x01}, {{0x01, 0x41, 0x02, 0x42, 0x17}, 0x01}, {{0x02, 0x41, 0x05}, 0x08},
                   {{0x02, 0x05}, 0x08}, {{0x15}, 0x01}, {{0x05}, 0x08}, {{0x04}, 0x01}, {{0x10, 0x30}, 0x01},
                   {{0x10, 0x31}, 0x01}, {{0x10, 0x04}, 0x01}, {{0x02, 0x41, 0x15}, 0x00}});
    }
}

TEST_CASE("line card: a station of a multipoint line in character mode")
{
    Bench b;
    b.wrapSdlc(0x80, 0x82);
    b.iocl(0xA, 0x2F);
    const auto status = [&b](const std::vector<uint8_t>& sent, bool taken) {
        b.iocl(0x4, 0x60);
        b.iol(1, 0xFF);
        b.iol(2, 0xFF);
        b.channel.lsrs[0x37] = 0x100;
        b.channel.lsrs[0x34] = 0x200;
        b.iol(4, 0xFE);
        b.put(sent);
        b.iol(8, static_cast<uint8_t>(sent.size()));
        b.iol(0xD, 0x90);
        b.pass(140 * kMs);
        CHECK((b.channel.lsrs[0x34] != 0x200) == taken);
        return b.iocs(2);
    };
    const std::vector<uint8_t> poll{0x2F, 0x2F, 0x2D}, other{0x2E, 0x2E, 0x2D}, text{0x02, 0x04, 0x05, 0x03}, eot{0x37};
    CHECK(status(poll, true) == 0x88);    // after the reset
    CHECK(b.ios(0xA) == 0x2F);
    CHECK(status(poll, false) == 0x00);   // not again
    CHECK(status(eot, false) == 0x20);
    CHECK(status(poll, true) == 0x88);
    CHECK(status(text, false) == 0x00);
    CHECK(status(eot, false) == 0x20);
    CHECK(status(other, false) == 0x00);
    CHECK(status(poll, false) == 0x00);
    CHECK(status(eot, false) == 0x20);
    b.iocl(0x5, 3 << 1);
    b.pass(400 * kMs);                    // timer 2 ends the search
    CHECK((b.iocs(3) & 0x02) == 0);
    CHECK(status(poll, false) == 0x00);
}

TEST_CASE("line card: the address of a multipoint line in character mode")
{
    // The address sent twice and an ENQ; the address read back, or -1.
    const auto address = [](bool ascii, uint8_t compared, uint8_t first, uint8_t second) {
        Bench b;
        const uint8_t code = ascii ? 0x08 : 0x00;
        b.wrapSdlc(0x80 | code, 0x86 | code);
        b.iocl(0xA, compared);
        b.iol(4, 0xFE);
        b.put({first, second, static_cast<uint8_t>(ascii ? 0x05 : 0x2D)});
        b.iol(8, 3);
        b.iol(0xD, 0x90);
        b.pass(140 * kMs);
        return b.iocs(2) == 0x88 ? b.ios(0xA) : -1;
    };
    CHECK(address(false, 0x31, 0x11, 0x11) == 0x11);   // bit 20 is not compared
    CHECK(address(false, 0x11, 0x31, 0x31) == 0x31);
    CHECK(address(false, 0x33, 0x33, 0x13) == -1);     // but both must be the same
    CHECK(address(false, 0x55, 0x55, 0x54) == -1);
    CHECK(address(false, 0x80, 0x00, 0x00) == -1);
    CHECK(address(true, 0x80, 0x00, 0x00) == 0x80);    // ASCII: odd parity on the line
    CHECK(address(true, 0x01, 0x00, 0x00) == -1);
    CHECK(address(true, 0x31, 0x11, 0x11) == 0x91);
}

TEST_CASE("line card: an ASCII character has seven bits")
{
    for (const uint8_t code : {0x08, 0x00}) {
        Bench b;
        b.wrapSdlc(0x80 | code, 0x80 | code);
        b.iol(4, 0xFE);
        b.put({0x02, 0x88, 0x03});
        b.iol(8, 3);
        b.iol(0xD, 0x90);
        b.pass(140 * kMs);
        CHECK(b.iocs(1) == (code != 0 ? 0x05 : 0x01));
        CHECK(b.channel.main[0x201] == (code != 0 ? 0x08 : 0x88));
    }
}

TEST_CASE("line card: the block check of a text")
{
    // Sent as SDLC bits, so the check is the one written here.
    const auto status = [](uint8_t receiver, std::vector<uint8_t> text) {
        Bench b;
        b.wrapSdlc(0x90, receiver);
        b.iol(4, 0xFE);
        for (int i = 0; i < 4; i++) text.push_back(0x55);
        b.put(text);
        b.iol(8, static_cast<uint8_t>(text.size()));
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        return b.iocs(2);
    };
    CHECK(status(0x80, {0x32, 0x32, 0x02, 0xC1, 0x32, 0xC2, 0x03, 0x40, 0x9D}) == 0x01);
    CHECK(status(0x80, {0x32, 0x32, 0x02, 0xC1, 0x32, 0xC2, 0x03, 0x41, 0x9D}) == 0x03);
    CHECK(status(0x88, {0x16, 0x16, 0x02, 0xC1, 0xC2, 0x83, 0x80}) == 0x01);
    CHECK(status(0x88, {0x16, 0x16, 0x02, 0xC1, 0xC2, 0x83, 0x01}) == 0x03);
}

// Steps the clock and reads the line, from the fourth bit on.
static std::vector<uint8_t> sampled(uint8_t transmitter, const std::vector<uint8_t>& data, int bytes, bool send = true)
{
    Bench b;
    b.iocl(0x4, 0x80);
    b.iocl(0xF, 0x83);
    b.iocl(0xC, 0x81);
    b.iocl(0xD, transmitter);
    b.channel.lsrs[0x37] = 0x100;
    b.put(data);
    if (send) {
        b.iol(8, static_cast<uint8_t>(data.size()));
        b.iol(0xD, 0x90);
    }
    const auto clock = [&] {
        b.iocl(0xB, 0x01);
        const bool level = (b.iocs(0xB) & 0x04) != 0;
        b.iocl(0xB, 0x00);
        return level;
    };
    for (int i = 0; i < 3; i++) clock();
    std::vector<uint8_t> out;
    for (int i = 0; i < bytes; i++) {
        uint8_t v = 0;
        for (int k = 0; k < 8; k++)
            if (clock()) v = static_cast<uint8_t>(v | (1 << k));
        out.push_back(v);
    }
    return out;
}

TEST_CASE("line card: what characters look like on the line")
{
    using Bytes = std::vector<uint8_t>;
    CHECK(sampled(0x80, {0x3D}, 7) == Bytes{0xAA, 0xAA, 0x32, 0x32, 0x3D, 0xFF, 0xFF});
    CHECK(sampled(0x81, {0x3D}, 8) == Bytes{0xAA, 0xAA, 0xAA, 0x32, 0x32, 0x3D, 0xFF, 0xFF});
    // ASCII with odd parity.
    CHECK(sampled(0x88, {0x06}, 6) == Bytes{0xAA, 0xAA, 0x16, 0x16, 0x86, 0xFF});
    // A transparent text: DLE before its own DLE and before the end, neither
    // in the check.
    const Bytes text = sampled(0x80, {0x10, 0x02, 0x10, 0xC1, 0x03}, 13);
    CHECK(Bytes(text.begin() + 4, text.begin() + 11) == Bytes{0x10, 0x02, 0x10, 0x10, 0xC1, 0x10, 0x03});
    const Bytes plain = sampled(0x80, {0x02, 0x10, 0xC1, 0x03}, 10);
    CHECK(Bytes(text.end() - 2, text.end()) == Bytes(plain.end() - 2, plain.end()));
}

TEST_CASE("line card: the line at rest")
{
    CHECK(sampled(0x90, {}, 2, false) == std::vector<uint8_t>{0xFF, 0xFF});
    CHECK(sampled(0x94, {}, 2, false) == std::vector<uint8_t>{0x00, 0x00});
}

TEST_CASE("line card: a transparent text in wrap")
{
    Bench b;
    b.wrapSdlc(0x80, 0x80);
    b.iol(4, 0xFE);
    b.put({0x10, 0x02, 0x03, 0x10, 0x32, 0x03});
    b.iol(8, 6);
    b.iol(0xD, 0x90);
    b.pass(200 * kMs);
    CHECK(b.iocs(2) == 0x01);
    // Its ETX and SYN are data, and every DLE put in is gone.
    const std::vector<uint8_t> want{0x10, 0x02, 0x03, 0x10, 0x32, 0x03};
    for (std::size_t i = 0; i < want.size(); i++) CHECK(b.channel.main[static_cast<uint16_t>(0x200 + i)] == want[i]);
    CHECK(b.channel.main.count(0x206) == 0);
}

TEST_CASE("line card: a long text has syncs in it, and the receiver takes them out")
{
    Bench b;
    b.wrapSdlc(0x80, 0x80);
    std::vector<uint8_t> text(200, 0xC1);
    text.front() = 0x02;
    text.back() = 0x03;
    b.put(text);
    b.iol(4, 0xFE);
    b.iol(8, 200);
    b.iol(0xD, 0x90);
    const uint64_t from = b.channel.time;
    while (b.iocs(2) == 0 && b.channel.time < from + 10'000 * kMs) b.pass(kMs);
    CHECK(b.iocs(2) == 0x01);
    CHECK(b.channel.main[0x200 + 199] == 0x03);
    CHECK(b.channel.main.count(0x200 + 200) == 0);
    // Two pads, two syncs, the text, the check, and a pair for the second.
    const uint64_t bits = (b.channel.time - from) / LineCard::kWrapBit;
    CHECK(bits >= 8 * (2 + 2 + 200 + 2 + 2));
}

TEST_CASE("line card: overrun")
{
    Bench b;
    b.wrapSdlc();
    b.put({0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17});
    b.iol(8, 8);
    SUBCASE("four bytes wait, and a count takes them")
    {
        b.iol(8, 2);   // with the check
        b.iol(4, 0);
        b.iol(0xD, 0x90);
        b.pass(150 * kMs);
        CHECK(b.iocs(2) == 0x80);
        b.iol(4, 4);
        CHECK(b.iocs(2) == 0x81);
        CHECK(b.channel.main[0x200] == 0x10);
    }
    SUBCASE("more are lost, and the frame's end still shows")
    {
        b.iol(4, 2);
        b.iol(0xD, 0x90);
        b.pass(200 * kMs);
        CHECK(b.iocs(2) == 0xC1);
        CHECK(b.channel.main.count(0x202) == 0);
    }
}

TEST_CASE("line card: X.21 call control")
{
    // Sent as SDLC bits, with the parity written here.
    const auto status = [](std::vector<uint8_t> signal, uint8_t& last) {
        Bench b;
        b.wrapSdlc(0x90, 0x89);
        b.iol(4, 0xFE);
        signal.insert(signal.begin(), {0x16, 0x16});
        b.put(signal);
        b.iol(8, static_cast<uint8_t>(signal.size()));
        b.iol(0xD, 0x90);
        b.pass(150 * kMs);
        last = static_cast<uint8_t>(b.channel.main[0x201]);
        return b.iocs(2);
    };
    uint8_t last = 0;
    CHECK(status({0x31, 0xAB}, last) == 0x01);
    CHECK(last == 0x2B);
    CHECK(status({0x31, 0x2B}, last) == 0x02);
    CHECK(last == 0x00);
}

TEST_CASE("line card: a reset into wrap shows only the receive clock")
{
    // As the customer setup's test of the card does, with a modem attached.
    Bench b(std::make_unique<devices::SdlcLine>());
    b.pass(10 * kMs);
    b.iocl(0x4, 0x80);
    b.iocl(0x4, 0x40);
    b.iocl(0xF, 0x83);
    CHECK(b.iocs(0xB) == 0x01);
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
