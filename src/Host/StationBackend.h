// The host side of a display or printer station: one listening socket, at
// most one attached session, records in and records out.
//
// This is the RFC 1205/Telnet transport seam, and it is deliberately
// primitive.  Nothing here mentions an IOB, an ACE or an SVC; a microcode
// control storage processor modelling the work station IOP below itself
// would drive exactly these methods, because a record of 5250 data stream
// bytes is what the wire carries whichever processor built it.
//
// What the backend owns: the listening socket and the attached client;
// Telnet option negotiation (RFC 1205 section 2, RFC 2877 section 3); the
// RFC 1205 section 3 record header, IAC doubling and IAC EOR.  What it does
// not own: the station's port and address, its device code, its unit block,
// which IOB command produced a record or which opcode a command maps to.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Host/ConsoleDisplay.h"
#include "Host/GuardedTracer.h"
#include "Host/HostFile.h"
#include "Host/PrintTray.h"
#include "Host/Sockets.h"
#include "Host/TerminalSession.h"
#include "Monitor/Tracer.h"

namespace sim36::host {

// The half of a station's host side that is the same whichever kind it is:
// one listening socket, at most one attached session, and the accounting.
// A printer endpoint and a display endpoint differ ONLY in how records are
// framed and what flows over them; the negotiation, the one-session-per-
// endpoint rule and the attach/detach lifecycle are identical.
class StationBackend {
public:
    StationBackend(StationKind kind, const std::string& host, int port, const std::string& label,
                   monitor::Tracer* trace, std::function<void()> signalMachine);
    virtual ~StationBackend();
    StationBackend(const StationBackend&) = delete;
    StationBackend& operator=(const StationBackend&) = delete;

    StationKind kind() const { return kind_; }
    const std::string& label() const { return label_; }
    std::string endpoint() const { return host_ + ":" + std::to_string(port_); }
    int port() const { return port_; }

    // True once the listener is bound.  A port of zero means this endpoint
    // is not served, which is a legitimate configuration.
    virtual bool listening() const { return listener_ != kInvalidSocket; }
    virtual bool attached() const;
    // True once Telnet negotiation has reached 5250 mode (RFC 1205 section
    // 2: Binary, End-Of-Record and Terminal-Type agreed).  Records sent
    // before this are refused rather than written.
    virtual bool ready() const;
    // The terminal type the client answered with ("IBM-3180-2" for a
    // display, "IBM-3812-1" for a printer); empty until it has.
    std::string terminalType() const;
    // RFC 2877 section 4's DEVNAME, empty when the client sent none.
    std::string deviceName() const;
    // RFC 1572's USER, empty when the client sent none; recorded only,
    // because sign-on happens inside SSP.
    std::string userName() const;

    // The power-off latch: a client hanging up is the twinax display being
    // switched off.  Set on whichever thread notices the socket is gone,
    // consumed on the guest thread.
    bool powerOffPending() const { return powerOffPending_; }
    // Guest thread only: read and clear the power-off latch.
    bool takePowerOffPending();
    // Hang up on the attached client, as if it had hung up itself.  False
    // when there is none.
    bool disconnectClient();
    // The attached client, for a list of sessions; nullopt when there is none.
    std::optional<TerminalSessionInfo> clientInfo(const std::string& station) const;
    // Read-only view of the device-attention latch, safe for diagnostics
    // because it does not consume the edge.
    bool attentionPending() const { return attentionPending_; }
    // Guest thread only: read and clear the attention latch.
    bool takeAttentionPending();

    long long sessionsAccepted() const { return sessionsAccepted_; }
    long long sessionsRefused() const { return sessionsRefused_; }
    long long sessionsRejected() const { return sessionsRejected_; }
    long long recordsSent() const { return recordsSent_; }
    long long recordsDropped() const { return recordsDropped_; }
    long long bytesSent() const { return bytesSent_; }
    long long recordsReceived() const { return recordsReceived_; }
    long long bytesReceived() const { return bytesReceived_; }

    virtual void listen();
    // Move a session-owned listener without reconstructing a guest machine.
    // An attached client is necessarily disconnected because its TCP
    // endpoint cannot migrate.
    void rebind(const std::string& host, int port, monitor::Tracer* trace, std::function<void()> signalMachine);
    // Retarget a persistent listener to the currently constructed machine's
    // trace and native-event doorbell, or back to the chassis.
    void bindMachine(monitor::Tracer* trace, std::function<void()> signalMachine);
    // Begin a new machine lifetime without disturbing the host listener or
    // its client.  An attached device is presented to the new adapter as an
    // attention edge, just as a device connected before a physical IPL is
    // present when the controller starts polling.
    virtual void resetForMachine();

    // Take over a session that some other listener negotiated: the station
    // multiplexer's handover.  The session arrives ALREADY in 5250 mode, so
    // the present edge an ordinary accept raises is raised here instead.
    // False when this endpoint already has a live client.
    virtual bool adoptSession(std::shared_ptr<TerminalSession> session);
    // Hand the live session back to whoever gave it to us, WITHOUT closing
    // it (the other half of adoptSession, for `reset`).  nullptr when there
    // is no live session to give back.
    virtual std::shared_ptr<TerminalSession> releaseSession();
    // Detach without destroying the endpoint: a slot persists across
    // disconnects, it is not created and destroyed.
    virtual void detach();
    virtual void dispose();

protected:
    // The session that owned this endpoint has gone away.  Only a session
    // that reached 5250 mode was ever present to the guest, so only that
    // one powers off.
    virtual void onSessionGone(const std::shared_ptr<TerminalSession>& session);
    // Accept/session thread: record that this device raised an I/O
    // attention.  Touches no guest storage, just the latch.
    void raiseAttention();
    // Latch "the display was switched off" for the guest thread.
    void latchPowerOff();
    // Wake the machine's guest-thread event pump after host-side state
    // changes; never touches guest storage.
    void signalMachine();
    void resetAttention(bool pending);
    std::shared_ptr<TerminalSession> session() const;
    // Whether a network client, as opposed to an intrinsic device attachment
    // such as the operator console, currently owns this endpoint.
    bool sessionAttached() const;
    // One complete record arrived from the client.
    virtual void onRecord(const WorkstationRecord& record) = 0;
    // Negotiation reached 5250 mode.  Called once per session.
    virtual void onReady() {}
    // The ordinary display attachment raises a device-present edge.
    virtual void sessionAdopted() { sessionReady(); }
    void countReceived(const WorkstationRecord& r);
    // Put an already-framed logical record on the wire.  False, and a
    // counted drop, when there is nowhere to put it.
    bool sendRecord(const std::vector<uint8_t>& record, int payloadBytes, const std::string& what);

    GuardedTracer trace_;
    std::atomic<long long> recordsSent_{0}, recordsDropped_{0}, bytesSent_{0}, recordsReceived_{0}, bytesReceived_{0};

private:
    void acceptLoop();
    void stopListener();
    void onKindMismatch(const std::string& terminalType, StationKind announced);
    void sessionReady();
    void installSession(std::shared_ptr<TerminalSession> session);

    StationKind kind_;
    std::string host_;
    int port_;
    std::string label_;
    std::mutex bindingGate_;   // signalMachine_, and every call through it
    std::function<void()> signalMachine_;
    SocketHandle listener_ = kInvalidSocket;
    std::thread accept_;
    std::atomic<bool> stopping_{false};
    mutable std::mutex sessionGate_;
    std::shared_ptr<TerminalSession> session_;
    std::atomic<bool> attentionPending_{false};
    std::atomic<bool> powerOffPending_{false};
    std::atomic<long long> sessionsAccepted_{0}, sessionsRefused_{0}, sessionsRejected_{0};
};

// A display station's host side.  The console attachment decodes to the
// operator interface instead of a socket; every other display is a telnet
// client.
class WorkstationBackend : public StationBackend {
public:
    // The park slot: the newest arrival overwrites the previous one, so the
    // drop policy is last-writer-wins.  The distinction between an
    // acceptable, parked and discarded response needs the outstanding-invite
    // state, which lives on the guest side of the single-owner boundary.
    static constexpr int kInboundLimit = 1;
    // Save-Screen replies are solicited, so they keep a real queue.
    static constexpr int kSaveResponseLimit = 8;

    struct DiagnosticRecord {
        long long sequence = 0;
        std::string direction;
        std::string disposition;
        WorkstationOpcode opcode = WorkstationOpcode::NoOperation;
        WorkstationRecordFlags flags = WorkstationRecordFlags::None;
        std::vector<uint8_t> data;
    };
    struct DiagnosticQueues {
        std::vector<WorkstationRecord> input;
        std::vector<WorkstationRecord> saveScreen;
        bool headStatusTaken = false;
    };

    WorkstationBackend(const std::string& host, int port, const std::string& label, monitor::Tracer* trace,
                       std::function<void()> signalMachine)
        : StationBackend(StationKind::Display, host, port, label, trace, std::move(signalMachine)) {}
    ~WorkstationBackend() override;

    // The console attachment's decoder; nullptr for an ordinary display.
    ConsoleDisplay* console() { return console_.get(); }
    bool isConsoleAttachment() const { return console_ != nullptr; }
    // A TN5250 client may mirror and operate the intrinsic system console
    // without replacing its monitor-side attachment.
    bool consoleClientAttached() const { return sessionAttached(); }
    // Attach this station to the emulator's operator interface rather than
    // to a listener: work-station address 0.0 is the console on every 5250
    // machine, it must be present for the IPL to complete, so it reports
    // itself present from power-on and never negotiates.
    void attachConsole() { console_ = std::make_unique<ConsoleDisplay>(); }
    // The console attachment's display as a checkpoint carries it: what the
    // screen shows, its format table and cursor, and the read command the
    // guest's last Put/Get ended with.
    struct ConsoleCheckpoint {
        ConsoleDisplay::RetainedState display;
        std::vector<uint8_t> readCommand;
    };
    ConsoleCheckpoint captureConsoleCheckpoint() const;
    // Put a restored console's screen back.  A mirror client already
    // attached is repainted at once; one that attaches later gets the same
    // image and read command any attaching client does.
    void restoreConsoleCheckpoint(const ConsoleCheckpoint& state);
    // Host-side half of a display power-off: whatever the departed client
    // left parked can never be read by the guest, and the next client starts
    // with input disabled until the guest invites it.  After powerCycle the
    // client is still there: its screen is cleared and it is present again.
    void clearForPowerOff();
    // Switch the display off and on with its client connected.  The guest
    // sees the power-off first; the present edge follows once it has
    // consumed that (clearForPowerOff), so neither hides the other.  False
    // with no client in 5250 mode, and for the console, which is never off.
    bool powerCycle();
    // Between powerCycle and the guest consuming its power-off.
    bool powerCyclePending() const { return powerCycle_; }
    // Send the console's image to its client again.  False with no client.
    bool repaintConsole();
    // The session this display was serving has ended (the machine was reset,
    // re-IPLed or torn down): clear the screen, leave the keyboard locked,
    // discard queued input, and discard anything the client sends until the
    // next session writes to the display.
    void endSession(const std::string& why);
    // Tell the client something the guest never will: for example that the
    // operating system has no work station at this address, so nothing will
    // ever write to this display.  Clears the screen, writes the lines from
    // row 2 with the keyboard locked, and marks the screen stale so anything
    // typed on it is discarded.  Host transport only: no guest storage, no
    // terminal unit block, no attention.  False when no client can be told.
    bool presentHostNotice(const std::vector<std::string>& lines);

    // How an inbound record is handled.  Only Input may occupy the input
    // park, so nothing else can evict a keystroke.
    enum class InboundClass {
        Input,              // Put/Get or No-op carrying cursor + AID
        Control,            // ATN / SRQ
        SaveResponse,       // opcode 04
        ReadScreenResponse, // the regen buffer answering an outstanding Read Screen
        TypedScreen,        // the same, from the console's terminal for a Save Screen
        Immediate,          // and its answer to a Read Immediate
        NegativeResponse,   // ERR flag: sense data for rejected output
        TestRequest,        // TRQ flag
        HelpInError,        // HLP flag
        Acknowledgement,    // header-only Cancel Invite / No-op
        Ignored
    };
    static InboundClass classify(const WorkstationRecord& r);
    static const char* classificationName(InboundClass c);

    bool adoptSession(std::shared_ptr<TerminalSession> session) override;
    std::shared_ptr<TerminalSession> releaseSession() override;
    bool listening() const override { return isConsoleAttachment() || StationBackend::listening(); }
    bool attached() const override { return isConsoleAttachment() || StationBackend::attached(); }
    bool ready() const override { return isConsoleAttachment() || StationBackend::ready(); }
    void listen() override { if (!isConsoleAttachment()) StationBackend::listen(); }
    void resetForMachine() override;

    int pendingInput() const;
    // An Attention or System Request nothing has taken yet.
    bool unsolicitedRequestPending() const { return unsolicitedRequest_ != WorkstationRecordFlags::None; }
    int pendingSaveScreens() const;
    int pendingReadScreens() const;
    // A bounded, non-consuming record of the wire-level terminal exchange.
    std::vector<DiagnosticRecord> captureDiagnosticHistory() const;
    // Non-consuming deep copy of both wire queues for a panic dump.
    DiagnosticQueues captureDiagnosticQueues() const;

    // Input enabled for this endpoint.  It is held here because it SELECTS
    // THE OPCODE: a data stream sent with input enabled is Put/Get, without
    // it Output Only (RFC 1205 section 4).
    bool inputEnabled() const { return inputEnabled_; }
    bool setInputEnabled(bool enabled);
    // Whether the guest waits for an operator's answer: input is enabled and
    // no input record has arrived since the guest's last record.  A display
    // locks its keyboard when it sends an AID; until the guest writes again
    // a key pressed is type-ahead, taken by whatever reads next.
    bool awaitingInput() const { return inputEnabled_ && !answered_; }
    // Inject one operator response from the monitor, through the SAME
    // inbound path a telnet reader uses.
    bool injectConsoleInput(uint8_t aid);
    // The console's Attn or Sys Req key from the monitor: the out-of-band
    // RFC 1205 control a TN5250 client sends (a header-only record with the
    // ATN or SRQ flag), through the same inbound path.  False for any other
    // flag, or when this is not the console attachment.
    bool injectConsoleControl(WorkstationRecordFlags key);
    // The display's message-waiting indicator.  The A/36 host's 5250 display
    // set-on / set-off message-waiting actions pass special opcode 11 / 12 to
    // the display, and its TN5250 driver's set and reset of the indicator
    // send exactly that as a header-only record: RFC 1205 opcode 0B Turn On
    // Message Light or 0C Turn Off Message Light.  The console attachment also shows it on the
    // operator interface.  The indicator outlives the client: a client that
    // attaches later is told it is on.
    bool messageWaiting() const { return messageWaiting_; }
    bool setMessageWaiting(bool on);
    bool sendDataStream(const uint8_t* data, int offset, int length);
    // Console only: how many times the console's decoded image has been
    // sent to a client (one attaching, or the client after a checkpoint
    // restore).  The image is 24 x 80; a console host whose screen is
    // 27 x 132 paints it again when this moves.
    long long consoleImagesPresented() const { return consoleImages_; }
    // One atomic display operation.  PUT-with-invite is RFC 1205 Put/Get
    // carrying the write and its appended read command in the same logical
    // record.
    bool sendPut(const uint8_t* data, int offset, int length, bool withInvite);
    bool sendSaveScreen();
    // The 5250 Read Screen command (ESC 62), sent as RFC 1205 opcode 08.  A
    // terminal answers with its regen buffer, one byte per screen position
    // and nothing else (lib5250 session.c tn5250_session_read_screen_immediate
    // sends it as a No-op record).  The console answers from its own decoded
    // buffer at once.  False when no terminal can be asked.
    bool sendReadScreen();
    bool sendRestoreScreen(const uint8_t* data, int offset, int length);
    bool sendSavedReadMode(uint8_t mode);

    // The screen size SSP asks for and the screen the client said it is.
    // SSP decides whether a station is 27x132 from the device code its own
    // configuration (CNFIGSSP) gives the station, never from the terminal,
    // and switches it with Clear Unit Alternate (ESC 20).  A client that
    // negotiated a 24x80 terminal type (RFC 1205 section 2: IBM-3179-2 and
    // the rest) has said it cannot show that.  The record still goes to the
    // client unchanged, because it is what the guest wrote and many clients
    // switch to 27x132 anyway; the operator is told once per session.
    static bool requestsWideScreen(const uint8_t* data, int offset, int length);
    // Clear Unit Alternate records sent to a client that negotiated a 24x80
    // display terminal type.
    long long wideRequestsToNarrowClient() const { return wideToNarrow_; }
    // The client's display terminal type, with the screen it is ("IBM-3179-2
    // (24x80)"); empty with no client.
    std::string terminalDescription() const;
    // Take the next data stream the station sent, verbatim, or false.
    bool tryTakeInput(std::vector<uint8_t>& stream);
    // True when the record whose status is about to be reported carries
    // modified field bytes beyond the cursor and AID.
    bool pendingInputHasFields() const;
    // Return cursor/AID from the head record once, without dequeuing it.
    bool tryTakeInputStatus(uint16_t& cursor, uint8_t& aid);
    // True while the head record carries a cursor/AID status that has not
    // been reported yet.  Until it has, the record must not be consumed and
    // its attention must not be dropped.
    bool inputStatusPending() const;
    // Take an out-of-band RFC 1205 Attention/System Request control.  These
    // are not cursor/AID input and must never occupy the input-field park.
    bool tryTakeUnsolicitedRequest(WorkstationRecordFlags& flags);
    bool tryReceive(WorkstationRecord& record);
    // What the console's terminal showed when the screen was saved: one byte
    // a position, and the cursor.  No cells when it was not asked.
    struct TypedScreen {
        std::vector<uint8_t> cells;
        // The answer to a Read Immediate: the cursor, and a text screen's changed lines.
        std::vector<uint8_t> now;
        int row = 0, col = 0;
        // Into a decoded copy of the same screen.
        void into(ConsoleDisplay& display) const;
    };
    bool tryTakeSaveScreen(std::vector<uint8_t>& body, TypedScreen* typed = nullptr);
    // Until the console answers a Save Screen without its terminal; -1 when
    // it is not waiting for one.
    int millisecondsUntilSaveAnswer() const;
    bool saveAnswerAwaited() const { return saveWaits_; }
    bool tryTakeReadScreen(std::vector<uint8_t>& image);
    // Harness entry point: the monitor's `send <station> input` exercises the receive
    // path without a client attached, by the same route a client's records
    // take.
    void injectInput(const WorkstationRecord& record);

protected:
    void onSessionGone(const std::shared_ptr<TerminalSession>& session) override;
    void sessionAdopted() override;
    void onRecord(const WorkstationRecord& r) override { enqueue(r, true); }

private:
    // fromClient: the record came off a socket (as opposed to the monitor's
    // injection), so it can have been typed on a stale screen.
    void enqueue(const WorkstationRecord& r, bool fromClient);
    void noteOutput(WorkstationOpcode opcode);
    // consoleGate_ held.
    std::vector<uint8_t> consoleImageLocked(bool keyboardUnlocked) const;
    // consoleGate_ held: the client's text lines go into console_.  Not done as
    // they arrive: a client on this machine can answer inside send().
    void takeClientInputLocked() const;
    // The console's Save Screen.  Its terminal is asked for the characters
    // typed there (Read Screen), when it is known to answer.  One in this
    // program has answered when send() returns.  A TN5250 client is asked once
    // after its first key, and from its answer on for every Save Screen; the
    // answer has kSaveWait to come.  Without one the console's own copy is it.
    static constexpr std::chrono::milliseconds kSaveWait{500};
    void askClient();
    bool askForScreen(TerminalSession& session);
    // consoleGate_ held.
    void finishSaveLocked();
    // gate_ held: the answer is there, or is not waited for any longer.
    bool saveDueLocked() const;
    // consoleGate_ held: send the console's image to a mirror client,
    // unlocked and followed by the outstanding read command when the guest
    // is reading.
    void presentConsoleLocked(TerminalSession& session, const char* why);
    void appendDiagnosticLocked(const char* direction, const char* disposition, WorkstationOpcode opcode,
                                WorkstationRecordFlags flags, const uint8_t* data, int offset, int length);
    bool send(WorkstationOpcode opcode, WorkstationRecordFlags flags, const uint8_t* data, int offset, int length);
    // After a record went to the client: count and report a 27x132 request
    // the client's terminal type cannot show.
    void noteScreenSize(const std::shared_ptr<TerminalSession>& session, const uint8_t* data, int offset, int length);

    static constexpr int kDiagnosticHistoryLimit = 64;
    mutable std::mutex gate_;
    std::deque<WorkstationRecord> inbound_;
    std::deque<WorkstationRecord> saveResponses_;
    // Console only: what its client sent and console_ has not taken yet.
    mutable std::deque<std::vector<uint8_t>> clientInput_;
    // With each of the console's saveResponses_.
    std::deque<TypedScreen> savedTyped_;
    // Read Screens the console's terminal has not answered, whether it ever
    // did, and the Save Screen that waits for an answer.  gate_ held.
    int asked_ = 0;
    bool clientAsked_ = false, clientAnswers_ = false, askedNow_ = false;
    // Written with gate_ held, read without it.
    std::atomic<bool> saveWaits_{false};
    std::vector<uint8_t> clientCells_, clientNow_;
    std::chrono::steady_clock::time_point saveDeadline_;
    // Where the last input left the cursor, until the next output.
    // consoleGate_ held.
    mutable int clientRow_ = 0, clientCol_ = 0;
    // Read Screen: requests sent and not yet answered, and the answers not
    // yet taken.  A No-op record is input or a Read Screen answer depending
    // only on whether a Read Screen is outstanding, so the count is what
    // tells them apart.  gate_ held.
    int readScreensOutstanding_ = 0;
    std::deque<std::vector<uint8_t>> readScreenResponses_;
    std::deque<DiagnosticRecord> history_;
    // Written with gate_ held, read without it.
    std::atomic<WorkstationRecordFlags> unsolicitedRequest_{WorkstationRecordFlags::None};
    bool headStatusTaken_ = false;
    long long historySequence_ = 0;
    // Set when a session ends or a machine lifetime begins; cleared by the
    // first output of the next one.  gate_ held.
    bool staleScreen_ = false;
    // Set when a power cycle reaches the guest, cleared with staleScreen_: a
    // Save Screen answer now is one the guest has given up on.  gate_ held.
    bool cycledScreen_ = false;
    std::atomic<bool> powerCycle_{false};
    std::atomic<bool> inputEnabled_{false};
    // An input record arrived after the guest's last record (awaitingInput).
    std::atomic<bool> answered_{false};
    std::atomic<bool> messageWaiting_{false};
    std::atomic<long long> wideToNarrow_{0};
    std::atomic<long long> consoleImages_{0};
    // The session already told about a 27x132 request.  gate_ held.
    std::weak_ptr<TerminalSession> wideWarned_;
    // Console only, consoleGate_ held: the read command the last Put/Get
    // ended with.
    std::vector<uint8_t> lastReadCommand_;
    // Serializes console decode + mirror with a client attaching to the
    // console, and guards the decoder against the attaching thread.
    mutable std::mutex consoleGate_;
    std::unique_ptr<ConsoleDisplay> console_;
};

// The host side of a printer station: one endpoint, one attached 5250
// printer client, and the RFC 2877 pass-through framing that client
// expects.  RFC 2877 gives printers their own record layout (section 10, a
// ten-octet pass-through header), their own startup handshake (section 9, a
// startup response record the server owes the client the moment negotiation
// completes) and their own acknowledgement (section 10.2, a print complete
// record for every print record).  What crosses the seam above is still
// bytes: the guest hands over a data stream by address (SA21-9436 5-50), and
// what goes into a print record is what SSP wrote.
class PrinterBackend : public StationBackend {
public:
    // Byte 9 of the pass-through header, RFC 2877 section 10: "'01'X
    // Print/Print complete", "'02'X Clear Print Buffers".
    static constexpr uint8_t kOpcodePrint = 0x01;
    static constexpr uint8_t kOpcodeClear = 0x02;
    // Byte 6 on a print record is 0A, giving six bytes of zero pad after
    // the opcode, so print data starts at byte 16.
    static constexpr uint8_t kPrintHeaderLength = 0x0A;
    static constexpr int kPrintRecordHeaderBytes = 6 + kPrintHeaderLength;
    // RFC 2877 section 9's response codes: I902 when a session starts.
    static constexpr const char* kResponseSessionStarted = "I902";

    PrinterBackend(const std::string& host, int port, const std::string& label, monitor::Tracer* trace,
                   std::function<void()> signalMachine, const std::string& output = "tn5250",
                   const std::string& outputPath = "", const std::string& paper = "green")
        : StationBackend(StationKind::Printer, host, port, label, trace, std::move(signalMachine)),
          output_(output), outputPath_(outputPath), paper_(paper) {}
    ~PrinterBackend() override;

    // The eight-character system name the startup response carries; nothing
    // on the volume supplies one, so it is the emulator's.
    std::string systemName = "S36REFEM";
    // The ten-character object name: the device this session is.  Set from
    // the station's identity by the device model above.
    std::string objectName = "PRT       ";
    // The station's port.address, for a tray job's description.  Set by the
    // device model above.
    std::string stationId;

    long long startupResponsesSent() const { return startupResponsesSent_; }
    long long printCompletesReceived() const { return printCompletesReceived_; }
    long long jobsEnded() const { return jobsEnded_; }
    const std::string& output() const { return output_; }
    const std::string& outputPath() const { return outputPath_; }
    const std::string& paper() const { return paper_; }
    bool networkOutput() const { return output_ == "tn5250"; }
    bool listening() const override { return networkOutput() && StationBackend::listening(); }
    bool attached() const override { return networkOutput() ? StationBackend::attached() : true; }
    // A client is ready once it has its startup response: no print record
    // may go before that.
    bool ready() const override { return networkOutput() ? StationBackend::ready() && greeted() : true; }
    // The last data stream could not be written to the output file.
    bool outputFailed() const { return outputFailed_; }
    void listen() override { if (networkOutput()) StationBackend::listen(); }

    // RFC 2877 section 9's startup response record, built from figure 1
    // BYTE FOR BYTE: only the response code at +16, the system name at +20
    // and the object name at +28 are substituted.
    static std::vector<uint8_t> startupResponse(const std::string& code, const std::string& systemName,
                                                const std::string& objectName);
    // The renderer's carriage: a column-addressed line buffer and the
    // paper's position.  It persists across Output Data records because a
    // record can end in the middle of a line or of a control sequence.
    struct ScsRenderState {
        std::vector<std::string> cells;   // one UTF-8 character per column; "" never printed
        int column = 0;                   // 0-based print position on the line
        int line = 1;                     // 1-based line on the current page
        bool ideographic = false;         // between SO and SI
        std::vector<uint8_t> pending;     // an incomplete control or DBCS pair
    };
    // Render the SCS subset emitted by SVC 26 for the human-readable console
    // lister.  Network and file printers continue to receive the byte stream
    // verbatim.
    static std::vector<std::string> renderConsoleDataStream(const uint8_t* data, int offset, int length);
    // The same rendering as the txtout/pdfout job files: one line per
    // printed line, a form feed line at each new page, no diagnostics.
    static std::string renderTextDataStream(const uint8_t* data, int offset, int length);
    // One print record (RFC 2877 section 10 figure 4), first and last of
    // chain because one Output Data command is one complete data stream.
    // A stream too long for one record's 16-bit length is sent as a chain.
    // False when it was not printed whole.  A file output keeps what it did
    // write of the stream, and the same stream sent again writes the rest.
    bool sendDataStream(const uint8_t* data, int offset, int length);
    // The refused stream will not be sent again.
    void forgetRefusedStream() { refusedStream_.clear(); }
    // The most print data one record can carry: its length field is 16
    // bits and counts the header too.
    static constexpr int kMaxPrintDataPerRecord = 0xFFFF - kPrintRecordHeaderBytes;
    // The chain of print records sendDataStream puts on the wire.
    static std::vector<std::vector<uint8_t>> printRecords(const uint8_t* data, int offset, int length);
    // The machine that printed is going: an open txtout, pdfout or tray job
    // is finished, so the next machine starts one of its own.
    void endMachineJob();
    // Forget the open job without publishing it.
    void dropJob();
    // End the job: RFC 2877 section 10.3's null print record, "the last
    // print command the server sends to the client for a print job", or
    // the txtout/pdfout job file or the finished tray job.  A job that printed nothing is not a job:
    // no file, no null record, no "[end of job]", and false is not returned
    // for it - there was nothing to fail.  The bytes such a job held (SCS
    // positioning, say) are dropped for a local output and, for a client,
    // simply lead the next job, where they have been sent already.
    bool endJob();
    // Has anything printed since the last job ended?
    bool jobHasOutput() const;
    std::string name() const { return label(); }

    // What a local (non-network) output holds between two Output Data
    // records: the console lister's carriage, and the txtout/pdfout/tray job
    // not yet ended.  A file output appends each record as it arrives and holds
    // nothing.  The checkpoint carries this so a restored machine continues
    // the job it was printing.
    struct HostState {
        ScsRenderState console;
        std::vector<uint8_t> job;
        // Whether a console or client job had printed.  A checkpoint that
        // does not say has it true, which costs at most one end of job.
        bool printed = true;
    };
    HostState captureHostState() const { return HostState{console_, jobBytes_, streamPrinted_}; }
    void restoreHostState(const HostState& state)
    {
        console_ = state.console;
        // The tray job that was printing stops here; the restored one gets a
        // folder of its own.
        tray_.abandon();
        trayFailed_ = false;
        jobBytes_ = state.job;
        streamPrinted_ = state.printed;
    }
    // A live client session: the one printer state a checkpoint cannot
    // carry, because the client is on the other end of a socket.
    bool liveSession() const { return networkOutput() && StationBackend::attached(); }

protected:
    void onReady() override;
    void onRecord(const WorkstationRecord& r) override;

private:
    static std::vector<uint8_t> printRecord(const uint8_t* data, int offset, int length, uint8_t flags);
    static void putEbcdic(std::vector<uint8_t>& into, int at, const std::string& s, int width);
    static uint8_t ebcdic(char c);

    std::string output_;
    std::string outputPath_;
    std::string paper_;
    bool sendPrintRecord(const std::vector<uint8_t>& record, int payload, const std::string& what);
    bool writeOutputFile(const uint8_t* data, std::size_t length);
    // Unbuffered, so what a failed write did put in the file is known.
    UniqueFile outputFile_;
    std::vector<uint8_t> refusedStream_;
    std::size_t refusedWritten_ = 0;   // how much of it is in the file
    std::atomic<bool> outputFailed_{false};
    // The client that has had this printer's startup response.
    bool greeted() const;
    mutable std::mutex greetedGate_;
    std::weak_ptr<TerminalSession> greeted_;
    // txtout, pdfout and tray gather a job here and publish it when it ends.
    bool jobOutput() const { return output_ == "txtout" || output_ == "pdfout" || output_ == "tray"; }
    std::vector<uint8_t> jobBytes_;
    // Publish the txtout/pdfout/tray job.  `published` says whether one was
    // made: a job whose text is empty makes none.
    bool finishDirectoryJob(bool& published);
    // A tray job is on disk from its first printed character on, so that it
    // can be seen while it prints and survives a crash.
    PrintTrayWriter tray_;
    bool trayFailed_ = false;   // written whole at its end instead
    bool startTrayJob(std::string& error);
    void continueTrayJob(const uint8_t* data, std::size_t length);
    bool finishTrayJob(const std::string& text);
    // For console, file and TN5250 output, whose bytes are not kept: did a stream
    // since the last end of job render any text?  A stream is judged on its
    // own, so a control sequence split across two streams can only make
    // this true too early, never hide a printed job.
    bool streamPrinted_ = false;
    // A job that could not be written is kept, raw, as job-N.failed beside
    // the output, and the buffer is emptied so the next job starts clean.
    // False when it could not be kept either.
    bool preserveFailedJob(const std::string& reason, const std::string& preferredName);
    // Console output is a stream: guest Output Data records can end in the
    // middle of either a word or an SCS control sequence.
    ScsRenderState console_;

    std::atomic<long long> startupResponsesSent_{0}, printCompletesReceived_{0}, jobsEnded_{0};
};

}  // namespace sim36::host
