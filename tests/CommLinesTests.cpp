// The SDLC line model behind SVC 44: the blocks it decodes, what a line with
// nothing connected answers, and how a CommLinkBackend's events map to the
// guest's completions and read blocks.
#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <string>
#include <tuple>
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

struct Rig {
    machine::MachineState m{1024 * 1024};
    monitor::Tracer trace;
    tests::TraceFile capture;
    CommLines lines{m, trace};
    long long now = 0;
    int nextStorage = 0x80000;
    int stored = 0;
    std::vector<std::pair<int, int>> posts;   // task id, read block
    std::vector<int> completions;
    std::vector<std::string> operatorLines;
    std::vector<std::tuple<std::string, int, uint64_t>> sspCalls;   // program, parameter block, token
    bool sspCallPosts = true;
    int workAreaBlock = 0x7000;
    int workArea = 0x60000;
    FakeCommLink* link = nullptr;

    explicit Rig(std::vector<int> numbers = {1})
    {
        trace.to(capture.file());
        trace.flags = monitor::TraceComm | monitor::TraceCommData | monitor::TraceSnusnu;
        lines.configure(numbers);
        lines.setClock([this] { return now; });
        devices::CommLineHost host;
        host.assignSystemStorage = [this](int bytes) {
            const int at = nextStorage;
            nextStorage += (bytes + 15) & ~15;
            stored += bytes;
            return at;
        };
        host.freeSystemStorage = [this](int, int bytes) { stored -= bytes; };
        host.postToTask = [this](int task, int iob) {
            posts.emplace_back(task, iob);
            return task == 0x00B5;
        };
        host.completeRetained = [this](int iob) {
            completions.push_back(iob);
            return true;
        };
        host.callSsp = [this](const std::string& program, int block, uint64_t token) {
            sspCalls.emplace_back(program, block, token);
            return sspCallPosts;
        };
        // A storage block's task work area: page n is at workArea + n * 2 KB.
        host.workAreaPage = [this](int block, int page, int& real) {
            if (block != workAreaBlock || page < 0 || page >= 4) return false;
            real = workArea + page * 2048;
            return true;
        };
        lines.setHost(std::move(host));
        lines.setOperatorSink([this](const std::string& s) { operatorLines.push_back(s); });
    }

    FakeCommLink& attachFake(int line = 1)
    {
        auto fake = std::make_unique<FakeCommLink>("line1 fake");
        link = fake.get();
        lines.attachBackend(line, std::move(fake), nullptr);
        return *link;
    }

    CommLines::Outcome issue(int iob)
    {
        return lines.request(iob, 0x01, "TEST IAR 0000", [](int field, int& real) {
            real = field;
            return true;
        });
    }

    // PL+24 is a secondary station's address.
    int lineOpen(int at, int line, uint8_t kind = 0x90, uint8_t station = 0xC1)
    {
        for (int i = 0; i < 32; i++) m.writeByte(at + i, 0);
        m.writeHalf(at, CommLines::kEyeLineOpen);
        m.writeByte(at + 7, kind);
        m.writeByte(at + 9, static_cast<uint8_t>(line));
        m.writeByte(at + 12, 0xEC);
        m.writeByte(at + 24, station);
        return at;
    }

    int request(int at, uint8_t op, uint8_t type = 2, int line = 1, uint8_t station = 0xC1, int buffer = 0,
                int length = 0)
    {
        for (int i = 0; i < 80; i++) m.writeByte(at + i, 0);
        m.writeHalf(at, CommLines::kEyeRequest);
        m.writeByte(at + 7, type);
        m.writeByte(at + 12, station);
        m.writeAddr24(at + 13, buffer);
        m.writeHalf(at + 16, static_cast<uint16_t>(length));
        m.writeByte(at + 38, op);
        m.writeByte(at + 42, static_cast<uint8_t>(line));
        m.writeHalf(at + 44, 0x00B5);
        return at;
    }

    // #CARW, the SSP module the last line open called, returns `result`
    // in its parameter block's +3 (#CARW 139E sets 30 when it is done).
    void carw(uint8_t result = 0x30)
    {
        REQUIRE_FALSE(sspCalls.empty());
        m.writeByte(std::get<1>(sspCalls.back()) + CommLines::kOffCarwResult, result);
        REQUIRE(lines.sspCallReturned(std::get<2>(sspCalls.back())));
        CHECK(lines.workPending());
        lines.service();
    }

    // A line open that #CARW lets through.
    void open(int at = 0x4000, int line = 1)
    {
        REQUIRE(issue(lineOpen(at, line)) == CommLines::Outcome::Retained);
        carw();
        REQUIRE(m.readByte(at + 8) == 0x00);
        REQUIRE(completions == std::vector<int>{at});
        completions.clear();
    }

    // Open and enable line 1 as a secondary (type 2) or primary (type 3).
    void enable(uint8_t type)
    {
        open();
        REQUIRE(issue(request(0x4100, CommLines::kOpEnable, type)) == CommLines::Outcome::Completed);
        REQUIRE(m.readByte(0x4100 + 39) == 0x10);
    }

    void service() { lines.service(); }

    uint8_t status(int iob) { return m.readByte(iob + 39); }
    uint8_t completion(int iob) { return m.readByte(iob + 6); }
};

}  // namespace

TEST_CASE("svc44: the trace decodes PL and IS blocks, and dumps data only at the data level")
{
    Rig r;
    r.trace.flags = monitor::TraceComm;
    r.m.writeAddr24(0x4000 + 25, 0x5000);
    r.open();
    r.issue(r.request(0x4100, CommLines::kOpEnable));
    r.m.writeByte(0x5000, 0xAB);
    r.issue(r.request(0x4200, CommLines::kOpChangeXid, 2, 1, 0xC1, 0x5000, 1));
    std::string text = r.capture.text();
    CHECK(text.find("PL line open, line +9=1 kind +7=90") != std::string::npos);
    CHECK(text.find("  params +10..16=00 00 EC") != std::string::npos);
    CHECK(text.find("complete: PL+8=00, code 0") != std::string::npos);
    CHECK(text.find("IS op +38=10 (enable) line +42=1 type +7=02 station +12=C1 task +44=00B5") != std::string::npos);
    CHECK(text.find("complete: status +39=10 (good), code 0") != std::string::npos);
    CHECK(text.find("local XID") == std::string::npos);   // a data dump needs the data level

    // The same file goes on taking lines after it has been read.
    r.trace.flags = monitor::TraceComm | monitor::TraceCommData;
    r.issue(r.request(0x4300, CommLines::kOpChangeXid, 2, 1, 0xC1, 0x5000, 1));
    CHECK(r.capture.text().find("local XID, 1 bytes: AB") != std::string::npos);
}

TEST_CASE("svc44: the line open waits for #CARW, then answers 00; 11 when already open, and 10 for no line")
{
    Rig r;
    r.lineOpen(0x4000, 1);
    r.m.writeByte(0x4000 + 10, 0x01);
    r.m.writeByte(0x4000 + 11, 0x4A);
    r.m.writeByte(0x4000 + 15, 0x16);
    r.m.writeHalf(0x4000 + 19, 0x00B5);
    CHECK(r.issue(0x4000) == CommLines::Outcome::Retained);
    CHECK(r.lines.isRetained(0x4000));
    CHECK(r.m.readByte(0x4000 + 6) == 0x00);
    CHECK(r.operatorLines.empty());
    REQUIRE(r.sspCalls.size() == 1);
    CHECK(std::get<0>(r.sspCalls[0]) == "#CARW");
    CHECK(std::get<2>(r.sspCalls[0]) == CommLines::carwToken(1));
    // The #CARW request's block: 'PL' 80 00, line 1, an SDLC secondary's descriptor
    // type 84, PL+10..14, and node 00B5's bit 40.
    const int block = std::get<1>(r.sspCalls[0]);
    const std::vector<uint8_t> expected = {0xD7, 0xD3, 0x80, 0x00, 0x01, 0x84, 0x00, 0x01, 0x4A, 0xEC, 0x00,
                                           0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00};
    for (int i = 0; i < CommLines::kCarwBlockBytes; i++) CHECK(r.m.readByte(block + i) == expected[i]);
    CHECK(r.stored == CommLines::kCarwBlockBytes);
    // A second open while #CARW runs is "already active".
    r.issue(r.lineOpen(0x4400, 1));
    CHECK(r.m.readByte(0x4400 + 8) == 0x11);
    CHECK(r.sspCalls.size() == 1);

    r.carw();
    CHECK(r.m.readByte(0x4000 + 8) == 0x00);
    CHECK(r.m.readByte(0x4000 + 6) == 0x40);
    CHECK(r.m.readByte(0x4000 + 12) == 0xEC);   // a parameter, never a result
    CHECK(r.completions == std::vector<int>{0x4000});
    CHECK_FALSE(r.lines.isRetained(0x4000));
    CHECK(r.stored == 0);   // the #CARW request frees the block
    REQUIRE(r.operatorLines.size() == 1);
    CHECK(r.operatorLines[0] == "line1: SDLC line opened by the system (2609 CMN01), nothing connected");
    // The call has been answered: the token is no longer waited for.
    CHECK_FALSE(r.lines.sspCallReturned(CommLines::carwToken(1)));

    r.issue(r.lineOpen(0x4000, 1));
    CHECK(r.m.readByte(0x4000 + 8) == 0x11);
    r.issue(r.lineOpen(0x4000, 2));
    CHECK(r.m.readByte(0x4000 + 8) == 0x10);
    Rig t({1});
    t.issue(t.lineOpen(0x4000, 1, 0xC0));   // token ring
    CHECK(t.m.readByte(0x4000 + 8) == 0x10);
    CHECK(t.sspCalls.empty());
}

TEST_CASE("svc44: #CARW's failures, and a call that cannot be posted")
{
    // The #CARW completion: bit 01 -> 22, else bit 02 -> 11, else 10.
    const std::vector<std::pair<uint8_t, uint8_t>> cases = {{uint8_t{0x01}, uint8_t{0x22}},
                                                            {uint8_t{0x03}, uint8_t{0x22}},
                                                            {uint8_t{0x02}, uint8_t{0x11}},
                                                            {uint8_t{0x00}, uint8_t{0x10}}};
    for (const auto& [outcome, result] : cases) {
        Rig r;
        REQUIRE(r.issue(r.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
        r.carw(outcome);
        CHECK(r.m.readByte(0x4000 + 8) == result);
        CHECK(r.m.readByte(0x4000 + 6) == 0x40);
        CHECK(r.completions == std::vector<int>{0x4000});
        CHECK(r.stored == 0);
        CHECK(r.operatorLines.empty());
        // The line was not opened: an enable is refused.
        r.issue(r.request(0x4100, CommLines::kOpEnable));
        CHECK(r.status(0x4100) == 0x42);
    }
    // $MALAM is asked for after #CARW succeeds, and is not run here.
    Rig malam;
    malam.lineOpen(0x4000, 1);
    malam.m.writeByte(0x4000 + 13, 0x40);
    REQUIRE(malam.issue(0x4000) == CommLines::Outcome::Retained);
    malam.carw();
    CHECK(malam.m.readByte(0x4000 + 8) == 0x10);

    Rig refused;
    refused.sspCallPosts = false;
    CHECK(refused.issue(refused.lineOpen(0x4000, 1)) == CommLines::Outcome::Completed);
    CHECK(refused.m.readByte(0x4000 + 8) == 0x10);
    CHECK(refused.stored == 0);
    // Another caller's token, or a line that is not opening, is not ours.
    CHECK_FALSE(refused.lines.sspCallReturned(0));
    CHECK_FALSE(refused.lines.sspCallReturned(CommLines::carwToken(1)));
}

TEST_CASE("svc44: the protocol a line open gives #CARW")
{
    auto block = [](uint8_t kind, uint8_t role, uint8_t pl13) {
        Rig r;
        r.lineOpen(0x4000, 1, kind);
        r.m.writeByte(0x4000 + 13, pl13);
        r.m.writeByte(0x4000 + 16, role);
        r.issue(0x4000);
        REQUIRE(r.sspCalls.size() == 1);
        const int at = std::get<1>(r.sspCalls[0]);
        return std::make_pair(r.m.readByte(at + 5), r.m.readByte(at + 16));
    };
    // 90 without a role: protocol 0, a secondary; with one: 3, a secondary.
    CHECK(block(0x90, 0, 0) == std::make_pair(uint8_t{0x84}, uint8_t{0x00}));
    CHECK(block(0x90, 2, 0) == std::make_pair(uint8_t{0x84}, uint8_t{0x00}));
    // A0 without a role: protocol 1, a primary, with +16 = 80 unless the
    // block's +10 (PL+13) has bit 40; with one: 2.
    CHECK(block(0xA0, 0, 0) == std::make_pair(uint8_t{0x83}, uint8_t{0x80}));
    CHECK(block(0xA0, 4, 0) == std::make_pair(uint8_t{0x83}, uint8_t{0x00}));

    // Node 00B5 finds its role on system queue header 5A: an element whose
    // +63 is PL+15 and whose +54 has bits 0C.
    Rig r;
    r.lineOpen(0x4000, 1);
    r.m.writeByte(0x4000 + 15, 0x16);
    r.m.writeHalf(0x4000 + 19, 0x00B5);
    r.m.writeAddr24(0x0C69, 0x6000);
    r.m.writeAddr24(0x6000 + 2, 0x6100);
    r.m.writeByte(0x6000 + 63, 0x17);
    r.m.writeByte(0x6100 + 63, 0x16);
    r.m.writeByte(0x6100 + 54, 0x0C);
    r.m.writeByte(0x4000 + 7, 0xA0);
    r.issue(0x4000);
    REQUIRE(r.sspCalls.size() == 1);
    CHECK(r.m.readByte(std::get<1>(r.sspCalls[0]) + 5) == 0x83);
    CHECK(r.m.readByte(std::get<1>(r.sspCalls[0]) + 16) == 0x00);   // protocol 2
}

TEST_CASE("svc44: requests on a line that is not open, or of another type")
{
    Rig r;
    // Line not open: 42; a detach of it is good.
    r.issue(r.request(0x4100, CommLines::kOpEnable));
    CHECK(r.status(0x4100) == 0x42);
    CHECK(r.completion(0x4100) == 0x40);
    r.issue(r.request(0x4100, CommLines::kOpTerminateDetach));
    CHECK(r.status(0x4100) == 0x10);
    // No such line.
    r.issue(r.request(0x4100, CommLines::kOpEnable, 2, 3));
    CHECK(r.status(0x4100) == 0x42);
    // Type 6 completes at once with code 0, and leaves +39 alone.
    r.request(0x4200, CommLines::kOpEnable, 6);
    r.m.writeByte(0x4200 + 39, 0x77);
    CHECK(r.issue(0x4200) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4200) == 0x77);
    CHECK(r.completion(0x4200) == 0x40);
    // An open SDLC line refuses a BSC-type request: protocol mismatch.
    r.open();
    r.issue(r.request(0x4100, CommLines::kOpEnable, 0x0B));
    CHECK(r.status(0x4100) == 0x42);
}

TEST_CASE("svc44: a secondary with nothing connected enables and waits for a primary that never calls")
{
    Rig r;
    r.enable(2);
    // The read blocks: 12 data of 512, 4 XID of 256, 4 status, 6 TEST of 512.
    CHECK(r.stored == 26 * 108 + 12 * 512 + 4 * 256 + 6 * 512);
    // The first read block follows #CARW's parameter block, which was freed.
    const int first = 0x80000 + ((CommLines::kCarwBlockBytes + 15) & ~15);
    CHECK(r.m.readHalf(first) == CommLines::kEyeRequest);
    CHECK(r.m.readByte(first + 38) == 0x01);
    CHECK(r.m.readByte(first + 39) == 0x01);
    CHECK(r.m.readHalf(first + 44) == 0x00B5);
    CHECK(r.m.readAddr24(first + 13) == first + 65);
    CHECK(r.m.readHalf(first + 16) == 512);

    // A second enable is good and builds nothing more.
    const int stored = r.stored;
    r.issue(r.request(0x4100, CommLines::kOpEnable));
    CHECK(r.status(0x4100) == 0x10);
    CHECK(r.stored == stored);

    // The station is still being activated: write and disconnect are 42.
    r.issue(r.request(0x4200, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 4));
    CHECK(r.status(0x4200) == 0x42);
    r.issue(r.request(0x4200, CommLines::kOpDisconnect));
    CHECK(r.status(0x4200) == 0x42);
    // Change XID is taken; XID/SNRM/TEST are a primary's and are ignored.
    r.issue(r.request(0x4300, CommLines::kOpChangeXid, 2, 1, 0xC1, 0x5000, 4));
    CHECK(r.status(0x4300) == 0x10);
    r.m.writeByte(0x4400 + 39, 0x00);
    CHECK(r.issue(r.request(0x4400, CommLines::kOpXid)) == CommLines::Outcome::Retained);
    CHECK(r.lines.isRetained(0x4400));
    CHECK(r.lines.millisecondsUntilNextTimer() == -1);

    // An hour later nothing has happened: no post, no completion.
    r.now += 3600 * kSecond;
    CHECK_FALSE(r.lines.workPending());
    r.service();
    CHECK(r.posts.empty());
    CHECK(r.completions.empty());
    CHECK(r.completion(0x4400) == 0x00);
    // The requester ends: the ignored request is dropped.
    CHECK(r.lines.cancel(0x4400));
    CHECK_FALSE(r.lines.isRetained(0x4400));

    // Operation 01 is not a request: it never completes.
    CHECK(r.issue(r.request(0x4500, CommLines::kOpReturnRead)) == CommLines::Outcome::NoCompletion);
    CHECK(r.completion(0x4500) == 0x00);

    // A write before the enable is 41.
    Rig n;
    n.open();
    n.issue(n.request(0x4200, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 4));
    CHECK(n.status(0x4200) == 0x41);
}

TEST_CASE("svc44: a primary with nothing connected gets 21 after the IOP's retries")
{
    Rig r;
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x10);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x23);

    r.m.writeByte(0x5000, 0x32);
    CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    CHECK(r.issue(r.request(0x4400, CommLines::kOpTest, 3)) == CommLines::Outcome::Retained);
    CHECK(r.lines.millisecondsUntilNextTimer() == 24000);
    CHECK(r.lines.timerRunning());
    r.now += 23 * kSecond;
    CHECK_FALSE(r.lines.workPending());
    CHECK(r.lines.millisecondsUntilNextTimer() == 1000);
    r.now += kSecond;
    CHECK(r.lines.workPending());
    r.service();
    CHECK(r.completions == std::vector<int>{0x4300, 0x4400});
    CHECK(r.status(0x4300) == 0x21);
    CHECK(r.completion(0x4300) == 0x40);
    CHECK(r.status(0x4400) == 0x21);

    // SNRM: no UA either.
    CHECK(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Retained);
    r.now += CommLines::kNoResponseNs;
    r.service();
    CHECK(r.status(0x4500) == 0x21);
    CHECK(r.posts.empty());

    // A terminate ends pending requests with 83.
    r.issue(r.request(0x4600, CommLines::kOpSnrm, 3));
    r.issue(r.request(0x4100, CommLines::kOpTerminate, 3));
    CHECK(r.status(0x4100) == 0x10);
    CHECK(r.status(0x4600) == 0x83);
    // Detach frees the read blocks.
    r.issue(r.request(0x4100, CommLines::kOpTerminateDetach, 3));
    CHECK(r.stored == 0);
}

TEST_CASE("svc44 over a link: a secondary answers XID, is contacted, and carries PIUs both ways")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.open();
    CHECK(r.operatorLines.back().find("carried by line1 fake") != std::string::npos);
    r.m.writeByte(0x5000, 0x32);
    r.m.writeByte(0x5001, 0x07);
    r.issue(r.request(0x4300, CommLines::kOpChangeXid, 2, 1, 0xC1, 0x5000, 2));
    r.issue(r.request(0x4100, CommLines::kOpEnable));
    REQUIRE(link.sent().size() == 1);
    CHECK(link.sent()[0].op == FakeCommLink::Op::Enable);

    link.inject(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, "welcome"});
    CHECK(r.lines.workPending());
    r.service();
    CHECK(r.operatorLines.back() == "line1: link up (line1 fake)");

    // The primary's XIDs: the line answers each with the station's XID,
    // without the guest.
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x00}, false, true, ""});
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x01}, false, true, ""});
    r.service();
    REQUIRE(link.sent().size() == 3);
    CHECK(link.sent()[2].op == FakeCommLink::Op::Xid);
    CHECK(link.sent()[2].response);
    CHECK(link.sent()[2].data == std::vector<uint8_t>{0x32, 0x07});
    CHECK(r.posts.empty());

    // Contact: the line answers it, and posts the primary's last XID in an
    // XID read block (status 18), then SNRM received (16).
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    CHECK(link.sent().back().op == FakeCommLink::Op::Contact);
    REQUIRE(r.posts.size() == 2);
    int block = r.posts[0].second;
    CHECK(r.posts[0].first == 0x00B5);
    CHECK(r.m.readByte(block + 39) == 0x18);
    CHECK(r.m.readHalf(block + 20) == 2);
    CHECK(r.m.readByte(block + 65) == 0x32);
    CHECK(r.m.readByte(block + 66) == 0x01);
    CHECK(r.m.readByte(block + 12) == 0xC1);
    CHECK(r.m.readByte(r.posts[1].second + 39) == 0x16);
    CHECK(r.m.readAddr24(r.posts[1].second + 13) == 0);

    // A write goes out with its prefix first.
    r.request(0x4200, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 2);
    r.m.writeByte(0x4200 + 63, 1);
    r.m.writeByte(0x4200 + 65, 0x2C);
    CHECK(r.issue(0x4200) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4200) == 0x10);
    CHECK(link.sent().back().op == FakeCommLink::Op::Piu);
    CHECK(link.sent().back().data == std::vector<uint8_t>{0x2C, 0x32, 0x07});

    // A PIU in: a data read block, status 10.
    link.inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {1, 2, 3}, false, false, ""});
    r.service();
    REQUIRE(r.posts.size() == 3);
    block = r.posts[2].second;
    CHECK(r.m.readByte(block + 39) == 0x10);
    CHECK(r.m.readHalf(block + 20) == 3);
    CHECK(r.m.readByte(block + 67) == 3);
    CHECK(r.capture.text().find("data: 01 02 03") != std::string::npos);
    // The guest hands it back with operation 01.
    r.m.writeByte(block + 38, 0x01);
    CHECK(r.issue(block) == CommLines::Outcome::NoCompletion);

    // The partner disconnects: DISC received (15).
    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "partner closed"});
    r.service();
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x15);
    r.issue(r.request(0x4200, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 2));
    CHECK(r.status(0x4200) == 0x42);
}

// The secondary's XID before any change XID is the PL's data block
// (kept by the secondary line task's PL handler and sent with the
// activate-station message); a PL
// whose +7 is not 90 leaves a null XID.
TEST_CASE("svc44 over a link: a secondary answers with the XID from its line open")
{
    for (const uint8_t kind : {uint8_t{0x90}, uint8_t{0xA0}}) {
        Rig r;
        FakeCommLink& link = r.attachFake();
        r.lineOpen(0x4000, 1, kind);
        r.m.writeAddr24(0x4000 + 25, 0x5000);
        r.m.writeHalf(0x4000 + 28, 3);
        r.m.writeByte(0x5000, 0x32);
        r.m.writeByte(0x5001, 0x03);
        r.m.writeByte(0x5002, 0x10);
        REQUIRE(r.issue(0x4000) == CommLines::Outcome::Retained);
        r.carw();
        REQUIRE(r.issue(r.request(0x4100, CommLines::kOpEnable)) == CommLines::Outcome::Completed);
        link.inject(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, "welcome"});
        link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x01}, false, true, ""});
        r.service();
        REQUIRE(link.sent().back().op == FakeCommLink::Op::Xid);
        if (kind == 0x90) CHECK(link.sent().back().data == std::vector<uint8_t>{0x32, 0x03, 0x10});
        else CHECK(link.sent().back().data.empty());
    }
}

// IOB+5 bit 40: the buffer field is a byte offset into the task work area
// of the storage block at IOB+56..58, counted from page block+12
// (the SNA communications I/O action's constructor).
TEST_CASE("svc44 over a link: a write's buffer may be an offset in a storage block's work area")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(2);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    r.m.writeByte(r.workAreaBlock + 12, 1);   // the area starts at page 1
    // Offset 0x0FFE from page 1 is page 0 + 0x7FE: two bytes, then page 1.
    r.m.writeByte(r.workArea + 0x7FE, 0xAA);
    r.m.writeByte(r.workArea + 0x7FF, 0xBB);
    r.m.writeByte(r.workArea + 0x800, 0xCC);
    r.request(0x4200, CommLines::kOpWrite, 2, 1, 0xC1, 0x800FFE, 3);
    r.m.writeByte(0x4200 + 5, 0xC0);
    r.m.writeAddr24(0x4200 + 56, r.workAreaBlock);
    CHECK(r.issue(0x4200) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4200) == 0x10);
    CHECK(link.sent().back().data == std::vector<uint8_t>{0xAA, 0xBB, 0xCC});
}

TEST_CASE("svc44 over a link: losing the link inoperates a contacted station")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(2);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    const std::size_t contacted = r.posts.size();
    // The link down is a lost carrier: nothing at once, as on a real line
    // whose modem dropped.  The secondary stops being polled, and its
    // inactivity timer reports the line inoperative: 81, +18 = FF.
    link.inject(CommLinkEvent{CommLinkEventKind::LineUnusable, {}, false, false, "connection closed (1006)"});
    r.service();
    CHECK(r.posts.size() == contacted);
    CHECK(r.operatorLines.back() == "line1: link down: connection closed (1006); reconnecting");
    CHECK(r.lines.millisecondsUntilNextTimer() == CommLines::kInactivityNs / 1000000);
    r.now += CommLines::kInactivityNs;
    CHECK(r.lines.workPending());
    r.service();
    REQUIRE(r.posts.size() == contacted + 1);
    const int block = r.posts.back().second;
    CHECK(r.m.readByte(block + 39) == 0x81);
    CHECK(r.m.readByte(block + 18) == 0xFF);

    // A refusal is printed once; the same refusal again is held back.
    link.inject(CommLinkEvent{CommLinkEventKind::PermanentError, {}, false, false, "HTTP 401"});
    link.inject(CommLinkEvent{CommLinkEventKind::PermanentError, {}, false, false, "HTTP 401"});
    r.service();
    const std::size_t printed = r.operatorLines.size();
    CHECK(r.operatorLines.back() == "line1: link refused: HTTP 401");
    link.inject(CommLinkEvent{CommLinkEventKind::PermanentError, {}, false, false, "HTTP 401"});
    r.service();
    CHECK(r.operatorLines.size() == printed);

    // The link lives from the line open to the detach; a terminate alone
    // keeps it.
    r.issue(r.request(0x4100, CommLines::kOpTerminate));
    CHECK(link.sent().back().op != FakeCommLink::Op::Terminate);
    r.issue(r.request(0x4100, CommLines::kOpTerminateDetach));
    CHECK(link.sent().back().op == FakeCommLink::Op::Terminate);
}

// A lost carrier (the concentrator restarted, the network went) is a modem
// drop, not a partner's disconnect: no RD or DISC reaches the guest.  The
// station hears nothing more, writes are taken and never acknowledged, and
// after the IOP's retries (a primary) or its inactivity timer (a
// secondary) the line is inoperative: 81 on either role, which SSP answers
// with its "connection failure" message and keeps the subsystem enabled.
TEST_CASE("svc44 over a link: a lost carrier is silence, then the line inoperative, never RD or DISC")
{
    for (const uint8_t type : {uint8_t{2}, uint8_t{3}}) {
        CAPTURE(type);
        Rig r;
        FakeCommLink& link = r.attachFake();
        r.enable(type);
        if (type == 3) {
            r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
            link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
            r.service();
            r.issue(r.request(0x4300, CommLines::kOpSnrm, 3));
            REQUIRE(r.status(0x4300) == 0x10);
        } else {
            link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
            r.service();
        }
        const std::size_t contacted = r.posts.size();
        link.inject(CommLinkEvent{CommLinkEventKind::CarrierLost, {}, false, false, "connection lost: 1006"});
        link.inject(CommLinkEvent{CommLinkEventKind::LineUnusable, {}, false, false, "1006"});
        r.service();
        CHECK(r.posts.size() == contacted);
        CHECK(r.operatorLines.back() == "line1: link down: 1006; reconnecting");
        // A write while silent is taken: the IOP queues it, nobody acks it.
        r.issue(r.request(0x4400, CommLines::kOpWrite, type, 1, 0xC1, 0x5000, 2));
        CHECK(r.status(0x4400) == 0x10);
        CHECK(r.posts.size() == contacted);
        const long long wait = type == 3 ? CommLines::kNoResponseNs : CommLines::kInactivityNs;
        r.now += wait - 1;
        r.service();
        CHECK(r.posts.size() == contacted);
        r.now += 1;
        r.service();
        REQUIRE(r.posts.size() == contacted + 1);
        CHECK(r.m.readByte(r.posts.back().second + 39) == 0x81);
        CHECK(r.m.readByte(r.posts.back().second + 18) == 0xFF);
        CHECK(r.capture.text().find("the line or modem is gone") != std::string::npos);
        // Nothing more: the station is no longer contacted.
        r.now += wait;
        r.service();
        CHECK(r.posts.size() == contacted + 1);
    }
}

// A new call while the old one is still silent ends the old station at
// once: the line inoperative, then the new call from the beginning.
TEST_CASE("svc44 over a link: a new call during the silence inoperates the old station at once")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(2);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    const std::size_t contacted = r.posts.size();
    link.inject(CommLinkEvent{CommLinkEventKind::CarrierLost, {}, false, false, "circuit reset: remote link"});
    r.service();
    CHECK(r.posts.size() == contacted);
    CHECK(r.operatorLines.back().find("line1: call lost: circuit reset: remote link") == 0);
    link.inject(CommLinkEvent{CommLinkEventKind::CircuitUp, {}, false, false, "QAALICE.S36"});
    r.service();
    REQUIRE(r.posts.size() == contacted + 1);
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x81);
    CHECK(r.lines.millisecondsUntilNextTimer() < 0);
}

// An XID the link could not deliver (no connection, no route) is sent
// again after the IOP's reply timer, as the IOP retries an unanswered
// XID: a link that comes back within the retries places the call.  The
// retries still end with 21 after 8 tries at 3 s.
TEST_CASE("svc44 over a link: an undelivered XID is retried every reply timer until the retries run out")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    r.m.writeByte(0x5000, 0x32);
    CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    std::size_t xids = 0;
    auto countXids = [&] {
        xids = 0;
        for (const auto& op : link.sent())
            if (op.op == FakeCommLink::Op::Xid) xids++;
    };
    countXids();
    CHECK(xids == 1);
    // Nothing comes back by itself: no retry is due.
    r.now += CommLines::kReplyTimerNs;
    r.service();
    countXids();
    CHECK(xids == 1);
    // The link says the XID went nowhere: the next retry sends it again.
    link.inject(CommLinkEvent{CommLinkEventKind::Timeout, {}, false, false, "the line is not connected"});
    r.service();
    countXids();
    CHECK(xids == 1);
    r.now += CommLines::kReplyTimerNs;
    CHECK(r.lines.workPending());
    r.service();
    countXids();
    CHECK(xids == 2);
    CHECK(link.sent().back().data == std::vector<uint8_t>{0x32});
    CHECK_FALSE(link.sent().back().response);
    // This time it is answered: the XID completes good.
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x09}, true, true, ""});
    r.service();
    CHECK(r.status(0x4300) == 0x10);

    // Undelivered every time with the link up (no route to the partner):
    // retried until the IOP's retries run out, then 21 as before.
    link.inject(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, "welcome"});
    r.service();
    auto exhaust = [&] {
        r.m.writeByte(0x4300 + 39, 0);
        r.m.writeByte(0x4300 + 18, 0);
        CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
        const long long start = r.now;
        while (r.now < start + CommLines::kNoResponseNs) {
            link.inject(CommLinkEvent{CommLinkEventKind::Timeout, {}, false, false, "no route"});
            r.service();
            r.now += CommLines::kReplyTimerNs;
            r.service();
        }
    };
    exhaust();
    CHECK(r.status(0x4300) == 0x21);
    // With the link to the concentrator down they run out on a dead line:
    // the line is inoperative, 81 with +18 = FF, which SSP offers to retry.
    link.inject(CommLinkEvent{CommLinkEventKind::LineUnusable, {}, false, false, "connection refused"});
    r.service();
    exhaust();
    CHECK(r.status(0x4300) == 0x81);
    CHECK(r.m.readByte(0x4300 + 18) == 0xFF);
}

TEST_CASE("svc44 over a link: a primary's XID, TEST and SNRM are answered by the partner")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    r.m.writeByte(0x5000, 0x32);
    CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    CHECK(link.sent().back().op == FakeCommLink::Op::Xid);
    CHECK_FALSE(link.sent().back().response);
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x09}, true, true, ""});
    r.service();
    CHECK(r.completions == std::vector<int>{0x4300});
    CHECK(r.status(0x4300) == 0x10);
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x11);
    CHECK(r.m.readByte(r.posts.back().second + 66) == 0x09);

    r.issue(r.request(0x4400, CommLines::kOpTest, 3, 1, 0xC1, 0x5000, 1));
    CHECK(link.sent().back().op == FakeCommLink::Op::Test);
    link.inject(CommLinkEvent{CommLinkEventKind::TestReceived, {0x32}, true, true, ""});
    r.service();
    CHECK(r.status(0x4400) == 0x10);
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x12);

    // A TEST command from the partner is answered by the line itself.
    link.inject(CommLinkEvent{CommLinkEventKind::TestReceived, {0x44}, false, true, ""});
    r.service();
    CHECK(link.sent().back().op == FakeCommLink::Op::Test);
    CHECK(link.sent().back().response);

    // SNRM: the link's adapter answers UA at once on the open circuit and
    // tells the partner its link is ready; the partner sends nothing back.
    CHECK(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Completed);
    CHECK(link.sent().back().op == FakeCommLink::Op::Contact);
    CHECK(r.status(0x4500) == 0x10);

    // Busy: the write waits for room, then completes.
    link.setSendLimit(1);
    r.issue(r.request(0x4600, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1));
    CHECK(r.status(0x4600) == 0x10);
    CHECK(r.issue(r.request(0x4700, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    link.acknowledgeSent(1);
    r.service();
    CHECK(r.status(0x4700) == 0x10);
    CHECK(r.completions.back() == 0x4700);

    // The partner asks to disconnect: RD received (14).
    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, ""});
    r.service();
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x14);
}

namespace {
int xidReads(Rig& r, std::size_t from)
{
    int n = 0;
    for (std::size_t i = from; i < r.posts.size(); i++)
        if (r.m.readByte(r.posts[i].second + 39) == 0x11) n++;
    return n;
}
}

TEST_CASE("svc44 over a link: a primary answers a combined partner's XID command and holds it for the next XID")
{
    // An LLC partner (OS/400 behind a router) answers the guest's XID with
    // a null XID, then sends its own XID3 as a command.  Read as a second
    // XID, that made SSP send two XIDs at once; the partner answered one,
    // and the other timed out (21) after the station was contacted.  The
    // line answers the command itself and keeps it as the answer to the
    // guest's next XID: one read per XID the guest sends, and nothing goes
    // out that the partner has no reason to answer.
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    r.m.writeByte(0x5000, 0x32);
    r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1));
    const std::size_t sentAfterFirst = link.sent().size();
    const std::size_t postsBefore = r.posts.size();
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {}, true, true, ""});
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x48}, false, true, ""});
    r.service();
    CHECK(r.completions == std::vector<int>{0x4300});
    CHECK(xidReads(r, postsBefore) == 1);   // the null XID only
    // The partner's command is answered by the line with the station's XID.
    REQUIRE(link.sent().size() == sentAfterFirst + 1);
    CHECK(link.sent().back().op == FakeCommLink::Op::Xid);
    CHECK(link.sent().back().response);
    const std::size_t reads = r.posts.size();

    // SSP's next XID is answered by the held XID3; nothing goes out.
    CHECK(r.issue(r.request(0x4310, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    CHECK(link.sent().size() == sentAfterFirst + 1);
    r.service();
    CHECK(r.completions.back() == 0x4310);
    CHECK(r.status(0x4310) == 0x10);
    REQUIRE(r.posts.size() == reads + 1);
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x11);
    CHECK(r.m.readByte(r.posts.back().second + 66) == 0x48);

    // A later XID goes to the partner again.
    r.issue(r.request(0x4320, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1));
    CHECK(link.sent().size() == sentAfterFirst + 2);
    CHECK_FALSE(link.sent().back().response);

    // Nothing is held across contact: a command after it reaches the guest.
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x48}, true, true, ""});
    r.service();
    CHECK(r.status(0x4320) == 0x10);
    CHECK(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Completed);
    const std::size_t sentAtContact = link.sent().size();
    const std::size_t postsAtContact = r.posts.size();
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x50}, false, true, ""});
    r.service();
    CHECK(link.sent().size() == sentAtContact);
    CHECK(xidReads(r, postsAtContact) == 1);
}

TEST_CASE("svc44 over a link: a partner's XID command before the primary's first XID reaches the guest")
{
    // The partner has not had the station's XID: the guest reads the
    // partner's XID and its own XID then goes out as a command.
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    const std::size_t sent = link.sent().size();
    const std::size_t postsBefore = r.posts.size();
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x48}, false, true, ""});
    r.service();
    CHECK(link.sent().size() == sent);
    CHECK(xidReads(r, postsBefore) == 1);
    r.m.writeByte(0x5000, 0x32);
    CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    REQUIRE(link.sent().size() == sent + 1);
    CHECK(link.sent().back().op == FakeCommLink::Op::Xid);
    CHECK_FALSE(link.sent().back().response);
}

TEST_CASE("svc44 over a link: a primary's SNRM without a circuit is not answered")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(3);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    // No XID went out, so no circuit is open: nothing answers the SNRM and
    // the IOP's retries run out.
    CHECK_FALSE(link.status().circuitOpen);
    CHECK(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Retained);
    r.now += CommLines::kNoResponseNs;
    r.service();
    CHECK(r.status(0x4500) == 0x21);
}

TEST_CASE("svc44: inbound traffic waits for a free read block; a lost owner is traced")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(2);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    for (int i = 0; i < 13; i++)
        link.inject(CommLinkEvent{CommLinkEventKind::PiuReceived, {static_cast<uint8_t>(i)}, false, false, ""});
    r.service();
    // An XID block and a status block, then the twelve data blocks; the
    // 13th PIU is held in the link until a block comes back.
    CHECK(r.posts.size() == 14);
    CHECK(link.pendingEvents() == 1);
    const int block = r.posts[2].second;
    r.m.writeByte(block + 38, 0x01);
    r.issue(block);
    r.service();
    CHECK(r.posts.size() == 15);
    CHECK(r.posts.back().second == block);
    CHECK(r.m.readByte(block + 65) == 12);
}

TEST_CASE("svc44: the line state survives a snapshot")
{
    Rig r;
    r.enable(3);
    r.issue(r.request(0x4300, CommLines::kOpXid, 3));
    r.now += 10 * kSecond;
    const std::vector<int> state = r.lines.capture();

    Rig back;
    back.now = 500 * kSecond;
    std::string failure;
    REQUIRE(back.lines.restore(state, failure));
    CHECK(failure.empty());
    CHECK(back.lines.capture() == state);
    CHECK(back.lines.isRetained(0x4300));
    CHECK(back.lines.millisecondsUntilNextTimer() == 14000);

    Rig other({2});
    CHECK_FALSE(other.lines.restore(state, failure));
    CHECK(failure.find("line 1") != std::string::npos);
    std::vector<int> truncated(state.begin(), state.end() - 1);
    CHECK_FALSE(back.lines.restore(truncated, failure));

    // A line open waiting for #CARW is carried, and finishes after restore.
    Rig opening;
    REQUIRE(opening.issue(opening.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    const int block = std::get<1>(opening.sspCalls[0]);
    Rig resumed;
    REQUIRE(resumed.lines.restore(opening.lines.capture(), failure));
    CHECK(resumed.lines.isRetained(0x4000));
    CHECK(resumed.lines.describe().find("opening: #CARW running") != std::string::npos);
    resumed.m.writeByte(block + CommLines::kOffCarwResult, 0x30);
    REQUIRE(resumed.lines.sspCallReturned(CommLines::carwToken(1)));
    resumed.service();
    CHECK(resumed.m.readByte(0x4000 + 8) == 0x00);
    CHECK(resumed.completions == std::vector<int>{0x4000});
}

namespace {

// #CARW's line descriptor for line 1 at `at`, as #CARW 1388..1394 files it:
// +5 the line, +6 the descriptor type, +0B..0F the PL's +10..14, +10 the
// nodes holding the line, +11 the role.
void fileDescriptor(Rig& r, int at)
{
    for (int i = 0; i < 24; i++) r.m.writeByte(at + i, 0);
    r.m.writeByte(at + 5, 0x01);
    r.m.writeByte(at + 6, 0x83);
    const uint8_t params[] = {0x01, 0x4A, 0xEC, 0x00, 0x15};
    for (int i = 0; i < 5; i++) r.m.writeByte(at + 0x0B + i, params[i]);
    r.m.writeByte(at + 0x10, 0x40);
}

// #CARW lets the open through and names the descriptor it built.
void carwWithDescriptor(Rig& r, int descriptor)
{
    REQUIRE_FALSE(r.sspCalls.empty());
    r.m.writeAddr24(std::get<1>(r.sspCalls.back()) + CommLines::kOffCarwDescriptor, descriptor);
    r.carw();
}

}  // namespace

TEST_CASE("svc44: a detach releases the line's #CARW descriptor, so the line opens again")
{
    Rig r;
    fileDescriptor(r, 0x6000);
    REQUIRE(r.issue(r.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    carwWithDescriptor(r, 0x6000);
    REQUIRE(r.m.readByte(0x4000 + 8) == 0x00);
    CHECK(r.lines.describe().find("line descriptor 006000") != std::string::npos);
    r.issue(r.request(0x4100, CommLines::kOpEnable, 3));
    // A terminate keeps the line and its descriptor.
    r.issue(r.request(0x4100, CommLines::kOpTerminate, 3));
    CHECK(r.sspCalls.size() == 1);

    // Terminate and detach: the line deallocates, and #CARW runs with
    // The #CARW request's release form (+2 = 00).
    REQUIRE(r.issue(r.request(0x4200, CommLines::kOpTerminateDetach, 3)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4200) == 0x10);
    REQUIRE(r.sspCalls.size() == 2);
    CHECK(std::get<0>(r.sspCalls[1]) == "#CARW");
    CHECK(std::get<2>(r.sspCalls[1]) == CommLines::carwReleaseToken(1));
    const int release = std::get<1>(r.sspCalls[1]);
    const std::vector<uint8_t> expected = {0xD7, 0xD3, 0x00, 0x00, 0x01, 0x83, 0x00, 0x01, 0x4A, 0xEC,
                                           0x00, 0x15, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00};
    for (int i = 0; i < CommLines::kCarwBlockBytes; i++) CHECK(r.m.readByte(release + i) == expected[i]);
    CHECK(r.stored == CommLines::kCarwBlockBytes);
    CHECK(r.lines.describe().find("closing: #CARW running") != std::string::npos);
    // Only the release's own token is taken.
    CHECK_FALSE(r.lines.sspCallReturned(CommLines::carwToken(1)));
    CHECK_FALSE(r.lines.sspCallReturned(CommLines::carwReleaseToken(2)));

    // An open while the release runs waits for it, without a #CARW of its own.
    CHECK(r.issue(r.lineOpen(0x4400, 1)) == CommLines::Outcome::Retained);
    CHECK(r.lines.isRetained(0x4400));
    CHECK(r.sspCalls.size() == 2);
    CHECK(r.lines.describe().find("opening: PL 004400 waits for the release") != std::string::npos);
    // A second open meanwhile is "already active".
    r.issue(r.lineOpen(0x4800, 1));
    CHECK(r.m.readByte(0x4800 + 8) == 0x11);

    // #CARW 13CE: done.  The block is freed and the waiting open's #CARW
    // runs.
    r.m.writeByte(release + CommLines::kOffCarwResult, 0x50);
    REQUIRE(r.lines.sspCallReturned(CommLines::carwReleaseToken(1)));
    CHECK_FALSE(r.lines.sspCallReturned(CommLines::carwReleaseToken(1)));
    CHECK(r.lines.workPending());
    r.service();
    REQUIRE(r.sspCalls.size() == 3);
    CHECK(std::get<2>(r.sspCalls[2]) == CommLines::carwToken(1));
    CHECK(r.stored == CommLines::kCarwBlockBytes);
    fileDescriptor(r, 0x6100);
    carwWithDescriptor(r, 0x6100);
    CHECK(r.m.readByte(0x4400 + 8) == 0x00);
    CHECK(r.completions.back() == 0x4400);
    CHECK(r.stored == 0);
    const std::string text = r.capture.text();
    CHECK(text.find("#CARW releases line descriptor 006000") != std::string::npos);
    CHECK(text.find("#CARW released the line descriptor, +3=50") != std::string::npos);
}

TEST_CASE("svc44: after the partner resets the circuit, the detach still releases the descriptor")
{
    // What SSP does when snusnu resets the circuit under an active session:
    // the station goes inoperative, the subsystem terminates and detaches
    // the line, and a fresh ENABLE opens it again (no IPL).
    Rig r;
    FakeCommLink& link = r.attachFake();
    fileDescriptor(r, 0x6000);
    REQUIRE(r.issue(r.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    carwWithDescriptor(r, 0x6000);
    link.inject(CommLinkEvent{CommLinkEventKind::LineReady, {}, false, false, ""});
    r.service();
    r.issue(r.request(0x4100, CommLines::kOpEnable, 3));
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    link.inject(CommLinkEvent{CommLinkEventKind::CircuitUp, {}, false, false, "SNUSNU.PING"});
    r.service();
    CHECK(r.issue(r.request(0x4300, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Completed);
    REQUIRE(r.status(0x4300) == 0x10);

    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "circuit reset: protocol"});
    r.service();
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x14);   // RD received, as the trace shows
    r.issue(r.request(0x4400, CommLines::kOpTerminateDetach, 3));
    REQUIRE(r.sspCalls.size() == 2);
    r.m.writeByte(std::get<1>(r.sspCalls[1]) + CommLines::kOffCarwResult, 0x50);
    REQUIRE(r.lines.sspCallReturned(std::get<2>(r.sspCalls[1])));
    r.service();

    REQUIRE(r.issue(r.lineOpen(0x4500, 1)) == CommLines::Outcome::Retained);
    REQUIRE(r.sspCalls.size() == 3);
    carwWithDescriptor(r, 0x6100);
    CHECK(r.m.readByte(0x4500 + 8) == 0x00);
    CHECK(link.sent().back().op == FakeCommLink::Op::Enable);
}

TEST_CASE("svc44: a release that cannot run, and a waiting open whose #CARW cannot")
{
    // No descriptor (the open's #CARW named none): nothing to release.
    Rig none;
    none.open();
    none.issue(none.request(0x4100, CommLines::kOpTerminateDetach));
    CHECK(none.sspCalls.size() == 1);

    // The release cannot be posted: the descriptor is forgotten.
    Rig refused;
    REQUIRE(refused.issue(refused.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    carwWithDescriptor(refused, 0x6000);
    refused.sspCallPosts = false;
    refused.issue(refused.request(0x4100, CommLines::kOpTerminateDetach));
    CHECK(refused.stored == 0);
    CHECK(refused.capture.text().find("to release line descriptor 006000 could not be posted") != std::string::npos);
    CHECK(refused.lines.describe().find("line descriptor") == std::string::npos);

    // The release runs, an open waits, and its own #CARW cannot be posted:
    // the open ends with PL+8 = 10.
    Rig waiting;
    REQUIRE(waiting.issue(waiting.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    carwWithDescriptor(waiting, 0x6000);
    waiting.issue(waiting.request(0x4100, CommLines::kOpTerminateDetach));
    REQUIRE(waiting.issue(waiting.lineOpen(0x4400, 1)) == CommLines::Outcome::Retained);
    waiting.sspCallPosts = false;
    REQUIRE(waiting.lines.sspCallReturned(CommLines::carwReleaseToken(1)));
    waiting.service();
    CHECK(waiting.m.readByte(0x4400 + 8) == 0x10);
    CHECK(waiting.completions.back() == 0x4400);
    CHECK_FALSE(waiting.lines.isRetained(0x4400));
    CHECK(waiting.stored == 0);
}

TEST_CASE("svc44: the descriptor and a running release survive a snapshot")
{
    Rig r;
    REQUIRE(r.issue(r.lineOpen(0x4000, 1)) == CommLines::Outcome::Retained);
    carwWithDescriptor(r, 0x6000);
    Rig open;
    std::string failure;
    REQUIRE(open.lines.restore(r.lines.capture(), failure));
    CHECK(open.lines.describe().find("line descriptor 006000") != std::string::npos);

    r.issue(r.request(0x4100, CommLines::kOpTerminateDetach));
    REQUIRE(r.issue(r.lineOpen(0x4400, 1)) == CommLines::Outcome::Retained);
    const std::vector<int> state = r.lines.capture();
    Rig resumed;
    REQUIRE(resumed.lines.restore(state, failure));
    CHECK(resumed.lines.capture() == state);
    CHECK(resumed.lines.isRetained(0x4400));
    REQUIRE(resumed.lines.sspCallReturned(CommLines::carwReleaseToken(1)));
    resumed.service();
    REQUIRE(resumed.sspCalls.size() == 1);
    CHECK(std::get<2>(resumed.sspCalls[0]) == CommLines::carwToken(1));
}

TEST_CASE("svc44: operator messages are printed on a change and summarised once a minute")
{
    devices::OperatorLog log;
    std::vector<std::string> out;
    log.setSink([&](const std::string& s) { out.push_back(s); });
    log.report("down", "link down", 0);
    for (int i = 1; i <= 5; i++) log.report("down", "link down", i * kSecond);
    CHECK(out.size() == 1);
    log.report("down", "link down", 61 * kSecond);
    REQUIRE(out.size() == 2);
    CHECK(out[1] == "link down; repeated 6 times");
    log.report("up", "link up", 62 * kSecond);
    CHECK(out.back() == "link up");
}


// A partner that ends the call on purpose (OS/400's switched disconnect
// after its last session) is an orderly disconnect, which the station
// machines of the A/36 host's SDLC line code take without giving up the line:
//   primary   posts RD (14) and the station waits for the guest's
//             disconnect; that disconnect is good at once and frees
//             the station, so the next open station is good;
//   secondary posts DISC (15) and makes the station inactive; a
//             disconnect on it is rejected (41), and the
//             next enable activates it again.
namespace {
void contactPrimary(Rig& r, FakeCommLink& link)
{
    r.enable(3);
    REQUIRE(r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3)) == CommLines::Outcome::Completed);
    REQUIRE(r.status(0x4200) == 0x10);
    r.m.writeByte(0x5000, 0x32);
    REQUIRE(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x09}, true, true, ""});
    r.service();
    REQUIRE(r.status(0x4300) == 0x10);
    REQUIRE(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Completed);
    REQUIRE(r.status(0x4500) == 0x10);
}
}  // namespace

TEST_CASE("svc44 over a link: show comm labels an autodetected local CP")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    contactPrimary(r, link);
    CHECK(r.lines.describe().find(", CP ") == std::string::npos);
    link.setLocalCp("NETA.S36", true);
    CHECK(r.lines.describe().find(", CP NETA.S36 (autodetected); PIUs") != std::string::npos);
    link.setLocalCp("NETA.S36", false);
    CHECK(r.lines.describe().find(", CP NETA.S36; PIUs") != std::string::npos);
}

TEST_CASE("svc44 over a link: after a partner's RD the primary's disconnect and open station are good")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    contactPrimary(r, link);

    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "closed by the partner"});
    r.service();
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x14);
    CHECK(r.lines.describe().find("waiting for disconnect") != std::string::npos);

    // While the station waits for its disconnect a write is rejected (41),
    // and a second open station still finds the station there (23).
    r.issue(r.request(0x4600, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1));
    CHECK(r.status(0x4600) == 0x41);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x23);

    // The guest's disconnect: good at once, not 42.
    const std::size_t sent = link.sent().size();
    CHECK(r.issue(r.request(0x4700, CommLines::kOpDisconnect, 3)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4700) == 0x10);
    CHECK(link.sent().size() == sent);   // the call is already gone

    // The station is free: open station is good, and the next XID places
    // the call again.
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x10);
    CHECK(r.issue(r.request(0x4300, CommLines::kOpXid, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    CHECK(link.sent().back().op == FakeCommLink::Op::Xid);
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x09}, true, true, ""});
    r.service();
    CHECK(r.status(0x4300) == 0x10);
    CHECK(r.issue(r.request(0x4500, CommLines::kOpSnrm, 3)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4500) == 0x10);
    CHECK(r.lines.describe().find("contacted") != std::string::npos);
}

TEST_CASE("svc44 over a link: a primary's own disconnect frees the station for the next open station")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    contactPrimary(r, link);
    CHECK(r.issue(r.request(0x4700, CommLines::kOpDisconnect, 3)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4700) == 0x10);
    CHECK(link.sent().back().op == FakeCommLink::Op::Disconnect);
    // The deactivate-station response frees the station: open station is good.
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x10);
}

TEST_CASE("svc44 over a link: after an unanswered station the primary waits for its disconnect")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    contactPrimary(r, link);
    // A write with no circuit: the station is inoperative, the write is
    // the request waiting on it and ends with the timeout (21), and no
    // timeout read follows.  The station then waits for the guest's
    // disconnect.
    link.disconnect();   // the circuit is gone under the line, unannounced
    const std::size_t posted = r.posts.size();
    CHECK(r.issue(r.request(0x4600, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4600) == 0x21);
    r.service();
    CHECK(r.posts.size() == posted);
    CHECK(r.lines.describe().find("waiting for disconnect") != std::string::npos);
    r.issue(r.request(0x4700, CommLines::kOpDisconnect, 3));
    CHECK(r.status(0x4700) == 0x10);
    r.issue(r.request(0x4200, CommLines::kOpOpenStation, 3));
    CHECK(r.status(0x4200) == 0x10);
}

TEST_CASE("svc44 over a link: a primary's station inop ends the pending writes with 21 and posts no read")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    contactPrimary(r, link);
    // One write the link holds (its send queue is full), then the circuit
    // goes unannounced and the next write finds it gone.
    link.setSendLimit(1);
    r.issue(r.request(0x4500, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1));
    CHECK(r.status(0x4500) == 0x10);
    CHECK(r.issue(r.request(0x4600, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    link.disconnect();
    const std::size_t posted = r.posts.size();
    CHECK(r.issue(r.request(0x4700, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Completed);
    // Both writes end with the timeout; the held one through its ACE.
    CHECK(r.status(0x4700) == 0x21);
    CHECK(r.status(0x4600) == 0x21);
    CHECK(r.completions.back() == 0x4600);
    CHECK_FALSE(r.lines.isRetained(0x4600));
    r.service();
    CHECK(r.posts.size() == posted);   // the read is held back
    CHECK(r.capture.text().find("no read is posted") != std::string::npos);
    CHECK(r.lines.describe().find("waiting for disconnect") != std::string::npos);
}

TEST_CASE("svc44: a primary's station inop posts the timeout read only when no write is pending")
{
    std::string failure;
    // A contacted primary with a write held for room, captured, and
    // restored: the call is not resumed, so the station is inoperative.
    // The held write ends with 21, and no read is posted.
    {
        Rig r;
        FakeCommLink& link = r.attachFake();
        contactPrimary(r, link);
        link.setSendLimit(1);
        r.issue(r.request(0x4500, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1));
        REQUIRE(r.issue(r.request(0x4600, CommLines::kOpWrite, 3, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
        const std::vector<int> state = r.lines.capture();

        Rig back;
        back.attachFake();
        REQUIRE(back.lines.restore(state, failure));
        CHECK(back.status(0x4600) == 0x21);
        CHECK(back.completions == std::vector<int>{0x4600});
        back.service();
        CHECK(back.posts.empty());
        CHECK(back.lines.describe().find("waiting for disconnect") != std::string::npos);
    }
    // The same with no write pending: the timeout is posted on a read.
    {
        Rig r;
        FakeCommLink& link = r.attachFake();
        contactPrimary(r, link);
        const std::vector<int> state = r.lines.capture();

        Rig back;
        back.attachFake();
        REQUIRE(back.lines.restore(state, failure));
        CHECK(back.completions.empty());
        back.service();
        REQUIRE(back.posts.size() == 1);
        CHECK(back.m.readByte(back.posts.back().second + 39) == 0x21);
        CHECK(back.m.readByte(back.posts.back().second + 18) == 0x00);
        CHECK(back.lines.describe().find("waiting for disconnect") != std::string::npos);
    }
}

TEST_CASE("svc44 over a link: after a partner's DISC the secondary is inactive until the next enable")
{
    Rig r;
    FakeCommLink& link = r.attachFake();
    r.enable(2);
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    // A write the link holds (its send queue is full) ends with the DISC.
    link.setSendLimit(1);
    r.issue(r.request(0x4500, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 1));
    CHECK(r.status(0x4500) == 0x10);
    CHECK(r.issue(r.request(0x4600, CommLines::kOpWrite, 2, 1, 0xC1, 0x5000, 1)) == CommLines::Outcome::Retained);
    link.inject(CommLinkEvent{CommLinkEventKind::Disconnected, {}, false, false, "closed by the partner"});
    r.service();
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x15);
    CHECK(r.status(0x4600) == 0x41);
    CHECK(r.completions.back() == 0x4600);

    // The station is inactive: a disconnect is rejected (41), and the primary's
    // XIDs go unanswered.
    r.issue(r.request(0x4700, CommLines::kOpDisconnect, 2));
    CHECK(r.status(0x4700) == 0x41);
    const std::size_t sent = link.sent().size();
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x00}, false, true, ""});
    r.service();
    CHECK(link.sent().size() == sent);

    // The next enable activates the station again: the primary's XID is
    // answered and its contact reaches the guest.
    CHECK(r.issue(r.request(0x4100, CommLines::kOpEnable, 2)) == CommLines::Outcome::Completed);
    CHECK(r.status(0x4100) == 0x10);
    link.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x00}, false, true, ""});
    r.service();
    CHECK(link.sent().back().op == FakeCommLink::Op::Xid);
    CHECK(link.sent().back().response);
    const std::size_t posted = r.posts.size();
    link.inject(CommLinkEvent{CommLinkEventKind::ContactReceived, {}, false, false, ""});
    r.service();
    REQUIRE(r.posts.size() == posted + 2);
    CHECK(r.m.readByte(r.posts.back().second + 39) == 0x16);
}

TEST_CASE("comm lines: the clock is read only for a line that waits for a time")
{
    Rig r;
    int reads = 0;
    r.lines.setClock([&reads] {
        reads++;
        return 0LL;
    });
    CHECK_FALSE(r.lines.workPending());
    CHECK_FALSE(r.lines.timerRunning());
    CHECK(r.lines.millisecondsUntilNextTimer() == -1);
    CHECK(reads == 0);
}
