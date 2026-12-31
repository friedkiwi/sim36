// One attached terminal, whatever carries it: a TN5250 client over TCP
// (Telnet5250Session) or a terminal inside this program
// (LocalTerminalSession).
//
// The station backends and the multiplexer know a terminal only as this:
// logical records of a 5250 data stream in both directions, a terminal type,
// and whether it is still there.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Monitor/Tracer.h"

namespace sim36::host {

// What is attached at a work-station-bus address.  The kind is the
// ATTACHMENT, not a transport option: a Display is attached over telnet, the
// Console is attached to this emulator's own operator interface and never
// opens a socket, and a Printer is a different 5250 family with its own
// record framing.  A client announces its family in the TERMINAL-TYPE
// sub-negotiation (RFC 1091), and the family has to be known before a single
// record can be built.
enum class StationKind { Display, Printer, Console };

// The operation code in the RFC 1205 section 3 record header.  These are the
// 5250 Telnet interface's own opcodes and nothing more: they are NOT
// System/36 work station IOB commands, and the mapping between the two
// belongs to the device model above.
enum class WorkstationOpcode : uint8_t {
    NoOperation = 0x00,
    Invite = 0x01,
    OutputOnly = 0x02,
    PutGet = 0x03,
    SaveScreen = 0x04,
    RestoreScreen = 0x05,
    ReadImmediate = 0x06,
    ReadScreen = 0x08,
    CancelInvite = 0x0A,
    TurnOnMessageLight = 0x0B,
    TurnOffMessageLight = 0x0C
};

// The flags of the RFC 1205 section 3 variable header.  The field is
// sixteen bits and every flag the RFC defines lives in the first octet
// ("Bits 8-15: reserved"), so this models the first octet and the second is
// always written as zero.  IBM numbers bits from 0 = most significant, so
// RFC 1205's "Bit 0: ERR" is mask 0x80.
enum class WorkstationRecordFlags : uint8_t {
    None = 0x00,
    DataStreamOutputError = 0x80,   // ERR
    Attention = 0x40,               // ATN, the 5250 Attn key
    SystemRequest = 0x04,           // SRQ, the 5250 System Request key
    TestRequest = 0x02,             // TRQ
    HelpInErrorState = 0x01         // HLP
};

inline WorkstationRecordFlags operator|(WorkstationRecordFlags a, WorkstationRecordFlags b)
{
    return static_cast<WorkstationRecordFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
inline uint8_t flagsByte(WorkstationRecordFlags f) { return static_cast<uint8_t>(f); }
inline bool hasFlag(WorkstationRecordFlags f, WorkstationRecordFlags bit)
{
    return (static_cast<uint8_t>(f) & static_cast<uint8_t>(bit)) != 0;
}

// The names the reference prints for an opcode and a flag set: the opcode's
// enumerator name (or its number when unassigned), and the flags as "None"
// or the set names in ascending value order, comma separated.
std::string opcodeName(WorkstationOpcode opcode);
std::string flagsName(WorkstationRecordFlags flags);
// "00-1A-12-A0": bytes as upper-case hex joined by dashes.
std::string hexDash(const uint8_t* data, int length);

// One logical record: an RFC 1205 header and the 5250 work station data
// stream that follows it.  `data` is the data stream alone; the ten header
// octets and the trailing IAC EOR belong to the transport and never reach a
// caller.
struct WorkstationRecord {
    WorkstationOpcode opcode = WorkstationOpcode::NoOperation;
    WorkstationRecordFlags flags = WorkstationRecordFlags::None;
    std::vector<uint8_t> data;

    WorkstationRecord() = default;
    WorkstationRecord(WorkstationOpcode o, WorkstationRecordFlags f, std::vector<uint8_t> d)
        : opcode(o), flags(f), data(std::move(d)) {}

    std::string toString() const;
};

class TerminalSession {
public:
    using DeliverFn = std::function<void(const WorkstationRecord&)>;
    using ReadyFn = std::function<void()>;
    using MismatchFn = std::function<void(const std::string&, StationKind)>;
    using ClosedFn = std::function<void()>;

    // Records and data stream bytes since the terminal connected, seen from
    // the machine.
    struct Traffic {
        long long recordsIn = 0, recordsOut = 0, bytesIn = 0, bytesOut = 0;
    };

    TerminalSession() = default;
    virtual ~TerminalSession() = default;
    TerminalSession(const TerminalSession&) = delete;
    TerminalSession& operator=(const TerminalSession&) = delete;

    // Invoked exactly once, on whichever thread notices the terminal is
    // gone.  The owner uses it to latch "the terminal was powered off"; the
    // session itself draws no conclusion.  Not part of retarget: ownership
    // of the connection, not the record callbacks, is what this reports on.
    virtual void setClosed(ClosedFn closed) = 0;

    // True once the device was PRESENT to the guest.  A client that hangs up
    // during negotiation was never present and its departure is not a
    // power-off.
    virtual bool readySignalled() const = 0;
    virtual bool connected() const = 0;
    // Records can flow both ways.
    virtual bool ready() const = 0;
    // A terminal inside this program, not a client on the network.
    virtual bool local() const { return false; }
    // A terminal in this program: it has answered when send() returns.  Takes
    // no lock.
    virtual bool answersInSend() const { return false; }
    // Re-point this session's tracer; returns once no trace call through the
    // previous one is still running, so the caller may then destroy it.
    virtual void setTracer(monitor::Tracer* trace) = 0;
    // Where the terminal is: "address:port", or "GUI".
    virtual const std::string& peer() const = 0;
    // Who hands the session to a station, for the trace.
    virtual const char* keeper() const = 0;

    // Re-point the callbacks at a different owner, without touching the
    // connection: the station multiplexer's handover.
    virtual void retarget(DeliverFn deliver, ReadyFn ready, MismatchFn mismatch, const std::string& label) = 0;

    virtual std::string terminalType() const = 0;
    // The device and user names the client sent, empty when it sent none.
    virtual std::string deviceName() const = 0;
    virtual std::string userName() const = 0;

    // One record to the terminal.
    virtual bool send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data, int offset,
                      int length) = 0;
    // One logical record the caller has already framed: the printer records.
    virtual bool sendFramed(const std::vector<uint8_t>& record) = 0;

    virtual void dispose() = 0;
    // After dispose: wait until no callback is running, unless the caller is
    // inside one.  Owners call this before they go away.
    virtual void waitForReader() = 0;

    Traffic traffic() const { return Traffic{recordsIn_, recordsOut_, bytesIn_, bytesOut_}; }
    std::chrono::system_clock::time_point connectedSince() const { return connectedSince_; }

protected:
    void countIn(std::size_t bytes)
    {
        recordsIn_++;
        bytesIn_ += static_cast<long long>(bytes);
    }
    void countOut(std::size_t bytes)
    {
        recordsOut_++;
        bytesOut_ += static_cast<long long>(bytes);
    }

private:
    std::atomic<long long> recordsIn_{0}, recordsOut_{0}, bytesIn_{0}, bytesOut_{0};
    const std::chrono::system_clock::time_point connectedSince_ = std::chrono::system_clock::now();
};

// One terminal session, for a list of them.
struct TerminalSessionInfo {
    enum class State {
        Negotiating,   // connected, not in 5250 mode yet
        Menu,          // on the multiplexer's station menu
        Parked,        // on a station of a machine that is not constructed
        Attached       // on a station of the machine
    };
    std::string station;   // port.address; empty before one is chosen
    StationKind kind = StationKind::Display;
    bool local = false;    // a GUI terminal, not a client on the network
    State state = State::Attached;
    std::string peer;
    std::string terminalType;   // empty until the client has said
    std::chrono::system_clock::time_point connectedSince;
    TerminalSession::Traffic traffic;

    static TerminalSessionInfo of(const TerminalSession& session, const std::string& station, StationKind kind,
                                  State state);
    static const char* stateText(State state);
};

}  // namespace sim36::host
