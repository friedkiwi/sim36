// Tape IOS, SVC 46.  The volume's unit definition table declares a 6380
// TAPE TAP01, so from the guest's side the drive exists; what this models is
// that drive, driving a generic tape backend (ITapeBackend; SIMH TAP and the
// legacy folder format both implement it).  An empty drive is a normal machine state,
// not an emulator gap.
//
// The command set was recovered behaviourally from the Advanced/36's own
// tape emulation, not from a manual: SA21-9436-5 "Tape IOS" (3-138.1)
// defers the whole IOB (command codes, field offsets, status codes) to the
// System Data Areas manual, which is not in this corpus.  What is VERIFIED:
// SVC 46 routing; the shared device-IOB header (iob+0x06 completion, +0x0A
// command, +0x0B modifier, +0x0D/0x0F data buffer); the data-transfer
// length at iob+0x10; the read commands 0x17/0x22 and write commands
// 0x18/0x21 (their DIRECTION proved by which way the byte-mover copies); the
// MIC/status tail at iob+0x1D..0x1F.  What is INFERRED: the exact per-condition
// completion nibble and MIC for a tape mark, end of data and write-protect;
// Command 0x16's labeled-dataset search and position are also verified from
// the tape find.  The remaining positioning command mappings and exact
// condition completions are still unsupported rather than inferred.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Devices/MediaSet.h"
#include "Storage/TapeBackend.h"

namespace sim36::devices {

// The tape input/output block, recovered by disassembling the Advanced/36's
// tape emulation.  It shares the device-IOB header with the disk, diskette
// and work-station blocks; the fields beyond that are tape's own.  Offsets
// are in hex.  Each field is VERIFIED (read at that offset by a decoded
// routine) or INFERRED (present and bounded, exact role not confirmed).
class TapeIob {
public:
    // ---- shared device-IOB header (VERIFIED) ----
    static constexpr int kOffCompletion = 0x06;   // the 0x40 bit is "complete", the low nibble the code
    static constexpr int kOffCommand = 0x0A;
    static constexpr int kOffModifier = 0x0B;
    static constexpr int kOffDataBuffer = 0x0D;   // 3 bytes, rightmost at 0x0F; 0x800000 = task-translated

    // ---- tape-specific data-transfer fields ----
    static constexpr int kOffBlockLength = 0x10;   // halfword, 1..0x7FFF for the data commands (VERIFIED)
    static constexpr int kOffReturnedLength = 0x12; // label/read bytes returned (VERIFIED for commands 16 and 22)
    static constexpr int kOffCount0 = 0x14;        // halfword bounded by iob+0x10; role INFERRED, not written back
    static constexpr int kOffCount1 = 0x16;        // its companion; role INFERRED
    static constexpr int kOffMicSource = 0x1C;     // generated source/type halfword (VERIFIED for condition 0x1b)
    static constexpr int kOffMic = 0x1E;           // generated condition/detail halfword (VERIFIED for condition 0x1b)
    static constexpr int kOffDataFlag = 0x21;      // required non-zero for a data command; role INFERRED

    // ---- commands ----
    static constexpr int kCommandMin = 0x01;   // the tape I/O entry subtracts one before its unsigned range check
    static constexpr int kCommandMax = 0x31;   // VERIFIED: (command - 1) must be <= 48 decimal
    static constexpr int kCommandActivate = 0x01;
    static constexpr int kCommandSetSession = 0x02;
    static constexpr int kCommandInitializeStandard = 0x12;
    static constexpr int kCommandReadVolumeLabels = 0x13;
    static constexpr int kCommandWriteHeaderLabels = 0x14;
    static constexpr int kCommandFindDataSet = 0x16;
    static constexpr int kCommandReadData = 0x17;      // the tape buffer is copied INTO the guest buffer
    static constexpr int kCommandReadDataAlt = 0x22;   // the 0x17/0x22 distinction is not recovered
    static constexpr int kCommandWriteData = 0x18;     // the guest buffer is copied INTO the tape buffer
    static constexpr int kCommandFinishDataSet = 0x19;
    static constexpr int kCommandFinalizeVolume = 0x1B;
    static constexpr int kCommandWriteDataAlt = 0x21;
    static constexpr int kCommandUnload = 0x27;
    static constexpr int kCommandControl = 0x10;       // with modifier 0x10: clear completion and return, no transfer
    static constexpr int kControlModifier = 0x10;
    static constexpr int kMaxBlockLength = 0x7FFF;

    // kModifierReadingCommands: which commands read the modifier at iob+0x0B.
    // The tape I/O code dispatches commands below 0x10 itself and the rest
    // through its jump table (command - 0x10).  Only these read iob+0x0B:
    //   02 (00, 01 or 03), 10 (10), 11/12 and 30 (through a shared modifier
    //   switch), 1A (00 or 01) and 26.
    // Commands 01, 13, 14, 16, 19, 1B, 21, 22 and 27 never read it, so the
    // byte SSP leaves there (often the previous command's) does not select
    // anything: R5's BLDLIBR and FROMLIBR issue 13/00, 14/00 and 16/00
    // where 7.5's issue 13/03, 14/03 and 16/03.
    static constexpr int kModifierReadingCommands[] = {0x02, 0x10, 0x11, 0x12, 0x1A, 0x26, 0x30};

    // ---- completion low nibbles (posted at iob+0x06 with the 0x40 bit) ----
    static constexpr int kCompletionOk = 0;          // VERIFIED
    static constexpr int kCompletionEndOfDataSet = 2; // VERIFIED: command 22, the end-of-file handler after valid trailer labels
    static constexpr int kCompletionError = 4;       // a non-success class; 4 and 5 are written on the error arms
    static constexpr int kCompletionEndOfFile = 5;   // INFERRED: kept distinct from the plain error

    // ---- host-facing MIC values (iob+0x1E); exact guest encodings can differ ----
    static constexpr int kMicInvalidCommand = 0x000A;
    static constexpr int kMicLength = 0x0025;
    static constexpr int kMicTapeMark = 0x0025;
    static constexpr int kMicWriteProtected = 0x000A;
    // A block that cannot be read back (a SIMH record carrying the error
    // flag, a write the medium refuses, or a host I/O failure under the
    // medium).  What is known and what is not:
    //
    //   KNOWN: the completion nibble is 4 (error), which keeps a data check
    //   apart from a tape mark (5).  0x000A is NOT a recovered data-check
    //   code: it is the same generic stand-in this file posts for an invalid
    //   command and for write protect, and nothing in the decoded driver or
    //   in a guest trace ties it to a data check.
    //
    //   KNOWN: the one tail recovered from the driver (command 16's search
    //   miss, below) is a pair - iob+0x1C = 0x7462, iob+0x1E = 0x1B36 - and
    //   it reads as an SSP message and its reference code: SYS-7462
    //   (invalid command or tape format) with SRC xx36 (logical end of data
    //   before the requested data), per the A/36 System Messages-SSP
    //   Addendum, SC21-8291.  The same manual lists the drive's data checks
    //   as SYS-7454 (on read) and SYS-7453 (on write), and SYS-7450 for a
    //   permanent equipment check, each shown with an SRC.
    //
    //   NOT KNOWN: the SRC halfword for a data check - neither its low byte
    //   (the SRC suffix) nor its high byte (the driver's internal condition)
    //   is documented or recovered - and how SSP's tape code turns the tail
    //   into the message it displays.  Posting 0x7453/0x7454 at iob+0x1C
    //   with an invented SRC would fabricate guest state, so the tail stays
    //   as it is: iob+0x1E = 0x000A and iob+0x1C unwritten.  The unit tests
    //   pin exactly that.
    static constexpr int kMicDataCheck = 0x000A;

    static const char* commandName(int command);
};

// What the tape device knows of the guest's requests.  A power-on assigns a
// new one.
class TapeDeviceState {
protected:
    long long readsIssued_ = 0, writesIssued_ = 0, controlOps_ = 0, unmappedCommands_ = 0;
    std::vector<uint8_t> lastRead_;
    std::vector<uint8_t> activeHeaderLabels_;
    bool reloadDataRead_ = false;
    bool hasLastRead_ = false;
};

class VirtualTape : public TapeDeviceState {
public:
    // The drive is the machine's (MediaSet); this is the native CSP's
    // request layer over it.  Without a drive to borrow, as in a test that
    // builds the device alone, it keeps one of its own.
    VirtualTape(machine::MachineState& m, TapeDrive& drive, monitor::Tracer& trace);
    VirtualTape(machine::MachineState& m, monitor::Tracer& trace);
    ~VirtualTape();
    VirtualTape(const VirtualTape&) = delete;
    VirtualTape& operator=(const VirtualTape&) = delete;

    TapeDrive& drive() { return drive_; }
    const TapeDrive& drive() const { return drive_; }
    // The cartridge in the drive, or null.  Mount and dismount are runtime
    // operations because that is what a tape drive is.
    storage::ITapeBackend* medium() { return drive_.medium(); }
    const storage::ITapeBackend* medium() const { return drive_.medium(); }
    // True once a cartridge is mounted AND spun up.
    bool hasCartridge() const { return drive_.hasCartridge(); }

    long long readsIssued() const { return readsIssued_; }
    long long writesIssued() const { return writesIssued_; }
    long long controlOps() const { return controlOps_; }
    long long unmappedCommands() const { return unmappedCommands_; }
    const std::vector<uint8_t>& lastRead() const { return lastRead_; }
    bool hasLastRead() const { return hasLastRead_; }

    // The drive's own load, unload and sync (see TapeDrive); the drive tells
    // this device when its cartridge changes.
    void load(std::unique_ptr<storage::ITapeBackend> medium) { drive_.load(std::move(medium)); }
    bool unload() { return drive_.unload(); }
    void sync() { drive_.sync(); }

    // The byte written into the guest structure for a device this
    // configuration does not provide, and where it goes: the same decline
    // every device uses.
    static constexpr uint8_t kNotInThisConfiguration = 0x20;
    static constexpr int kOffDeviceStatus = 12;

    // Execute the IOB at `iob`.  False when the request was refused; the
    // completion code has been posted either way.
    bool execute(int iob, uint8_t qByte);
    // As a new machine has it; what is outside the device stays.
    void powerOn() { static_cast<TapeDeviceState&>(*this) = TapeDeviceState(); }

private:
    bool read(int iob, int command, int length, int bufferField);
    bool write(int iob, int command, int length, int bufferField);
    bool activate(int iob, int modifier);
    bool setSession(int iob, int modifier);
    bool initializeStandard(int iob, int modifier, int length, int bufferField);
    bool readVolumeLabels(int iob, int modifier, int length, int bufferField);
    bool writeHeaderLabels(int iob, int modifier, int length, int bufferField);
    bool findDataSet(int iob, int modifier, int length, int bufferField);
    bool finishReadDataSet(int iob, int completion = TapeIob::kCompletionEndOfDataSet);
    bool finishDataSet(int iob, int modifier, int length);
    bool finalizeVolume(int iob, int modifier, int length);
    bool unloadCommand(int iob, int modifier, int length);
    bool control(int iob, int modifier);
    bool validLength(int iob, int length);
    bool notReady(int iob);
    bool dispatch(int iob, int command, int modifier, int length, int bufferField);
    // A block carried the recorded-data error flag: put the head back on
    // it and answer a data check.
    bool dataCheck(int iob, const char* where);
    // The host failed under a tape operation: answer a device error.
    bool hostFault(int iob, const std::string& what);
    void postError(int iob, int completion, int mic);

    // A cartridge change ends whatever this device knew of the old one.
    void cartridgeChanged();

    machine::MachineState& m_;
    monitor::Tracer& trace_;
    // Set only when no drive was given; declared before drive_ so it exists
    // when drive_ is bound to it.
    std::unique_ptr<TapeDrive> ownDrive_;
    TapeDrive& drive_;
};

}  // namespace sim36::devices
