// The 5360/5362 form of SVC 44: the multiline communications adapter.  The
// IOBs here are synthetic: built field by field from the layout the CSP's
// $MLIN reads, never copied from a guest.
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "Devices/CommLines.h"
#include "Devices/FakeCommLink.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "TraceFile.h"

using namespace sim36;
using devices::CommLines;
using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using devices::FakeCommLink;

namespace {

constexpr long long kSecond = 1000LL * 1000 * 1000;

struct MlcaRig {
    machine::MachineState m{1024 * 1024};
    monitor::Tracer trace;
    tests::TraceFile file;
    CommLines lines{m, trace};
    long long now = 0;
    std::vector<int> completions;   // IOBs posted after the request returned
    std::vector<std::string> operatorLines;
    FakeCommLink* link = nullptr;

    explicit MlcaRig(std::vector<int> numbers = {1})
    {
        trace.to(file.file());
        trace.flags = monitor::TraceComm | monitor::TraceCommData;
        lines.configure(numbers);
        lines.setAdapter(CommLines::Adapter::Mlca);
        lines.setClock([this] { return now; });
        devices::CommLineHost host;
        host.completeRetained = [this](int iob) {
            completions.push_back(iob);
            return true;
        };
        lines.setHost(std::move(host));
        lines.setOperatorSink([this](const std::string& s) { operatorLines.push_back(s); });
    }
    MlcaRig(const MlcaRig&) = delete;
    MlcaRig& operator=(const MlcaRig&) = delete;

    FakeCommLink& attachFake(int line = 1)
    {
        auto fake = std::make_unique<FakeCommLink>("line1 fake");
        link = fake.get();
        lines.attachBackend(line, std::move(fake), nullptr);
        return *link;
    }

    // An "IS" block with an MLCA command: protocol at +07, command and
    // modifier at +0A/+0B, station +0C, buffer +0D..0F, length +10..11, the
    // line code at +18 (16 is line 1).
    int iob(int at, uint8_t command, uint8_t modifier, uint8_t protocol = 2, int buffer = 0, int length = 0,
            int line = 1)
    {
        for (int i = 0; i < 0x40; i++) m.writeByte(at + i, 0);
        m.writeHalf(at, CommLines::kEyeRequest);
        m.writeByte(at + CommLines::kOffMlcaProtocol, protocol);
        m.writeByte(at + CommLines::kOffMlcaCommand, command);
        m.writeByte(at + CommLines::kOffMlcaModifier, modifier);
        m.writeByte(at + CommLines::kOffMlcaStation, 0x01);
        m.writeAddr24(at + CommLines::kOffMlcaBuffer, buffer);
        m.writeHalf(at + CommLines::kOffMlcaLength, static_cast<uint16_t>(length));
        m.writeByte(at + CommLines::kOffMlcaLineCode, static_cast<uint8_t>(CommLines::kMlcaLineCodeBase + line));
        return at;
    }

    CommLines::Outcome issue(int at)
    {
        return lines.request(at, 0x00, "TEST IAR 0000", [](int field, int& real) {
            real = field;
            return true;
        });
    }

    void enable(uint8_t protocol = 2)
    {
        REQUIRE(issue(iob(0x4000, 0x80, 0xC0, protocol, 0x4800, 8)) == CommLines::Outcome::Completed);
        REQUIRE(completion(0x4000) == 0x40);
    }

    // A receive IOB whose buffer follows it, as #SDLC builds them.
    int receive(int at, uint8_t command = 0x87, int length = 0x110)
    {
        return iob(at, command, 0x00, 2, at + 0x40, length);
    }

    // A transmit as #SDLC builds it: the control byte at IOB+40 with +3F
    // = 1, the information field in a buffer of its own.
    int transmit(int at, uint8_t command, const std::vector<uint8_t>& frame, uint8_t protocol = 2)
    {
        const int info = at + 0x80;
        iob(at, command, 0x00, protocol, info, static_cast<int>(frame.size()) - 1);
        m.writeByte(at + CommLines::kOffMlcaPrefixLength, 0x01);
        m.writeByte(at + CommLines::kOffMlcaPrefix, frame.at(0));
        for (std::size_t i = 1; i < frame.size(); i++) m.writeByte(info + static_cast<int>(i) - 1, frame[i]);
        return at;
    }

    // The S/34 layout: control byte and information field in the buffer.
    int transmitWhole(int at, uint8_t command, const std::vector<uint8_t>& frame)
    {
        iob(at, command, 0x00, 2, at + 0x40, static_cast<int>(frame.size()));
        for (std::size_t i = 0; i < frame.size(); i++) m.writeByte(at + 0x40 + static_cast<int>(i), frame[i]);
        return at;
    }

    std::vector<uint8_t> received(int at)
    {
        std::vector<uint8_t> bytes;
        const int n = m.readHalf(at + CommLines::kOffMlcaReceived);
        for (int i = 0; i < n; i++) bytes.push_back(m.readByte(at + 0x40 + i));
        return bytes;
    }

    uint8_t completion(int at) { return m.readByte(at + 6); }
    uint8_t status0(int at) { return m.readByte(at + CommLines::kOffMlcaStatus0); }
    void service() { lines.service(); }

    std::string traced() const { return file.text(); }
};

}  // namespace

TEST_CASE("mlca: 80C0 enables the line at once (DTR and DSR), 8080 disables it")
{
    MlcaRig r;
    r.enable();
    CHECK(r.status0(0x4000) == 0x00);
    CHECK(r.lines.describe().find("line1: MLCA, open, enabled, secondary station 01") != std::string::npos);
    REQUIRE(r.operatorLines.size() == 1);
    CHECK(r.operatorLines[0] == "line1: SDLC line enabled by the system (MLCA, secondary station 01), nothing connected");

    // The receive IOBs it queued are SSP's to reclaim: the disable forgets
    // them without posting.
    REQUIRE(r.issue(r.receive(0x5000, 0x83)) == CommLines::Outcome::Retained);
    REQUIRE(r.issue(r.receive(0x5200)) == CommLines::Outcome::Retained);
    CHECK(r.lines.isRetained(0x5000));
    REQUIRE(r.issue(r.iob(0x4000, 0x80, 0x80)) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x4000) == 0x40);
    CHECK_FALSE(r.lines.isRetained(0x5000));
    CHECK_FALSE(r.lines.isRetained(0x5200));
    CHECK(r.completions.empty());
    CHECK(r.lines.describe().find("line1: MLCA, not open, not enabled") != std::string::npos);

    // 80D0, reenable, is an enable without the microcode load.
    REQUIRE(r.issue(r.iob(0x4000, 0x80, 0xD0)) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x4000) == 0x40);
}

TEST_CASE("mlca: the line is IOB+18 less 15; a line the machine lacks and a protocol not modelled are controller checks")
{
    MlcaRig r({1, 2});
    REQUIRE(r.issue(r.iob(0x4000, 0x80, 0xC0, 2, 0, 0, 2)) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x4000) == 0x40);
    CHECK(r.lines.describe().find("line2: MLCA, open, enabled") != std::string::npos);
    CHECK(r.lines.describe().find("line1: MLCA, not open") != std::string::npos);

    r.issue(r.iob(0x4100, 0x80, 0xC0, 2, 0, 0, 3));
    CHECK(r.completion(0x4100) == 0x44);
    r.issue(r.iob(0x4200, 0x80, 0xC0, 0x04));   // BSC EBCDIC
    CHECK(r.completion(0x4200) == 0x44);
    // A request on a line that is not enabled.
    r.issue(r.receive(0x4300));
    CHECK(r.completion(0x4300) == 0x44);
    // The IS block's A/36 operation byte is not read on this machine.
    r.issue(r.iob(0x4400, 0x80, 0xC0));
    r.m.writeByte(0x4400 + CommLines::kOffOperation, CommLines::kOpEnable);
    CHECK(r.completion(0x4400) == 0x40);
}

TEST_CASE("mlca: with nothing connected a secondary's receives and transmits wait for ever")
{
    MlcaRig r;
    r.enable();
    CHECK(r.issue(r.receive(0x5000, 0x83)) == CommLines::Outcome::Retained);
    CHECK(r.issue(r.receive(0x5200)) == CommLines::Outcome::Retained);
    CHECK(r.issue(r.transmit(0x5400, 0x82, {0x01})) == CommLines::Outcome::Retained);
    CHECK(r.issue(r.iob(0x5600, 0x88, 0x00)) == CommLines::Outcome::Retained);   // autoresponse
    // A nonswitched receive has no inactivity timer.
    r.now += 3600 * kSecond;
    CHECK_FALSE(r.lines.workPending());
    CHECK(r.lines.millisecondsUntilNextTimer() == -1);
    r.service();
    CHECK(r.completions.empty());
    for (int at : {0x5000, 0x5200, 0x5400, 0x5600}) {
        CHECK(r.lines.isRetained(at));
        CHECK(r.completion(at) == 0x00);
    }
    CHECK(r.lines.describe().find("2 receive IOB(s) held, 1 transmit(s) held, autoresponse active") !=
          std::string::npos);
    // The requester ending forgets its IOB.
    CHECK(r.lines.cancel(0x5200));
    CHECK_FALSE(r.lines.isRetained(0x5200));
}

TEST_CASE("mlca: a stop is posted, then the start it stops")
{
    MlcaRig r;
    r.enable();
    REQUIRE(r.issue(r.iob(0x5000, 0x88, 0x00)) == CommLines::Outcome::Retained);
    REQUIRE(r.issue(r.iob(0x5100, 0x8F, 0x00)) == CommLines::Outcome::Retained);
    CHECK(r.lines.workPending());
    r.service();
    CHECK(r.completions == std::vector<int>{0x5100, 0x5000});
    CHECK(r.completion(0x5100) == 0x40);
    CHECK(r.completion(0x5000) == 0x40);
    CHECK_FALSE(r.lines.workPending());
}

TEST_CASE("mlca: a primary's frame goes to the modem, and idle detect posts the next receive after 3 s")
{
    MlcaRig r;
    r.enable(3);
    CHECK(r.lines.describe().find("primary station 01") != std::string::npos);
    REQUIRE(r.issue(r.receive(0x5000)) == CommLines::Outcome::Retained);
    REQUIRE(r.issue(r.receive(0x5200)) == CommLines::Outcome::Retained);
    // SNRM with P, sent with transmit initial.
    REQUIRE(r.issue(r.transmit(0x5400, 0x86, {0x93})) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x5400) == 0x40);
    CHECK(r.lines.millisecondsUntilNextTimer() == 3000);
    r.now += 2 * kSecond;
    r.service();
    CHECK(r.completions.empty());
    r.now += 1 * kSecond;
    CHECK(r.lines.workPending());
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.completion(0x5000) == 0x41);
    CHECK(r.status0(0x5000) == CommLines::kMlcaIdle);
    CHECK(r.m.readHalf(0x5000 + CommLines::kOffMlcaReceived) == 0);
    CHECK(r.lines.isRetained(0x5200));
    // Transmit final carries no poll: no timer.
    REQUIRE(r.issue(r.transmit(0x5600, 0x84, {0x53})) == CommLines::Outcome::Completed);
    CHECK(r.lines.millisecondsUntilNextTimer() == -1);
    // DSR wait: a nonswitched modem's DSR is on.
    REQUIRE(r.issue(r.iob(0x5800, 0x8E, 0x00, 3)) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x5800) == 0x40);
}

TEST_CASE("mlca: over a link the model is the secondary's primary: XID, SNRM, I-frames, acknowledgement, DISC")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable();
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Enable);
    link.clearSent();
    for (int i = 0; i < 4; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200, i == 0 ? 0x83 : 0x87)) ==
                                        CommLines::Outcome::Retained);

    // The partner's XID arrives as an XID command with P.
    r.link->inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x40}, false, true, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.completion(0x5000) == 0x40);
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0xBF, 0x32, 0x40});
    CHECK(r.m.readHalf(0x5000 + CommLines::kOffMlcaResidual) == 0x110 - 3);
    // The guest answers with its own XID, F on: a response to the link.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0xBF, 0x32, 0x99})) == CommLines::Outcome::Completed);
    // The XID control byte at IOB+40, its information in the buffer.
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Xid);
    CHECK(link.sent()[0].response);
    CHECK(link.sent()[0].data == std::vector<uint8_t>{0x32, 0x99});
    link.clearSent();
    r.completions.clear();

    // Contact: SNRM to the guest; its UA makes the link ready.
    r.link->inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5200});
    CHECK(r.received(0x5200) == std::vector<uint8_t>{0x93});
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x73})) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Contact);
    CHECK(r.lines.describe().find("link in normal response mode") != std::string::npos);
    link.clearSent();
    r.completions.clear();

    // A PIU from the partner: I-frame N(S)=0 N(R)=0, P on.
    r.link->inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {0x2D, 0x00, 0x01}, false, false, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5400});
    CHECK(r.received(0x5400) == std::vector<uint8_t>{0x10, 0x2D, 0x00, 0x01});
    r.completions.clear();
    // The guest's I-frame N(S)=0 N(R)=1, F on: a PIU to the link, and an RR
    // with N(R)=1 acknowledges it.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x30, 0x2D, 0x00, 0x02})) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Piu);
    CHECK(link.sent()[0].data == std::vector<uint8_t>{0x2D, 0x00, 0x02});
    link.clearSent();
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5600});
    CHECK(r.received(0x5600) == std::vector<uint8_t>{0x31});
    r.completions.clear();
    // A repeated N(S) is not sent again; an RR from the guest carries nothing.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x30, 0x2D})) == CommLines::Outcome::Completed);
    REQUIRE(r.issue(r.transmitWhole(0x6000, 0x82, {0x31})) == CommLines::Outcome::Completed);
    CHECK(link.sent().empty());

    // The call ends: DISC to the guest, which must have a receive IOB first.
    r.link->inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "partner left"});
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.lines.describe().find("DISC sent to the guest") != std::string::npos);
    REQUIRE(r.issue(r.receive(0x5000)) == CommLines::Outcome::Retained);
    CHECK(r.lines.workPending());
    r.service();
    CHECK(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0x53});
}

// A lost carrier under a contacted secondary: the primary this model plays
// stops polling and sends no DISC.  The guest hears nothing more (its own
// inactivity timer ends the session), and the partner's next call
// contacts it again with SNRM.
TEST_CASE("mlca: a lost carrier stops the primary's polls without a DISC; the next call contacts again")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable();
    for (int i = 0; i < 3; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200, i == 0 ? 0x83 : 0x87)) ==
                                        CommLines::Outcome::Retained);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x73})) == CommLines::Outcome::Completed);
    CHECK(r.lines.describe().find("link in normal response mode") != std::string::npos);
    r.completions.clear();

    link.inject(CommLinkEvent{CommLinkEventKind::CarrierLost, {}, false, false, "connection lost"});
    link.inject(CommLinkEvent{CommLinkEventKind::LineUnusable, {}, false, false, "connection lost"});
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.lines.describe().find("DISC sent") == std::string::npos);
    CHECK(r.lines.describe().find("normal response mode") == std::string::npos);
    CHECK(r.lines.millisecondsUntilNextTimer() < 0);
    // A frame the guest sends now waits: nobody polls it.
    CHECK(r.issue(r.transmit(0x6000, 0x82, {0x31})) == CommLines::Outcome::Retained);

    // The partner calls again: SNRM.
    link.inject(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, "welcome"});
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    bool snrm = false;
    for (int iob : r.completions) snrm |= iob >= 0x5000 && iob < 0x6000 && r.received(iob) == std::vector<uint8_t>{0x93};
    CHECK(snrm);
}

TEST_CASE("mlca: a frame longer than the receive buffer is an overrun (41, status 10)")
{
    MlcaRig r;
    r.attachFake();
    r.enable();
    REQUIRE(r.issue(r.receive(0x5000, 0x83, 2)) == CommLines::Outcome::Retained);
    r.link->inject(CommLinkEvent{CommLinkEventKind::XidReceived, {1, 2, 3, 4}, false, true, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.completion(0x5000) == 0x41);
    CHECK(r.status0(0x5000) == CommLines::kMlcaOverrun);
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0xBF, 0x01});
}

TEST_CASE("mlca: a PIU the link cannot take yet holds the transmit until the link is writable")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    link.setSendLimit(1);
    r.enable();
    for (int i = 0; i < 3; i++) r.issue(r.receive(0x5000 + i * 0x200, i == 0 ? 0x83 : 0x87));
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x73})) == CommLines::Outcome::Completed);
    link.clearSent();
    REQUIRE(r.issue(r.transmit(0x6100, 0x85, {0x00, 0xAA})) == CommLines::Outcome::Completed);
    CHECK(r.issue(r.transmit(0x6200, 0x82, {0x12, 0xBB})) == CommLines::Outcome::Retained);
    CHECK(r.lines.isRetained(0x6200));
    r.completions.clear();
    link.acknowledgeSent(1);
    r.service();
    // The transmit goes, and the RR acknowledging N(S) 0 and 1 follows.
    CHECK(r.completions == std::vector<int>{0x6200, 0x5200});
    CHECK(r.completion(0x6200) == 0x40);
    CHECK(r.received(0x5200) == std::vector<uint8_t>{0x51});
    const auto sent = link.sent();
    REQUIRE(sent.size() >= 2);
    CHECK(sent[0].data == std::vector<uint8_t>{0xAA});
    CHECK(sent.back().data == std::vector<uint8_t>{0xBB});
}

TEST_CASE("mlca: the held IOBs survive a snapshot")
{
    MlcaRig r;
    r.enable(3);
    r.issue(r.receive(0x5000, 0x83));
    r.issue(r.receive(0x5200));
    r.issue(r.transmit(0x5400, 0x82, {0x93}));
    const std::vector<int> state = r.lines.capture();

    MlcaRig s;
    std::string failure;
    REQUIRE(s.lines.restore(state, failure));
    CHECK(failure.empty());
    CHECK(s.lines.isRetained(0x5000));
    CHECK(s.lines.isRetained(0x5200));
    CHECK(s.lines.describe().find("primary station 01, 2 receive IOB(s) held") != std::string::npos);
    s.now += 3 * kSecond;
    s.service();
    CHECK(s.completions == std::vector<int>{0x5000});
    CHECK(s.status0(0x5000) == CommLines::kMlcaIdle);

    // A snapshot from before the MLCA state was carried (the line state
    // alone) still loads: the MLCA section of one idle line is 6 values.
    MlcaRig probe;
    std::vector<int> prefix = probe.lines.capture();
    REQUIRE(prefix.size() > 6);
    prefix.resize(prefix.size() - 6);
    MlcaRig old;
    CHECK(old.lines.restore(prefix, failure));
}

TEST_CASE("mlca: a PIU that comes with the partner's link ready waits for the guest's UA")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable();
    for (int i = 0; i < 3; i++) r.issue(r.receive(0x5000 + i * 0x200, i == 0 ? 0x83 : 0x87));
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    link.inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {0x2D, 0x00, 0x01}, false, false, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0x93});
    r.completions.clear();
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x73})) == CommLines::Outcome::Completed);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5200});
    CHECK(r.received(0x5200) == std::vector<uint8_t>{0x10, 0x2D, 0x00, 0x01});
}

// ---- a primary guest: autopoll over SSP's poll list ---------------------------

namespace {

constexpr long long kPass = 131LL * 1000 * 1000;

// A poll list as #SDIT builds it: a group control entry at `at` chained to
// itself, then one station entry (0x18 bytes each).
void pollList(MlcaRig& r, int at, uint8_t station, uint8_t ctl2, int queue = 0, int interval = 0x28,
              int counter = 0, uint8_t nrns = 0)
{
    for (int i = 0; i < 0x30; i++) r.m.writeByte(at + i, 0);
    r.m.writeByte(at, 0xD7);
    r.m.writeByte(at + 1, 0xD6);
    r.m.writeByte(at + 2, 0x90);              // last group, group control
    r.m.writeAddr24(at + 3, at);              // the chain: itself
    const int s = at + 0x18;
    r.m.writeByte(s, station);
    r.m.writeByte(s + 1, nrns);
    r.m.writeByte(s + 2, 0x49);               // last entry, operational, active
    r.m.writeByte(s + 3, ctl2);
    r.m.writeByte(s + 4, 0x41);
    r.m.writeAddr24(s + 5, queue);
    r.m.writeHalf(s + 8, static_cast<uint16_t>(interval));
    r.m.writeHalf(s + 10, static_cast<uint16_t>(counter));
}

int startPoll(MlcaRig& r, int at, int list, uint8_t command = 0x88)
{
    REQUIRE(r.issue(r.iob(at, command, 0x00, 3, list, 0)) == CommLines::Outcome::Retained);
    return at;
}

}  // namespace

TEST_CASE("mlca primary: autopoll ends on a queued transmit; XID, SNRM and I-frames go to the link's secondary")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    link.clearSent();
    for (int i = 0; i < 6; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200)) == CommLines::Outcome::Retained);

    // A station not yet contacted, nothing queued: passed over, pass after pass.
    pollList(r, 0x7000, 0x01, 0x00);
    startPoll(r, 0x4800, 0x7000);
    CHECK(r.lines.describe().find("autopoll active") != std::string::npos);
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.lines.millisecondsUntilNextTimer() == 131);
    r.now += kPass;
    r.service();
    CHECK(r.completions.empty());

    // #SDRI queues the XID on the station: the next pass ends autopoll.
    r.m.writeAddr24(0x7018 + 5, 0x012345);
    r.now += kPass;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x4800});
    CHECK(r.completion(0x4800) == 0x40);
    CHECK(r.status0(0x4800) == 0x00);
    CHECK(r.m.readByte(0x4800 + CommLines::kOffMlcaStation) == 0x01);
    CHECK(r.m.readHalf(0x4800 + CommLines::kOffMlcaReceived) == 2);   // passes
    r.completions.clear();

    // XID with P (transmit initial): a command to the link; the partner's
    // response fills the next receive, with the station at +0C.
    REQUIRE(r.issue(r.transmit(0x6000, 0x86, {0xBF, 0x32, 0x01}, 3)) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Xid);
    CHECK_FALSE(link.sent()[0].response);
    CHECK(link.sent()[0].pollFinal);
    CHECK(link.sent()[0].data == std::vector<uint8_t>{0x32, 0x01});
    CHECK(r.lines.millisecondsUntilNextTimer() == 3000);
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x02}, true, true, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0xBF, 0x32, 0x02});
    CHECK(r.m.readByte(0x5000 + CommLines::kOffMlcaStation) == 0x01);
    CHECK(r.lines.millisecondsUntilNextTimer() == -1);
    r.completions.clear();
    link.clearSent();

    // SNRM: the circuit is open, so the link's station answers UA.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x93}, 3)) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Contact);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5200});
    CHECK(r.received(0x5200) == std::vector<uint8_t>{0x73});
    CHECK(r.lines.describe().find("link in normal response mode") != std::string::npos);
    r.completions.clear();

    // In normal response mode, nothing queued: RR polls get the RR expected
    // and autopoll goes on.  The start at the station keeps the group's chain.
    pollList(r, 0x7000, 0x01, 0x80);
    startPoll(r, 0x4800, 0x7018);
    r.service();
    r.now += kPass;
    r.service();
    CHECK(r.completions.empty());

    // A PIU from the partner: at the next poll it is the station's answer,
    // an I-frame with F; the receive is posted, then the start IOB.
    link.inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {0x2C, 0x00, 0x01}, false, false, ""});
    r.now += kPass;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5400, 0x4800});
    CHECK(r.received(0x5400) == std::vector<uint8_t>{0x10, 0x2C, 0x00, 0x01});
    CHECK(r.m.readHalf(0x4800 + CommLines::kOffMlcaReceived + 2) == 2);   // RRs that matched
    r.completions.clear();
    link.clearSent();

    // The guest's I-frame N(S)=0 N(R)=1 with P: a PIU to the link, and RR
    // N(R)=1 with F back.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x30, 0x2C, 0x00, 0x02}, 3)) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Piu);
    CHECK(link.sent()[0].data == std::vector<uint8_t>{0x2C, 0x00, 0x02});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5600});
    CHECK(r.received(0x5600) == std::vector<uint8_t>{0x31});
    r.completions.clear();

    // A poll whose RR does not match the station's N(S) is posted.
    pollList(r, 0x7000, 0x01, 0x80, 0, 0x28, 0, 0x12);   // N(R)=1, N(S)=2: the link has N(R)=1
    REQUIRE(r.issue(r.receive(0x5000)) == CommLines::Outcome::Retained);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5800, 0x4800});
    CHECK(r.received(0x5800) == std::vector<uint8_t>{0x31});
    r.completions.clear();

    // The partner ends the call: the next poll is answered RD.
    pollList(r, 0x7000, 0x01, 0x80, 0, 0x28, 0, 0x11);
    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "gone"});
    startPoll(r, 0x4800, 0x7000);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5A00, 0x4800});
    CHECK(r.received(0x5A00) == std::vector<uint8_t>{0x53});
    r.completions.clear();
    // DISC: UA, and the circuit goes.
    link.clearSent();
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x53}, 3)) == CommLines::Outcome::Completed);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0x73});
}

TEST_CASE("mlca primary: an unanswered poll is idle detect, then the start; timeout ERP and stops")
{
    MlcaRig r;   // nothing connected
    r.enable(3);
    for (int i = 0; i < 2; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200)) == CommLines::Outcome::Retained);
    pollList(r, 0x7000, 0x01, 0x80);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.lines.millisecondsUntilNextTimer() == 3000);
    r.now += 3 * kSecond;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000, 0x4800});
    CHECK(r.completion(0x5000) == 0x41);
    CHECK(r.status0(0x5000) == CommLines::kMlcaIdle);
    CHECK(r.m.readByte(0x5000 + CommLines::kOffMlcaStation) == 0x01);
    CHECK(r.completion(0x4800) == 0x40);
    r.completions.clear();

    // Timeout ERP on the station ends autopoll at once: 41, status 01.
    pollList(r, 0x7000, 0x01, 0x81);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x4800});
    CHECK(r.completion(0x4800) == 0x41);
    CHECK(r.status0(0x4800) == CommLines::kMlcaIdle);
    r.completions.clear();

    // A second start while one runs is refused; a stop with autopoll off is
    // posted at once; a stop with it on is posted, then the start.
    pollList(r, 0x7000, 0x01, 0x00);
    startPoll(r, 0x4800, 0x7000);
    r.issue(r.iob(0x4900, 0x88, 0x00, 3, 0x7000, 0));
    CHECK(r.completion(0x4900) == 0x44);
    REQUIRE(r.issue(r.iob(0x4A00, 0x8F, 0x00, 3)) == CommLines::Outcome::Retained);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x4A00, 0x4800});
    REQUIRE(r.issue(r.iob(0x4A00, 0x8F, 0x00, 3)) == CommLines::Outcome::Completed);
    CHECK(r.completion(0x4A00) == 0x40);
    // Without a poll list the start is a controller check.
    r.issue(r.iob(0x4900, 0x88, 0x00, 3, 0, 0));
    CHECK(r.completion(0x4900) == 0x44);
}

TEST_CASE("mlca primary: slow poll counts passes down and polls with TEST; interval 0 hands the queue to SSP")
{
    {
        // Nothing connected: the TEST goes unanswered and the counter is
        // refreshed from the interval.
        MlcaRig q;
        q.enable(3);
        pollList(q, 0x7000, 0x01, 0x00, 0x012345, 2, 1);
        startPoll(q, 0x4800, 0x7000);
        q.service();
        CHECK(q.completions.empty());
        CHECK(q.m.readHalf(0x7018 + 10) == 2);
    }
    MlcaRig r;
    r.attachFake();
    r.enable(3);
    // Not in normal response mode, a transmit queued, interval 2, counter 2.
    pollList(r, 0x7000, 0x01, 0x00, 0x012345, 2, 2);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.m.readHalf(0x7018 + 10) == 1);
    // Counter at 0: TEST; the link's station answers, which ends autopoll.
    r.now += kPass;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x4800});
    CHECK(r.completion(0x4800) == 0x40);
    r.completions.clear();
    // Interval 0: a queued transmit ends autopoll at once.
    pollList(r, 0x7000, 0x01, 0x00, 0x012345, 0, 0);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    CHECK(r.completions == std::vector<int>{0x4800});
    r.completions.clear();
    // A poll list that does not come back to its start is an adapter check.
    pollList(r, 0x7000, 0x01, 0x00);
    r.m.writeByte(0x7018 + 2, 0x09);   // not the last entry: the walk runs on
    for (int i = 0x7030; i < 0x7030 + 0x18 * 300; i += 0x18) r.m.writeByte(i + 2, 0x00);
    startPoll(r, 0x4800, 0x7000);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x4800});
    CHECK(r.status0(0x4800) == CommLines::kMlcaAdapterCheck);
}

TEST_CASE("mlca primary: SNRM before the circuit waits for the partner's link ready; its PIU waits for UA")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    for (int i = 0; i < 3; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200)) == CommLines::Outcome::Retained);
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x93}, 3)) == CommLines::Outcome::Completed);
    r.service();
    CHECK(r.completions.empty());
    CHECK(r.lines.millisecondsUntilNextTimer() == 3000);
    link.inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {0x2C, 0x01}, false, false, ""});
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0x73});
    r.completions.clear();
    // The held PIU is the answer to the first poll.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x11}, 3)) == CommLines::Outcome::Completed);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5200});
    CHECK(r.received(0x5200) == std::vector<uint8_t>{0x10, 0x2C, 0x01});
    // An XID nobody answers: idle detect after 3 s.
    r.completions.clear();
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0xBF}, 3)) == CommLines::Outcome::Completed);
    link.inject(CommLinkEvent{CommLinkEventKind::Timeout, {}, false, false, ""});
    r.now += 3 * kSecond;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5400});
    CHECK(r.status0(0x5400) == CommLines::kMlcaIdle);
}

// A lost carrier under a primary guest: the far station stops answering,
// with no RD.  The guest's next poll meets idle detect, as on a line whose
// modem dropped; its ERP then sends XID and SNRM again, which redials.
TEST_CASE("mlca primary: a lost carrier is unanswered polls, not RD")
{
    MlcaRig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    for (int i = 0; i < 3; i++) REQUIRE(r.issue(r.receive(0x5000 + i * 0x200)) == CommLines::Outcome::Retained);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x93}, 3)) == CommLines::Outcome::Completed);
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5000});
    CHECK(r.received(0x5000) == std::vector<uint8_t>{0x73});
    r.completions.clear();

    link.inject(CommLinkEvent{CommLinkEventKind::CarrierLost, {}, false, false, "connection lost"});
    link.inject(CommLinkEvent{CommLinkEventKind::LineUnusable, {}, false, false, "connection lost"});
    r.service();
    CHECK(r.completions.empty());
    // A poll: nothing answers, idle detect after 3 s, never RD.
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x11}, 3)) == CommLines::Outcome::Completed);
    r.service();
    CHECK(r.completions.empty());
    r.now += 3 * kSecond;
    r.service();
    REQUIRE(r.completions == std::vector<int>{0x5200});
    CHECK(r.completion(0x5200) == 0x41);
    CHECK(r.status0(0x5200) == CommLines::kMlcaIdle);
}

TEST_CASE("mlca primary: a buffer relative to a storage block's work area (+5 bit 40) is read through it")
{
    MlcaRig r;
    devices::CommLineHost host;
    host.completeRetained = [&r](int iob) {
        r.completions.push_back(iob);
        return true;
    };
    host.workAreaPage = [](int block, int page, int& real) {
        if (block != 0x8000 || page != 0) return false;
        real = 0x9000;
        return true;
    };
    r.lines.setHost(std::move(host));
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    REQUIRE(r.issue(r.receive(0x5000)) == CommLines::Outcome::Retained);
    for (int i = 0; i < 3; i++) r.m.writeByte(0x9010 + i, static_cast<uint8_t>(0xA0 + i));
    REQUIRE(r.issue(r.transmit(0x6000, 0x82, {0x93}, 3)) == CommLines::Outcome::Completed);   // UA, circuit later
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    link.clearSent();
    const int at = r.transmit(0x6000, 0x82, {0x10, 0x00, 0x00, 0x00}, 3);
    r.m.writeByte(at + 5, 0x40);
    r.m.writeAddr24(at + 0x38, 0x8000);
    r.m.writeByte(0x8000 + 12, 0);
    r.m.writeAddr24(at + CommLines::kOffMlcaBuffer, 0x800010);
    REQUIRE(r.issue(at) == CommLines::Outcome::Completed);
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].data == std::vector<uint8_t>{0xA0, 0xA1, 0xA2});
}
