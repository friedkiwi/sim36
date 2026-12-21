// The communications lines behind SVC 44, Data Communications IOCH.
//
// On an Advanced/36 SVC 44 is answered by the A/36 host: the SVC handler builds
// the request's action, a per-line task (the SDLC line code, the host's
// reimplementation of the S/36 communications microcode) interprets the
// guest's blocks, and the 2609 communications IOP runs the SDLC data link
// itself (flags, FCS, polling, N(S)/N(R), retransmission, timers).  No host
// routine builds an SDLC control byte, so the guest never sees frames: a
// line works at the level of PIUs, XIDs, TEST and link events (contact,
// disconnect, station inop).  This model is that layer, transcribed from the
// Advanced/36's internal code (svc44 contract), with the IOP's side either:
//   - absent: the line is up and cabled to a modem, but no remote station
//     answers.  The IOP's commands go unanswered and are reported the way
//     its retry exhaustion is reported (status 21, timeout); or
//   - a CommLinkBackend, which carries the XIDs, TEST, contact, PIUs and
//     disconnects to a partner (the snusnu link).
//
// A line open is not answered at once.  The host's #CARW request first
// runs the SSP module #CARW through an SSP call request with a 19-byte parameter
// block; #CARW builds the line's descriptor, queues it on system queue
// header 5F, where the APPC and line tasks look a line up, and reports in
// the block's +3.  Only then is the PL carried out (the #CARW request's
// completion), and the line's link manager keeps the descriptor's address
// (at its +0x38).  The descriptor marks the line as held by the
// opening node (its +10, #CARW 116A), and #CARW refuses another open while
// that mark stands (+3 = 80, #CARW 1113; the PL ends with PL+8 = 10 and
// SSP reports SYS-1916, DLC open failure 43).  Terminate and detach (op 20)
// deallocates the line, and the A/36 host then deactivates its protocol
// (in the SDLC line code); the device's SNA quiesce action runs #CARW once
// more with the release form of the block, +2 = 00, which clears
// the mark and frees the descriptor (#CARW 13A5..13D5).
//
// The guest's blocks (all V unless marked I):
//   PL  line open: +7 line kind, +8 result, +9 line number, +25..27
//       data block address, +28..29 its length.
//   IS  request: +6 completion, +7 line type (2 SDLC secondary,
//       3 SDLC primary; 6 completes at once), +12 station address, +13..15
//       buffer, +16..17 its length, +18 exception flag, +20..21 received
//       length, +38 operation, +39 status, +42 line, +44..45 owning task id,
//       +63 prefix length, +65 the prefix.
// A request completes through its ACE (IOB+6 = 40|code, event 0800) with
// its result at IOB+39 (PL+8 for a line open).  Inbound traffic does not
// complete a request: the line fills one of the read blocks it built in
// system storage at enable and posts it to the owning task as a new ACE
// (a comm read completion post: event 0800, flags 68); the guest returns it with operation 01.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Devices/CommLinkBackend.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"

namespace sim36::devices {

// What the control processor does for the line model.
struct CommLineHost {
    // Assign system queue space for a read block; 0 when there is none.
    std::function<int(int bytes)> assignSystemStorage;
    // Takes the length that was assigned; the host frees the whole allocation.
    std::function<void(int address, int bytes)> freeSystemStorage;
    // Post a comm read completion (task id, block, event 0800, flags 68).  False when no task has
    // the id.
    std::function<bool(int taskId, int iob)> postToTask;
    // A request this model retained has completed (its ECM is already
    // posted): post its ACE to the requester.
    std::function<bool(int iob)> completeRetained;
    // The SSP call request: run the SSP `program` with XR2 at `parameterBlock`.  When
    // the call's worker ends, the host calls CommLines::sspCallReturned
    // with `token`.  False when the call could not be posted.
    std::function<bool(const std::string& program, int parameterBlock, uint64_t token)> callSsp;
    // The real address of page `page` of the task
    // work area behind storage block `block` (its +24..26); false when the
    // block has no such page.
    std::function<bool(int block, int page, int& real)> workAreaPage;
};

// Rate-limited operator messages: a line is printed when its state changes;
// the same state repeated is held back, and summarised at most once a
// minute, so a reconnect loop does not flood the console.
class OperatorLog {
public:
    using Sink = std::function<void(const std::string&)>;
    void setSink(Sink sink) { sink_ = std::move(sink); }
    // `state` keys the de-duplication; `message` is what is printed.
    void report(const std::string& state, const std::string& message, long long nowNs);
    static constexpr long long kRepeatIntervalNs = 60LL * 1000 * 1000 * 1000;

private:
    Sink sink_;
    std::string state_;
    long long lastPrintedNs_ = 0;
    int held_ = 0;
};

class CommLines {
public:
    // The IOP's line defaults, which OS/400 gives the line description
    // (when the host sets the SDLC node parameters): 7 retries (+278) of a command whose
    // reply timer is 3.0 s (+286/+288, 30 tenths).  An unanswered XID, SNRM
    // or TEST is sent 1 + 7 times before the IOP reports the station
    // inoperative (I: the field names are OS/400's FRAMERTY and the reply
    // timer; the values are V).
    static constexpr int kRetries = 7;
    static constexpr long long kReplyTimerNs = 3000LL * 1000 * 1000;
    static constexpr long long kNoResponseNs = (kRetries + 1) * kReplyTimerNs;
    // A secondary that stops being polled reports its station inoperative
    // when its inactivity timer runs out.  OS/400's SDLC line default
    // (INACTTMR 300 tenths) is taken for the IOP's [inferred: the value
    // the host's SDLC node parameters give is not decoded]; SSP's own SETCOMM
    // "secondary SDLC inactivity time-out" is 0-20 (SC21-8386-00 1.4.5).
    static constexpr long long kInactivityNs = 30000LL * 1000 * 1000;

    // Block layouts and codes.
    static constexpr uint16_t kEyeRequest = 0xC9E2;    // "IS"
    static constexpr uint16_t kEyeLineOpen = 0xD7D3;   // "PL"
    static constexpr uint16_t kEyeBsc = 0xC9C2;        // "IB"
    static constexpr uint16_t kEyeAsync = 0xC1C9;      // "AI"
    static constexpr uint16_t kEyeX25 = 0xE7F2;        // "X2"
    static constexpr int kOffLineOpenResult = 8;
    static constexpr int kOffLineOpenLine = 9;
    static constexpr int kOffLineType = 7;
    static constexpr int kOffStation = 12;
    static constexpr int kOffBuffer = 13;
    static constexpr int kOffBufferLength = 16;
    static constexpr int kOffException = 18;
    static constexpr int kOffReceived = 20;
    static constexpr int kOffOperation = 38;
    static constexpr int kOffStatus = 39;
    static constexpr int kOffLine = 42;
    static constexpr int kOffTask = 44;
    static constexpr int kOffPrefixLength = 63;
    static constexpr int kOffPrefix = 65;
    static constexpr int kReadBlockHeader = 108;      // system queue space assigned: size + 108

    enum Op : uint8_t {
        kOpReturnRead = 0x01, kOpWrite = 0x02, kOpDisconnect = 0x03, kOpXid = 0x04, kOpSnrm = 0x05,
        kOpTest = 0x06, kOpOpenStation = 0x07, kOpChangeXid = 0x0A, kOpEnable = 0x10,
        kOpTerminateDetach = 0x20, kOpTerminate = 0x40,
    };
    enum Status : uint8_t {
        kGood = 0x10, kXidNull = 0x11, kTestResponse = 0x12, kRequestDisconnect = 0x14, kDisc = 0x15,
        kSnrmReceived = 0x16, kXidFormat = 0x18, kTimeout = 0x21, kStationInUse = 0x23, kRejected = 0x41,
        kLineNotAvailable = 0x42, kPermanentError = 0x81, kAbnormalTermination = 0x83,
    };
    // Read block classes (IOB+39 on a read block).
    enum ReadClass : uint8_t { kData = 1, kXidBuffer = 2, kNoBuffer = 3, kTestBuffer = 4 };

    // The MLCA's IOB (5360/5362; CommLinesMlca.cpp cites each field).
    static constexpr int kOffMlcaProtocol = 0x07;
    static constexpr int kOffMlcaCommand = 0x0A;
    static constexpr int kOffMlcaModifier = 0x0B;
    static constexpr int kOffMlcaStation = 0x0C;
    static constexpr int kOffMlcaBuffer = 0x0D;     // 3 bytes
    static constexpr int kOffMlcaLength = 0x10;     // 2 bytes
    static constexpr int kOffMlcaStatus0 = 0x12;
    static constexpr int kOffMlcaStatus1 = 0x13;
    static constexpr int kOffMlcaReceived = 0x14;   // 2 bytes
    static constexpr int kOffMlcaLineCode = 0x18;   // 16 for line 1
    static constexpr int kOffMlcaResidual = 0x1E;   // 2 bytes
    static constexpr int kOffMlcaPrefixLength = 0x3F;   // a transmit's bytes at +40, sent before the buffer
    static constexpr int kOffMlcaPrefix = 0x40;         // a transmit's control byte
    static constexpr int kMlcaLineCodeBase = 0x15;
    // Status byte 0 (SY31-9017 30-523).
    enum MlcaStatus : uint8_t {
        kMlcaTimeout = 0x80, kMlcaFrameCheck = 0x40, kMlcaAdapterCheck = 0x20, kMlcaOverrun = 0x10,
        kMlcaInvalidFrame = 0x08, kMlcaAbortiveDisconnect = 0x04, kMlcaNotDataSetReady = 0x02, kMlcaIdle = 0x01,
    };
    // Completion codes, the low bits of IOB+06 under 40 ($MLIN 0288-029C).
    static constexpr int kMlcaError = 1;
    static constexpr int kMlcaControllerCheck = 4;
    // The primary's idle detect timer (SA21-9243-4 12-46: 3 s +- 30 %).
    static constexpr long long kMlcaIdleDetectNs = 3000LL * 1000 * 1000;
    static constexpr long long kMlcaPollPassNs = 131LL * 1000 * 1000;
    static constexpr int kMlcaPollEntry = 0x18;   // poll list entry stride

    // What deviceSvc does with the request's ACE.
    enum class Outcome {
        Completed,       // the ECM is posted; post the ACE now
        Retained,        // completes later through CommLineHost::completeRetained
        NoCompletion,    // the SVC handler frees the ACE: operation 01, which never completes
    };

    // Which SVC 44 a machine's lines answer.  The Advanced/36 hands its
    // lines to a communications IOP through the A/36 host (the PL/IS operation form
    // above); the 5360 and 5362 have the multiline communications adapter
    // (MLCA), driven by SSP's own line modules (#SDIT, #SDLC, #SDRI) with
    // adapter commands in IOB+0A/+0B.  See CommLinesMlca.cpp.
    enum class Adapter : uint8_t { Iop, Mlca };

    CommLines(machine::MachineState& m, monitor::Tracer& trace);
    ~CommLines();
    CommLines(const CommLines&) = delete;
    CommLines& operator=(const CommLines&) = delete;

    // The machine's lines (S/36 line numbers), each with nothing connected.
    void configure(const std::vector<int>& lines);
    void setAdapter(Adapter adapter) { adapter_ = adapter; }
    Adapter adapter() const { return adapter_; }
    // Carry `line` over a backend.  The doorbell is rung (from any thread)
    // when the backend has queued something.
    void attachBackend(int line, std::unique_ptr<CommLinkBackend> backend, std::function<void()> doorbell);
    void setHost(CommLineHost host) { host_ = std::move(host); }
    const CommLineHost& host() const { return host_; }
    // Operator messages (line attached, link up and down, refusals).
    void setOperatorSink(OperatorLog::Sink sink);
    // Time, in machine nanoseconds; the machine's clock by default.
    void setClock(std::function<long long()> now) { now_ = std::move(now); }

    // The token a line open gives its #CARW call, and the line it names.
    static uint64_t carwToken(int line) { return (kCarwTokenTag << 8) | static_cast<uint64_t>(line & 0xFF); }
    // The token of the #CARW call that releases a detached line's descriptor.
    static uint64_t carwReleaseToken(int line)
    {
        return (kCarwReleaseTokenTag << 8) | static_cast<uint64_t>(line & 0xFF);
    }
    // The native SSP call with `token` returned (its worker ended).  False
    // when no line is waiting for it.
    bool sspCallReturned(uint64_t token);

    // The #CARW request's parameter block (19 bytes).
    static constexpr int kCarwBlockBytes = 19;
    static constexpr int kOffCarwResult = 3;        // set by #CARW: 10 done, 01/02 failures
    static constexpr int kOffCarwDescriptor = 12;   // 3 bytes: the descriptor #CARW built

    // SVC 44 on a resolved block.  `resolve` maps a buffer field (+13) to a
    // real address, false when its page is not mapped.
    Outcome request(int iob, uint8_t q, const std::string& source,
                    const std::function<bool(int field, int& real)>& resolve);
    bool isRetained(int iob) const;
    // The requester ended: forget a retained request.
    bool cancel(int iob);

    // At a host boundary: take the backends' events and expire the IOP's
    // timers.  True when guest work was posted.
    bool service();
    // Cheap: whether service() has anything to do now.
    bool workPending() const;
    // -1 when no timer runs.
    int millisecondsUntilNextTimer() const;

    // `show comm`.
    std::string describe() const;

    // Snapshot: the lines' state as integers (the backends are host
    // configuration and are not carried).
    std::vector<int> capture() const;
    bool restore(const std::vector<int>& state, std::string& failure);

    bool hasLine(int line) const;

private:
    // An MLCA request the adapter holds: the IOB, its command (IOB+0A) and
    // its buffer, resolved when it was issued.
    struct MlcaHeld {
        int iob = 0;
        uint8_t command = 0;
        int buffer = 0;           // real address; 0 when the IOB has none
        int length = 0;           // IOB+10..11
        long long due = -1;       // complete at this time (8F), -1 when held
    };
    // The SDLC link state of the primary this model plays toward a
    // secondary guest over a link.
    enum class MlcaPeer : uint8_t { Idle, SnrmSent, Normal, DiscSent };
    struct ReadBlock {
        int iob = 0;
        int bufferBytes = 0;
        uint8_t cls = kData;
        bool held = false;        // posted to the guest, not yet returned
    };
    struct Pending {
        int iob = 0;
        uint8_t op = 0;
        long long deadline = -1;  // machine ns; -1 waits for the partner
        bool waitsForever = false;   // an operation the line task ignores
        // An XID or TEST the link could not deliver (no connection, no
        // route, the call refused) goes out again at this time, as the
        // IOP's next retry would: a call is placed again as soon as the
        // link is back, within the same retry budget.  -1 when none is due.
        long long retryAt = -1;
        std::vector<uint8_t> data;   // a TEST's information field, for the retry
    };
    struct Inbound {
        uint8_t cls = kNoBuffer;
        uint8_t status = kGood;
        uint8_t exception = 0;
        std::vector<uint8_t> data;
    };
    enum class Station : uint8_t {
        Inactive,          // line not enabled
        AwaitingContact,   // enabled; a secondary waits for the primary
        Open,              // primary: station opened (op 07)
        Contacted,         // data state
        // Primary: the partner ended the call (RD) or the station went
        // inoperative in data state.  The station still exists, and waits
        // for the guest's disconnect (the primary station machine's
        // waiting-for-disconnect state).
        AwaitingDisconnect,
    };
    struct Line {
        int number = 0;
        bool open = false;        // PL accepted
        bool enabled = false;
        bool primary = false;
        Station station = Station::Inactive;
        uint8_t stationAddress = 0;
        int owner = 0;            // task id from the enable block's +44
        int carwLineOpen = 0;     // the PL waiting for #CARW
        int carwBlock = 0;        // its parameter block
        bool carwReturned = false;
        // The descriptor #CARW built for the open line (link manager +0x38); 0
        // when the line holds none.
        int descriptor = 0;
        // The release #CARW runs after a detach: its parameter block, and
        // whether its worker ended.  A line open that comes meanwhile waits
        // for it (carwLineOpen set, carwBlock 0).
        int carwRelease = 0;
        bool carwReleaseReturned = false;
        std::vector<uint8_t> templateBytes;   // +7, +25..29 of the enable block
        std::vector<ReadBlock> pool;
        std::vector<uint8_t> localXid;        // the station's XID: PL data block, op 0A, op 04
        // A secondary's last XID from the primary; a primary's partner XID
        // command the link answered, held as the answer to the next XID.
        std::vector<uint8_t> receivedXid;
        std::deque<Inbound> inbound;
        std::vector<Pending> pending;
        std::unique_ptr<CommLinkBackend> backend;
        bool linkReady = false;
        bool partnerReady = false;   // the partner signalled its link ready
        bool xidSent = false;        // primary: the guest's XID went to the partner on this call
        bool writeBlocked = false;
        // The carrier is gone (CarrierLost, or the link down) under a
        // contacted station: the station hears nothing more, and at this
        // time (machine ns) its retries or inactivity timer report it
        // inoperative.  -1 when the line is not silent.
        long long silentUntil = -1;
        OperatorLog log;
        // The MLCA form (CommLinesMlca.cpp).
        uint8_t mlcaProtocol = 0;             // IOB+07 of the enable: 02 secondary, 03 primary
        bool mlcaReceiving = false;           // queue processing started (8300, or a primary's transmit)
        std::vector<MlcaHeld> mlcaQueue;      // requests the adapter holds, in arrival order
        long long mlcaIdleDeadline = -1;      // primary: idle detect after a frame with P
        // The remote station over a link (secondary guest): the frames
        // the guest has yet to receive, and the SDLC counts of the primary
        // this model plays.
        std::deque<std::vector<uint8_t>> mlcaToGuest;
        std::deque<std::vector<uint8_t>> mlcaEarlyPius;   // PIUs that came before the guest's UA
        MlcaPeer mlcaPeer = MlcaPeer::Idle;
        uint8_t mlcaVs = 0;                   // N(S) of the next I-frame to the guest
        uint8_t mlcaVr = 0;                   // N(S) expected from the guest
        uint8_t mlcaAcked = 0;                // the last N(R) the guest was given
        // A primary guest (CommLinesMlca.cpp, "autopoll"): the adapter's
        // walk of SSP's poll list, and the secondary station this model
        // plays at the far end of the cable.
        int mlcaPollIob = 0;                  // the start-autopoll IOB while autopoll runs
        int mlcaPollStart = 0;                // poll list entry the pass starts at (real)
        int mlcaPollNext = 0;                 // the next entry to fetch (real)
        int mlcaPollChain = 0;                // the current group's chain (real)
        uint8_t mlcaPollStation = 0;          // the station of the entry last processed
        bool mlcaPollStationSet = false;
        bool mlcaPollWaitsIdle = false;       // a normal poll went unanswered: idle detect ends autopoll
        long long mlcaPollDeadline = -1;      // the next pass of the poll list
        int mlcaPollPasses = 0;               // posted in the start IOB +14..15
        int mlcaPollRrs = 0;                  // ... and +16..17
        uint8_t mlcaIdleStation = 0;          // the station an idle detect is posted for
        uint8_t mlcaRemote = 0x01;            // the address the remote secondary answers with
        uint8_t mlcaGuestNr = 0;              // the guest's last N(R): our I-frames it has acknowledged
        enum class Await : uint8_t { None, Xid, Ua, Test } mlcaAwait = Await::None;
        bool mlcaRdPending = false;           // the partner ended the call: RD at the next poll
        std::deque<std::vector<uint8_t>> mlcaPartnerPius;   // PIUs waiting for the guest's poll
    };

    Line* line(int number);
    const Line* line(int number) const;
    long long now() const;

    Outcome lineOpen(int iob, const std::function<bool(int, int&)>& resolve);
    int lineOpenProtocol(int iob) const;
    int buildCarwBlock(int iob, int number);
    bool startCarw(Line& l, int iob, std::string& why);
    bool finishCarw(Line& l);
    void releaseDescriptor(Line& l);
    bool finishCarwRelease(Line& l);
    std::string openLine(Line& l);
    std::vector<uint8_t> lineOpenXid(int iob, const std::function<bool(int, int&)>& resolve);
    Outcome sdlcRequest(int iob, const std::function<bool(int, int&)>& resolve);
    // status < 0 leaves +39 alone.
    Outcome complete(int iob, int status, int code, const std::string& why);
    void completeLater(Line& l, int iob, uint8_t status, const std::string& why);
    void retain(Line& l, int iob, uint8_t op, long long deadline, bool forever = false);
    Pending* findPending(Line& l, uint8_t op);
    void removePending(Line& l, int iob);
    bool buildPool(Line& l, int enableIob);
    void freePool(Line& l);
    void returnRead(Line& l, int iob);
    void queueInbound(Line& l, uint8_t cls, uint8_t status, std::vector<uint8_t> data, uint8_t exception = 0);
    bool deliverInbound(Line& l);
    void terminate(Line& l, bool detach);
    void takeEvent(Line& l, const CommLinkEvent& e, bool& posted);
    // A contacted station is inoperative: on a primary 21, on its pending
    // writes (counting `writeInFlight`, a write the caller completes
    // itself) or else on a read; on a secondary 81 on the writes and a
    // read.  With `lineDown` the line failed under it (a lost carrier),
    // which is 81 on either role.
    void stationLost(Line& l, const std::string& why, bool lineDown = false, bool writeInFlight = false);
    // The far station went silent under a contacted station: start the
    // retry or inactivity timer that reports it inoperative.
    void carrierLost(Line& l, const std::string& why);
    bool expireTimers(Line& l);
    std::vector<uint8_t> outboundData(int iob, const std::function<bool(int, int&)>& resolve, bool withPrefix);
    bool guestBytes(int iob, int field, int length, const std::function<bool(int, int&)>& resolve,
                    std::vector<uint8_t>& out);
    void announce(Line& l, const std::string& state, const std::string& message);

    // The MLCA form (CommLinesMlca.cpp).
    Outcome mlcaRequest(int iob, const std::function<bool(int, int&)>& resolve);
    Outcome mlcaComplete(int iob, int code, uint8_t status0, const std::string& why);
    void mlcaPostLater(Line& l, int iob, int code, uint8_t status0, const std::string& why);
    void mlcaReset(Line& l);
    bool mlcaTransmit(Line& l, const MlcaHeld& h, bool& completeNow, std::string& why);
    void mlcaFromGuest(Line& l, const std::vector<uint8_t>& frame);
    void mlcaToGuestFrame(Line& l, std::vector<uint8_t> frame, const char* what);
    void mlcaPiuToGuest(Line& l, const std::vector<uint8_t>& piu);
    bool mlcaDeliver(Line& l);
    bool mlcaTakeEvent(Line& l, const CommLinkEvent& e);
    bool mlcaService(Line& l);
    bool mlcaRetryHeldTransmits(Line& l);
    void mlcaPrimaryFrame(Line& l, const std::vector<uint8_t>& frame, uint8_t address);
    int mlcaAnswerPoll(Line& l, uint8_t nr);
    void mlcaAckFromGuest(Line& l, uint8_t c);
    bool mlcaPollPass(Line& l);
    void mlcaEndAutopoll(Line& l, uint8_t status0, const std::string& why);
    bool mlcaPrimaryEvent(Line& l, const CommLinkEvent& e);
    long long mlcaNextDeadline(const Line& l) const;
    int mlcaFreeReceives(const Line& l) const;
    std::string mlcaDescribe(const Line& l) const;
    void mlcaCapture(std::vector<int>& v) const;
    bool mlcaRestore(const std::vector<int>& v, std::size_t& at, std::string& failure);
    static const char* mlcaCommandName(uint8_t command, uint8_t protocol);

    static std::string hex(const std::vector<uint8_t>& bytes);
    static const char* opName(uint8_t op);
    static const char* statusName(uint8_t status);

    // "CARW" in ASCII: the high bytes of a line's call token.
    static constexpr uint64_t kCarwTokenTag = 0x43415257;
    // "CARX": a release call's.
    static constexpr uint64_t kCarwReleaseTokenTag = 0x43415258;

    machine::MachineState& m_;
    monitor::Tracer& trace_;
    CommLineHost host_;
    OperatorLog::Sink operatorSink_;
    std::function<long long()> now_;
    std::map<int, std::unique_ptr<Line>> lines_;
    // Rung by a backend's doorbell, from any thread.
    std::shared_ptr<std::atomic<bool>> rung_;
    Adapter adapter_ = Adapter::Iop;
};

}  // namespace sim36::devices
