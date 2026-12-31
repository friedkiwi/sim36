// The snusnu communications link: wire encoding, the router protocol driven
// by a scripted concentrator, credit, reconnect epochs, credential handling,
// and the in-process fake link the line model tests use.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "Host/SnusnuWire.h"

#include "Configuration/EmulatorConfig.h"
#include "Devices/FakeCommLink.h"
#include "Host/HostFile.h"
#include "Host/SnusnuLink.h"
#include "Host/SnusnuProtocol.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"
#include "Monitor/Tracer.h"
#include "TraceFile.h"

using namespace sim36;
using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using devices::CommLinkSend;
using host::SnaName;
using host::SnusnuProtocol;
namespace wire = snusnu::control::v1;
using Clock = std::chrono::steady_clock;

namespace {

std::string bytes16(char fill) { return std::string(16, fill); }

wire::WsEnvelope decode(const std::string& b)
{
    wire::WsEnvelope e;
    REQUIRE(e.ParseFromString(b));
    return e;
}

std::string encode(const wire::WsEnvelope& e)
{
    std::string out;
    REQUIRE(e.SerializeToString(&out));
    return out;
}

std::string welcome(char routerFill = 'R', char epochFill = 'E', const std::string& netid = "QAALICE")
{
    wire::WsEnvelope e;
    wire::RouterWelcome* w = e.mutable_welcome();
    w->set_router_id(bytes16(routerFill));
    w->set_connection_epoch(bytes16(epochFill));
    w->set_max_message_bytes(65536);
    w->set_max_circuits(64);
    w->set_display_name("Alice V4R4");
    w->set_allowed_netid(netid);
    w->set_max_information_bytes(16384);
    w->set_max_circuit_window_bytes(1048576);
    return encode(e);
}

// The concentrator's own SNUSNU.SVC origin, as it advertises SNUSNU.PING.
std::string serviceRoutes(char epochFill = 'S')
{
    wire::WsEnvelope e;
    wire::OriginRouteSnapshot* o = e.mutable_origin_routes();
    o->set_router_id(bytes16('V'));
    wire::RouteSnapshot* s = o->mutable_snapshot();
    s->set_epoch(bytes16(epochFill));
    s->set_revision(1);
    wire::RouteExport* cp = s->add_routes();
    cp->set_id(1);
    cp->set_generation(1);
    cp->mutable_control_point()->set_netid("SNUSNU");
    cp->mutable_control_point()->set_name("SVC");
    wire::RouteExport* lu = s->add_routes();
    lu->set_id(2);
    lu->set_generation(1);
    lu->mutable_logical_unit()->mutable_lu()->set_netid("SNUSNU");
    lu->mutable_logical_unit()->mutable_lu()->set_name("PING");
    lu->mutable_logical_unit()->mutable_hosting_cp()->set_netid("SNUSNU");
    lu->mutable_logical_unit()->mutable_hosting_cp()->set_name("SVC");
    lu->mutable_logical_unit()->add_supported_types(wire::LU_TYPE_6_2);
    return encode(e);
}

// A format-3 XID naming NETID.CP, built the way the concentrator's tests
// build one: 29 fixed bytes, then the CP-name control vector.
std::vector<uint8_t> xid3(const std::string& netidCp)
{
    std::vector<uint8_t> x(29, 0);
    x[0] = 0x32;
    x[2] = 0xFF; x[3] = 0xF2; x[4] = 0x34; x[5] = 0x56;
    x[8] = 0xB0; x[9] = 0x88;
    x[19] = 0x50;
    x[21] = 0x05; x[22] = 0xD8; x[27] = 1;
    std::vector<uint8_t> name{0xF4};
    for (char c : netidCp) {
        if (c >= 'A' && c <= 'I') name.push_back(static_cast<uint8_t>(0xC1 + (c - 'A')));
        else if (c >= 'J' && c <= 'R') name.push_back(static_cast<uint8_t>(0xD1 + (c - 'J')));
        else if (c >= 'S' && c <= 'Z') name.push_back(static_cast<uint8_t>(0xE2 + (c - 'S')));
        else if (c >= '0' && c <= '9') name.push_back(static_cast<uint8_t>(0xF0 + (c - '0')));
        else if (c == '.') name.push_back(0x4B);
    }
    x.push_back(0x0E);
    x.push_back(static_cast<uint8_t>(name.size()));
    x.insert(x.end(), name.begin(), name.end());
    x[1] = static_cast<uint8_t>(x.size());
    return x;
}

std::vector<wire::WsEnvelope> out(SnusnuProtocol& p)
{
    std::vector<wire::WsEnvelope> v;
    for (const std::string& b : p.takeOutbound()) v.push_back(decode(b));
    return v;
}

std::vector<CommLinkEventKind> kinds(const std::vector<CommLinkEvent>& events)
{
    std::vector<CommLinkEventKind> k;
    for (const CommLinkEvent& e : events) k.push_back(e.kind);
    return k;
}

SnusnuProtocol makeProtocol(const std::string& partner = "SNUSNU.PING", const std::string& cp = "")
{
    host::SnusnuOptions o;
    o.partner = partner;
    o.localCp = cp;
    o.publishSettle = std::chrono::milliseconds(0);
    return SnusnuProtocol(o);
}

// Brings a protocol through welcome, the service routes and an accepted
// open, as the concentrator would.  Returns the circuit ID.
std::string openCircuit(SnusnuProtocol& p, Clock::time_point now, uint64_t peerAllowance = 1500)
{
    p.onConnected(now);
    p.onMessage(welcome(), now);
    p.onMessage(serviceRoutes(), now);
    out(p);
    p.takeEvents();
    REQUIRE(p.sendXid(xid3("QAALICE.S36"), false, true, now));
    uint64_t request = 0;
    for (const wire::WsEnvelope& e : out(p))
        if (e.has_open_request()) request = e.open_request().request_id();
    REQUIRE(request != 0);
    wire::WsEnvelope result;
    result.mutable_open_result()->set_request_id(request);
    result.mutable_open_result()->set_accepted(true);
    result.mutable_open_result()->set_circuit_id(bytes16('C'));
    result.mutable_open_result()->set_peer_receive_allowance_bytes(peerAllowance);
    p.onMessage(encode(result), now);
    std::vector<wire::WsEnvelope> flushed = out(p);
    REQUIRE(flushed.size() == 1);
    REQUIRE(flushed[0].circuit_event().has_type1());
    p.takeEvents();
    return bytes16('C');
}

std::string information(const std::string& circuit, const std::string& data)
{
    wire::WsEnvelope e;
    e.mutable_circuit_event()->set_circuit_id(circuit);
    e.mutable_circuit_event()->set_sna_information(data);
    return encode(e);
}

std::string credit(const std::string& circuit, uint64_t allowance)
{
    wire::WsEnvelope e;
    e.mutable_circuit_credit()->set_circuit_id(circuit);
    e.mutable_circuit_credit()->set_allowance_bytes(allowance);
    return encode(e);
}

}  // namespace

TEST_CASE("snusnu: envelopes round-trip as one protobuf message each")
{
    wire::WsEnvelope e;
    wire::CircuitEvent* ce = e.mutable_circuit_event();
    ce->set_circuit_id(bytes16('C'));
    wire::DlcType1* t = ce->mutable_type1();
    t->set_kind(wire::TYPE1_KIND_XID);
    t->set_response(true);
    t->set_poll_final(true);
    t->set_dsap(4);
    t->set_ssap(4);
    const std::vector<uint8_t> x = xid3("QAALICE.S36");
    t->set_information(std::string(x.begin(), x.end()));
    const wire::WsEnvelope back = decode(encode(e));
    CHECK(back.body_case() == wire::WsEnvelope::kCircuitEvent);
    CHECK(back.circuit_event().type1().kind() == wire::TYPE1_KIND_XID);
    CHECK(back.circuit_event().type1().response());
    CHECK(back.circuit_event().type1().information() == std::string(x.begin(), x.end()));

    // An unknown body (a later version's message) decodes to an empty
    // oneof and is ignored, not an error.
    std::string unknown = encode(decode(welcome()));
    SnusnuProtocol p = makeProtocol();
    p.onConnected(Clock::now());
    p.onMessage(unknown, Clock::now());
    std::string future;
    future.push_back(static_cast<char>(0x9A));   // field 99, length-delimited
    future.push_back(static_cast<char>(0x06));
    future.push_back(0);
    p.onMessage(future, Clock::now());
    std::string why;
    CHECK_FALSE(p.takeFatal(why));
}

TEST_CASE("snusnu: SNA names, XID3 CP names and route IDs")
{
    SnaName n;
    CHECK(SnaName::parse("qaalice.s36", n));
    CHECK(n.qualified() == "QAALICE.S36");
    CHECK_FALSE(SnaName::parse("QAALICE", n));
    CHECK_FALSE(SnaName::parse("1NET.CP", n));
    CHECK_FALSE(SnaName::parse("NET.TOOLONGNAME", n));
    CHECK_FALSE(SnaName::parse("NET.C P", n));

    const host::Xid3Identity id = host::parseXid3(xid3("QAALICE.S36"));
    CHECK(id.format3);
    CHECK(id.cp.qualified() == "QAALICE.S36");
    CHECK(host::parseXid3({}).cp.empty());
    CHECK(host::parseXid3({0x32, 5, 0, 0, 0}).cp.empty());

    const SnaName cp{"QAALICE", "SNAA"};
    const uint64_t cpId = SnusnuProtocol::cpRouteId(cp);
    const uint64_t luId = SnusnuProtocol::luRouteId(cp, cp);
    CHECK(cpId != 0);
    CHECK(luId != 0);
    CHECK(cpId != luId);
    CHECK((cpId >> 63) == 0);
    CHECK((luId >> 63) == 0);
    CHECK(SnusnuProtocol::cpRouteId(cp) == cpId);
}

TEST_CASE("snusnu: welcome, route snapshot, circuit, XID, link ready, PIU and close")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    p.onConnected(now);
    CHECK(out(p).empty());

    // Welcome: the line becomes usable and publishes the configured CP as a
    // CP route and as an LU 6.2 location, revision 1, echoing the epoch.
    p.onMessage(welcome(), now);
    CHECK(kinds(p.takeEvents()) == std::vector<CommLinkEventKind>{CommLinkEventKind::LineReady});
    std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].has_publish_routes());
    const wire::RouteSnapshot& snap = sent[0].publish_routes();
    CHECK(snap.epoch() == bytes16('E'));
    CHECK(snap.revision() == 1);
    REQUIRE(snap.routes_size() == 2);
    CHECK(snap.routes(0).control_point().netid() == "QAALICE");
    CHECK(snap.routes(0).control_point().name() == "S36");
    CHECK(snap.routes(1).logical_unit().lu().name() == "S36");
    CHECK(snap.routes(1).logical_unit().hosting_cp().name() == "S36");
    REQUIRE(snap.routes(1).logical_unit().supported_types_size() == 1);
    CHECK(snap.routes(1).logical_unit().supported_types(0) == wire::LU_TYPE_6_2);
    // The S/36 takes only native circuits: the CP route and its LU routes
    // all say so.
    CHECK(snap.routes(0).native_only());
    CHECK(snap.routes(1).native_only());
    const uint64_t sourceLu = snap.routes(1).id();

    // The concentrator's route snapshot is accepted into the directory.
    p.onMessage(serviceRoutes(), now);
    CHECK(out(p).empty());

    // The guest's first XID command opens a v2 native circuit to the partner
    // with the S/36's LU route as its source; the XID waits for the circuit.
    const std::vector<uint8_t> x = xid3("QAALICE.S36");
    CHECK(p.sendXid(x, false, true, now));
    sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].has_open_request());
    const wire::OpenRequest& open = sent[0].open_request();
    CHECK(open.target().router_id() == bytes16('V'));
    CHECK(open.target().route_id() == 2);
    CHECK(open.source_route().router_id() == bytes16('R'));
    CHECK(open.source_route().epoch() == bytes16('E'));
    CHECK(open.source_route().route_id() == sourceLu);
    CHECK(open.profile() == wire::CIRCUIT_PROFILE_NATIVE_DLC);
    CHECK(open.receive_allowance_bytes() == 16384);

    wire::WsEnvelope result;
    result.mutable_open_result()->set_request_id(open.request_id());
    result.mutable_open_result()->set_accepted(true);
    result.mutable_open_result()->set_circuit_id(bytes16('C'));
    result.mutable_open_result()->set_peer_receive_allowance_bytes(1500);
    p.onMessage(encode(result), now);
    CHECK(kinds(p.takeEvents()) == std::vector<CommLinkEventKind>{CommLinkEventKind::CircuitUp});
    sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].circuit_event().has_type1());
    CHECK(sent[0].circuit_event().circuit_id() == bytes16('C'));
    CHECK(sent[0].circuit_event().type1().kind() == wire::TYPE1_KIND_XID);
    CHECK_FALSE(sent[0].circuit_event().type1().response());
    CHECK(sent[0].circuit_event().type1().poll_final());
    CHECK(sent[0].circuit_event().type1().dsap() == 4);
    CHECK(sent[0].circuit_event().type1().information() == std::string(x.begin(), x.end()));

    // The partner's XID response reaches the line.
    wire::WsEnvelope reply;
    reply.mutable_circuit_event()->set_circuit_id(bytes16('C'));
    reply.mutable_circuit_event()->mutable_type1()->set_kind(wire::TYPE1_KIND_XID);
    reply.mutable_circuit_event()->mutable_type1()->set_response(true);
    reply.mutable_circuit_event()->mutable_type1()->set_information("xid-of-partner");
    p.onMessage(encode(reply), now);
    std::vector<CommLinkEvent> ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::XidReceived);
    CHECK(ev[0].response);
    CHECK(std::string(ev[0].data.begin(), ev[0].data.end()) == "xid-of-partner");

    // Contact: the local link is up.
    CHECK(p.contact());
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].circuit_event().has_link_ready());

    // A PIU out, within the partner's 1500-byte allowance.
    const std::vector<uint8_t> piu(100, 0x2D);
    CHECK(p.sendPiu(piu) == CommLinkSend::Accepted);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].circuit_event().sna_information().size() == 100);
    CHECK(p.sentBytes() == 100);

    // A PIU in, then the line consumes it: the credit returns exactly that.
    p.onMessage(information(bytes16('C'), std::string(40, 'x')), now);
    ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::PiuReceived);
    CHECK(ev[0].data.size() == 40);
    p.consumed(40);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].circuit_credit().allowance_bytes() == 16384 + 40);

    // The partner closes: the line hears Disconnected, and later messages
    // for that circuit are ignored.
    wire::WsEnvelope close;
    close.mutable_circuit_close()->set_circuit_id(bytes16('C'));
    p.onMessage(encode(close), now);
    ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::Disconnected);
    CHECK_FALSE(p.circuitOpen());
    p.onMessage(information(bytes16('C'), "late"), now);
    CHECK(p.takeEvents().empty());
    CHECK(p.sendPiu(piu) == CommLinkSend::NoCircuit);
    std::string why;
    CHECK_FALSE(p.takeFatal(why));
}

TEST_CASE("snusnu: every published route, registered LUs included, is native-only")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("", "QAALICE.S36");
    p.onConnected(now);
    p.onMessage(welcome(), now);
    std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].publish_routes().routes_size() == 2);
    for (const wire::RouteExport& r : sent[0].publish_routes().routes()) CHECK(r.native_only());
    // The field survives the wire: an older reader keeps it as an unknown
    // field, a current one reads it back.
    wire::WsEnvelope again;
    REQUIRE(again.ParseFromString(encode(sent[0])));
    CHECK(again.publish_routes().routes(0).native_only());
}

namespace {

// The partner's XID3 as the line receives it through an open circuit.
std::vector<uint8_t> receivedXid(SnusnuProtocol& p, const std::vector<uint8_t>& info, Clock::time_point now)
{
    wire::WsEnvelope e;
    e.mutable_circuit_event()->set_circuit_id(bytes16('C'));
    e.mutable_circuit_event()->mutable_type1()->set_kind(wire::TYPE1_KIND_XID);
    e.mutable_circuit_event()->mutable_type1()->set_poll_final(true);
    e.mutable_circuit_event()->mutable_type1()->set_information(std::string(info.begin(), info.end()));
    p.onMessage(encode(e), now);
    std::vector<CommLinkEvent> ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    REQUIRE(ev[0].kind == CommLinkEventKind::XidReceived);
    return ev[0].data;
}

// SSP 7.5 APPC's own XID3 on a primary SDLC line (the syspass_research note
// comms/appn-vs-len-on-the-wire-2026-12-17.md, decoded field by field
// there; protocol field values, no program bytes): NRM, max BTU 265,
// window 7, product set ID vector, no CP name.
std::vector<uint8_t> s36Xid3()
{
    return {0x32, 0x33, 0x03, 0xE0, 0x5D, 0x01, 0x00, 0x00, 0xA0, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x01, 0x0B, 0x10, 0x00, 0x01, 0x09, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x10, 0x14, 0x00, 0x13, 0x11,
            0x01, 0x10, 0x00, 0x10, 0xF5, 0xF3, 0xF6, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF5, 0xF9, 0xF0, 0xD4, 0xC7};
}

}  // namespace

TEST_CASE("snusnu: a relayed XID3's link fields are rewritten for the SDLC line")
{
    const Clock::time_point now = Clock::now();

    SUBCASE("an LLC2 partner's ABM XID3: ABM cleared, BTU and window clamped, nothing else changed")
    {
        SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
        const std::string circuit = openCircuit(p, now);
        CHECK(circuit == bytes16('C'));
        // An IBM i-style XID3 on an ABM LLC2 link: ABM on, negotiable role,
        // TWS; max BTU 32000 (beyond the circuit's 16384) and window 127
        // (modulo 128), with the reserved bits of bytes 21 and 27 as sent.
        std::vector<uint8_t> x = xid3("QAALICE.IBMI");
        x[9] = 0x84;              // exchange state: negotiation proceeding
        x[17] = 0x01; x[18] = 0x0B;
        x[19] = 0x71;             // ABM, negotiable, TWS
        x[21] = 0x7D; x[22] = 0x00;   // 32000
        x[27] = 0x7F;
        const std::vector<uint8_t> got = receivedXid(p, x, now);
        REQUIRE(got.size() == x.size());
        CHECK(got[19] == 0x31);                         // ABM off; role and TWS kept
        CHECK(((got[21] << 8) | got[22]) == 16384);     // the welcome's max information
        CHECK(got[27] == 0x07);
        for (std::size_t i = 0; i < x.size(); ++i)
            if (i != 19 && i != 21 && i != 22 && i != 27) CHECK_MESSAGE(got[i] == x[i], "byte ", i);
        CHECK(host::parseXid3(got).cp.qualified() == "QAALICE.IBMI");

        // The router's own LLC2 values (1496, window 1) fit: only ABM changes.
        x[21] = 0x05; x[22] = 0xD8; x[27] = 0x01;
        std::vector<uint8_t> want = x;
        want[19] = 0x31;
        CHECK(receivedXid(p, x, now) == want);

        // Reserved bit 0 of byte 27 is kept; a BTU with the undefined format
        // flag is left as sent.
        x[21] = 0x85; x[22] = 0x00; x[27] = 0x8C;
        want = x;
        want[19] = 0x31;
        want[27] = 0x87;
        CHECK(receivedXid(p, x, now) == want);
    }

    SUBCASE("another S/36's XID3 crosses byte for byte")
    {
        SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
        openCircuit(p, now);
        const std::vector<uint8_t> x = s36Xid3();
        REQUIRE(x.size() == 0x33);
        CHECK(receivedXid(p, x, now) == x);
        std::vector<uint8_t> secondary = x;
        secondary[19] = 0x00;
        CHECK(receivedXid(p, secondary, now) == secondary);
    }

    SUBCASE("the cap is the circuit's information limit from the welcome")
    {
        std::vector<uint8_t> x = s36Xid3();
        x[21] = 0x10; x[22] = 0x09;   // 4105
        std::vector<uint8_t> y = x;
        CHECK_FALSE(host::adaptXid3ForSdlc(y, 16384).changed());
        CHECK(y == x);
        const host::Xid3LinkRewrite r = host::adaptXid3ForSdlc(y, 1496);
        CHECK(r.changed());
        CHECK_FALSE(r.abmCleared);
        CHECK(r.maxBtuFrom == 4105);
        CHECK(r.maxBtuTo == 1496);
        CHECK(((y[21] << 8) | y[22]) == 1496);
    }

    SUBCASE("null, short, malformed and other-format XIDs pass unchanged")
    {
        const std::vector<std::vector<uint8_t>> cases{
            {},
            {0x32, 0x05, 0x00, 0x00, 0x00},
            [] { std::vector<uint8_t> v = s36Xid3(); v[1] = 0x20; v[19] = 0x50; v[27] = 0x7F; return v; }(),
            [] { std::vector<uint8_t> v = s36Xid3(); v[0] = 0x12; v[19] = 0x50; return v; }(),
            [] { std::vector<uint8_t> v = s36Xid3(); v[17] = 0x02; v[19] = 0x50; return v; }(),
        };
        for (const std::vector<uint8_t>& c : cases) {
            std::vector<uint8_t> v = c;
            CHECK_FALSE(host::adaptXid3ForSdlc(v, 16384).changed());
            CHECK(v == c);
        }
        // A TEST field is never treated as an XID.
        SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
        openCircuit(p, now);
        std::vector<uint8_t> x = xid3("QAALICE.IBMI");
        x[19] = 0x71;
        x[27] = 0x7F;
        wire::WsEnvelope e;
        e.mutable_circuit_event()->set_circuit_id(bytes16('C'));
        e.mutable_circuit_event()->mutable_type1()->set_kind(wire::TYPE1_KIND_TEST);
        e.mutable_circuit_event()->mutable_type1()->set_information(std::string(x.begin(), x.end()));
        p.onMessage(encode(e), now);
        std::vector<CommLinkEvent> ev = p.takeEvents();
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == CommLinkEventKind::TestReceived);
        CHECK(ev[0].data == x);
    }
}

TEST_CASE("snusnu: a CP configured by name alone joins the assigned NETID")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.PING", "sim36");
    CHECK(p.localCp().empty());   // the NETID is not known before the welcome
    p.onConnected(now);
    p.onMessage(welcome(), now);
    const std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].publish_routes().routes_size() >= 1);
    CHECK(sent[0].publish_routes().routes(0).control_point().netid() == "QAALICE");
    CHECK(sent[0].publish_routes().routes(0).control_point().name() == "SIM36");
    CHECK(p.localCp().qualified() == "QAALICE.SIM36");

    // An invalid name is ignored, as an invalid NETID.NAME is.
    SnusnuProtocol q = makeProtocol("SNUSNU.PING", "TOOLONGNAME");
    CHECK(q.localCp().empty());
}

TEST_CASE("snusnu: the guest's XID3 names the published CP")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.PING");
    p.onConnected(now);
    p.onMessage(welcome(), now);
    std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].publish_routes().routes_size() == 0);   // nothing known yet
    p.onMessage(serviceRoutes(), now);
    CHECK(p.sendXid(xid3("QAALICE.GUESTCP"), false, true, now));
    sent = out(p);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].publish_routes().revision() == 2);
    CHECK(sent[0].publish_routes().routes(0).control_point().name() == "GUESTCP");
    CHECK(sent[1].has_open_request());
    CHECK(p.localCp().qualified() == "QAALICE.GUESTCP");

    // A CP outside the assigned NETID is never published.
    SnusnuProtocol q = makeProtocol("SNUSNU.PING");
    q.onConnected(now);
    q.onMessage(welcome(), now);
    out(q);
    q.sendXid(xid3("OTHER.CP"), false, true, now);
    for (const wire::WsEnvelope& e : out(q))
        if (e.has_publish_routes()) CHECK(e.publish_routes().routes_size() == 0);
    // ... and without a source route the XID cannot open a circuit.
    q.onMessage(serviceRoutes(), now);
    std::vector<CommLinkEvent> ev = q.takeEvents();
    bool timedOut = false;
    for (const CommLinkEvent& e : ev) timedOut |= e.kind == CommLinkEventKind::Timeout;
    CHECK(timedOut);
}

TEST_CASE("snusnu: the status says whether the local CP was autodetected")
{
    const Clock::time_point now = Clock::now();
    const auto statusAfter = [&](const std::string& configured, const std::string& guestCp) {
        SnusnuProtocol p = makeProtocol("SNUSNU.PING", configured);
        p.onConnected(now);
        p.onMessage(welcome(), now);
        if (!guestCp.empty()) p.sendXid(xid3(guestCp), false, true, now);
        return p.status();
    };
    // Neither set nor learned: no CP.
    devices::CommLinkStatus s = statusAfter("", "");
    CHECK(s.localCp.empty());
    CHECK_FALSE(s.localCpAutodetected);
    CHECK(s.describeNames().empty());
    // Learned from the guest.
    s = statusAfter("", "QAALICE.S36");
    CHECK(s.localCpAutodetected);
    CHECK(s.describeNames() == ", CP QAALICE.S36 (autodetected)");
    // Set by hand, also when the guest then names the same CP.
    CHECK(statusAfter("QAALICE.S36", "").describeNames() == ", CP QAALICE.S36");
    CHECK(statusAfter("QAALICE.S36", "QAALICE.S36").describeNames() == ", CP QAALICE.S36");
    CHECK(statusAfter("s36", "QAALICE.S36").describeNames() == ", CP QAALICE.S36");
    // The guest names another CP, which is then the one in use.
    CHECK(statusAfter("QAALICE.OTHER", "QAALICE.S36").describeNames() == ", CP QAALICE.S36 (autodetected)");
}

TEST_CASE("snusnu: the default partner is called on the guest's XID command only")
{
    const Clock::time_point now = Clock::now();
    const auto opens = [&](const std::string& setting, bool response) {
        configuration::CommLineConfig line;
        line.snusnuPartner = setting;
        host::SnusnuOptions o = host::snusnuSettingsFor(line, "t").protocol;
        o.publishSettle = std::chrono::milliseconds(0);
        SnusnuProtocol p(o);
        p.onConnected(now);
        p.onMessage(welcome(), now);
        p.onMessage(serviceRoutes(), now);
        const auto openRequests = [&] {
            int n = 0;
            for (const wire::WsEnvelope& e : out(p)) n += e.has_open_request() ? 1 : 0;
            return n;
        };
        CHECK(openRequests() == 0);   // the link alone calls nobody
        p.sendXid(xid3("QAALICE.S36"), response, true, now);
        return openRequests();
    };
    CHECK(opens("", false) == 1);
    CHECK(opens("", true) == 0);
    CHECK(opens("none", false) == 0);
    CHECK(opens("SNUSNU.PING", false) == 1);
}

TEST_CASE("snusnu: an open is held until a changed snapshot has settled")
{
    host::SnusnuOptions o;
    o.partner = "SNUSNU.PING";
    o.publishSettle = std::chrono::milliseconds(1100);
    SnusnuProtocol p(o);
    const Clock::time_point t0 = Clock::now();
    p.onConnected(t0);
    CHECK(p.nextTimer() == Clock::time_point::max());
    p.onMessage(welcome(), t0);
    p.onMessage(serviceRoutes(), t0);
    out(p);
    CHECK(p.nextTimer() == Clock::time_point::max());
    p.sendXid(xid3("QAALICE.S36"), false, true, t0 + std::chrono::milliseconds(100));
    std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].has_publish_routes());
    // The link sleeps until the snapshot has settled, and no longer.
    CHECK(p.nextTimer() == t0 + std::chrono::milliseconds(1200));
    p.tick(t0 + std::chrono::milliseconds(600));
    CHECK(out(p).empty());
    CHECK(p.nextTimer() == t0 + std::chrono::milliseconds(1200));
    p.tick(t0 + std::chrono::milliseconds(1300));
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].has_open_request());
    CHECK(p.nextTimer() == Clock::time_point::max());
}

TEST_CASE("snusnu: credit gates information in both directions")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    const std::string c = openCircuit(p, now, 250);

    // Out: 250 bytes of allowance.  The second 200-byte PIU waits.
    const std::vector<uint8_t> piu(200, 1);
    CHECK(p.sendPiu(piu) == CommLinkSend::Accepted);
    CHECK(p.sendPiu(piu) == CommLinkSend::Accepted);
    std::vector<wire::WsEnvelope> sent = out(p);
    CHECK(sent.size() == 1);
    CHECK(p.sentBytes() == 200);
    CHECK(p.queuedSendBytes() == 200);
    CHECK(p.takeDrainedBytes() == 200);
    // A repeated grant changes nothing.
    p.onMessage(credit(c, 250), now);
    CHECK(out(p).empty());
    // The partner consumed the first: allowance 450 releases the second.
    p.onMessage(credit(c, 450), now);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(p.sentBytes() == 400);
    CHECK(p.queuedSendBytes() == 0);
    CHECK(p.takeDrainedBytes() == 200);

    // The bounded send queue refuses rather than grows.
    CHECK(p.sendPiu(std::vector<uint8_t>(16384, 2)) == CommLinkSend::Accepted);
    CHECK(p.sendPiu(std::vector<uint8_t>(16385, 2)) == CommLinkSend::Invalid);
    for (int i = 0; i < 3; ++i) p.sendPiu(std::vector<uint8_t>(16384, 2));
    CHECK(p.sendPiu(std::vector<uint8_t>(16384, 2)) == CommLinkSend::Busy);
    out(p);

    // A credit that goes backwards resets the circuit with CREDIT.
    p.onMessage(credit(c, 300), now);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].has_circuit_reset());
    CHECK(sent[0].circuit_reset().reason() == wire::RESET_REASON_CREDIT);
    std::vector<CommLinkEvent> ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::Disconnected);
    CHECK(p.queuedSendBytes() == 0);

    // In: the partner may not exceed our allowance.
    SnusnuProtocol q = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    const std::string d = openCircuit(q, now);
    q.onMessage(information(d, std::string(16000, 'a')), now);
    CHECK(q.takeEvents().size() == 1);
    q.onMessage(information(d, std::string(1000, 'b')), now);   // 17000 > 16384
    sent = out(q);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].circuit_reset().reason() == wire::RESET_REASON_CREDIT);
    ev = q.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::Disconnected);

    // Consumption restores exactly what was consumed, so the window never
    // exceeds the initial allowance.
    SnusnuProtocol r = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    const std::string e = openCircuit(r, now);
    r.onMessage(information(e, std::string(10000, 'a')), now);
    r.onMessage(information(e, std::string(6384, 'a')), now);
    CHECK(r.takeEvents().size() == 2);
    r.consumed(10000);
    sent = out(r);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].circuit_credit().allowance_bytes() == 26384);
    CHECK(r.receiveAllowance() - r.receivedBytes() == 10000);
}

TEST_CASE("snusnu: a reconnect starts a new epoch and never resumes a circuit")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    const std::string c = openCircuit(p, now);
    CHECK(p.revision() == 1);

    // A lost connection drops the line under the circuit: CarrierLost, not
    // a partner's disconnect.
    p.onDisconnected("network unreachable");
    std::vector<CommLinkEvent> ev = p.takeEvents();
    CHECK(kinds(ev) == std::vector<CommLinkEventKind>{CommLinkEventKind::CarrierLost, CommLinkEventKind::LineUnusable});
    CHECK_FALSE(p.circuitOpen());
    CHECK_FALSE(p.welcomed());

    // New connection, new epoch: the snapshot starts at revision 1 again and
    // echoes the new epoch.
    p.onConnected(now);
    p.onMessage(welcome('R', 'F'), now);
    std::vector<wire::WsEnvelope> sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].publish_routes().epoch() == bytes16('F'));
    CHECK(sent[0].publish_routes().revision() == 1);
    p.takeEvents();

    // Messages for the old circuit are ignored, not resumed.
    p.onMessage(information(c, "old"), now);
    CHECK(p.takeEvents().empty());
    CHECK(out(p).empty());

    // An open naming the old epoch is refused; one naming the new one is
    // accepted.
    wire::WsEnvelope incoming;
    wire::IncomingOpen* in = incoming.mutable_incoming_open();
    in->set_circuit_id(bytes16('D'));
    in->set_source_router_id(bytes16('B'));
    in->mutable_target()->set_router_id(bytes16('R'));
    in->mutable_target()->set_epoch(bytes16('E'));
    in->mutable_target()->set_route_id(SnusnuProtocol::cpRouteId(SnaName{"QAALICE", "S36"}));
    in->mutable_target()->set_route_generation(1);
    in->set_source_receive_allowance_bytes(4096);
    p.onMessage(encode(incoming), now);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK_FALSE(sent[0].open_decision().accept());
    CHECK(sent[0].open_decision().reason() == wire::OPEN_FAILURE_ROUTE_GONE);

    in->mutable_target()->set_epoch(bytes16('F'));
    p.onMessage(encode(incoming), now);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].open_decision().accept());
    CHECK(sent[0].open_decision().receive_allowance_bytes() == 16384);

    // Events before OpenReady are ignored; a contact and a response XID wait
    // for it and go out once it arrives.
    p.onMessage(information(bytes16('D'), "early"), now);
    CHECK(p.takeEvents().empty());
    CHECK(p.contact());
    CHECK(p.sendXid({}, true, true, now));
    CHECK(out(p).empty());
    wire::WsEnvelope ready;
    ready.mutable_open_ready()->set_circuit_id(bytes16('D'));
    p.onMessage(encode(ready), now);
    CHECK(kinds(p.takeEvents()) == std::vector<CommLinkEventKind>{CommLinkEventKind::CircuitUp});
    sent = out(p);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].circuit_event().has_type1());
    CHECK(sent[0].circuit_event().type1().response());
    CHECK(sent[1].circuit_event().has_link_ready());

    // A second open while the circuit is up is refused as busy.
    in->set_circuit_id(bytes16('G'));
    p.onMessage(encode(incoming), now);
    sent = out(p);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].open_decision().reason() == wire::OPEN_FAILURE_BUSY);
}

// How a circuit ends decides what the guest is shown.  The partner closing
// it is a disconnect (DISC or RD on the line); the partner's link going
// (its station, its router's link, its route) is a carrier loss, which
// the line shows as silence; a reset for a protocol, credit or queue
// fault is a disconnect.
TEST_CASE("snusnu: a circuit that ends without the partner ending it is a carrier loss")
{
    const Clock::time_point now = Clock::now();
    struct Case {
        int reset;   // -1 for a close
        CommLinkEventKind kind;
    };
    const Case cases[] = {
        {-1, CommLinkEventKind::Disconnected},
        {wire::RESET_REASON_LOCAL_LINK, CommLinkEventKind::CarrierLost},
        {wire::RESET_REASON_REMOTE_LINK, CommLinkEventKind::CarrierLost},
        {wire::RESET_REASON_ROUTE_GONE, CommLinkEventKind::CarrierLost},
        {wire::RESET_REASON_PROTOCOL, CommLinkEventKind::Disconnected},
        {wire::RESET_REASON_IDLE, CommLinkEventKind::Disconnected},
        {wire::RESET_REASON_UNSPECIFIED, CommLinkEventKind::Disconnected},
    };
    for (const Case& c : cases) {
        CAPTURE(c.reset);
        SnusnuProtocol p = makeProtocol("SNUSNU.PING", "QAALICE.S36");
        const std::string id = openCircuit(p, now);
        wire::WsEnvelope end;
        if (c.reset < 0) {
            end.mutable_circuit_close()->set_circuit_id(id);
        } else {
            end.mutable_circuit_reset()->set_circuit_id(id);
            end.mutable_circuit_reset()->set_reason(static_cast<wire::ResetReason>(c.reset));
        }
        p.onMessage(encode(end), now);
        CHECK(kinds(p.takeEvents()) == std::vector<CommLinkEventKind>{c.kind});
        CHECK_FALSE(p.circuitOpen());
        CHECK(p.welcomed());
    }
}

TEST_CASE("snusnu: a refused or unroutable open is a timeout to the guest")
{
    const Clock::time_point now = Clock::now();
    SnusnuProtocol p = makeProtocol("SNUSNU.NOWHERE", "QAALICE.S36");
    p.onConnected(now);
    p.onMessage(welcome(), now);
    p.onMessage(serviceRoutes(), now);
    out(p);
    p.takeEvents();
    p.sendXid({}, false, true, now);
    Clock::time_point t = now;
    for (int i = 0; i < 10; ++i) {
        t += std::chrono::seconds(10);
        p.tick(t);
    }
    std::vector<CommLinkEvent> ev = p.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::Timeout);
    CHECK(ev[0].detail.find("SNUSNU.NOWHERE") != std::string::npos);

    SnusnuProtocol q = makeProtocol("SNUSNU.PING", "QAALICE.S36");
    q.onConnected(now);
    q.onMessage(welcome(), now);
    q.onMessage(serviceRoutes(), now);
    out(q);
    q.takeEvents();
    q.sendXid({}, false, true, now);
    std::vector<wire::WsEnvelope> sent = out(q);
    REQUIRE(sent.size() == 1);
    wire::WsEnvelope refused;
    refused.mutable_open_result()->set_request_id(sent[0].open_request().request_id());
    refused.mutable_open_result()->set_accepted(false);
    refused.mutable_open_result()->set_reason(wire::OPEN_FAILURE_UNSUPPORTED);
    q.onMessage(encode(refused), now);
    ev = q.takeEvents();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == CommLinkEventKind::Timeout);
}

TEST_CASE("snusnu: protocol violations close the connection")
{
    const Clock::time_point now = Clock::now();
    std::string why;
    SnusnuProtocol p = makeProtocol();
    p.onConnected(now);
    p.onMessage(serviceRoutes(), now);   // before the welcome
    CHECK(p.takeFatal(why));

    SnusnuProtocol q = makeProtocol();
    q.onConnected(now);
    q.onMessage("\xff\xff\xff", now);
    CHECK(q.takeFatal(why));

    SnusnuProtocol r = makeProtocol();
    r.onConnected(now);
    wire::WsEnvelope bad;
    bad.mutable_welcome()->set_router_id("short");
    r.onMessage(encode(bad), now);
    CHECK(r.takeFatal(why));
}

// ---------------------------------------------------------------------------
// The link and its credential

namespace {

// A scripted concentrator end of a WebSocket.
struct ScriptedServer {
    std::mutex gate;
    std::condition_variable changed;
    std::deque<std::string> toClient;
    std::vector<std::string> fromClient;
    std::vector<std::string> bearers;
    std::vector<std::vector<std::pair<std::string, std::string>>> headers;
    std::deque<host::WebSocketTransport::Result> connectResults;
    int closeCode = 0;
    bool closeNow = false;
    int connects = 0;
    // What the link's network thread did: receive() calls, the waits it
    // asked for, interrupts, and pings.  Answering pings refreshes the
    // read deadline, as a Pong would.
    int receives = 0;
    int interrupts = 0;
    int pings = 0;
    bool pongs = true;
    std::chrono::milliseconds lastWait{-1};

    void push(const std::string& m)
    {
        std::lock_guard<std::mutex> lock(gate);
        toClient.push_back(m);
        changed.notify_all();
    }
    template <typename Pred>
    bool waitFor(Pred pred, std::chrono::milliseconds limit = std::chrono::milliseconds(5000))
    {
        std::unique_lock<std::mutex> lock(gate);
        return changed.wait_for(lock, limit, [&pred] { return pred(); });
    }
    std::vector<wire::WsEnvelope> received()
    {
        std::lock_guard<std::mutex> lock(gate);
        std::vector<wire::WsEnvelope> v;
        for (const std::string& b : fromClient) {
            // A frame that does not parse shows up as an empty envelope,
            // which no expectation matches.
            wire::WsEnvelope e;
            if (!e.ParseFromString(b)) e.Clear();
            v.push_back(e);
        }
        return v;
    }
};

class ScriptedSocket : public host::WebSocketTransport {
public:
    explicit ScriptedSocket(ScriptedServer& s) : s_(s) {}
    Result connect(const Request& request, const std::string& bearer) override
    {
        std::lock_guard<std::mutex> lock(s_.gate);
        ++s_.connects;
        s_.bearers.push_back(bearer);
        s_.headers.push_back(request.headers);
        s_.changed.notify_all();
        if (!s_.connectResults.empty()) {
            Result r = s_.connectResults.front();
            s_.connectResults.pop_front();
            if (!r.ok()) return r;
        }
        last_ = Clock::now();
        return {};
    }
    Receive receive(std::string& message, std::chrono::milliseconds wait) override
    {
        std::unique_lock<std::mutex> lock(s_.gate);
        ++s_.receives;
        s_.lastWait = wait;
        s_.changed.notify_all();
        s_.changed.wait_for(lock, wait, [this] { return !s_.toClient.empty() || s_.closeNow || interrupted_; });
        interrupted_ = false;
        if (s_.closeNow) {
            s_.closeNow = false;
            code_ = s_.closeCode;
            return Receive::Closed;
        }
        if (s_.toClient.empty()) return Receive::Nothing;
        message = s_.toClient.front();
        s_.toClient.pop_front();
        last_ = Clock::now();
        return Receive::Message;
    }
    bool sendBinary(const std::string& message) override
    {
        std::lock_guard<std::mutex> lock(s_.gate);
        s_.fromClient.push_back(message);
        s_.changed.notify_all();
        return true;
    }
    void interrupt() override
    {
        std::lock_guard<std::mutex> lock(s_.gate);
        ++s_.interrupts;
        interrupted_ = true;
        s_.changed.notify_all();
    }
    bool sendPing() override
    {
        std::lock_guard<std::mutex> lock(s_.gate);
        ++s_.pings;
        if (s_.pongs) last_ = Clock::now();
        s_.changed.notify_all();
        return true;
    }
    void close(int, const std::string&) override {}
    Clock::time_point lastFrameAt() const override { return last_; }
    int closeCode() const override { return code_; }
    std::string closeReason() const override { return "closed"; }
    std::string lastError() const override { return "scripted close"; }

private:
    ScriptedServer& s_;
    Clock::time_point last_ = Clock::now();
    int code_ = 0;
    bool interrupted_ = false;   // under s_.gate
};

const char* const kToken = "qa-alice-router-token-1234567890";

host::SnusnuLinkSettings scriptedSettings(ScriptedServer& server)
{
    host::SnusnuLinkSettings s;
    s.name = "line1 snusnu";
    s.url = "ws://127.0.0.1:18081/router/v1/ws";
    s.softwareVersion = "0.0.test";
    s.protocol.partner = "SNUSNU.PING";
    s.protocol.localCp = "QAALICE.S36";
    s.protocol.publishSettle = std::chrono::milliseconds(0);
    s.credential = [](std::string& token, std::string&) {
        token = kToken;
        return true;
    };
    s.transport = [&server] { return std::make_unique<ScriptedSocket>(server); };
    s.firstRetry = std::chrono::milliseconds(20);
    s.maxRetry = std::chrono::milliseconds(40);
    s.rejectedRetry = std::chrono::milliseconds(50);
    return s;
}

bool waitEvent(devices::CommLinkBackend& link, CommLinkEventKind kind, CommLinkEvent* got = nullptr,
               std::chrono::milliseconds limit = std::chrono::milliseconds(5000))
{
    const auto deadline = Clock::now() + limit;
    while (Clock::now() < deadline) {
        CommLinkEvent e;
        while (link.pollEvent(e)) {
            if (e.kind == kind) {
                if (got) *got = e;
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

}  // namespace

TEST_CASE("snusnu link: the network thread hands events to the emulator through the queue")
{
    ScriptedServer server;
    host::SnusnuLink link(scriptedSettings(server));
    std::atomic<int> rings{0};
    link.setDoorbell([&rings] { ++rings; });
    std::vector<std::string> logs;
    std::mutex logGate;
    link.setLogSink([&](const std::string& l) {
        std::lock_guard<std::mutex> lock(logGate);
        logs.push_back(l);
    });
    link.enable();
    REQUIRE(server.waitFor([&] { return server.connects == 1; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    CHECK(rings.load() > 0);
    server.push(serviceRoutes());

    {
        std::lock_guard<std::mutex> lock(server.gate);
        REQUIRE(server.bearers.size() == 1);
        CHECK(server.bearers[0] == kToken);
        bool named = false;
        for (const auto& h : server.headers[0])
            named |= h.first == "X-Snusnu-Software-Name" && h.second == "sim36";
        CHECK(named);
    }

    CHECK(link.sendXid(xid3("QAALICE.S36"), false, true));
    REQUIRE(server.waitFor([&] {
        for (const std::string& b : server.fromClient) {
            wire::WsEnvelope e;
            if (e.ParseFromString(b) && e.has_open_request()) return true;
        }
        return false;
    }));
    uint64_t request = 0;
    for (const wire::WsEnvelope& e : server.received())
        if (e.has_open_request()) request = e.open_request().request_id();
    wire::WsEnvelope result;
    result.mutable_open_result()->set_request_id(request);
    result.mutable_open_result()->set_accepted(true);
    result.mutable_open_result()->set_circuit_id(bytes16('C'));
    result.mutable_open_result()->set_peer_receive_allowance_bytes(1500);
    server.push(encode(result));
    REQUIRE(waitEvent(link, CommLinkEventKind::CircuitUp));
    CHECK(link.status().circuitOpen);

    // A PIU in: it is credited back only once the line model takes it.
    server.push(information(bytes16('C'), std::string(64, 'p')));
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    CommLinkEvent e;
    bool held = false;
    while (Clock::now() < deadline && !held) {
        held = !link.pollEvent(e, false) && link.status().piusReceived == 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(held);
    for (const wire::WsEnvelope& m : server.received()) CHECK_FALSE(m.has_circuit_credit());
    REQUIRE(link.pollEvent(e, true));
    CHECK(e.kind == CommLinkEventKind::PiuReceived);
    REQUIRE(server.waitFor([&] {
        for (const std::string& b : server.fromClient) {
            wire::WsEnvelope m;
            if (m.ParseFromString(b) && m.has_circuit_credit()) return m.circuit_credit().allowance_bytes() == 16384 + 64;
        }
        return false;
    }));

    CHECK(link.sendPiu(std::vector<uint8_t>(10, 1)) == CommLinkSend::Accepted);
    REQUIRE(server.waitFor([&] {
        for (const std::string& b : server.fromClient) {
            wire::WsEnvelope m;
            if (m.ParseFromString(b) && m.circuit_event().sna_information().size() == 10) return true;
        }
        return false;
    }));

    // The connection drops: the circuit ends, the line is unusable, and the
    // link reconnects by itself and is welcomed into a new epoch.
    {
        std::lock_guard<std::mutex> lock(server.gate);
        server.closeCode = 1012;
        server.closeNow = true;
        server.changed.notify_all();
    }
    REQUIRE(waitEvent(link, CommLinkEventKind::LineUnusable));
    REQUIRE(server.waitFor([&] { return server.connects == 2; }));
    server.push(welcome('R', 'F'));
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    CHECK_FALSE(link.status().circuitOpen);
    CHECK(link.identity().find("epoch 46464646") != std::string::npos);

    link.terminate();
    CHECK(link.status().state == "disabled");
    std::lock_guard<std::mutex> lock(logGate);
    CHECK_FALSE(logs.empty());
    for (const std::string& l : logs) CHECK(l.find(kToken) == std::string::npos);
}

namespace {

// Settings whose timers are all far away: an idle link has no reason to
// wake for a minute.
host::SnusnuLinkSettings quietSettings(ScriptedServer& server)
{
    host::SnusnuLinkSettings s = scriptedSettings(server);
    s.pingInterval = std::chrono::milliseconds(60000);
    s.idleTimeout = std::chrono::milliseconds(60000);
    s.welcomeTimeout = std::chrono::milliseconds(60000);
    return s;
}

bool sentEnvelope(ScriptedServer& server, bool (*match)(const wire::WsEnvelope&),
                  std::chrono::milliseconds limit = std::chrono::milliseconds(5000))
{
    return server.waitFor(
        [&] {
            for (const std::string& b : server.fromClient) {
                wire::WsEnvelope e;
                if (e.ParseFromString(b) && match(e)) return true;
            }
            return false;
        },
        limit);
}

}  // namespace

TEST_CASE("snusnu link: the network thread sleeps until a frame, a timer or the emulator wakes it")
{
    ScriptedServer server;
    host::SnusnuLinkSettings settings = quietSettings(server);
    settings.protocol.publishSettle = std::chrono::milliseconds(300);
    settings.protocol.localCp.clear();   // the guest's XID3 names the CP
    host::SnusnuLink link(settings);
    link.enable();
    REQUIRE(server.waitFor([&] { return server.connects == 1; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    server.push(serviceRoutes());

    // Idle: one long wait, bounded by the next timer, not a tick.
    REQUIRE(server.waitFor([&] { return server.receives >= 3; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int before = 0;
    {
        std::lock_guard<std::mutex> lock(server.gate);
        before = server.receives;
        CHECK(server.lastWait > std::chrono::milliseconds(50000));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    {
        std::lock_guard<std::mutex> lock(server.gate);
        CHECK(server.receives == before);
    }

    // A command from the emulator thread interrupts the wait at once.  The
    // guest's XID3 changes the snapshot, and the open it starts is due when
    // that has settled: the next wait ends then, not a minute later.
    const auto queued = Clock::now();
    CHECK(link.sendXid(xid3("QAALICE.S36"), false, true));
    REQUIRE(sentEnvelope(server, [](const wire::WsEnvelope& e) { return e.has_publish_routes() && e.publish_routes().routes_size() > 0; },
                         std::chrono::milliseconds(1000)));
    CHECK(Clock::now() - queued < std::chrono::milliseconds(250));
    {
        std::lock_guard<std::mutex> lock(server.gate);
        CHECK(server.interrupts > 0);
    }
    REQUIRE(sentEnvelope(server, [](const wire::WsEnvelope& e) { return e.has_open_request(); },
                         std::chrono::milliseconds(3000)));
    const auto opened = Clock::now() - queued;
    CHECK(opened >= std::chrono::milliseconds(250));
    CHECK(opened < std::chrono::milliseconds(2000));
    link.terminate();
}

TEST_CASE("snusnu link: pings and the read and welcome deadlines fire on time")
{
    // Pings every 100 ms; the waits in between are no shorter than needed.
    // The rate is measured over the time that actually passed: on a loaded
    // CI runner the link and server threads can be starved for hundreds of
    // milliseconds, so a fixed one-second window may see too few pings
    // without the link doing anything wrong.  Too few pings would still be
    // caught by the deadline; too many by the upper bound.
    {
        ScriptedServer server;
        host::SnusnuLinkSettings settings = quietSettings(server);
        settings.pingInterval = std::chrono::milliseconds(100);
        host::SnusnuLink link(settings);
        link.enable();
        REQUIRE(server.waitFor([&] { return server.connects == 1; }));
        server.push(welcome());
        REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
        int pings0 = 0, receives0 = 0;
        {
            std::lock_guard<std::mutex> lock(server.gate);
            pings0 = server.pings;
            receives0 = server.receives;
        }
        const auto start = std::chrono::steady_clock::now();
        CHECK(server.waitFor([&] { return server.pings - pings0 >= 10; }, std::chrono::milliseconds(5000)));
        std::lock_guard<std::mutex> lock(server.gate);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        const int pings = server.pings - pings0, receives = server.receives - receives0;
        CHECK(pings >= 10);
        CHECK(pings <= elapsed.count() / 100 + 2);
        CHECK(receives <= 2 * pings + 4);
        CHECK(server.lastWait <= std::chrono::milliseconds(100));
    }
    // No frame (no Pong) for the read deadline: the connection is dropped
    // and the line reported unusable, then the link reconnects.
    {
        ScriptedServer server;
        host::SnusnuLinkSettings settings = quietSettings(server);
        settings.pingInterval = std::chrono::milliseconds(100);
        settings.idleTimeout = std::chrono::milliseconds(300);
        server.pongs = false;
        host::SnusnuLink link(settings);
        std::vector<std::string> logs;
        std::mutex logGate;
        link.setLogSink([&](const std::string& l) {
            std::lock_guard<std::mutex> lock(logGate);
            logs.push_back(l);
        });
        link.enable();
        REQUIRE(server.waitFor([&] { return server.connects == 1; }));
        server.push(welcome());
        REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
        const auto ready = Clock::now();
        REQUIRE(waitEvent(link, CommLinkEventKind::LineUnusable, nullptr, std::chrono::milliseconds(3000)));
        const auto dropped = Clock::now() - ready;
        CHECK(dropped >= std::chrono::milliseconds(150));
        CHECK(dropped < std::chrono::milliseconds(1500));
        REQUIRE(server.waitFor([&] { return server.connects == 2; }));
        link.terminate();
        std::lock_guard<std::mutex> lock(logGate);
        bool said = false;
        for (const std::string& l : logs) said |= l.find("no frame from the concentrator") != std::string::npos;
        CHECK(said);
    }
    // No RouterWelcome within the handshake deadline.
    {
        ScriptedServer server;
        host::SnusnuLinkSettings settings = quietSettings(server);
        settings.welcomeTimeout = std::chrono::milliseconds(300);
        host::SnusnuLink link(settings);
        link.enable();
        REQUIRE(server.waitFor([&] { return server.connects == 1; }));
        const auto connected = Clock::now();
        REQUIRE(server.waitFor([&] { return server.connects == 2; }, std::chrono::milliseconds(3000)));
        const auto again = Clock::now() - connected;
        CHECK(again >= std::chrono::milliseconds(250));
        CHECK(again < std::chrono::milliseconds(2000));
        link.terminate();
    }
}

TEST_CASE("snusnu link: terminate wakes an idle network thread at once")
{
    ScriptedServer server;
    host::SnusnuLink link(quietSettings(server));
    link.enable();
    REQUIRE(server.waitFor([&] { return server.connects == 1; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    REQUIRE(server.waitFor([&] { return server.lastWait > std::chrono::milliseconds(50000); }));
    const auto start = Clock::now();
    link.terminate();
    CHECK(Clock::now() - start < std::chrono::milliseconds(1000));
    CHECK(link.status().state == "disabled");
    // And again from a fresh enable, which reconnects.
    link.enable();
    REQUIRE(server.waitFor([&] { return server.connects == 2; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    const auto again = Clock::now();
    link.terminate();
    CHECK(Clock::now() - again < std::chrono::milliseconds(1000));
}

TEST_CASE("snusnu link: the trace shows state and frames, never the credential")
{
    tests::TraceFile out;
    monitor::Tracer trace;
    trace.to(out.file());
    trace.flags = monitor::parseTraceFlags("snusnu-frames");
    ScriptedServer server;
    host::WebSocketTransport::Result refused;
    refused.failure = host::WebSocketTransport::Failure::Rejected;
    refused.httpStatus = 401;
    refused.message = std::string("HTTP 401 for Authorization: Bearer ") + kToken;
    server.connectResults.push_back(refused);
    host::SnusnuLink link(scriptedSettings(server));
    link.setLogSink([&trace](const std::string& l) { trace.snusnu("{}", l); });
    link.setFrameSink([&trace](const std::string& l) { trace.snusnuFrame("{}", l); });
    link.enable();
    REQUIRE(waitEvent(link, CommLinkEventKind::PermanentError));
    REQUIRE(server.waitFor([&] { return server.connects >= 2; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    link.terminate();

    const std::string text = out.text();
    CHECK(text.find("snusnu line1 snusnu: ") != std::string::npos);
    CHECK(text.find("snusnuf line1 snusnu: <- welcome, ") != std::string::npos);
    CHECK(text.find("welcome: router") != std::string::npos);
    CHECK(text.find("[redacted]") != std::string::npos);
    CHECK(text.find(kToken) == std::string::npos);
    CHECK(text.find("Bearer qa") == std::string::npos);
    CHECK(host::snusnuEnvelopeName(std::string("\x52\x00", 2)) == "circuit_event");
    CHECK(host::snusnuEnvelopeName(std::string()) == "envelope");
}

// While the concentrator is unreachable the line has no carrier: an XID
// the guest sends is unanswered at once (Timeout), so the line model's
// retries go on; nothing queued meanwhile is replayed into the next
// connection, where the guest's next retry places the call.
TEST_CASE("snusnu link: while reconnecting, XIDs go unanswered and nothing stale is replayed")
{
    ScriptedServer server;
    host::SnusnuLinkSettings s = scriptedSettings(server);
    s.firstRetry = std::chrono::milliseconds(600);
    s.maxRetry = std::chrono::milliseconds(600);
    host::SnusnuLink link(s);
    link.enable();
    REQUIRE(server.waitFor([&] { return server.connects == 1; }));
    server.push(welcome());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    host::WebSocketTransport::Result down;
    down.failure = host::WebSocketTransport::Failure::Transient;
    down.message = "Could not connect to server";
    {
        std::lock_guard<std::mutex> lock(server.gate);
        server.connectResults.push_back(down);
        server.closeCode = 1006;
        server.closeNow = true;
        server.changed.notify_all();
    }
    REQUIRE(waitEvent(link, CommLinkEventKind::LineUnusable));
    REQUIRE(server.waitFor([&] { return server.connects == 2; }));
    // Offline: the XID is answered with Timeout well before the next
    // attempt, and the contact and PIU are dropped.
    const auto sentAt = Clock::now();
    CHECK(link.sendXid(xid3("QAALICE.S36"), false, true));
    CHECK(link.contact());
    CHECK(link.sendPiu(std::vector<uint8_t>(8, 1)) == CommLinkSend::NoCircuit);
    CommLinkEvent e;
    REQUIRE(waitEvent(link, CommLinkEventKind::Timeout, &e, std::chrono::milliseconds(400)));
    CHECK(Clock::now() - sentAt < std::chrono::milliseconds(400));
    CHECK(e.detail.find("not connected") != std::string::npos);

    // Back: welcomed into a new epoch, and nothing from the outage goes out.
    REQUIRE(server.waitFor([&] { return server.connects == 3; }));
    const std::size_t before = server.received().size();
    server.push(welcome('R', 'F'));
    server.push(serviceRoutes());
    REQUIRE(waitEvent(link, CommLinkEventKind::LineReady));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // Called with server.gate held (inside waitFor) or not (once, below).
    auto opensLocked = [&] {
        int n = 0;
        for (std::size_t i = before; i < server.fromClient.size(); i++) {
            wire::WsEnvelope e;
            if (e.ParseFromString(server.fromClient[i]) && (e.has_open_request() || e.has_circuit_event())) n++;
        }
        return n;
    };
    {
        std::lock_guard<std::mutex> lock(server.gate);
        CHECK(opensLocked() == 0);
    }
    // The guest's next retry redials.
    CHECK(link.sendXid(xid3("QAALICE.S36"), false, true));
    REQUIRE(server.waitFor([&] { return opensLocked() >= 1; }));
    link.terminate();
}

TEST_CASE("snusnu link: refusals are permanent errors; a bad configuration is not retried")
{
    ScriptedServer server;
    host::WebSocketTransport::Result refused;
    refused.failure = host::WebSocketTransport::Failure::Rejected;
    refused.httpStatus = 401;
    refused.message = std::string("HTTP 401 refused the upgrade for ") + kToken;
    server.connectResults.push_back(refused);
    host::SnusnuLink link(scriptedSettings(server));
    link.enable();
    CommLinkEvent e;
    REQUIRE(waitEvent(link, CommLinkEventKind::PermanentError, &e));
    // Even a message that somehow carries the credential is scrubbed.
    CHECK(e.detail.find(kToken) == std::string::npos);
    CHECK(e.detail.find("[redacted]") != std::string::npos);
    // Retried after the (shortened) refusal delay.
    REQUIRE(server.waitFor([&] { return server.connects >= 2; }));
    link.terminate();
    for (const std::string& l : link.recentLog()) CHECK(l.find(kToken) == std::string::npos);

    ScriptedServer server2;
    host::SnusnuLinkSettings s = scriptedSettings(server2);
    s.url = "ws://snusnu.example/router/v1/ws";
    host::SnusnuLink bad(s);
    bad.enable();
    REQUIRE(waitEvent(bad, CommLinkEventKind::PermanentError, &e));
    CHECK(e.detail.find("loopback") != std::string::npos);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(server2.connects == 0);
    bad.terminate();

    // A close with an administrative code is a permanent error too.
    ScriptedServer server3;
    host::SnusnuLink paused(scriptedSettings(server3));
    paused.enable();
    REQUIRE(server3.waitFor([&] { return server3.connects == 1; }));
    server3.push(welcome());
    REQUIRE(waitEvent(paused, CommLinkEventKind::LineReady));
    {
        std::lock_guard<std::mutex> lock(server3.gate);
        server3.closeCode = 4001;
        server3.closeNow = true;
        server3.changed.notify_all();
    }
    REQUIRE(waitEvent(paused, CommLinkEventKind::PermanentError, &e));
    CHECK(e.detail.find("4001") != std::string::npos);
    paused.terminate();
}

TEST_CASE("snusnu: the router credential is never shown, saved, echoed or kept in history")
{
    configuration::EmulatorConfig c;
    configuration::CommLineConfig& line = c.findOrCreateCommLine(1);
    line.snusnu = true;
    line.snusnuUrl = "wss://snusnu.example/router/v1/ws";
    line.snusnuToken = std::make_shared<const configuration::Secret>(kToken);
    line.snusnuPartner = "SNUSNU.PING";
    const std::string human = monitor::ConfigurationRenderer::renderHuman(c, false);
    const std::string replay = monitor::ConfigurationRenderer::renderReplay(c);
    CHECK(human.find(kToken) == std::string::npos);
    CHECK(replay.find(kToken) == std::string::npos);
    CHECK(human.find("(entered, not shown)") != std::string::npos);
    CHECK(replay.find("set line1 snusnu wss://snusnu.example/router/v1/ws") != std::string::npos);
    CHECK(replay.find("not saved") != std::string::npos);

    // A copy of the configuration shares the secret; nothing prints it.
    configuration::EmulatorConfig copy = c;
    CHECK(copy.commLines.at(0).describeToken() == "(entered, not shown)");

    // A source reference is safe to show and save.
    line.snusnuToken.reset();
    line.snusnuTokenSource = "env:SNUSNU_TOKEN";
    CHECK(monitor::ConfigurationRenderer::renderReplay(c).find("set line1 snusnu-token env:SNUSNU_TOKEN") !=
          std::string::npos);

    const std::string typed = std::string("set line1 snusnu-token ") + kToken;
    CHECK(monitor::CommandRegistry::carriesSecret(typed));
    CHECK(monitor::CommandRegistry::redactCommandLine(typed).find(kToken) == std::string::npos);
    CHECK_FALSE(monitor::CommandRegistry::carriesSecret("set line1 snusnu-token env:SNUSNU_TOKEN"));
    CHECK_FALSE(monitor::CommandRegistry::carriesSecret("set line1 snusnu-token file:/run/token"));
    CHECK(monitor::CommandRegistry::redactCommandLine("set line1 snusnu-cp QAALICE.S36") ==
          "set line1 snusnu-cp QAALICE.S36");

    CHECK(host::redactSecret(std::string("a ") + kToken + " b " + kToken, kToken) == "a [redacted] b [redacted]");
}

TEST_CASE("snusnu: set line<n> configures a line and save config keeps the credential out")
{
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
        ("sim36-snusnu-" + host::HostFile::randomHex(8));
    std::filesystem::create_directories(dir);
    monitor::SimulatorSession session;
    CHECK_THROWS(session.execute("set line9 snusnu wss://snusnu.example/router/v1/ws"));
    CHECK_THROWS(session.execute("set line1 snusnu ws://snusnu.example/router/v1/ws"));
    CHECK_THROWS(session.execute("set line1 snusnu-colour blue"));
    // Only the default line, with nothing connected.
    REQUIRE(session.definition().commLines.size() == 1);
    CHECK_FALSE(session.definition().commLines[0].snusnu);

    // Any setting attaches the line, to the public concentrator by default.
    session.execute("set line3 snusnu-token env:SNUSNU_TOKEN");
    REQUIRE(session.definition().findCommLine(3) != nullptr);
    CHECK(session.definition().findCommLine(3)->effectiveUrl() == "wss://snusnu.crusty.computer/router/v1/ws");
    CHECK(session.definition().findCommLine(3)->snusnu);
    session.execute("set line3 snusnu off");
    CHECK_FALSE(session.definition().findCommLine(3)->snusnu);
    session.execute("set line3 none");
    session.execute("set line4 snusnu on");
    CHECK(session.definition().findCommLine(4)->snusnuUrl.empty());

    session.execute("set line1 snusnu wss://snusnu.example/router/v1/ws");
    session.execute(std::string("set line1 snusnu-token ") + kToken);
    session.execute("set line1 snusnu-cp qaalice.s36");
    session.execute("set line1 snusnu-partner SNUSNU.PING");
    CHECK_THROWS(session.execute("set line1 snusnu-cp S36.TOOLONGNAME"));
    CHECK_THROWS(session.execute("set line1 snusnu-partner PING"));
    session.execute("set line1 snusnu-cp sim36");   // a CP name alone joins the assigned NETID
    CHECK(session.definition().findCommLine(1)->snusnuLocalCp == "SIM36");
    session.execute("set line1 snusnu-cp qaalice.s36");
    CHECK_THROWS(session.execute("set line1 snusnu-ca-file " + (dir / "missing.pem").string()));
    session.execute("set line2 snusnu ws://127.0.0.1:18081/router/v1/ws");
    session.execute("set line2 snusnu-token env:SNUSNU_TOKEN");
    const configuration::CommLineConfig* line = session.definition().findCommLine(1);
    REQUIRE(line != nullptr);
    CHECK(line->hasToken());
    CHECK(line->snusnuLocalCp == "QAALICE.S36");

    const std::filesystem::path saved = dir / "saved.sim";
    session.execute("save config " + saved.string());
    std::string text;
    {
        // Closed before the directory is removed: Windows refuses to
        // delete an open file.
        std::ifstream in(saved);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(text.find(kToken) == std::string::npos);
    CHECK(text.find("set line1 snusnu-cp QAALICE.S36") != std::string::npos);
    CHECK(text.find("set line2 snusnu-token env:SNUSNU_TOKEN") != std::string::npos);
    CHECK(text.find("set line4 snusnu on") != std::string::npos);

    // The saved lines replay into the same lines (less the typed token).
    // Only the line commands: the rest would bind the station ports.
    monitor::SimulatorSession replayed;
    std::istringstream lines(text);
    for (std::string command; std::getline(lines, command);)
        if (command.rfind("set line", 0) == 0) replayed.execute(command);
    REQUIRE(replayed.definition().commLines.size() == 3);
    CHECK(replayed.definition().findCommLine(4)->snusnuUrl.empty());
    CHECK_FALSE(replayed.definition().findCommLine(1)->hasToken());
    CHECK(replayed.definition().findCommLine(2)->snusnuTokenSource == "env:SNUSNU_TOKEN");

    // Detaching the link keeps the line, with nothing connected.
    session.execute("set line2 snusnu off");
    REQUIRE(session.definition().findCommLine(2) != nullptr);
    CHECK_FALSE(session.definition().findCommLine(2)->snusnu);
    std::error_code removed;
    std::filesystem::remove_all(dir, removed);
}

TEST_CASE("snusnu: credentials come from the environment or a file")
{
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
        ("sim36-snusnu-" + host::HostFile::randomHex(8));
    std::filesystem::create_directories(dir);
    const std::filesystem::path file = dir / "token";
    {
        std::ofstream out(file);
        out << "  " << kToken << "\n";
    }
    std::string token, error;
    CHECK(host::readCredential("file:" + file.string(), token, error));
    CHECK(token == kToken);
    CHECK_FALSE(host::readCredential("file:" + (dir / "missing").string(), token, error));
    CHECK(error.find(kToken) == std::string::npos);
    CHECK_FALSE(host::readCredential("env:SIM36_SNUSNU_TEST_UNSET_VARIABLE", token, error));
    CHECK_FALSE(host::readCredential("plain", token, error));
    std::error_code removed;
    std::filesystem::remove_all(dir, removed);

    CHECK(host::validateSnusnuUrl("wss://snusnu.example/router/v1/ws").empty());
    CHECK(host::validateSnusnuUrl("ws://127.0.0.1:18081/router/v1/ws").empty());
    CHECK(host::validateSnusnuUrl("ws://localhost:18081/router/v1/ws").empty());
    CHECK(host::validateSnusnuUrl("ws://[::1]:18081/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("ws://snusnu.example/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("wss://user:pw@snusnu.example/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("https://snusnu.example/router/v1/ws").empty());
    // ws:// only to localhost or a literal loopback address, as snusnu's
    // router: not to a name that merely starts with 127.
    CHECK(host::validateSnusnuUrl("ws://127.1.2.3:18081/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("ws://127.evil.example/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("ws://127.0.0.1.evil.example/router/v1/ws").empty());
    CHECK_FALSE(host::validateSnusnuUrl("ws://128.0.0.1/router/v1/ws").empty());
    // No credential in the URL, in any form.
    CHECK_FALSE(host::validateSnusnuUrl("wss://snusnu.example/router/v1/ws?token=abc").empty());
    CHECK(host::validateSnusnuUrl(configuration::CommLineConfig::kDefaultSnusnuUrl).empty());

    // The public concentrator needs a token; another may be reached without.
    configuration::CommLineConfig line;
    line.line = 1;
    std::string token2, error2;
    CHECK_FALSE(host::snusnuSettingsFor(line, "t").credential(token2, error2));
    CHECK(error2.find("public concentrator") != std::string::npos);
    line.snusnuUrl = "ws://127.0.0.1:18081/router/v1/ws";
    CHECK(host::snusnuSettingsFor(line, "t").credential(token2, error2));
    CHECK(token2.empty());
    line.snusnuTokenSource = "env:SIM36_SNUSNU_TEST_UNSET_VARIABLE";
    CHECK_FALSE(host::snusnuSettingsFor(line, "t").credential(token2, error2));   // configured but missing
}

// ---------------------------------------------------------------------------
// The in-process fake

TEST_CASE("fake comm link: two lines back to back")
{
    devices::FakeCommLink a("a"), b("b");
    devices::FakeCommLink::connect(a, b);
    int rang = 0;
    b.setDoorbell([&rang] { ++rang; });
    a.enable();
    b.enable();
    CommLinkEvent e;
    REQUIRE(a.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::LineReady);
    REQUIRE(b.pollEvent(e));

    CHECK(a.sendXid({0x32, 0x1D}, false, true));
    REQUIRE(b.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::XidReceived);
    CHECK_FALSE(e.response);
    CHECK(e.pollFinal);
    CHECK(rang > 0);
    CHECK(b.sendXid({0x32}, true, true));
    REQUIRE(a.pollEvent(e));
    CHECK(e.response);

    CHECK(a.contact());
    REQUIRE(b.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::ContactReceived);

    CHECK(a.sendPiu({1, 2, 3}) == CommLinkSend::Accepted);
    // A line with no read buffer leaves the PIU queued.
    CHECK_FALSE(b.pollEvent(e, false));
    CHECK(b.pendingEvents() == 1);
    REQUIRE(b.pollEvent(e, true));
    CHECK(e.kind == CommLinkEventKind::PiuReceived);
    CHECK(b.piuBytesTaken() == 3);

    a.disconnect();
    REQUIRE(b.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::Disconnected);
    CHECK(a.sendPiu({1}) == CommLinkSend::NoCircuit);
}

TEST_CASE("fake comm link: scripted partner, busy and writable")
{
    devices::FakeCommLink line;
    line.setResponder([](const devices::FakeCommLink::Call& call, devices::FakeCommLink& self) {
        if (call.op == devices::FakeCommLink::Op::Xid && !call.response)
            self.inject(CommLinkEvent{CommLinkEventKind::XidReceived, {0x32, 0x09}, true, true, {}});
    });
    CHECK_FALSE(line.sendXid({}, false, true));   // not enabled
    line.enable();
    CommLinkEvent e;
    REQUIRE(line.pollEvent(e));
    CHECK(line.sendXid({}, false, true));
    REQUIRE(line.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::XidReceived);
    CHECK(e.response);

    line.setSendLimit(2);
    CHECK(line.sendPiu({1}) == CommLinkSend::Accepted);
    CHECK(line.sendPiu({2}) == CommLinkSend::Accepted);
    CHECK(line.sendPiu({3}) == CommLinkSend::Busy);
    CHECK(line.sendPiu({}) == CommLinkSend::Invalid);
    line.acknowledgeSent(1);
    REQUIRE(line.pollEvent(e));
    CHECK(e.kind == CommLinkEventKind::Writable);
    CHECK(line.sendPiu({3}) == CommLinkSend::Accepted);
    const std::vector<devices::FakeCommLink::Call> calls = line.sent();
    CHECK(calls.size() == 5);   // enable, the XID, three accepted PIUs
    line.terminate();
    CHECK_FALSE(line.status().enabled);
}
