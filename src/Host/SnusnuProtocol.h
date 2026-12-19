// The snusnu router <-> concentrator protocol, as a small router with one
// local endpoint: the emulated System/36 node behind one communications
// line.  Transport-agnostic and single-threaded: it is fed whole WebSocket
// binary messages and line-side calls, and it produces whole messages to
// send and CommLinkEvents for the line model.  SnusnuLink runs it on its
// network thread; the unit tests drive it directly with a scripted server.
//
// Protocol: docs/websocket-protocol.md and proto/snusnu_*.proto of the
// snusnu repository (vendored under proto/snusnu).  This client speaks
// snusnu.v2 and the native DLC/PIU circuit profile only:
//   - RouterWelcome assigns the router UUID, NETID, epoch and limits;
//   - RouteSnapshot publishes the S/36's CP as a CP route and as an LU 6.2
//     location (its CP name), plus LUs the node registered with SNUSNU.SVC;
//   - a circuit is opened to the configured partner when the guest sends its
//     first XID command, or accepted when a partner opens one to the S/36;
//   - XID/TEST, LinkReady and SNA information fields cross the circuit;
//   - per-direction cumulative byte credit gates information fields;
//   - a lost connection ends the circuit; a reconnect gets a new epoch and
//     circuits are never resumed.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Devices/CommLinkBackend.h"

namespace sim36::host {

// A network-qualified SNA name, NETID.NAME, each part 1-8 characters of
// A-Z 0-9 @ # $ starting with a non-digit.
struct SnaName {
    std::string netid;
    std::string name;

    std::string qualified() const { return netid + "." + name; }
    bool empty() const { return netid.empty() && name.empty(); }
    bool operator==(const SnaName& o) const { return netid == o.netid && name == o.name; }
    bool operator!=(const SnaName& o) const { return !(*this == o); }
    bool operator<(const SnaName& o) const { return netid != o.netid ? netid < o.netid : name < o.name; }

    static bool validPart(const std::string& part);
    // Parses NETID.NAME (case-folded to upper case).  False when invalid.
    static bool parse(const std::string& text, SnaName& out);
};

// What an XID information field says about the station that sent it.
struct Xid3Identity {
    bool format3 = false;       // a format-3 XID (byte 0 X'32')
    SnaName cp;                 // control vector X'0E' type X'F4', when present
};
// Reads the CP name from a format-3 XID; tolerant of everything else.
Xid3Identity parseXid3(const std::vector<uint8_t>& info);

// On the native circuit profile an XID3 crosses from the sender's link to
// ours, and its DLC-dependent link fields describe the sender's link
// (snusnu docs/websocket-protocol.md, "Link fields in a relayed XID3"; SNA
// Formats GA27-3136-20, 3.2, XID format 3, non-channel DLC):
//   byte 19 bit 1 (X'40')   ABM: "XID sender is using ABM on this link";
//   bytes 21-22             maximum BTU the XID sender can receive (bit 0
//                           of byte 21 is a format flag, 0 = length);
//   byte 27 bits 1-7        I-frames the XID sender receives before an
//                           acknowledgment; on NRM "less than 8 implies a
//                           modulus of 8; 8 or greater ... 128".
// The station behind this client is on an SDLC line in NRM with modulo-8
// sequence counts, so before it sees a relayed XID3 the client rewrites
// those fields for its own link: ABM cleared, the receive window clamped
// to kSdlcMaxIFrames, the maximum BTU clamped to `maxBtu` (the largest
// information field the circuit carries from this station).  Only a field
// beyond those limits changes; everything else (node identity, exchange
// state, link station role, control vectors, the length) crosses
// unchanged, so an XID3 from another NRM SDLC station is untouched.  Not a
// well-formed format-3 XID (byte 0 X'32', byte 1 the length, 29 fixed
// bytes), or a DLC type other than X'01' (non-channel DLC) with its
// 11-byte section: returned unchanged.
struct Xid3LinkRewrite {
    bool abmCleared = false;
    unsigned maxBtuFrom = 0, maxBtuTo = 0;       // equal when unchanged
    unsigned windowFrom = 0, windowTo = 0;       // equal when unchanged
    bool changed() const { return abmCleared || maxBtuFrom != maxBtuTo || windowFrom != windowTo; }
};
constexpr unsigned kSdlcMaxIFrames = 7;
Xid3LinkRewrite adaptXid3ForSdlc(std::vector<uint8_t>& info, std::size_t maxBtu);

struct SnusnuOptions {
    // NETID.NAME of the route to open when the guest calls (empty: the line
    // only answers).
    std::string partner;
    // NETID.CP to publish until the guest's XID3 names its CP.
    std::string localCp;
    // Initial receive allowance per circuit (capped by the welcome's window).
    uint64_t receiveWindow = 16384;
    // Most bytes of outbound information fields held for credit.
    std::size_t sendQueueLimit = 64 * 1024;
    // Snapshots are applied at most once a second; an open sent sooner after
    // a changed snapshot could name a source route the concentrator has not
    // applied yet.
    std::chrono::milliseconds publishSettle{1100};
};

class SnusnuProtocol {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr const char* kSubprotocol = "snusnu.v2";
    static constexpr std::size_t kMaxMessageBytes = 64 * 1024;
    static constexpr std::size_t kMaxInformationBytes = 16384;
    static constexpr std::size_t kMaxPendingType1 = 16;
    static constexpr int kMaxOpenAttempts = 4;

    explicit SnusnuProtocol(SnusnuOptions options);
    ~SnusnuProtocol();
    SnusnuProtocol(const SnusnuProtocol&) = delete;
    SnusnuProtocol& operator=(const SnusnuProtocol&) = delete;

    // ---- transport ----------------------------------------------------
    // A fresh connection is up; RouterWelcome must be the first message.
    void onConnected(Clock::time_point now);
    // The connection is gone.  Ends any circuit (Disconnected) and reports
    // LineUnusable.  Everything tied to the epoch is forgotten.
    void onDisconnected(const std::string& why);
    // One binary WebSocket message.
    void onMessage(const std::string& bytes, Clock::time_point now);
    // Timers: deferred opens and retries.
    void tick(Clock::time_point now);
    // When tick() next has something to do; Clock::time_point::max() when
    // nothing is waiting on time.
    Clock::time_point nextTimer() const;
    // Set when the peer broke the protocol and the connection must be
    // closed; the reason is returned once.
    bool takeFatal(std::string& why);

    // ---- line side ----------------------------------------------------
    // False when the line cannot carry anything (no welcome yet): the
    // caller reports a Timeout to the guest.
    bool sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal, Clock::time_point now);
    bool sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal, Clock::time_point now);
    bool contact();
    devices::CommLinkSend sendPiu(const std::vector<uint8_t>& piu);
    void disconnect();
    // The line model took `bytes` of received information: credit them back.
    void consumed(std::size_t bytes);
    // Forget circuits and queues without a transport change (line terminate).
    void reset();

    // ---- outputs -------------------------------------------------------
    std::vector<std::string> takeOutbound();
    std::vector<devices::CommLinkEvent> takeEvents();
    std::vector<std::string> takeLog();
    // Bytes of information fields that were queued by sendPiu() and have
    // since left the queue (sent or discarded with their circuit).
    std::size_t takeDrainedBytes();

    // ---- state ----------------------------------------------------------
    bool welcomed() const { return welcomed_; }
    bool circuitOpen() const { return circuit_ != nullptr; }
    bool circuitReady() const { return circuit_ != nullptr && circuit_->ready; }
    const std::string& allowedNetid() const { return netid_; }
    const std::string& displayName() const { return displayName_; }
    std::string routerId() const;   // UUID text, empty before welcome
    std::string epochHex() const;   // empty before welcome
    uint64_t revision() const { return revision_; }
    SnaName localCp() const { return localCp_; }
    devices::CommLinkStatus status() const;
    // Circuit accounting, for tests and show commands.
    uint64_t sendAllowance() const { return circuit_ ? circuit_->sendAllowance : 0; }
    uint64_t sentBytes() const { return circuit_ ? circuit_->sent : 0; }
    uint64_t receiveAllowance() const { return circuit_ ? circuit_->receiveAllowance : 0; }
    uint64_t receivedBytes() const { return circuit_ ? circuit_->received : 0; }
    std::size_t queuedSendBytes() const { return queuedBytes_; }

    // Route IDs as the bundled router computes them: FNV-1a over a kind
    // byte and the name parts, high bit cleared (the concentrator stores
    // them signed).
    static uint64_t cpRouteId(const SnaName& cp);
    static uint64_t luRouteId(const SnaName& lu, const SnaName& host);

private:
    struct Impl;
    struct Circuit {
        std::string id;              // 16 bytes
        bool ready = false;          // events may be sent
        bool outgoing = false;
        bool contacted = false;
        bool contactPending = false;
        uint64_t sendAllowance = 0, sent = 0;
        uint64_t receiveAllowance = 0, received = 0;
        std::string partner;
        std::deque<std::string> pendingType1;   // encoded CircuitEvents' bodies
    };
    struct PendingOpen {
        uint64_t requestId = 0;
        bool sent = false;
        bool cancelled = false;
        bool contact = false;
        int attempts = 0;
        Clock::time_point notBefore{};
        std::deque<std::string> type1;   // serialized DlcType1 waiting for the circuit
    };

    void log(const std::string& line);
    void event(devices::CommLinkEventKind kind, std::string detail = {});
    void fatal(const std::string& why);
    // Forgets the circuit; with `notify`, reports `kind` (Disconnected, or
    // CarrierLost when the circuit ended without the partner ending it).
    void endCircuit(const std::string& why, bool notify,
                    devices::CommLinkEventKind kind = devices::CommLinkEventKind::Disconnected);
    void publishIfChanged(Clock::time_point now, bool force);
    void startOpen(Clock::time_point now);
    void trySendOpen(Clock::time_point now);
    void flushSends();
    void learnLocalCp(const std::vector<uint8_t>& xid);
    void queueOrSendType1(const std::string& type1);
    void sendCircuitType1(const std::string& type1);
    void resetCircuit(int reason, const std::string& why);

    SnusnuOptions options_;
    std::unique_ptr<Impl> impl_;

    bool connected_ = false;
    bool welcomed_ = false;
    std::string fatal_;
    std::string routerId_, epoch_, netid_, displayName_;
    uint32_t maxMessage_ = kMaxMessageBytes;
    uint64_t maxWindow_ = 0;
    std::size_t maxInformation_ = kMaxInformationBytes;

    SnaName configuredCp_, learnedCp_, localCp_;
    bool warnedNetid_ = false;
    uint64_t revision_ = 0;
    std::string publishedSignature_;
    Clock::time_point lastPublish_{};
    std::set<uint64_t> publishedIds_;
    uint64_t sourceLuRouteId_ = 0;
    std::vector<SnaName> registeredLus_;
    uint64_t registeredRevision_ = 0;

    std::unique_ptr<Circuit> circuit_;
    std::unique_ptr<PendingOpen> open_;
    uint64_t nextRequestId_ = 1;
    std::deque<std::string> recentlyClosed_;
    std::deque<std::vector<uint8_t>> sendQueue_;
    std::size_t queuedBytes_ = 0;
    std::size_t drainedBytes_ = 0;

    std::vector<std::string> outbound_;
    std::vector<devices::CommLinkEvent> events_;
    std::vector<std::string> log_;

    uint64_t piusSent_ = 0, piusReceived_ = 0, bytesSent_ = 0, bytesReceived_ = 0;
};

}  // namespace sim36::host
