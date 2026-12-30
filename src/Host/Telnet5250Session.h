// One attached client, speaking the 5250 Telnet interface.
//
// This is transport and nothing else.  It knows Telnet option negotiation,
// the RFC 1205 section 3 record header and IAC escaping; it does not know
// what a work station is.  Everything here is implemented from the
// published specifications, and each rule cites the section it comes from:
//
//   RFC 854   Telnet protocol - IAC, WILL/WONT/DO/DONT, SB/SE
//   RFC 856   Binary Transmission (option 0)
//   RFC 885   End of Record (option 25, and the EOR command 239)
//   RFC 1091  Terminal-Type (option 24, IS/SEND)
//   RFC 1205  5250 Telnet Interface - which options 5250 mode needs, and
//             the General Data Stream record header
//   RFC 1572  New Environment (option 39, VAR/VALUE/USERVAR)
//   RFC 2877  5250 Telnet Enhancements - DEVNAME and the negotiation order
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "Host/GuardedTracer.h"
#include "Host/Sockets.h"
#include "Host/TerminalSession.h"
#include "Monitor/Tracer.h"

namespace sim36::host {

class Telnet5250Session final : public TerminalSession, public std::enable_shared_from_this<Telnet5250Session> {
public:
    // RFC 1205 section 3: six octets fixed plus four variable.
    static constexpr int kHeaderLength = 10;
    // The record length field is sixteen bits and counts the whole logical
    // record, so no conforming record is longer than this.  A client that
    // sends more before IAC EOR is not speaking RFC 1205 and is closed
    // rather than buffered without limit.
    static constexpr int kMaxRecordBytes = 0xFFFF;
    // No sub-negotiation this server asks for (TERMINAL-TYPE, NEW-ENVIRON)
    // is anywhere near this long.
    static constexpr int kMaxSubnegotiationBytes = 8192;
    // A write that cannot be completed in this time means the client has
    // stopped reading; the session is closed instead of blocking the
    // emulator thread that is writing to it.
    static constexpr int kSendTimeoutMilliseconds = 5000;
    // A client that has not reached 5250 mode within this time is dropped,
    // so a half-open connection cannot hold a station or keep the guest
    // loop yielding to a negotiation that will never finish.
    static constexpr int kDefaultNegotiationTimeoutMilliseconds = 30000;
    // Tests shorten the negotiation timeout; applies to sessions started
    // afterwards.
    static void setNegotiationTimeoutMilliseconds(int ms) { negotiationTimeoutMs_ = ms; }
    static int negotiationTimeoutMilliseconds() { return negotiationTimeoutMs_; }

    // `client` is an accepted, connected socket; `peer` its "address:port".
    // The session owns the socket from here on.
    Telnet5250Session(SocketHandle client, std::string peer, std::string label, StationKind kind,
                      monitor::Tracer* trace, DeliverFn deliver, ReadyFn ready, MismatchFn mismatch);
    ~Telnet5250Session() override;

    // Reported by the reader thread on a peer close or read failure, by the
    // caller's thread on dispose or a failed write.
    void setClosed(ClosedFn closed) override;

    // True once the ready callback has fired.
    bool readySignalled() const override { return readySignalled_; }

    bool connected() const override { return !closed_; }
    void setTracer(monitor::Tracer* trace) override { trace_.set(trace); }
    const std::string& peer() const override { return peer_; }
    const char* keeper() const override { return "the station multiplexer"; }

    // Re-point this session's callbacks at a different owner, without
    // touching the socket or the negotiated Telnet state: the station
    // multiplexer's handover.  Above the transport seam nothing can tell the
    // result from a client that connected to the station's own listener.
    void retarget(DeliverFn deliver, ReadyFn ready, MismatchFn mismatch, const std::string& label) override;

    // The terminal type the client answered with; empty until it has.
    std::string terminalType() const override;
    // RFC 2877 section 4's DEVNAME USERVAR, empty when the client sent none.
    std::string deviceName() const override;
    // RFC 1572's USER standard VAR, empty when the client sent none.
    std::string userName() const override;
    // Every environment string the client sent, whether or not this emulator
    // has a use for it.
    std::map<std::string, std::string> environment() const;

    // RFC 1205 section 2: 5250 mode needs Binary, End-Of-Record and
    // Terminal-Type agreed, both directions for the first two.
    bool ready() const override;

    void start();

    // Frame and write one record: RFC 1205 section 3's six-octet fixed
    // header, four-octet variable header, the data stream, then IAC EOR.
    bool send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data, int offset,
              int length) override;
    // Write one logical record the caller has already framed, from its
    // length field onward: the printer records carry other variable-header
    // lengths, and only the IAC doubling and the terminating IAC EOR are
    // common to all.
    bool sendFramed(const std::vector<uint8_t>& record) override;

    // Close("session closed").
    void dispose() override;

    // Wait for the reader thread to finish (after a close), unless the
    // caller IS the reader thread.  Owners call this before they go away so
    // no callback runs into a destroyed owner.
    void waitForReader() override;

private:
    enum class ReadState { Data, HaveIac, HaveVerb, InSubnegotiation, SubnegotiationIac };

    static void appendEscaped(std::vector<uint8_t>& into, const uint8_t* src, int off, int len);
    bool writeRaw(const uint8_t* b, int len);
    bool writeRaw(const std::vector<uint8_t>& b) { return writeRaw(b.data(), static_cast<int>(b.size())); }
    void sendVerb(uint8_t verb, uint8_t option);
    void readLoop();
    void deliver(const std::vector<uint8_t>& record);
    void handleVerb(uint8_t v, uint8_t option);
    static bool acceptable(uint8_t option);
    void handleSubnegotiation(const std::vector<uint8_t>& sb);
    bool acceptableTerminalType();
    static bool classifyTerminalType(const std::string& type, StationKind& kind);
    void signalReadyOnce();
    void parseEnvironment(const std::vector<uint8_t>& sb);
    static std::string readEnvironToken(const std::vector<uint8_t>& sb, std::size_t& i);
    static std::string verbName(uint8_t v);
    static std::string optionName(uint8_t o);
    void close(const std::string& why);
    std::string label() const;

    SocketHandle client_;
    std::string peer_;
    GuardedTracer trace_;
    StationKind kind_;

    mutable std::mutex stateGate_;   // label, callbacks, negotiated state
    std::string label_;
    DeliverFn deliver_;
    ReadyFn ready_;
    MismatchFn mismatch_;
    ClosedFn closed_fn_;
    std::string terminalType_, deviceName_, userName_;
    std::map<std::string, std::string> environment_;
    // Option state, per RFC 854's rule that a party "only requests a change
    // in option status": a response is sent when the state changes and not
    // otherwise, which is what stops a WILL/DO exchange looping forever.
    std::set<uint8_t> peerWill_, peerDo_, weSentDo_, weSentWill_;

    std::mutex sendGate_;
    std::thread reader_;
    std::atomic<bool> closed_{false};
    std::atomic<bool> readySignalled_{false};
    static std::atomic<int> negotiationTimeoutMs_;
    int sessionNegotiationTimeoutMs_ = kDefaultNegotiationTimeoutMilliseconds;   // fixed at start()
};

}  // namespace sim36::host
