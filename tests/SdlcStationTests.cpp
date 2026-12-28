// The SDLC station on a real line (SdlcLineStation) against a scripted
// link and a guest written out frame by frame: nothing may be lost or
// delivered twice when frames are.  The adapter form of the same station is
// covered by CommLinesMlcaTests.cpp.
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "Devices/FakeCommLink.h"
#include "Devices/SdlcLineStation.h"

using namespace sim36::devices;
using Bytes = std::vector<uint8_t>;
using Op = FakeCommLink::Op;
using Kind = CommLinkEventKind;

namespace {

constexpr long long kMs = 1000000;
constexpr uint8_t kStation = 0xC1;

struct Rig {
    explicit Rig(bool guestPrimary)
    {
        auto fake = std::make_unique<FakeCommLink>("test link");
        link = fake.get();
        station = std::make_unique<SdlcLineStation>(std::move(fake), guestPrimary);
        station->lineOpened();
        station->guestAddress(kStation);
        next();
        link->clearSent();
    }
    void guest(Bytes frame)
    {
        frame.insert(frame.begin(), kStation);
        station->frameFromGuest(frame, now);
    }
    // The next frame for the guest without its address, empty for none.
    Bytes next()
    {
        now += 2 * kMs;
        Bytes f;
        if (!station->nextFrame(f, now)) return {};
        REQUIRE(f.size() >= 2);
        CHECK(f[0] == kStation);
        return Bytes(f.begin() + 1, f.end());
    }
    std::vector<Bytes> all()
    {
        std::vector<Bytes> out;
        for (Bytes f = next(); !f.empty(); f = next()) out.push_back(f);
        return out;
    }
    Bytes ask(const Bytes& frame)
    {
        guest(frame);
        return next();
    }
    void event(Kind kind, Bytes data = {}, bool response = false)
    {
        link->inject(CommLinkEvent{kind, std::move(data), response, true, "test"});
    }
    int count(Op op) const
    {
        int n = 0;
        for (const FakeCommLink::Call& c : link->sent()) n += c.op == op ? 1 : 0;
        return n;
    }
    std::vector<Bytes> pius() const
    {
        std::vector<Bytes> out;
        for (const FakeCommLink::Call& c : link->sent())
            if (c.op == Op::Piu) out.push_back(c.data);
        return out;
    }
    FakeCommLink* link = nullptr;
    std::unique_ptr<SdlcLineStation> station;
    long long now = 0;
};

// Up to normal response mode as a primary guest does it.
void contactPrimary(Rig& r)
{
    r.guest({0xBF, 0x01});
    r.event(Kind::XidReceived, {0x02}, true);
    CHECK(r.next() == Bytes{0xBF, 0x02});
    r.event(Kind::ContactReceived);
    r.next();
    CHECK(r.ask({0x93}) == Bytes{0x73});
}

// The same for a secondary guest.
void contactSecondary(Rig& r)
{
    r.event(Kind::XidReceived, {0x01}, false);
    CHECK(r.next() == Bytes{0xBF, 0x01});
    r.guest({0xBF, 0x02});
    r.event(Kind::ContactReceived);
    CHECK(r.next() == Bytes{0x93});
    r.guest({0x73});
}

}  // namespace

// ---- a primary guest ------------------------------------------------------------

TEST_CASE("sdlc station, primary guest: XID, contact, data and the end of the call")
{
    Rig r(true);
    contactPrimary(r);
    CHECK(r.count(Op::Xid) == 1);
    CHECK(r.count(Op::Contact) == 1);
    CHECK(r.ask({0x11}) == Bytes{0x11});
    CHECK(r.ask({0x10, 0xAA, 0xBB}) == Bytes{0x31});
    CHECK(r.pius() == std::vector<Bytes>{{0xAA, 0xBB}});
    r.event(Kind::PiuReceived, {0x55});
    r.event(Kind::PiuReceived, {0x66});
    CHECK(r.next().empty());   // a secondary speaks only when polled
    r.guest({0x31 & ~0x20});   // RR N(R)=0 P
    CHECK(r.all() == std::vector<Bytes>{{0x20, 0x55}, {0x32, 0x66}});
    CHECK(r.ask({0x51}) == Bytes{0x31});
    r.event(Kind::Disconnected);
    CHECK(r.next().empty());
    CHECK(r.ask({0x51}) == Bytes{0x53});   // RD
    CHECK(r.ask({0x51}) == Bytes{0x53});   // again: the first may be lost
    CHECK(r.ask({0x53}) == Bytes{0x73});
}

TEST_CASE("sdlc station, primary guest: a repeated command is one call")
{
    Rig r(true);
    r.guest({0xBF, 0x01});
    CHECK(r.next().empty());
    r.guest({0xBF, 0x01});   // the partner has not answered yet
    CHECK(r.next().empty());
    CHECK(r.count(Op::Xid) == 1);
    r.event(Kind::XidReceived, {0x02}, true);
    CHECK(r.next() == Bytes{0xBF, 0x02});
    CHECK(r.ask({0xBF, 0x01}) == Bytes{0xBF, 0x02});   // the answer was lost
    CHECK(r.count(Op::Xid) == 1);
    r.guest({0xBF, 0x03});   // another XID is a new command
    CHECK(r.count(Op::Xid) == 2);
    r.event(Kind::Timeout);
    CHECK(r.next().empty());
    r.guest({0xBF, 0x03});   // the call failed: the retry places a new one
    CHECK(r.count(Op::Xid) == 3);
}

TEST_CASE("sdlc station, primary guest: SNRM waits for the partner, and a lost UA is sent again")
{
    Rig r(true);
    // A circuit is not open yet, so the partner's link ready decides.
    r.guest({0x93});
    CHECK(r.next().empty());
    r.guest({0x93});
    CHECK(r.next().empty());
    CHECK(r.station->station().state() == SdlcStation::State::SnrmSent);
    r.event(Kind::ContactReceived);
    CHECK(r.next() == Bytes{0x73});
    CHECK(r.ask({0x93}) == Bytes{0x73});
    CHECK(r.ask({0x11}) == Bytes{0x11});
}

TEST_CASE("sdlc station, primary guest: a lost I-frame or answer neither loses nor doubles a PIU")
{
    Rig r(true);
    contactPrimary(r);
    // The guest's second frame is lost: the third is out of sequence.
    r.guest({0x00, 0x01});
    r.guest({0x14, 0x03});
    CHECK(r.next() == Bytes{0x31});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}});
    r.guest({0x02, 0x02});
    CHECK(r.ask({0x14, 0x03}) == Bytes{0x71});
    // The answer to that was lost: the guest sends the last frame again.
    CHECK(r.ask({0x14, 0x03}) == Bytes{0x71});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}, {0x02}, {0x03}});

    // The partner's second PIU is lost on the way to the guest.
    for (const uint8_t b : {uint8_t{0x0A}, uint8_t{0x0B}, uint8_t{0x0C}}) r.event(Kind::PiuReceived, {b});
    r.next();
    r.guest({0x11});
    CHECK(r.all() == std::vector<Bytes>{{0x60, 0x0A}, {0x62, 0x0B}, {0x74, 0x0C}});
    r.guest({0x31});   // N(R)=1
    CHECK(r.all() == std::vector<Bytes>{{0x62, 0x0B}, {0x74, 0x0C}});
    CHECK(r.ask({0x71}) == Bytes{0x71});
    CHECK(r.station->station().heldPius() == 0);
}

TEST_CASE("sdlc station, primary guest: a full send queue is RNR until there is room")
{
    Rig r(true);
    contactPrimary(r);
    r.link->setSendLimit(1);
    CHECK(r.ask({0x10, 0x01}) == Bytes{0x31});
    CHECK(r.ask({0x12, 0x02}) == Bytes{0x35});
    CHECK(r.ask({0x11}) == Bytes{0x35});
    // The partner's data still goes, with RNR after it.
    r.event(Kind::PiuReceived, {0x77});
    r.next();
    r.guest({0x11});
    CHECK(r.all() == std::vector<Bytes>{{0x20, 0x77}, {0x35}});
    r.link->acknowledgeSent(1);
    r.next();
    CHECK(r.ask({0x31}) == Bytes{0x31});
    CHECK(r.ask({0x32, 0x02}) == Bytes{0x51});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}, {0x02}});
}

TEST_CASE("sdlc station, primary guest: the window, a busy guest and an impossible N(R)")
{
    Rig r(true);
    contactPrimary(r);
    for (int i = 0; i < 10; i++) r.event(Kind::PiuReceived, {static_cast<uint8_t>(i)});
    r.next();
    CHECK(r.link->pendingEvents() == 2);   // the rest waits in the link
    CHECK(r.ask({0x15}) == Bytes{0x11});   // RNR: no data to a busy guest
    r.guest({0x11});
    const std::vector<Bytes> sent = r.all();
    REQUIRE(sent.size() == 7);
    CHECK(sent[5] == Bytes{0x0A, 0x05});
    CHECK(sent[6] == Bytes{0x1C, 0x06});
    r.guest({0xF1});   // N(R)=7: all seven
    CHECK(r.next() == Bytes{0x1E, 0x07});
    CHECK(r.ask({0x71}).empty());          // N(R)=3 was never possible here
}

TEST_CASE("sdlc station, primary guest: a lost carrier is silence")
{
    Rig r(true);
    contactPrimary(r);
    r.event(Kind::CarrierLost);
    CHECK(r.next().empty());
    CHECK(r.ask({0x11}).empty());
    r.guest({0xBF, 0x01});
    CHECK(r.count(Op::Xid) == 2);
}

// ---- a secondary guest -----------------------------------------------------------

TEST_CASE("sdlc station, secondary guest: XID, contact, polls and data")
{
    Rig r(false);
    contactSecondary(r);
    CHECK(r.count(Op::Contact) == 1);
    CHECK(r.next().empty());
    r.now += 250 * kMs;
    CHECK(r.next() == Bytes{0x11});
    CHECK(r.next().empty());               // the guest's turn
    r.guest({0x11});
    r.event(Kind::PiuReceived, {0x42});
    CHECK(r.next() == Bytes{0x10, 0x42});   // data does not wait for the poll time
    r.guest({0x20, 0x01});
    r.guest({0x32, 0x02});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}, {0x02}});
    CHECK(r.next() == Bytes{0x51});         // acknowledged at once
    r.guest({0x31});
    r.event(Kind::Disconnected);
    CHECK(r.next() == Bytes{0x53});
    r.guest({0x73});
    CHECK(r.station->station().state() == SdlcStation::State::Idle);
    CHECK(r.next().empty());
}

TEST_CASE("sdlc station, secondary guest: unanswered commands and polls go again, then the call ends")
{
    Rig r(false);
    r.event(Kind::XidReceived, {0x01}, false);
    CHECK(r.next() == Bytes{0xBF, 0x01});
    CHECK(r.next().empty());
    r.now += SdlcLineStation::kResponseTimeNs + 10 * kMs;
    CHECK(r.next() == Bytes{0xBF, 0x01});
    r.guest({0xBF, 0x02});
    r.event(Kind::ContactReceived);
    CHECK(r.next() == Bytes{0x93});
    r.now += SdlcLineStation::kResponseTimeNs + 10 * kMs;
    CHECK(r.next() == Bytes{0x93});
    r.guest({0x73});
    CHECK(r.count(Op::Contact) == 1);
    r.now += 250 * kMs;
    CHECK(r.next() == Bytes{0x11});
    for (int i = 0; i < SdlcLineStation::kRetries; i++) {
        r.now += SdlcLineStation::kResponseTimeNs + 10 * kMs;
        CHECK(r.next() == Bytes{0x11});
    }
    r.now += SdlcLineStation::kResponseTimeNs + 10 * kMs;
    CHECK(r.next().empty());
    CHECK(r.count(Op::Disconnect) == 1);
}

TEST_CASE("sdlc station, secondary guest: lost frames both ways")
{
    Rig r(false);
    contactSecondary(r);
    r.event(Kind::PiuReceived, {0x0A});
    r.event(Kind::PiuReceived, {0x0B});
    CHECK(r.all() == std::vector<Bytes>{{0x00, 0x0A}, {0x12, 0x0B}});
    // The first was lost; the guest's answer says so.
    r.guest({0x11});
    CHECK(r.all() == std::vector<Bytes>{{0x00, 0x0A}, {0x12, 0x0B}});
    // The answer is lost: a poll asks what arrived.
    r.now += SdlcLineStation::kResponseTimeNs + 10 * kMs;
    CHECK(r.next() == Bytes{0x11});
    r.guest({0x50, 0x01});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}});
    CHECK(r.next() == Bytes{0x31});
    // That acknowledgement was lost: the guest sends its frame again.
    r.guest({0x50, 0x01});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}});
    CHECK(r.station->station().heldPius() == 0);
}

TEST_CASE("sdlc station, secondary guest: a full send queue is polled with RNR")
{
    Rig r(false);
    contactSecondary(r);
    r.link->setSendLimit(1);
    r.now += 250 * kMs;
    CHECK(r.next() == Bytes{0x11});
    r.guest({0x00, 0x01});
    r.guest({0x12, 0x02});
    CHECK(r.next() == Bytes{0x35});
    r.guest({0x11});
    r.link->acknowledgeSent(1);
    r.now += 250 * kMs;
    CHECK(r.next() == Bytes{0x31});
    r.guest({0x12, 0x02});
    CHECK(r.pius() == std::vector<Bytes>{{0x01}, {0x02}});
}

TEST_CASE("sdlc station, secondary guest: frames of another station are not its own")
{
    Rig r(false);
    r.event(Kind::XidReceived, {0x01}, false);
    r.next();
    r.station->frameFromGuest({0xC2, 0xBF, 0x02}, r.now);
    CHECK(r.count(Op::Xid) == 0);
}
