// The seam between an emulated communications line and whatever carries its
// traffic on the host.  It works at the level the A/36 microcode hands to its
// communications adapter: XIDs, TEST, contact, one PIU at a time, and link
// events.  Frames, addresses, polling, N(S)/N(R), RR/RNR and retransmission
// never cross it: an emulated SDLC station ends them locally, the way an
// adapter below the microcode would.
//
// Threading.  Every method is called on the emulator thread.  A backend that
// runs its own network thread hands what arrives to the emulator ONLY through
// the event queue drained by pollEvent(), and rings the doorbell set with
// setDoorbell() when something was queued.  Nothing reaches guest storage
// from a network thread.
//
// The guest-facing contract (IOB layout, status bytes, roles) is not settled
// yet, so this interface stays protocol-level.  Mapping an event to an IOB
// status byte belongs to the line model:
//   XidReceived        -> X-class read, XID status
//   TestReceived       -> T-class read, TEST status
//   ContactReceived    -> N-class read, SNRM received (secondary)
//   PiuReceived        -> D-class read, one PIU per read
//   Disconnected       -> N-class read, DISC (guest secondary) or RD (guest primary)
//   CarrierLost        -> nothing at once: the station hears no more frames,
//                         and its retry or inactivity timer reports it inop
//   Timeout            -> timeout status
//   LineUnusable       -> line not available
//   PermanentError     -> permanent error
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sim36::devices {

enum class CommLinkEventKind : uint8_t {
    // The host transport is up and the line can carry circuits.  Informational:
    // the line model may report the line usable again.
    LineReady,
    // The host transport is down or not yet up.  Any circuit has already been
    // reported Disconnected.  The backend keeps retrying by itself.
    LineUnusable,
    // The host refused the line in a way a prompt retry cannot fix: a bad
    // configuration (invalid URL, unreadable credential), which stops the
    // backend until it is enabled again, or a refusal by the server (rejected
    // credential, failed TLS verification, administrative close), after which
    // the backend waits minutes before trying again.  `detail` says which.
    PermanentError,
    // A circuit to a partner station is open (outgoing or incoming).  `detail`
    // names the partner when known.  Informational.
    CircuitUp,
    // An XID arrived.  `data` is the XID information field, empty for a null
    // XID; `response` tells a response from a command.
    XidReceived,
    // A TEST command or response arrived; `data` is its information field.
    TestReceived,
    // The partner's link is ready: the SNRM/UA a remote primary would send.
    ContactReceived,
    // One information field: one PIU, or one segment of a larger PIU.
    PiuReceived,
    // The circuit ended: the partner disconnected, or the concentrator reset
    // it.  `detail` says why.  Nothing more arrives for that circuit.
    Disconnected,
    // An XID or TEST could not be delivered: there is no partner configured,
    // the partner is not reachable, or it refused the circuit.  To the guest
    // this is an unanswered command.
    Timeout,
    // sendPiu() returned Busy earlier and there is room again.
    Writable,
    // The circuit ended without the partner ending it: the host transport
    // dropped (a concentrator restart, a lost network), or the concentrator
    // reset the circuit because the partner's own link went (remote link,
    // route gone).  On a real line this is a modem or line drop: no DISC is
    // ever received, the station simply hears nothing more.  `detail` says
    // why.  Nothing more arrives for that circuit; the next XID places a
    // new call.
    CarrierLost,
};

const char* commLinkEventName(CommLinkEventKind kind);

struct CommLinkEvent {
    CommLinkEventKind kind = CommLinkEventKind::LineUnusable;
    std::vector<uint8_t> data;
    bool response = false;    // XID/TEST: a response rather than a command
    bool pollFinal = false;   // XID/TEST: the P/F bit
    std::string detail;       // human-readable reason; never carries a credential
};

// What sendPiu() did with an information field.
enum class CommLinkSend : uint8_t {
    Accepted,     // queued; it goes out in order as the partner's credit allows
    Busy,         // the bounded send queue is full; try again after Writable
    NoCircuit,    // no open circuit: the station is not contacted
    Invalid,      // empty, or larger than the backend's largest information field
};

const char* commLinkSendName(CommLinkSend result);

// A non-consuming view for show commands and traces.
struct CommLinkStatus {
    bool enabled = false;
    bool lineReady = false;     // transport up and welcomed
    bool circuitOpen = false;
    bool contacted = false;     // contact() called on the open circuit
    std::string state;          // short human-readable state
    std::string localCp;        // NETID.CP this line presents, when known
    bool localCpAutodetected = false;   // localCp came from the guest's XID3, not from snusnu-cp
    std::string partner;        // NETID.NAME of the circuit's partner, when known
    uint64_t piusSent = 0, piusReceived = 0;
    uint64_t bytesSent = 0, bytesReceived = 0;

    // ", CP <name>[ (autodetected)]" and ", partner <name>", each when known.
    std::string describeNames() const;
};

class CommLinkBackend {
public:
    virtual ~CommLinkBackend() = default;

    // A stable name for traces, e.g. "line1 snusnu".
    virtual std::string name() const = 0;

    // Called (from any thread) whenever an event has been queued.  It must
    // not touch guest state; it rings the machine's doorbell.
    virtual void setDoorbell(std::function<void()> doorbell) = 0;

    // Enable the line (IOB op 0x10): start the host transport.  Asynchronous;
    // LineReady or LineUnusable/PermanentError follows as an event.
    virtual void enable() = 0;
    // Terminate the line (op 0x20/0x40): end any circuit and stop the host
    // transport.  Queued events are discarded.
    virtual void terminate() = 0;

    // Present the local station's identity XID (op 0x04, or the XID a
    // secondary answers with after op 0x0A).  `info` is the XID information
    // field, empty for a null XID.  The first XID command opens a circuit to
    // the configured partner when none is open.  False when the line is not
    // enabled.
    virtual bool sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal) = 0;
    // TEST command or response (op 0x06).
    virtual bool sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal) = 0;
    // The local link is up: the guest, as primary, sent SNRM; or, as
    // secondary, accepted one.  Tells the partner its link is ready.
    virtual bool contact() = 0;
    // One information field (op 0x02): prefix and buffer already joined.
    virtual CommLinkSend sendPiu(const std::vector<uint8_t>& piu) = 0;
    // End the circuit (op 0x03).  The line stays enabled.
    virtual void disconnect() = 0;

    // Take the next event, in arrival order.  With canTakePiu false, a PIU at
    // the head stays queued (and everything behind it waits): that is how the
    // line model holds the partner off while it has no read buffer.  The
    // partner's credit is returned only for PIUs taken here.
    virtual bool pollEvent(CommLinkEvent& out, bool canTakePiu = true) = 0;

    virtual CommLinkStatus status() const = 0;
};

}  // namespace sim36::devices
