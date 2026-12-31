#include "Host/SnusnuProtocol.h"

#include <algorithm>
#include <cctype>
#include <utility>

#include <fmt/format.h>

#include "Host/SnusnuWire.h"

namespace sim36::host {

namespace wire = snusnu::control::v1;
using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using devices::CommLinkSend;

namespace {

constexpr std::size_t kMaxRecentlyClosed = 64;
constexpr std::size_t kMaxRegisteredLus = 256;
constexpr std::size_t kMaxOrigins = 1024;
constexpr uint32_t kSnaSap = 0x04;   // the SNA path control SAP; SDLC has none

std::string hex(const std::string& bytes)
{
    std::string out;
    for (unsigned char c : bytes) out += fmt::format("{:02x}", c);
    return out;
}

std::string uuidText(const std::string& b)
{
    if (b.size() != 16) return hex(b);
    const std::string h = hex(b);
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
}

std::string shortId(const std::string& b) { return hex(b).substr(0, 8); }

char ebcdicToAscii(uint8_t c)
{
    if (c >= 0xC1 && c <= 0xC9) return static_cast<char>('A' + (c - 0xC1));
    if (c >= 0xD1 && c <= 0xD9) return static_cast<char>('J' + (c - 0xD1));
    if (c >= 0xE2 && c <= 0xE9) return static_cast<char>('S' + (c - 0xE2));
    if (c >= 0xF0 && c <= 0xF9) return static_cast<char>('0' + (c - 0xF0));
    if (c == 0x4B) return '.';
    if (c == 0x7C) return '@';
    if (c == 0x7B) return '#';
    if (c == 0x5B) return '$';
    return 0;
}

uint64_t fnv(const std::vector<uint8_t>& bytes)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint8_t b : bytes) {
        hash ^= b;
        hash *= 0x00000100000001b3ull;
    }
    return hash & 0x7fffffffffffffffull;
}

void appendName(std::vector<uint8_t>& out, const SnaName& n)
{
    out.insert(out.end(), n.netid.begin(), n.netid.end());
    out.push_back(0);
    out.insert(out.end(), n.name.begin(), n.name.end());
}

const char* resetReasonName(int reason)
{
    switch (reason) {
    case wire::RESET_REASON_LOCAL_LINK: return "local link";
    case wire::RESET_REASON_REMOTE_LINK: return "remote link";
    case wire::RESET_REASON_ROUTE_GONE: return "route gone";
    case wire::RESET_REASON_CREDIT: return "credit";
    case wire::RESET_REASON_PROTOCOL: return "protocol";
    case wire::RESET_REASON_QUEUE: return "queue";
    case wire::RESET_REASON_IDLE: return "idle";
    default: return "unspecified";
    }
}

const char* openFailureName(int reason)
{
    switch (reason) {
    case wire::OPEN_FAILURE_ROUTE_GONE: return "route gone";
    case wire::OPEN_FAILURE_FORBIDDEN: return "forbidden";
    case wire::OPEN_FAILURE_UNSUPPORTED: return "unsupported";
    case wire::OPEN_FAILURE_BUSY: return "busy";
    case wire::OPEN_FAILURE_PROTOCOL: return "protocol";
    default: return "unspecified";
    }
}

// Serialising fails only for a message past protobuf's 2 GiB limit, and every
// message built here is bounded by maxInformation_, so the result (which
// protobuf marks [[nodiscard]]) is deliberately not checked.
std::string encode(const google::protobuf::MessageLite& message)
{
    std::string out;
    static_cast<void>(message.SerializeToString(&out));
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Names and XID3

bool SnaName::validPart(const std::string& part)
{
    if (part.empty() || part.size() > 8) return false;
    for (std::size_t i = 0; i < part.size(); ++i) {
        const char c = part[i];
        const bool letter = (c >= 'A' && c <= 'Z') || c == '@' || c == '#' || c == '$';
        const bool digit = c >= '0' && c <= '9';
        if (!(letter || (digit && i > 0))) return false;
    }
    return true;
}

bool SnaName::parse(const std::string& text, SnaName& out)
{
    std::string upper;
    for (char c : text) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    const std::size_t dot = upper.find('.');
    if (dot == std::string::npos || upper.find('.', dot + 1) != std::string::npos) return false;
    SnaName n{upper.substr(0, dot), upper.substr(dot + 1)};
    if (!validPart(n.netid) || !validPart(n.name)) return false;
    out = n;
    return true;
}

Xid3Identity parseXid3(const std::vector<uint8_t>& info)
{
    Xid3Identity id;
    // Format 3 (byte 0 X'3n'), fixed part of 29 bytes, then control vectors
    // as key/length/data.  Byte 1 is the total length.
    if (info.size() < 29 || (info[0] & 0xF0) != 0x30 || info[1] != info.size()) return id;
    id.format3 = true;
    for (std::size_t o = 29; o + 2 <= info.size();) {
        const uint8_t key = info[o];
        const std::size_t n = info[o + 1];
        o += 2;
        if (o + n > info.size()) break;
        if (key == 0x0E && n > 1 && info[o] == 0xF4) {
            std::string text;
            bool ok = true;
            for (std::size_t i = 1; i < n && ok; ++i) {
                const char c = ebcdicToAscii(info[o + i]);
                if (c == 0) ok = false;
                else text.push_back(c);
            }
            SnaName cp;
            if (ok && SnaName::parse(text, cp)) id.cp = cp;
        }
        o += n;
    }
    return id;
}

Xid3LinkRewrite adaptXid3ForSdlc(std::vector<uint8_t>& info, std::size_t maxBtu)
{
    Xid3LinkRewrite r;
    // Format 3, its length in byte 1, the 29 fixed bytes, and DLC type
    // X'01' (non-channel DLC: SDLC, token ring, Ethernet, frame relay),
    // whose DLC-dependent section carries bytes 19-28.
    if (info.size() < 29 || info[0] != 0x32 || info[1] != info.size() || info[17] != 0x01 || info[18] < 0x0B)
        return r;
    if (info[19] & 0x40) {
        info[19] = static_cast<uint8_t>(info[19] & ~0x40);
        r.abmCleared = true;
    }
    // Bit 0 of byte 21 is the format flag; only 0 (a length) is defined.
    if ((info[21] & 0x80) == 0) {
        const unsigned btu = static_cast<unsigned>(info[21]) << 8 | info[22];
        const unsigned cap = static_cast<unsigned>(std::min<std::size_t>(maxBtu, 0x7FFF));
        r.maxBtuFrom = r.maxBtuTo = btu;
        if (cap != 0 && btu > cap) {
            info[21] = static_cast<uint8_t>(cap >> 8);
            info[22] = static_cast<uint8_t>(cap & 0xFF);
            r.maxBtuTo = cap;
        }
    }
    // Bit 0 of byte 27 is reserved and kept; 0 means no I-frames on the TG.
    const unsigned window = info[27] & 0x7F;
    r.windowFrom = r.windowTo = window;
    if (window > kSdlcMaxIFrames) {
        info[27] = static_cast<uint8_t>((info[27] & 0x80) | kSdlcMaxIFrames);
        r.windowTo = kSdlcMaxIFrames;
    }
    return r;
}

uint64_t SnusnuProtocol::cpRouteId(const SnaName& cp)
{
    std::vector<uint8_t> b{'C'};
    appendName(b, cp);
    return fnv(b);
}

uint64_t SnusnuProtocol::luRouteId(const SnaName& lu, const SnaName& host)
{
    std::vector<uint8_t> b{'L'};
    appendName(b, lu);
    b.push_back(0);
    appendName(b, host);
    return fnv(b);
}

// ---------------------------------------------------------------------------

struct SnusnuProtocol::Impl {
    // The other routers' live exports, by router UUID bytes.
    std::map<std::string, wire::OriginRouteSnapshot> origins;
};

SnusnuProtocol::SnusnuProtocol(SnusnuOptions options) : options_(std::move(options)), impl_(std::make_unique<Impl>())
{
    // NETID.NAME, or a NAME alone: the CP then takes the NETID the
    // concentrator assigns to the token, at the welcome.
    if (!options_.localCp.empty() && !SnaName::parse(options_.localCp, configuredCp_)) {
        std::string upper;
        for (char c : options_.localCp) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (SnaName::validPart(upper)) configuredCp_.name = upper;
        else log("configured local CP '" + options_.localCp + "' is not NETID.NAME or NAME; ignored");
    }
    if (configuredCp_.netid.empty() && !configuredCp_.name.empty()) {
        localCp_ = {};   // not known until the welcome names the NETID
    } else {
        localCp_ = configuredCp_;
    }
}

SnusnuProtocol::~SnusnuProtocol() = default;

void SnusnuProtocol::log(const std::string& line) { log_.push_back(line); }

void SnusnuProtocol::event(CommLinkEventKind kind, std::string detail)
{
    CommLinkEvent e;
    e.kind = kind;
    e.detail = std::move(detail);
    events_.push_back(std::move(e));
}

void SnusnuProtocol::fatal(const std::string& why)
{
    if (fatal_.empty()) fatal_ = why;
    log("protocol violation: " + why);
}

bool SnusnuProtocol::takeFatal(std::string& why)
{
    if (fatal_.empty()) return false;
    why = fatal_;
    fatal_.clear();
    return true;
}

std::string SnusnuProtocol::routerId() const { return welcomed_ ? uuidText(routerId_) : std::string(); }
std::string SnusnuProtocol::epochHex() const { return welcomed_ ? hex(epoch_) : std::string(); }

std::vector<std::string> SnusnuProtocol::takeOutbound() { return std::exchange(outbound_, {}); }
std::vector<CommLinkEvent> SnusnuProtocol::takeEvents() { return std::exchange(events_, {}); }
std::vector<std::string> SnusnuProtocol::takeLog() { return std::exchange(log_, {}); }
std::size_t SnusnuProtocol::takeDrainedBytes() { return std::exchange(drainedBytes_, 0); }

void SnusnuProtocol::onConnected(Clock::time_point)
{
    connected_ = true;
    welcomed_ = false;
}

void SnusnuProtocol::onDisconnected(const std::string& why)
{
    const bool wasWelcomed = welcomed_;
    // A lost connection is a dropped line, not a partner's DISC.
    endCircuit("connection lost: " + why, true, CommLinkEventKind::CarrierLost);
    if (open_) {
        if (!open_->type1.empty()) event(CommLinkEventKind::Timeout, "connection lost before the circuit opened");
        open_.reset();
    }
    connected_ = false;
    welcomed_ = false;
    routerId_.clear();
    epoch_.clear();
    revision_ = 0;
    publishedSignature_.clear();
    publishedIds_.clear();
    sourceLuRouteId_ = 0;
    registeredLus_.clear();
    registeredRevision_ = 0;
    impl_->origins.clear();
    recentlyClosed_.clear();
    if (wasWelcomed) log("connection lost: " + why);
    event(CommLinkEventKind::LineUnusable, why);
}

void SnusnuProtocol::reset()
{
    endCircuit("line terminated", false);
    open_.reset();
    events_.clear();
}

// ---------------------------------------------------------------------------
// Inbound

void SnusnuProtocol::onMessage(const std::string& bytes, Clock::time_point now)
{
    if (bytes.size() > kMaxMessageBytes) {
        fatal("message larger than 64 KiB");
        return;
    }
    wire::WsEnvelope envelope;
    if (!envelope.ParseFromString(bytes)) {
        fatal("undecodable envelope");
        return;
    }
    if (!welcomed_) {
        if (envelope.body_case() != wire::WsEnvelope::kWelcome) {
            fatal("first message is not RouterWelcome");
            return;
        }
    }
    switch (envelope.body_case()) {
    case wire::WsEnvelope::kWelcome: {
        if (welcomed_) {
            fatal("second RouterWelcome");
            return;
        }
        const wire::RouterWelcome& w = envelope.welcome();
        if (w.router_id().size() != 16 || w.connection_epoch().size() != 16) {
            fatal("welcome UUID or epoch is not 16 bytes");
            return;
        }
        if (!SnaName::validPart(w.allowed_netid())) {
            fatal("invalid allowed NETID");
            return;
        }
        if (w.max_message_bytes() == 0 || w.max_message_bytes() > kMaxMessageBytes || w.max_circuits() == 0) {
            fatal("invalid server limits");
            return;
        }
        welcomed_ = true;
        routerId_ = w.router_id();
        epoch_ = w.connection_epoch();
        netid_ = w.allowed_netid();
        displayName_ = w.display_name();
        maxMessage_ = w.max_message_bytes();
        maxWindow_ = w.max_circuit_window_bytes();
        maxInformation_ = w.max_information_bytes() == 0
            ? kMaxInformationBytes
            : std::min<std::size_t>(kMaxInformationBytes, w.max_information_bytes());
        revision_ = 0;
        warnedNetid_ = false;
        if (configuredCp_.netid.empty() && !configuredCp_.name.empty()) {
            // A CP configured as NAME alone joins the assigned NETID.
            configuredCp_.netid = netid_;
            if (learnedCp_.empty()) localCp_ = configuredCp_;
        }
        log(fmt::format("welcome: router {} \"{}\" NETID {} epoch {} limits message={} circuits={} "
                        "information={} window={}",
                        uuidText(routerId_), displayName_, netid_, shortId(epoch_), maxMessage_,
                        w.max_circuits(), maxInformation_, maxWindow_));
        if (w.has_software_update_available())
            log("concentrator reports a newer client: " + w.software_update_available().latest_version());
        event(CommLinkEventKind::LineReady, "welcome from concentrator, NETID " + netid_);
        publishIfChanged(now, true);
        return;
    }
    case wire::WsEnvelope::kIdentityUpdate:
        displayName_ = envelope.identity_update().display_name();
        log("router renamed to \"" + displayName_ + "\"");
        return;
    case wire::WsEnvelope::kOriginRoutes: {
        const wire::OriginRouteSnapshot& o = envelope.origin_routes();
        if (o.router_id().size() != 16 || !o.has_snapshot() || o.snapshot().epoch().size() != 16) {
            log("ignored a malformed origin route snapshot");
            return;
        }
        if (impl_->origins.size() >= kMaxOrigins && impl_->origins.count(o.router_id()) == 0) {
            log("ignored an origin snapshot beyond the directory limit");
            return;
        }
        auto it = impl_->origins.find(o.router_id());
        if (it != impl_->origins.end() && it->second.snapshot().epoch() == o.snapshot().epoch() &&
            it->second.snapshot().revision() >= o.snapshot().revision()) {
            log("ignored a stale origin snapshot");
            return;
        }
        impl_->origins[o.router_id()] = o;
        log(fmt::format("route snapshot from router {}: revision {}, {} routes", shortId(o.router_id()),
                        o.snapshot().revision(), o.snapshot().routes_size()));
        if (open_ && !open_->sent) trySendOpen(now);
        return;
    }
    case wire::WsEnvelope::kOriginWithdraw: {
        const wire::OriginWithdraw& w = envelope.origin_withdraw();
        auto it = impl_->origins.find(w.router_id());
        if (it != impl_->origins.end() && it->second.snapshot().epoch() == w.epoch()) {
            impl_->origins.erase(it);
            log("routes of router " + shortId(w.router_id()) + " withdrawn");
        }
        return;
    }
    case wire::WsEnvelope::kRegisteredLus: {
        const wire::RegisteredLuSnapshot& r = envelope.registered_lus();
        if (r.recipient_epoch() != epoch_ || r.revision() <= registeredRevision_) return;
        registeredRevision_ = r.revision();
        std::vector<SnaName> lus;
        bool valid = true;
        for (const wire::RegisteredLus& cp : r.control_points()) {
            SnaName host{cp.hosting_cp().netid(), cp.hosting_cp().name()};
            if (localCp_.empty() || host != localCp_) continue;
            for (const wire::SnaName& lu : cp.lus()) {
                SnaName n{lu.netid(), lu.name()};
                if (!SnaName::validPart(n.netid) || !SnaName::validPart(n.name) || n.netid != localCp_.netid) {
                    valid = false;
                    continue;
                }
                if (n != localCp_ && std::find(lus.begin(), lus.end(), n) == lus.end()) lus.push_back(n);
            }
        }
        if (!valid || lus.size() > kMaxRegisteredLus) lus.clear();
        std::sort(lus.begin(), lus.end());
        if (lus != registeredLus_) {
            registeredLus_ = lus;
            log(fmt::format("{} registered LUs for {}", registeredLus_.size(), localCp_.qualified()));
            publishIfChanged(now, false);
        }
        return;
    }
    case wire::WsEnvelope::kNodeProbe: {
        const wire::NodeProbe& p = envelope.node_probe();
        wire::WsEnvelope reply;
        wire::NodeProbeResult* r = reply.mutable_node_probe_result();
        r->set_probe_id(p.probe_id());
        const bool ours = p.target().router_id() == routerId_ && p.target().epoch() == epoch_ &&
                          publishedIds_.count(p.target().route_id()) != 0;
        r->set_reachability(ours && circuit_ && circuit_->contacted ? wire::NODE_REACHABILITY_LINK_ACTIVE
                                                                     : wire::NODE_REACHABILITY_UNSPECIFIED);
        outbound_.push_back(encode(reply));
        return;
    }
    case wire::WsEnvelope::kManagedCpBindings:
        // Virtual LLC MACs: this line has no LAN port.
        return;
    case wire::WsEnvelope::kIncomingOpen: {
        const wire::IncomingOpen& in = envelope.incoming_open();
        if (in.circuit_id().size() != 16 || in.source_router_id().size() != 16) {
            fatal("invalid incoming circuit ID");
            return;
        }
        const wire::RouteReference& t = in.target();
        const bool targetOk = in.has_target() && t.router_id() == routerId_ && t.epoch() == epoch_ &&
                              publishedIds_.count(t.route_id()) != 0 && t.route_generation() == 1;
        int reason = wire::OPEN_FAILURE_UNSPECIFIED;
        if (in.profile() != wire::CIRCUIT_PROFILE_NATIVE_DLC) reason = wire::OPEN_FAILURE_UNSUPPORTED;
        else if (!targetOk) reason = wire::OPEN_FAILURE_ROUTE_GONE;
        else if (circuit_ || open_) reason = wire::OPEN_FAILURE_BUSY;
        const bool accept = reason == wire::OPEN_FAILURE_UNSPECIFIED;
        uint64_t allowance = options_.receiveWindow;
        if (maxWindow_ != 0) allowance = std::min(allowance, maxWindow_);
        wire::WsEnvelope reply;
        wire::OpenDecision* d = reply.mutable_open_decision();
        d->set_circuit_id(in.circuit_id());
        d->set_accept(accept);
        if (accept) d->set_receive_allowance_bytes(allowance);
        else d->set_reason(static_cast<wire::OpenFailure>(reason));
        outbound_.push_back(encode(reply));
        if (!accept) {
            log(fmt::format("refused incoming circuit {} from router {}: {}", shortId(in.circuit_id()),
                            shortId(in.source_router_id()), openFailureName(reason)));
            return;
        }
        circuit_ = std::make_unique<Circuit>();
        circuit_->id = in.circuit_id();
        circuit_->outgoing = false;
        circuit_->sendAllowance = in.source_receive_allowance_bytes();
        circuit_->receiveAllowance = allowance;
        circuit_->partner = "router " + shortId(in.source_router_id());
        log(fmt::format("accepted incoming circuit {} from router {} (send allowance {}, receive allowance {})",
                        shortId(in.circuit_id()), shortId(in.source_router_id()), circuit_->sendAllowance,
                        allowance));
        return;
    }
    case wire::WsEnvelope::kOpenReady: {
        const std::string& id = envelope.open_ready().circuit_id();
        if (!circuit_ || circuit_->id != id || circuit_->ready) {
            log("ignored OpenReady for a circuit not pending here");
            return;
        }
        circuit_->ready = true;
        log("circuit " + shortId(id) + " ready");
        event(CommLinkEventKind::CircuitUp, circuit_->partner);
        while (!circuit_->pendingType1.empty()) {
            sendCircuitType1(circuit_->pendingType1.front());
            circuit_->pendingType1.pop_front();
        }
        if (circuit_->contactPending) contact();
        flushSends();
        return;
    }
    case wire::WsEnvelope::kOpenResult: {
        const wire::OpenResult& r = envelope.open_result();
        if (!open_ || !open_->sent || r.request_id() != open_->requestId) {
            log("ignored an unexpected OpenResult");
            return;
        }
        if (!r.accepted()) {
            const int reason = r.reason();
            log(fmt::format("open to {} refused: {}", options_.partner, openFailureName(reason)));
            const bool transient = reason == wire::OPEN_FAILURE_ROUTE_GONE || reason == wire::OPEN_FAILURE_BUSY ||
                                   reason == wire::OPEN_FAILURE_FORBIDDEN;
            if (transient && !open_->cancelled && open_->attempts < kMaxOpenAttempts) {
                open_->sent = false;
                open_->notBefore = now + std::chrono::milliseconds(500 << open_->attempts);
                return;
            }
            const bool waiting = !open_->type1.empty();
            open_.reset();
            if (waiting) event(CommLinkEventKind::Timeout, std::string("circuit refused: ") + openFailureName(reason));
            return;
        }
        if (r.circuit_id().size() != 16) {
            fatal("invalid circuit ID in OpenResult");
            return;
        }
        std::unique_ptr<PendingOpen> open = std::move(open_);
        uint64_t allowance = options_.receiveWindow;
        if (maxWindow_ != 0) allowance = std::min(allowance, maxWindow_);
        circuit_ = std::make_unique<Circuit>();
        circuit_->id = r.circuit_id();
        circuit_->outgoing = true;
        circuit_->ready = true;
        circuit_->sendAllowance = r.peer_receive_allowance_bytes();
        circuit_->receiveAllowance = allowance;
        circuit_->partner = options_.partner;
        log(fmt::format("circuit {} to {} open (send allowance {}, receive allowance {})", shortId(circuit_->id),
                        options_.partner, circuit_->sendAllowance, allowance));
        if (open->cancelled) {
            endCircuit("disconnected while opening", false);
            return;
        }
        event(CommLinkEventKind::CircuitUp, circuit_->partner);
        for (const std::string& t : open->type1) sendCircuitType1(t);
        if (open->contact) contact();
        return;
    }
    case wire::WsEnvelope::kCircuitEvent: {
        const wire::CircuitEvent& e = envelope.circuit_event();
        if (!circuit_ || circuit_->id != e.circuit_id()) {
            if (e.circuit_id().size() != 16) fatal("malformed circuit ID");
            return;   // late or unknown: ignored
        }
        if (!circuit_->ready) {
            log("ignored a circuit event before OpenReady");
            return;
        }
        switch (e.event_case()) {
        case wire::CircuitEvent::kType1: {
            const wire::DlcType1& t = e.type1();
            if (t.information().size() > kMaxInformationBytes) return;
            CommLinkEvent out;
            if (t.kind() == wire::TYPE1_KIND_XID) out.kind = CommLinkEventKind::XidReceived;
            else if (t.kind() == wire::TYPE1_KIND_TEST) out.kind = CommLinkEventKind::TestReceived;
            else return;
            out.data.assign(t.information().begin(), t.information().end());
            if (out.kind == CommLinkEventKind::XidReceived) {
                // The partner's link fields become this SDLC line's.
                const Xid3LinkRewrite r = adaptXid3ForSdlc(out.data, maxInformation_);
                if (r.changed())
                    log(fmt::format("partner XID3 link fields rewritten for SDLC: ABM {}, max BTU {} -> {}, "
                                    "window {} -> {}",
                                    r.abmCleared ? "cleared" : "off", r.maxBtuFrom, r.maxBtuTo, r.windowFrom,
                                    r.windowTo));
            }
            out.response = t.response();
            out.pollFinal = t.poll_final();
            events_.push_back(std::move(out));
            return;
        }
        case wire::CircuitEvent::kLinkReady:
            log("partner link ready");
            event(CommLinkEventKind::ContactReceived, circuit_->partner);
            return;
        case wire::CircuitEvent::kSnaInformation: {
            const std::string& data = e.sna_information();
            if (data.empty() || data.size() > kMaxInformationBytes) {
                resetCircuit(wire::RESET_REASON_PROTOCOL, "invalid information field size");
                return;
            }
            if (circuit_->received + data.size() > circuit_->receiveAllowance) {
                resetCircuit(wire::RESET_REASON_CREDIT, "partner exceeded the receive allowance");
                return;
            }
            circuit_->received += data.size();
            ++piusReceived_;
            bytesReceived_ += data.size();
            CommLinkEvent out;
            out.kind = CommLinkEventKind::PiuReceived;
            out.data.assign(data.begin(), data.end());
            events_.push_back(std::move(out));
            return;
        }
        case wire::CircuitEvent::kSessionEvent:
            resetCircuit(wire::RESET_REASON_PROTOCOL, "session event on a native circuit");
            return;
        default:
            return;   // unknown event kind: ignored
        }
    }
    case wire::WsEnvelope::kCircuitCredit: {
        const wire::CircuitCredit& c = envelope.circuit_credit();
        if (!circuit_ || circuit_->id != c.circuit_id()) return;
        const uint64_t a = c.allowance_bytes();
        if (a == circuit_->sendAllowance) return;
        if (a < circuit_->sendAllowance) {
            resetCircuit(wire::RESET_REASON_CREDIT, "credit decreased");
            return;
        }
        if (maxWindow_ != 0 && a - circuit_->sent > maxWindow_) {
            resetCircuit(wire::RESET_REASON_CREDIT, "credit opens a window above the limit");
            return;
        }
        circuit_->sendAllowance = a;
        flushSends();
        return;
    }
    case wire::WsEnvelope::kCircuitClose:
        if (circuit_ && circuit_->id == envelope.circuit_close().circuit_id())
            endCircuit("partner closed the circuit", true);
        return;
    case wire::WsEnvelope::kCircuitReset:
        if (circuit_ && circuit_->id == envelope.circuit_reset().circuit_id()) {
            // The partner's link went (its station, its router's link or its
            // route): to this station that is a carrier loss, not a DISC.
            const int reason = envelope.circuit_reset().reason();
            const bool carrier = reason == wire::RESET_REASON_LOCAL_LINK || reason == wire::RESET_REASON_REMOTE_LINK ||
                                 reason == wire::RESET_REASON_ROUTE_GONE;
            endCircuit(std::string("circuit reset: ") + resetReasonName(reason), true,
                       carrier ? CommLinkEventKind::CarrierLost : CommLinkEventKind::Disconnected);
        }
        return;
    case wire::WsEnvelope::kPublishRoutes:
    case wire::WsEnvelope::kOpenRequest:
    case wire::WsEnvelope::kOpenDecision:
    case wire::WsEnvelope::kNodeProbeResult:
        log("ignored a router-to-concentrator message from the concentrator");
        return;
    case wire::WsEnvelope::BODY_NOT_SET:
    default:
        return;   // a body this version does not know: ignored
    }
}

// ---------------------------------------------------------------------------
// Routes

void SnusnuProtocol::learnLocalCp(const std::vector<uint8_t>& xid)
{
    Xid3Identity id = parseXid3(xid);
    if (id.cp.empty() || id.cp == learnedCp_) return;
    learnedCp_ = id.cp;
    if (!configuredCp_.empty() && configuredCp_ != learnedCp_)
        log("the guest's XID3 names CP " + learnedCp_.qualified() + ", not the configured " +
            configuredCp_.qualified() + "; using the guest's");
    else
        log("the guest's XID3 names CP " + learnedCp_.qualified());
    localCp_ = learnedCp_;
    registeredLus_.clear();
}

void SnusnuProtocol::publishIfChanged(Clock::time_point now, bool force)
{
    if (!welcomed_) return;
    wire::WsEnvelope envelope;
    wire::RouteSnapshot* s = envelope.mutable_publish_routes();
    s->set_epoch(epoch_);
    std::string signature;
    std::set<uint64_t> ids;
    uint64_t sourceLu = 0;
    if (!localCp_.empty() && localCp_.netid != netid_) {
        if (!warnedNetid_)
            log("CP " + localCp_.qualified() + " is outside the assigned NETID " + netid_ + "; it is not published");
        warnedNetid_ = true;
    } else if (!localCp_.empty()) {
        wire::RouteExport* cp = s->add_routes();
        const uint64_t cpId = cpRouteId(localCp_);
        cp->set_id(cpId);
        cp->set_generation(1);
        // The S/36 takes only the native circuit profile: its SDLC LEN node
        // relays XID3 end to end and has no SessionV1 path.  Every route of
        // the node says so, so a router opens a native circuit to it
        // (snusnu docs/websocket-protocol.md, "Native-only routes").
        cp->set_native_only(true);
        cp->mutable_control_point()->set_netid(localCp_.netid);
        cp->mutable_control_point()->set_name(localCp_.name);
        ids.insert(cpId);
        // An APPN node always accepts sessions for its CP name, so the CP is
        // also an LU 6.2 location.  It is the source route of v2 opens.
        std::vector<SnaName> lus{localCp_};
        lus.insert(lus.end(), registeredLus_.begin(), registeredLus_.end());
        for (const SnaName& lu : lus) {
            const uint64_t id = luRouteId(lu, localCp_);
            if (id == 0 || !ids.insert(id).second) continue;
            wire::RouteExport* r = s->add_routes();
            r->set_id(id);
            r->set_generation(1);
            r->set_native_only(true);
            wire::LuReachability* l = r->mutable_logical_unit();
            l->mutable_lu()->set_netid(lu.netid);
            l->mutable_lu()->set_name(lu.name);
            l->mutable_hosting_cp()->set_netid(localCp_.netid);
            l->mutable_hosting_cp()->set_name(localCp_.name);
            l->add_supported_types(wire::LU_TYPE_6_2);
            if (lu == localCp_) sourceLu = id;
        }
        signature = localCp_.qualified();
        for (const SnaName& lu : registeredLus_) signature += "," + lu.qualified();
    }
    if (!force && revision_ != 0 && signature == publishedSignature_) return;
    s->set_revision(++revision_);
    outbound_.push_back(encode(envelope));
    publishedSignature_ = signature;
    publishedIds_ = ids;
    sourceLuRouteId_ = sourceLu;
    lastPublish_ = now;
    log(fmt::format("published route snapshot revision {}: {}", revision_,
                    signature.empty() ? std::string("(no routes)") : signature));
}

// ---------------------------------------------------------------------------
// Circuits

void SnusnuProtocol::startOpen(Clock::time_point now)
{
    open_ = std::make_unique<PendingOpen>();
    open_->requestId = nextRequestId_++;
    open_->notBefore = now;
}

void SnusnuProtocol::trySendOpen(Clock::time_point now)
{
    if (!open_ || open_->sent || !welcomed_) return;
    if (now < open_->notBefore) return;
    if (lastPublish_ != Clock::time_point{} && now < lastPublish_ + options_.publishSettle) {
        open_->notBefore = lastPublish_ + options_.publishSettle;
        return;
    }
    SnaName target;
    std::string why;
    if (options_.partner.empty()) why = "no partner configured";
    else if (!SnaName::parse(options_.partner, target)) why = "partner '" + options_.partner + "' is not NETID.NAME";
    else if (sourceLuRouteId_ == 0) why = "the local CP is not known yet (no XID3 and no configured CP)";
    const wire::RouteReference* found = nullptr;
    wire::RouteReference ref;
    if (why.empty()) {
        // An LU route of that name first, then a CP route.
        for (int pass = 0; pass < 2 && found == nullptr; ++pass) {
            for (const auto& kv : impl_->origins) {
                for (const wire::RouteExport& r : kv.second.snapshot().routes()) {
                    bool match = false;
                    if (pass == 0 && r.has_logical_unit())
                        match = r.logical_unit().lu().netid() == target.netid && r.logical_unit().lu().name() == target.name;
                    if (pass == 1 && r.has_control_point())
                        match = r.control_point().netid() == target.netid && r.control_point().name() == target.name;
                    if (!match) continue;
                    ref.set_router_id(kv.first);
                    ref.set_epoch(kv.second.snapshot().epoch());
                    ref.set_route_id(r.id());
                    ref.set_route_generation(r.generation());
                    found = &ref;
                    break;
                }
                if (found) break;
            }
        }
        if (!found) why = "no live route to " + target.qualified();
    }
    if (!why.empty()) {
        // A route may still arrive; retry a few times before giving up.
        if (++open_->attempts >= kMaxOpenAttempts || options_.partner.empty() || sourceLuRouteId_ == 0) {
            log("cannot open a circuit: " + why);
            const bool waiting = !open_->type1.empty();
            open_.reset();
            if (waiting) event(CommLinkEventKind::Timeout, why);
            return;
        }
        open_->notBefore = now + std::chrono::milliseconds(500 << open_->attempts);
        return;
    }
    uint64_t allowance = options_.receiveWindow;
    if (maxWindow_ != 0) allowance = std::min(allowance, maxWindow_);
    wire::WsEnvelope envelope;
    wire::OpenRequest* o = envelope.mutable_open_request();
    o->set_request_id(open_->requestId);
    *o->mutable_target() = ref;
    o->set_receive_allowance_bytes(allowance);
    wire::RouteReference* source = o->mutable_source_route();
    source->set_router_id(routerId_);
    source->set_epoch(epoch_);
    source->set_route_id(sourceLuRouteId_);
    source->set_route_generation(1);
    o->set_profile(wire::CIRCUIT_PROFILE_NATIVE_DLC);
    outbound_.push_back(encode(envelope));
    open_->sent = true;
    ++open_->attempts;
    log(fmt::format("opening a circuit to {} (request {})", target.qualified(), open_->requestId));
}

void SnusnuProtocol::tick(Clock::time_point now)
{
    if (open_ && !open_->sent) trySendOpen(now);
}

SnusnuProtocol::Clock::time_point SnusnuProtocol::nextTimer() const
{
    // Only an open that has not been sent waits on time (trySendOpen): for
    // its retry delay, and for a changed snapshot to settle.
    if (!open_ || open_->sent || !welcomed_) return Clock::time_point::max();
    Clock::time_point at = open_->notBefore;
    if (lastPublish_ != Clock::time_point{}) at = std::max(at, lastPublish_ + options_.publishSettle);
    return at;
}

void SnusnuProtocol::endCircuit(const std::string& why, bool notify, CommLinkEventKind kind)
{
    if (!circuit_) return;
    log("circuit " + shortId(circuit_->id) + " ended: " + why);
    recentlyClosed_.push_back(circuit_->id);
    while (recentlyClosed_.size() > kMaxRecentlyClosed) recentlyClosed_.pop_front();
    circuit_.reset();
    drainedBytes_ += queuedBytes_;
    queuedBytes_ = 0;
    sendQueue_.clear();
    if (notify) event(kind, why);
}

void SnusnuProtocol::resetCircuit(int reason, const std::string& why)
{
    if (!circuit_) return;
    wire::WsEnvelope envelope;
    envelope.mutable_circuit_reset()->set_circuit_id(circuit_->id);
    envelope.mutable_circuit_reset()->set_reason(static_cast<wire::ResetReason>(reason));
    outbound_.push_back(encode(envelope));
    endCircuit(std::string("reset (") + resetReasonName(reason) + "): " + why, true);
}

void SnusnuProtocol::sendCircuitType1(const std::string& type1)
{
    wire::WsEnvelope envelope;
    wire::CircuitEvent* e = envelope.mutable_circuit_event();
    e->set_circuit_id(circuit_->id);
    // type1 holds bytes encode() made from a DlcType1, so they always parse.
    static_cast<void>(e->mutable_type1()->ParseFromString(type1));
    outbound_.push_back(encode(envelope));
}

void SnusnuProtocol::queueOrSendType1(const std::string& type1)
{
    if (circuit_ && circuit_->ready) {
        sendCircuitType1(type1);
    } else if (circuit_) {
        if (circuit_->pendingType1.size() < kMaxPendingType1) circuit_->pendingType1.push_back(type1);
    } else if (open_) {
        if (open_->type1.size() < kMaxPendingType1) open_->type1.push_back(type1);
    }
}

bool SnusnuProtocol::sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal, Clock::time_point now)
{
    learnLocalCp(info);
    if (!welcomed_) return false;
    publishIfChanged(now, false);
    if (info.size() > maxInformation_) return false;
    wire::DlcType1 t;
    t.set_kind(wire::TYPE1_KIND_XID);
    t.set_response(response);
    t.set_poll_final(pollFinal);
    t.set_dsap(kSnaSap);
    t.set_ssap(kSnaSap);
    t.set_information(std::string(info.begin(), info.end()));
    const std::string bytes = encode(t);
    if (!circuit_ && !open_) {
        if (response) return true;   // nobody asked: a response to no one is dropped
        startOpen(now);
    }
    queueOrSendType1(bytes);
    if (open_ && !open_->sent) trySendOpen(now);
    return true;
}

bool SnusnuProtocol::sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal, Clock::time_point now)
{
    if (!welcomed_) return false;
    if (info.size() > maxInformation_) return false;
    wire::DlcType1 t;
    t.set_kind(wire::TYPE1_KIND_TEST);
    t.set_response(response);
    t.set_poll_final(pollFinal);
    t.set_dsap(kSnaSap);
    t.set_ssap(kSnaSap);
    t.set_information(std::string(info.begin(), info.end()));
    const std::string bytes = encode(t);
    if (!circuit_ && !open_) {
        if (response) return true;
        startOpen(now);
    }
    queueOrSendType1(bytes);
    if (open_ && !open_->sent) trySendOpen(now);
    return true;
}

bool SnusnuProtocol::contact()
{
    if (!circuit_) {
        if (!open_) return false;
        open_->contact = true;    // sent once the circuit opens
        return true;
    }
    if (!circuit_->ready) {
        circuit_->contactPending = true;
        return true;
    }
    circuit_->contactPending = false;
    if (circuit_->contacted) return true;
    circuit_->contacted = true;
    wire::WsEnvelope envelope;
    envelope.mutable_circuit_event()->set_circuit_id(circuit_->id);
    envelope.mutable_circuit_event()->mutable_link_ready();
    outbound_.push_back(encode(envelope));
    log("local link ready");
    return true;
}

CommLinkSend SnusnuProtocol::sendPiu(const std::vector<uint8_t>& piu)
{
    if (piu.empty() || piu.size() > maxInformation_) return CommLinkSend::Invalid;
    if (!circuit_) return CommLinkSend::NoCircuit;
    if (queuedBytes_ + piu.size() > options_.sendQueueLimit) return CommLinkSend::Busy;
    sendQueue_.push_back(piu);
    queuedBytes_ += piu.size();
    flushSends();
    return CommLinkSend::Accepted;
}

void SnusnuProtocol::flushSends()
{
    while (circuit_ && circuit_->ready && !sendQueue_.empty()) {
        const std::vector<uint8_t>& piu = sendQueue_.front();
        if (circuit_->sent + piu.size() > circuit_->sendAllowance) return;   // wait for credit
        wire::WsEnvelope envelope;
        envelope.mutable_circuit_event()->set_circuit_id(circuit_->id);
        envelope.mutable_circuit_event()->set_sna_information(std::string(piu.begin(), piu.end()));
        outbound_.push_back(encode(envelope));
        circuit_->sent += piu.size();
        ++piusSent_;
        bytesSent_ += piu.size();
        queuedBytes_ -= piu.size();
        drainedBytes_ += piu.size();
        sendQueue_.pop_front();
    }
}

void SnusnuProtocol::disconnect()
{
    if (open_) {
        if (open_->sent) open_->cancelled = true;
        else open_.reset();
        if (open_) open_->type1.clear();
    }
    if (!circuit_) return;
    wire::WsEnvelope envelope;
    envelope.mutable_circuit_close()->set_circuit_id(circuit_->id);
    outbound_.push_back(encode(envelope));
    endCircuit("closed by the line", false);
}

void SnusnuProtocol::consumed(std::size_t bytes)
{
    if (!circuit_ || bytes == 0) return;
    // Restore exactly what was consumed: the window never exceeds the
    // initial allowance.
    circuit_->receiveAllowance += bytes;
    wire::WsEnvelope envelope;
    envelope.mutable_circuit_credit()->set_circuit_id(circuit_->id);
    envelope.mutable_circuit_credit()->set_allowance_bytes(circuit_->receiveAllowance);
    outbound_.push_back(encode(envelope));
}

devices::CommLinkStatus SnusnuProtocol::status() const
{
    devices::CommLinkStatus s;
    s.lineReady = welcomed_;
    s.circuitOpen = circuit_ != nullptr;
    s.contacted = circuit_ && circuit_->contacted;
    s.localCp = localCp_.empty() ? std::string() : localCp_.qualified();
    s.localCpAutodetected = !learnedCp_.empty() && localCp_ == learnedCp_ && learnedCp_ != configuredCp_;
    s.partner = circuit_ ? circuit_->partner : std::string();
    s.state = !connected_ ? "disconnected"
            : !welcomed_ ? "awaiting welcome"
            : circuit_ ? (circuit_->ready ? (circuit_->contacted ? "contacted" : "circuit open") : "circuit pending")
            : open_ ? "opening circuit" : "ready";
    s.piusSent = piusSent_;
    s.piusReceived = piusReceived_;
    s.bytesSent = bytesSent_;
    s.bytesReceived = bytesReceived_;
    return s;
}

}  // namespace sim36::host
