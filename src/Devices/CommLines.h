// The communications lines behind SVC 44, Data Communications IOCH.
//
// On an Advanced/36 SVC 44 is answered by SLIC: nusvc builds the request's
// action, a per-line task (NuS36dlc, SLIC's reimplementation of the S/36
// communications microcode) interprets the guest's blocks, and the 2609
// communications IOP runs the SDLC data link itself (flags, FCS, polling,
// N(S)/N(R), retransmission, timers).  No SLIC routine builds an SDLC
// control byte, so the guest never sees frames: a line works at the level of
// PIUs, XIDs, TEST and link events (contact, disconnect, station inop).
// This model is that layer, transcribed from the V4R4 SLIC (svc44 contract,
// addresses cited at each rule), with the IOP's side either:
//   - absent: the line is up and cabled to a modem, but no remote station
//     answers.  The IOP's commands go unanswered and are reported the way
//     its retry exhaustion is reported (status 21, timeout); or
//   - a CommLinkBackend, which carries the XIDs, TEST, contact, PIUs and
//     disconnects to a partner (the snusnu link).
//
// A line open is not answered at once.  SLIC's NuCarw (c16c79a4) first
// runs the SSP module #CARW through NuCallSSP with a 19-byte parameter
// block; #CARW builds the line's descriptor, queues it on system queue
// header 5F, where the APPC and line tasks look a line up, and reports in
// the block's +3.  Only then is the PL carried out (carwComplete
// c183ce50).
//
// The guest's blocks (all V unless marked I):
//   PL  line open (sdlhp): +7 line kind, +8 result, +9 line number, +25..27
//       data block address, +28..29 its length.
//   IS  request (sdiob): +6 completion, +7 line type (2 SDLC secondary,
//       3 SDLC primary; 6 completes at once), +12 station address, +13..15
//       buffer, +16..17 its length, +18 exception flag, +20..21 received
//       length, +38 operation, +39 status, +42 line, +44..45 owning task id,
//       +63 prefix length, +65 the prefix.
// A request completes through its ACE (IOB+6 = 40|code, event 0800) with
// its result at IOB+39 (PL+8 for a line open).  Inbound traffic does not
// complete a request: the line fills one of the read blocks it built in
// system storage at enable and posts it to the owning task as a new ACE
// (nupostic: event 0800, flags 68); the guest returns it with operation 01.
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
    // nuasgncs: system queue space for a read block; 0 when there is none.
    std::function<int(int bytes)> assignSystemStorage;
    std::function<void(int address, int bytes)> freeSystemStorage;
    // nupostic(task id, block, event 0800, flags 68).  False when no task has
    // the id.
    std::function<bool(int taskId, int iob)> postToTask;
    // A request this model retained has completed (its ECM is already
    // posted): post its ACE to the requester.
    std::function<bool(int iob)> completeRetained;
    // NuCallSSP: run the SSP `program` with XR2 at `parameterBlock`.  When
    // the call's worker ends, the host calls CommLines::sspCallReturned
    // with `token`.  False when the call could not be posted.
    std::function<bool(const std::string& program, int parameterBlock, uint64_t token)> callSsp;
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
    // (NucdlcSetNdParmsSDLC c17ce550): 7 retries (+278) of a command whose
    // reply timer is 3.0 s (+286/+288, 30 tenths).  An unanswered XID, SNRM
    // or TEST is sent 1 + 7 times before the IOP reports the station
    // inoperative (I: the field names are OS/400's FRAMERTY and the reply
    // timer; the values are V).
    static constexpr int kRetries = 7;
    static constexpr long long kReplyTimerNs = 3000LL * 1000 * 1000;
    static constexpr long long kNoResponseNs = (kRetries + 1) * kReplyTimerNs;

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
    static constexpr int kReadBlockHeader = 108;      // nuasgncs(size + 108), c183dbcc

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
    // Read block classes (IOB+39 on a read block, c183e648).
    enum ReadClass : uint8_t { kData = 1, kXidBuffer = 2, kNoBuffer = 3, kTestBuffer = 4 };

    // What deviceSvc does with the request's ACE.
    enum class Outcome {
        Completed,       // the ECM is posted; post the ACE now
        Retained,        // completes later through CommLineHost::completeRetained
        NoCompletion,    // nusvc frees the ACE: operation 01, which never completes
    };

    CommLines(machine::MachineState& m, monitor::Tracer& trace);
    ~CommLines();
    CommLines(const CommLines&) = delete;
    CommLines& operator=(const CommLines&) = delete;

    // The machine's lines (S/36 line numbers), each with nothing connected.
    void configure(const std::vector<int>& lines);
    // Carry `line` over a backend.  The doorbell is rung (from any thread)
    // when the backend has queued something.
    void attachBackend(int line, std::unique_ptr<CommLinkBackend> backend, std::function<void()> doorbell);
    void setHost(CommLineHost host) { host_ = std::move(host); }
    // Operator messages (line attached, link up and down, refusals).
    void setOperatorSink(OperatorLog::Sink sink);
    // Time, in machine nanoseconds; the machine's clock by default.
    void setClock(std::function<long long()> now) { now_ = std::move(now); }

    // The token a line open gives its #CARW call, and the line it names.
    static uint64_t carwToken(int line) { return (kCarwTokenTag << 8) | static_cast<uint64_t>(line & 0xFF); }
    // The native SSP call with `token` returned (its worker ended).  False
    // when no line is waiting for it.
    bool sspCallReturned(uint64_t token);

    // NuCarw's parameter block (c16c7a58: 19 bytes).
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
        std::vector<uint8_t> templateBytes;   // +7, +25..29 of the enable block
        std::vector<ReadBlock> pool;
        std::vector<uint8_t> localXid;        // op 0A / op 04 information field
        std::deque<Inbound> inbound;
        std::vector<Pending> pending;
        std::unique_ptr<CommLinkBackend> backend;
        bool linkReady = false;
        bool partnerReady = false;   // the partner signalled its link ready
        bool writeBlocked = false;
        OperatorLog log;
    };

    Line* line(int number);
    const Line* line(int number) const;
    long long now() const;

    Outcome lineOpen(int iob, const std::function<bool(int, int&)>& resolve);
    int lineOpenProtocol(int iob) const;
    int buildCarwBlock(int iob, int number);
    bool finishCarw(Line& l);
    std::string openLine(Line& l);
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
    void stationLost(Line& l, const std::string& why);
    bool expireTimers(Line& l);
    std::vector<uint8_t> outboundData(int iob, const std::function<bool(int, int&)>& resolve, bool withPrefix);
    void announce(Line& l, const std::string& state, const std::string& message);

    static std::string hex(const std::vector<uint8_t>& bytes);
    static const char* opName(uint8_t op);
    static const char* statusName(uint8_t status);

    // "CARW" in ASCII: the high bytes of a line's call token.
    static constexpr uint64_t kCarwTokenTag = 0x43415257;

    machine::MachineState& m_;
    monitor::Tracer& trace_;
    CommLineHost host_;
    OperatorLog::Sink operatorSink_;
    std::function<long long()> now_;
    std::map<int, std::unique_ptr<Line>> lines_;
    // Rung by a backend's doorbell, from any thread.
    std::shared_ptr<std::atomic<bool>> rung_;
};

}  // namespace sim36::devices
