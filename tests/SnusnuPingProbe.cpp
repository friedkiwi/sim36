// sim36_snusnu_probe: drives the snusnu link the way the SDLC line model
// will, against a running concentrator, and runs one APING conversation with
// the concentrator's SNUSNU.PING service.  It is test tooling, not part of
// the emulator: the "guest" here is a script that plays the primary SDLC
// station and an LU 6.2 partner.
//
//   sim36_snusnu_probe [--url URL] [--token env:NAME|file:PATH]
//                      --cp NETID.CP|CP [--partner SNUSNU.PING]
//                      [--idle-seconds N] [--test-echoes N]
//                      [--node BBBIIIII] [--settle-ms N]
//
// --node sets the node ID (block and ID number, 8 hex digits) in the
// probe's XID3; it defaults to FFF23456.  A System/36 compares a partner's
// node ID with the remote system's block and XID in its configuration and
// rejects the XID3 when they differ.  --settle-ms waits that long after the
// last XID answer before sending link ready, as a real line's transfer time
// would.
//
// --test-echoes N times N TEST round trips (which the concentrator's service
// echoes before link ready) and prints the link's added latency: from
// sendTest() to the frame going out, and from a frame coming in to the
// doorbell.  --idle-seconds also reports how often the link's network
// thread woke while idle (Linux only).
//
// The URL defaults to the public concentrator.  A bare CP name is placed in
// the NETID the concentrator assigns, learned from a first connection.
//
// Exit status 0 when the whole conversation completes, 1 otherwise.  The
// script follows the concentrator's own local-service test (the session
// bytes there are the concentrator's, not IBM's).
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/CommLinkBackend.h"
#include "Host/SnusnuLink.h"
#include "Host/SnusnuProtocol.h"
#include "Host/WebSocketTransport.h"

#if defined(__linux__)
#include <unistd.h>
#endif

using namespace sim36;
using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

namespace {

Bytes ebcdic(const std::string& s)
{
    Bytes out;
    for (char c : s) {
        if (c >= 'A' && c <= 'I') out.push_back(static_cast<uint8_t>(0xC1 + (c - 'A')));
        else if (c >= 'J' && c <= 'R') out.push_back(static_cast<uint8_t>(0xD1 + (c - 'J')));
        else if (c >= 'S' && c <= 'Z') out.push_back(static_cast<uint8_t>(0xE2 + (c - 'S')));
        else if (c >= '0' && c <= '9') out.push_back(static_cast<uint8_t>(0xF0 + (c - '0')));
        else if (c == '.') out.push_back(0x4B);
        else if (c == ' ') out.push_back(0x40);
        else out.push_back(0x6F);
    }
    return out;
}

std::string hex(const Bytes& b, std::size_t limit = 24)
{
    std::string s;
    char buf[4];
    for (std::size_t i = 0; i < b.size() && i < limit; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", b[i]);
        s += buf;
    }
    if (b.size() > limit) s += "...";
    return s;
}

void append(Bytes& to, const Bytes& from) { to.insert(to.end(), from.begin(), from.end()); }
Bytes repeat(uint8_t v, std::size_t n) { return Bytes(n, v); }
Bytes fromHex(const char* h)
{
    Bytes out;
    for (std::size_t i = 0; h[i] && h[i + 1]; i += 2)
        out.push_back(static_cast<uint8_t>(std::stoi(std::string(h + i, 2), nullptr, 16)));
    return out;
}

// A format-3 XID for a primary APPN-less T2.1 station: fixed part, then the
// CP name, station name and product-set vectors.
Bytes xid3(const std::string& cp, bool proceeding, uint32_t node)
{
    Bytes x(29, 0);
    x[0] = 0x32;
    x[2] = static_cast<uint8_t>(node >> 24); x[3] = static_cast<uint8_t>(node >> 16);
    x[4] = static_cast<uint8_t>(node >> 8); x[5] = static_cast<uint8_t>(node);
    x[8] = 0xB0;
    x[9] = proceeding ? 0x84 : 0x88;
    x[16] = 1; x[17] = 1; x[18] = 0x0B;
    x[19] = 0x40 | 0x10;           // primary
    x[21] = 0x05; x[22] = 0xD8;    // 1496-byte BTU
    x[27] = 1;
    auto vector = [&x](uint8_t key, const Bytes& data) {
        x.push_back(key);
        x.push_back(static_cast<uint8_t>(data.size()));
        append(x, data);
    };
    Bytes cpv{0xF4};
    append(cpv, ebcdic(cp));
    vector(0x0E, cpv);
    Bytes station{0xF7};
    append(station, ebcdic("SIM36"));
    vector(0x0E, station);
    vector(0x10, {0x00, 0x0B, 0x11, 0x0C, 0x08, 0x06, 0xE2, 0xD5, 0xE4, 0xE2, 0xD5, 0xE4});
    x[1] = static_cast<uint8_t>(x.size());
    return x;
}

// An LU 6.2 BIND from PLU `plu` to the service LU, as the concentrator's
// test builds it; `mode` is SNASVCMG for the management session or blank.
Bytes bindRequest(const std::string& plu, const std::string& slu, bool management, uint8_t fqFill, uint8_t oaf)
{
    const Bytes p = ebcdic(plu), s = ebcdic(slu);
    Bytes ru = management
        ? Bytes{0x31, 0, 0x13, 7, 0xB0, 0xB0, 0x51, 0x33, 7, 0x87, 0x86, 0x86, 0x87, 7, 6, 2, 0, 0, 0, 0, 0, 0, 0, 0x94, 0x43, 0x40, 0}
        : Bytes{0x31, 0, 0x13, 7, 0xB0, 0xB0, 0x51, 0x33, 3, 0x83, 0xC7, 0xC7, 0x83, 3, 6, 2, 0, 0, 0, 0, 0, 0, 0, 0x94, 0x43, 0x40, 0};
    Bytes user{0, 9, 2};
    append(user, management ? ebcdic("SNASVCMG") : repeat(0x40, 8));
    append(user, {9, 3, 1});
    append(user, repeat(0, 7));
    user.push_back(static_cast<uint8_t>(1 + p.size()));
    user.push_back(4);
    append(user, p);
    append(user, {10, 0x13});
    append(user, repeat(0, 9));
    ru.push_back(static_cast<uint8_t>(p.size()));
    append(ru, p);
    ru.push_back(static_cast<uint8_t>(user.size()));
    append(ru, user);
    ru.push_back(0);
    ru.push_back(static_cast<uint8_t>(s.size()));
    append(ru, s);
    ru.push_back(0x60);
    ru.push_back(static_cast<uint8_t>(9 + p.size()));
    append(ru, repeat(fqFill, 8));
    ru.push_back(static_cast<uint8_t>(p.size()));
    append(ru, p);
    append(ru, {0x2C, 0x0A});
    append(ru, repeat(0, 10));
    Bytes piu{0x2F, 0, oaf, 2, 0, 0, 0x6B, 0x85, 0};
    append(piu, ru);
    return piu;
}

Bytes fqpcid(const std::string& plu, uint8_t fqFill)
{
    const Bytes p = ebcdic(plu);
    Bytes v{0x60, static_cast<uint8_t>(9 + p.size())};
    append(v, repeat(fqFill, 8));
    v.push_back(static_cast<uint8_t>(p.size()));
    append(v, p);
    return v;
}

// When the link rang the doorbell and when circuit events crossed the
// WebSocket, for --test-echoes; the doorbell also wakes the probe's waits.
struct Timing {
    std::mutex gate;
    std::condition_variable rang;
    bool pending = false;
    std::vector<Clock::time_point> rings, sent, received;

    void ring()
    {
        std::lock_guard<std::mutex> lock(gate);
        rings.push_back(Clock::now());
        pending = true;
        rang.notify_all();
    }
    void frame(const std::string& line)
    {
        if (line.find(" circuit_event,") == std::string::npos) return;
        const auto now = Clock::now();
        std::lock_guard<std::mutex> lock(gate);
        (line.find(": -> ") != std::string::npos ? sent : received).push_back(now);
    }
    void clear()
    {
        std::lock_guard<std::mutex> lock(gate);
        rings.clear();
        sent.clear();
        received.clear();
    }
    // Waits for the doorbell, at most `limit`.
    void wait(std::chrono::milliseconds limit)
    {
        std::unique_lock<std::mutex> lock(gate);
        rang.wait_for(lock, limit, [this] { return pending; });
        pending = false;
    }
};

// Context switches of every thread but the main one: the link's network
// thread, and any resolver thread libcurl starts.  -1 where unknown.
long long otherThreadSwitches()
{
#if defined(__linux__)
    long long total = 0;
    std::error_code ec;
    const std::string self = std::to_string(::getpid());
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        if (entry.path().filename().string() == self) continue;
        std::ifstream in(entry.path() / "status");
        std::string line;
        while (std::getline(in, line))
            if (line.rfind("voluntary_ctxt_switches:", 0) == 0 || line.rfind("nonvoluntary_ctxt_switches:", 0) == 0)
                total += std::atoll(line.substr(line.find(':') + 1).c_str());
    }
    return ec ? -1 : total;
#else
    return -1;
#endif
}

struct Probe {
    host::SnusnuLink& link;
    Timing& timing;
    int failures = 0;

    bool next(CommLinkEvent& e, std::chrono::seconds limit = std::chrono::seconds(15))
    {
        const auto deadline = Clock::now() + limit;
        while (Clock::now() < deadline) {
            if (link.pollEvent(e)) return true;
            timing.wait(std::chrono::milliseconds(100));
        }
        return false;
    }

    // Waits for an event of `kind`, reporting (and skipping) anything else.
    bool expect(CommLinkEventKind kind, CommLinkEvent& e, std::chrono::seconds limit = std::chrono::seconds(15))
    {
        const auto deadline = Clock::now() + limit;
        while (Clock::now() < deadline) {
            if (!next(e, std::chrono::seconds(1))) continue;
            if (e.kind == kind) return true;
            std::printf("probe: (event %s %s)\n", devices::commLinkEventName(e.kind), e.detail.c_str());
            if (e.kind == CommLinkEventKind::Disconnected || e.kind == CommLinkEventKind::CarrierLost ||
                e.kind == CommLinkEventKind::LineUnusable ||
                e.kind == CommLinkEventKind::PermanentError || e.kind == CommLinkEventKind::Timeout)
                return false;
        }
        std::printf("probe: timed out waiting for %s\n", devices::commLinkEventName(kind));
        return false;
    }

    bool check(bool ok, const std::string& what)
    {
        std::printf("probe: %-44s %s\n", what.c_str(), ok ? "ok" : "FAILED");
        if (!ok) ++failures;
        return ok;
    }

    Bytes piu()
    {
        CommLinkEvent e;
        if (!expect(CommLinkEventKind::PiuReceived, e)) return {};
        return e.data;
    }

    void send(const Bytes& p)
    {
        while (true) {
            const devices::CommLinkSend r = link.sendPiu(p);
            if (r == devices::CommLinkSend::Accepted) return;
            if (r != devices::CommLinkSend::Busy) {
                check(false, std::string("send PIU: ") + devices::commLinkSendName(r));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
};

[[noreturn]] void usage()
{
    std::fprintf(stderr,
                 "usage: sim36_snusnu_probe [--url URL] [--token env:NAME|file:PATH] --cp NETID.CP|CP "
                 "[--partner NETID.NAME] [--ca-file PATH] [--idle-seconds N] [--test-echoes N] [--node BBBIIIII] "
                 "[--settle-ms N]\n");
    std::exit(2);
}

}  // namespace

int main(int argc, char** argv)
{
    std::string url, tokenSource, cp, partner = "SNUSNU.PING", caFile;
    int idleSeconds = 0, testEchoes = 0, settleMs = 0;
    uint32_t node = 0xFFF23456;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) usage();
            return argv[++i];
        };
        if (a == "--url") url = value();
        else if (a == "--token") tokenSource = value();
        else if (a == "--cp") cp = value();
        else if (a == "--partner") partner = value();
        else if (a == "--ca-file") caFile = value();
        else if (a == "--idle-seconds") idleSeconds = std::atoi(value().c_str());
        else if (a == "--test-echoes") testEchoes = std::atoi(value().c_str());
        else if (a == "--settle-ms") settleMs = std::atoi(value().c_str());
        else if (a == "--node") {
            const std::string v = value();
            if (v.size() != 8 || v.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) usage();
            node = static_cast<uint32_t>(std::stoul(v, nullptr, 16));
        }
        else usage();
    }
    if (url.empty()) url = configuration::CommLineConfig::kDefaultSnusnuUrl;
    host::SnaName cpName, partnerName;
    // NETID.CP, or a bare CP name to be placed in the NETID the
    // concentrator assigns (learned from a first, short connection).
    const bool bareCp = cp.find('.') == std::string::npos;
    if ((bareCp ? !host::SnaName::parse("NETID." + cp, cpName) : !host::SnaName::parse(cp, cpName)) ||
        !host::SnaName::parse(partner, partnerName))
        usage();

    std::printf("probe: %s\n", host::curlVersionText().c_str());
    std::printf("probe: trust: %s\n", host::describePlatformTrust().c_str());

    Timing timing;
    auto makeLink = [&](const std::string& localCp) {
        host::SnusnuLinkSettings settings;
        settings.name = "probe";
        settings.url = url;
        settings.caFile = caFile;
        settings.softwareVersion = "probe";
        settings.protocol.partner = partnerName.qualified();
        settings.protocol.localCp = localCp;
        settings.credential = [tokenSource](std::string& token, std::string& error) {
            if (tokenSource.empty()) {
                token.clear();
                return true;
            }
            return host::readCredential(tokenSource, token, error);
        };
        auto link = std::make_unique<host::SnusnuLink>(settings);
        link->setLogSink([](const std::string& line) { std::printf("link: %s\n", line.c_str()); });
        link->setFrameSink([&timing](const std::string& line) { timing.frame(line); });
        link->setDoorbell([&timing] { timing.ring(); });
        link->enable();
        return link;
    };
    // The link retries by itself until the concentrator is listening.
    auto welcome = [](host::SnusnuLink& link) {
        CommLinkEvent ev;
        for (const auto until = Clock::now() + std::chrono::seconds(30); Clock::now() < until;) {
            if (!link.pollEvent(ev)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (ev.kind == CommLinkEventKind::LineReady) return true;
            if (ev.kind == CommLinkEventKind::PermanentError) {
                std::printf("probe: permanent error: %s\n", ev.detail.c_str());
                return false;
            }
        }
        return false;
    };

    if (bareCp) {
        std::unique_ptr<host::SnusnuLink> first = makeLink("");
        if (!welcome(*first)) return std::printf("probe: no welcome\n"), 1;
        const std::string identity = first->identity();
        const std::size_t at = identity.find(" NETID ");
        first->terminate();
        if (at == std::string::npos) return std::printf("probe: no NETID in the welcome\n"), 1;
        const std::string netid = identity.substr(at + 7, identity.find(' ', at + 7) - (at + 7));
        if (!host::SnaName::parse(netid + "." + cp, cpName)) return std::printf("probe: bad NETID %s\n", netid.c_str()), 1;
        std::printf("probe: the concentrator assigns NETID %s; using CP %s\n", netid.c_str(),
                    cpName.qualified().c_str());
    }
    std::unique_ptr<host::SnusnuLink> owned = makeLink(cpName.qualified());
    host::SnusnuLink& link = *owned;
    Probe probe{link, timing};
    CommLinkEvent e;
    if (!probe.check(welcome(link), "welcome received; line ready")) return 1;
    std::printf("probe: %s\n", link.identity().c_str());

    if (idleSeconds > 0) {
        // The connection must survive an idle spell longer than the 15 s
        // read deadline: pings keep it alive in both directions.
        std::printf("probe: idling %d s\n", idleSeconds);
        const auto from = Clock::now();
        const auto until = from + std::chrono::seconds(idleSeconds);
        const long long switchesBefore = otherThreadSwitches();
        bool dropped = false;
        while (Clock::now() < until) {
            if (link.pollEvent(e) && (e.kind == CommLinkEventKind::LineUnusable ||
                                      e.kind == CommLinkEventKind::PermanentError)) {
                dropped = true;
                std::printf("probe: dropped while idle: %s\n", e.detail.c_str());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        const long long switchesAfter = otherThreadSwitches();
        if (switchesBefore >= 0 && switchesAfter >= 0) {
            const double seconds = std::chrono::duration<double>(Clock::now() - from).count();
            std::printf("probe: idle: %lld network-thread wakeups in %.1f s (%.1f/s)\n", switchesAfter - switchesBefore,
                        seconds, static_cast<double>(switchesAfter - switchesBefore) / seconds);
        }
        probe.check(!dropped && link.status().lineReady, "connection survived the idle spell");
    }

    // Exchange identification as the primary station: a null XID, then our
    // XID3 in prenegotiation, then proceeding.
    link.sendXid({}, false, true);
    if (!probe.check(probe.expect(CommLinkEventKind::CircuitUp, e), "circuit to " + partnerName.qualified() + " open"))
        return 1;
    const char* const states[] = {"prenegotiation", "proceeding", "proceeding"};
    for (int round = 0; round < 3; ++round) {
        if (round > 0) link.sendXid(xid3(cpName.qualified(), round == 2, node), false, true);
        if (!probe.expect(CommLinkEventKind::XidReceived, e)) {
            probe.check(false, "XID response");
            return 1;
        }
        const host::Xid3Identity id = host::parseXid3(e.data);
        const uint8_t state = e.data.size() > 9 ? e.data[9] & 0x0C : 0xFF;
        probe.check(e.response && id.format3 && id.cp.qualified() == "SNUSNU.SVC" &&
                        state == (round == 0 ? 0x08 : 0x04),
                    std::string("XID3 response ") + std::to_string(round + 1) + " (" + id.cp.qualified() + ", " +
                        states[round] + ")");
    }
    if (testEchoes > 0) {
        // TEST round trips: the service echoes a TEST command until link
        // ready.  Outbound: sendTest() to the frame leaving; inbound: the
        // answering frame arriving to the doorbell; RTT: sendTest() to the
        // probe holding the TestReceived event.
        std::vector<long long> outbound, inbound, rtt, wire;
        for (int i = 0; i < testEchoes; ++i) {
            // The concentrator allows a circuit 32 TEST/XID events a second
            // (burst 64) and resets it beyond that: pace at 20 a second.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            timing.clear();
            const Bytes info = ebcdic("ECHO" + std::to_string(i));
            const auto t0 = Clock::now();
            link.sendTest(info, false, true);
            if (!probe.expect(CommLinkEventKind::TestReceived, e) || e.data != info) {
                probe.check(false, "TEST echo " + std::to_string(i));
                return 1;
            }
            const auto t4 = Clock::now();
            std::lock_guard<std::mutex> lock(timing.gate);
            if (timing.sent.empty() || timing.received.empty()) continue;
            const auto in = timing.received.front();
            auto ring = std::find_if(timing.rings.begin(), timing.rings.end(), [in](Clock::time_point r) { return r >= in; });
            if (ring == timing.rings.end()) continue;
            auto us = [](Clock::duration d) { return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(d).count()); };
            outbound.push_back(us(timing.sent.front() - t0));
            inbound.push_back(us(*ring - in));
            wire.push_back(us(in - timing.sent.front()));
            rtt.push_back(us(t4 - t0));
        }
        auto report = [](const char* what, std::vector<long long> v) {
            if (v.empty()) return;
            std::sort(v.begin(), v.end());
            long long sum = 0;
            for (long long x : v) sum += x;
            std::printf("probe: %-34s n=%zu min %lld us, median %lld us, mean %lld us, p90 %lld us, max %lld us\n", what,
                        v.size(), v.front(), v[v.size() / 2], sum / static_cast<long long>(v.size()),
                        v[v.size() * 9 / 10], v.back());
        };
        report("outbound (sendTest -> wire)", outbound);
        report("inbound (wire -> doorbell)", inbound);
        report("concentrator turnaround (wire)", wire);
        report("TEST round trip (probe)", rtt);
        probe.check(rtt.size() == static_cast<std::size_t>(testEchoes), std::to_string(testEchoes) + " TEST echoes timed");
    }
    if (settleMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(settleMs));
    if (!probe.check(link.contact(), "link ready sent")) return 1;

    // One APING conversation with the service.
    const std::string me = cpName.qualified();
    const std::string svc = partnerName.qualified();
    const Bytes mgmtBind = bindRequest(me, svc, true, 0x11, 1);
    probe.send(mgmtBind);
    Bytes r = probe.piu();
    if (!probe.check(r.size() >= 10 && r[6] == 0xEB && r[9] == 0x31, "management BIND response " + hex(r))) return 1;

    probe.send(fromHex("2e00010200010b91200c0502ff0003d000000206f100191210020000000000080004000400084040404040404040"));
    Bytes ipr = probe.piu();
    r = probe.piu();
    if (!probe.check(ipr == Bytes{0x2F, 0, 2, 1, 0, 0, 0x83, 1, 0} && r.size() >= 9 && r[6] == 3,
                     "CNOS accepted " + hex(r)))
        return 1;
    probe.send(fromHex("2e00010200024b910070"));
    ipr = probe.piu();
    r = probe.piu();
    if (!probe.check(r == Bytes{0x2E, 0, 2, 1, 0, 2, 0x4B, 0xB0, 0, 0x70}, "management BIS answered")) return 1;

    probe.send(bindRequest(me, svc, false, 0x22, 2));
    r = probe.piu();
    if (!probe.check(r.size() >= 10 && r[6] == 0xEB && r[9] == 0x31, "user BIND response " + hex(r))) return 1;
    Bytes unbind{0x2F, 0, 1, 2, 0, 0, 0x6B, 0x80, 0, 0x32, 1, 0, 0, 0, 0};
    append(unbind, fqpcid(me, 0x11));
    probe.send(unbind);
    r = probe.piu();
    if (!probe.check(r == Bytes{0x2F, 0, 2, 1, 0, 0, 0xEB, 0x80, 0, 0x32}, "management UNBIND response")) return 1;

    Bytes attach{0x2E, 0, 2, 2, 0, 1, 0x0A, 0x91, 0};
    Bytes fmh{0x2F, 5, 2, 0xFF, 0, 3, 0xD1, 0, 0x40, 6};
    append(fmh, ebcdic("APINGD"));
    fmh.resize(47, 0);
    append(attach, fmh);
    probe.send(attach);
    const Bytes grant = probe.piu();
    if (!probe.check(grant == Bytes{0x2F, 0, 2, 2, 0, 0, 0x83, 1, 0}, "Attach APINGD granted")) return 1;

    Bytes versionRequest{0x2E, 0, 2, 2, 0, 2, 1, 0x95, 0x20};
    append(versionRequest, fromHex("000f12ff01022b02d6e261f4f0f000"));
    probe.send(versionRequest);
    probe.piu();
    r = probe.piu();
    const Bytes wantVersion = fromHex("000e12ff01022b02534e55534e55");
    if (!probe.check(r.size() == 9 + wantVersion.size() && Bytes(r.begin() + 9, r.end()) == wantVersion,
                     "APINGD version exchange"))
        return 1;
    probe.send({0x2F, 0, 2, 2, 0, 0, 0x83, 1, 0, 0, 0, 6});

    const Bytes packet = fromHex("001412ff00000000000000000000000000000000");
    Bytes echo{0x2E, 0, 2, 2, 0, 3, 3, 0x91, 0x20};
    append(echo, packet);
    const auto sentAt = Clock::now();
    probe.send(echo);
    probe.piu();
    r = probe.piu();
    const auto rtt = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sentAt).count();
    if (!probe.check(r.size() == 9 + packet.size() && Bytes(r.begin() + 9, r.end()) == packet,
                     "APING echo of " + std::to_string(packet.size()) + " bytes, " + std::to_string(rtt / 1000) + "." +
                         std::to_string(rtt % 1000 / 100) + " ms"))
        return 1;

    Bytes noEcho{0x2E, 0, 2, 2, 0, 4, 3, 0xA1, 0};
    append(noEcho, fromHex("000812ff00000000000812ff00000000"));
    probe.send(noEcho);
    probe.piu();
    r = probe.piu();
    probe.check(r == Bytes{0x2E, 0, 2, 2, 0x80, 0, 0x83, 0xA0, 0}, "no-echo send acknowledged");
    probe.send({0x2E, 0, 2, 2, 0, 5, 0x4B, 0xA0, 1, 4, 0, 6});
    r = probe.piu();
    probe.check(r == Bytes{0x2E, 0, 2, 2, 0x80, 0, 0xCB, 0xA0, 0, 4}, "CONFIRM answered");
    probe.send({0x2E, 0, 2, 2, 0, 6, 0x4B, 0x91, 0, 0x70});
    probe.piu();
    r = probe.piu();
    probe.check(r == Bytes{0x2E, 0, 2, 2, 0, 3, 0x4B, 0xB0, 0, 0x70}, "user BIS answered");
    Bytes userUnbind{0x2F, 0, 2, 2, 0, 0, 0x6B, 0x80, 0, 0x32, 1, 0, 0, 0, 0};
    append(userUnbind, fqpcid(me, 0x22));
    probe.send(userUnbind);
    r = probe.piu();
    probe.check(r == Bytes{0x2F, 0, 2, 2, 0, 0, 0xEB, 0x80, 0, 0x32}, "user UNBIND response");

    const devices::CommLinkStatus st = link.status();
    std::printf("probe: PIUs sent %llu (%llu bytes), received %llu (%llu bytes)\n",
                static_cast<unsigned long long>(st.piusSent), static_cast<unsigned long long>(st.bytesSent),
                static_cast<unsigned long long>(st.piusReceived), static_cast<unsigned long long>(st.bytesReceived));
    link.disconnect();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    link.terminate();
    std::printf("probe: %s\n", probe.failures == 0 ? "APING complete" : "FAILED");
    return probe.failures == 0 ? 0 : 1;
}
