// Diskette IOS, SVC 41.  Delayed and privileged; XR1 carries the IOB and the
// Q-byte's bit 7 is "wait on this event" (SA21-9436 3-133).
//
// This device has no supervisor-side command table, and that is a finding
// rather than a gap: the supervisor copies the IOB into a request structure
// and hands the whole thing to the diskette driver without interpreting the
// commands, which are the device's own.  So they come from the device's own
// documentation: SA21-9243-4 (System/34 Functions Reference) figure 8-3,
// pages 8-6..8-11.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Devices/MediaSet.h"
#include "Storage/DisketteBackend.h"

namespace sim36::devices {

// The diskette input/output block, which is not the disk's.
//
// Bytes 0..6 are the event control mask and +0x0A/+0x0B the command and its
// modifier, shared with every other device IOB, and +0x0D..0x0F is the data
// buffer, resolved for every device SVC.  Everything else differs: the
// layout is SA21-9243-4 figure 8-3 (8-6..8-11) shifted by +7, and the shift
// is pinned at three points by things this machine does (the command at
// +0x0A, the data address at +0x0D which IPL phase 1 stores an assigned
// buffer into, and the five-byte CHRNX at +0x24..0x28 which phase 1 fills
// with 00 00 07 00 02: cylinder 0, head 0, record 7, 128-byte records, three
// of them, the VOL1 label and the two HDR1s after it).
class DisketteIoBlock {
public:
    // Five of these are confirmed by what the guest writes (the command, the
    // modifier, the data address, the autoloader slot and CHRNX) and those
    // are the only five the model reads.  The completion fields the device
    // writes back (iob+10..12, 18, 1C..1F and 20) are the exact set
    // diskette read-back stores.  The rest are a best fit of the field
    // shapes onto the System/34 layout.
    static constexpr int kOffFlags = 0x07;
    // Bit 6 of iob+07 (mask 0x02): on a write-control-record request (D6)
    // to the label cylinder, write the one record in the buffer to every
    // sector from R to the end of the track.  The diskette driver reads
    // the byte (copied from iob+07 by the diskette read setup) and, with
    // this bit set and C = 0, sets its per-call record count to one and
    // loops over the rest of the track with the same buffer.  SSP sets it when it deletes the
    // unused data-set labels: one 'D' record, R to the end of the track.
    static constexpr int kFlagRepeatToEndOfTrack = 0x02;
    static constexpr int kOffCommand = 0x0A;
    static constexpr int kOffCommandModifier = 0x0B;
    static constexpr int kOffDataBuffer = 0x0D;   // 3 bytes, rightmost at 0x0F
    static constexpr int kOffStatus0 = 0x10;      // 0x10..0x13
    // The completion address of a CHRNX request: the cylinder, head and
    // record AFTER the last one processed.  The device writes these three
    // bytes; nothing reads them on the way in.  The diskette driver
    // computes them and the diskette read-back copies them to iob+10..12.
    // #CSVJ, the diskette label reader behind TOLIBR, builds its next label
    // read from iob+12 (`MVC 26(XR1),12(XR1)` after every SVC 41).
    static constexpr int kOffNextCylinder = 0x10;
    static constexpr int kOffNextHead = 0x11;
    static constexpr int kOffNextRecord = 0x12;
    // Number of sectors - 1 for a SEQUENTIAL-SECTOR transfer: two bytes,
    // right-justified, at 0x11..0x12.  IPL phase 1 builds it beside the
    // address, and the value it writes (27 = 28 sectors from sequential
    // sector 5) ends exactly at the last sector of #IPLBOOT's extent.
    static constexpr int kOffSequentialSectorCount = 0x11;
    static constexpr int kOffAutoloaderSlot = 0x14;   // phase 1 writes it before D8
    // 3 bytes.  The diskette read setup copies them for every request
    // (+176); SVC 45 is the one that reads them: the chain field,
    // the real address of the disk IOB (SA21-9436 3-138 note 2).
    static constexpr int kOffChain = 0x15;
    // The sides of the medium, as the caller declares them: 00 two-sided,
    // 80 one-sided.  The diskette driver reads it to choose the
    // sectors-per-cylinder arithmetic of a CHRNX address and never writes
    // it; the read-back copies it back unchanged.
    static constexpr int kOffSides = 0x18;
    static constexpr int kSidesTwo = 0x00;
    static constexpr int kSidesOne = 0x80;
    // The next sequential sector to process, written by the DEVICE and read
    // by the caller: SA21-9243-4 8-11's "the SS of the last sector processed
    // +1".  The reload module's read loop copies 0x1C..0x1D into its request
    // at 0x1E..0x1F after every transfer and compares it with the HDR1 end
    // of extent; this write is what ends a volume.
    static constexpr int kOffNextSequentialSector = 0x1C;
    // The sequential sector address the caller supplies, used when modifier
    // bit 2 is clear (no CHRNX at all).  Phase 1's recalibrate seek carries
    // FFFF here, which SA21-9243-4 8-12 names as the recalibrate address.
    // After a CHRNX request the device overwrites it with the completion
    // cylinder and head (cylinder in the high byte): SA21-9243-4 8-11's
    // "final cylinder and head", and the halfword the diskette driver
    // stores for the read-back to copy here.
    static constexpr int kOffSequentialSector = 0x1E;
    static constexpr int kOffResidualSectorCount = 0x20;
    // Reads 0000 in every observed IOB; role unknown, nothing reads it.
    static constexpr int kOffStartingSectorAddress = 0x21;
    // Where the System/34's sequential-sector count would land under the +7
    // shift; reads 00 on every observed IOB, so it is traced, never read.
    static constexpr int kOffSequentialCountS34 = 0x23;
    // CHRNX: cylinder, head, record, record length code, count - 1.
    static constexpr int kOffCylinder = 0x24;
    static constexpr int kOffHead = 0x25;
    static constexpr int kOffRecord = 0x26;
    static constexpr int kOffRecordLength = 0x27;
    static constexpr int kOffRecordCount = 0x28;
    // X = 26 (hex 1A) on a write-control-record request means "to the end
    // of the track", and the driver posts completion 44, end of track, for
    // it.
    static constexpr int kRecordCountToEndOfTrack = 26;
    // The record field of a format (D7) request: SSP's INIT puts B7 there
    // and the driver never reads it.
    static constexpr int kLabelTrackRecords = 26;

    // Command codes: the System/34 set (SA21-9243-4 8-8) plus D0.  IPL phase
    // 1 issues DB, DA, D8, D0 and D2 in that order, which is abort
    // autoloader, orient autoloader, select diskette, seek, read: the exact
    // sequence the manual prescribes.
    static constexpr int kCommandSeek = 0xD0;
    static constexpr int kCommandReadData = 0xD1;
    static constexpr int kCommandReadDataControlAm = 0xD2;
    static constexpr int kCommandReadId = 0xD3;
    static constexpr int kCommandWriteData = 0xD5;
    static constexpr int kCommandWriteDataControlAm = 0xD6;
    static constexpr int kCommandWriteId = 0xD7;
    static constexpr int kCommandSelectDiskette = 0xD8;
    static constexpr int kCommandEjectDiskette = 0xD9;
    static constexpr int kCommandOrientAutoloader = 0xDA;
    static constexpr int kCommandAbortAutoloader = 0xDB;
    // DE and DF are the control-storage lifecycle pair used around a
    // diskette load. A virtual Advanced/36 has no writable control storage,
    // so these are acknowledged as successful compatibility operations.
    static constexpr int kCommandControlStorageDe = 0xDE;
    static constexpr int kCommandControlStorageDf = 0xDF;

    // Autoloader slot 01, "I/O slot 1 (carriage orient position)",
    // SA21-9243-4 8-10: the only slot a drive without a magazine has.
    static constexpr int kIoSlot1 = 0x01;

    // Modifier bit 2 (mask 0x20): this IOB has a CHRNX field; clear selects
    // sequential-sector addressing.
    static constexpr int kModifierChrnx = 0x20;
    static constexpr int kModifierMfm = 0x80;
    static constexpr int kModifierReturnOnNotReady = 0x40;
    static constexpr int kModifierReturnOnEndOfTrack = 0x04;
    // Modifier bits 6-7: the physical record length for sequential-sector
    // addressing, "the same as bits 6 and 7 of the command modifier" as the
    // N byte (SA21-9243-4 8-11).
    static constexpr int kModifierSectorSize = 0x03;

    // SA21-9243-4 8-13: a recalibrate is started by a seek with "either a
    // sequential sector address of hexadecimal FFFF or a CHRNX cylinder byte
    // of hexadecimal FF".
    static constexpr int kSequentialRecalibrate = 0xFFFF;
    // A CHRNX seek whose cylinder byte is FF is the recalibrate (SA21-9243-4 8-12).
    static constexpr int kChrnxRecalibrate = 0xFF;

    // Completion codes, SA21-9243-4 8-7, the diskette's own: 40 successful,
    // 41 permanent I/O error, 42 end of volume, 43 not ready or empty slot,
    // 44 end of track, 49 unsupported control record.  The event control
    // mask's iob+6 carries 0x40 | code, so these are the low nibbles.
    static constexpr int kPermanentError = 1;
    static constexpr int kEndOfVolume = 2;
    static constexpr int kNotReady = 3;
    static constexpr int kEndOfTrack = 4;
    // 45, write protected: the Advanced/36's own addition to the System/34
    // set.  The diskette IOP reports a write to a protected diskette as
    // error class 02, code 88, and every write-side error routine of the
    // driver turns that into 45 and nothing else does: the error-recovery
    // write, control-record write (D6), format (D7) and write-protect check
    // (the drive's write-protect status bit).  The error-recovery read never
    // produces it.  SSP tests for it by name: #CSVJ's
    // record 3 write at the start of a diskette job, #CSVI's data write
    // (CLI X'45',6(XR1) after SVC 41).
    static constexpr int kWriteProtected = 5;
    static constexpr int kUnsupportedControlRecord = 9;

    // The last linear record index a request on 1024-byte media may end
    // past: the diskette driver forms the index after the request's last record, and when it exceeds
    // 1184 with 1024-byte records and no format in progress the request
    // completes 42, end of volume, without touching the medium.  1184 is the
    // last record of cylinder 74 head 1, so the alternate cylinders 75 and
    // 76 are out of reach on 1024-byte media.
    static constexpr int kLastIndex1024 = 1184;
    // The driver's alternate cylinders, which a CHRNX request never reaches
    // (see VirtualDiskette::pastLastIndex).
    static constexpr int kFirstAlternateCylinder = 75;

    // What a successful CHRNX request (D0..D7) leaves in the IOB, computed
    // the way the diskette driver does it: the request's first record
    // becomes a linear index (cylinder 0 is 26 records per side whatever N
    // says; other cylinders 26 per side for N=0/1 and 8 for N=2/3), the
    // record count X+1 is added, and the result is turned back into
    // cylinder, head and record.  When the sides byte is neither 00 nor 80
    // the driver takes its sequential-sector branch instead and posts the
    // index + 1 at iob+1C, which `chr` false reports.
    struct ChrnxCompletion {
        bool chr = true;
        int cylinder = 0, head = 0, record = 0;
        int nextSequential = 0;
    };
    static ChrnxCompletion chrnxCompletion(int c, int h, int r, int n, int records, int sides);
    // The linear index of a CHRNX address, as chrnxCompletion forms it.
    static int chrnxIndex(int c, int h, int r, int n, int sides);

    // Record length code N -> bytes, or 0 if N is not one.
    static int sectorBytesOf(int n);
    static const char* commandName(int command);
    static const char* knownCommands();
    // The modifier, spelled out: IBM numbers bits from 0 = most significant.
    static std::string modifierText(int modifier);
};

// What the diskette device knows of the guest's requests and its medium.  A
// power-on assigns a new one.
class DisketteDeviceState {
protected:
    // The medium was changed.  HostStamp: no request has gone to it since.
    // ReadyLatch: the 'diskette ready' latch is off, until a recalibrate.
    bool mediaChanged_ = false;
    // The diskette driver's media-change stamp (r28+0x148 and r28+120): Off after DF,
    // Armed after DE or DA, Saving while a record 3 write is in flight,
    // Kept once it completed, Changed when another diskette was found (a
    // later change is then not checked, until record 3 is written again).
    static constexpr int kStampRecord = 3;
    enum class StampState { Off, Armed, Saving, Kept, Changed };
    StampState stampState_ = StampState::Off;
    std::array<uint8_t, 4> stamp_{};
    // Where a format sequence stands, the diskette driver's own state (r28+0x138):
    // a format is the label cylinder's two tracks and then the first data
    // track, which formats the whole diskette; the tracks after it are
    // checked and counted until the last primary track ends the sequence.
    // Failed is the state a refused whole-diskette format leaves: the
    // driver's format error routine adds 256 to r28+0x138, so no later track
    // request fits a step of the sequence until a new one starts.
    enum class FormatState { Idle, LabelHead0, LabelHead1, Formatted, Failed };
    FormatState formatState_ = FormatState::Idle;
    long long readsIssued_ = 0, recordsRead_ = 0, writesIssued_ = 0, recordsWritten_ = 0;
    long long virtualCspOperations_ = 0;
    long long formatsIssued_ = 0;
    long long protectedWrites_ = 0;
    std::vector<uint8_t> lastRead_;
    bool hasLastRead_ = false;
};

class VirtualDiskette : public DisketteDeviceState {
public:
    // The drive is the machine's (MediaSet); this is the native CSP's
    // request layer over it.  Without a drive to borrow, as in a test that
    // builds the device alone, it keeps one of its own.
    VirtualDiskette(machine::MachineState& m, DisketteDrive& drive, monitor::Tracer& trace);
    VirtualDiskette(machine::MachineState& m, monitor::Tracer& trace);
    ~VirtualDiskette();
    VirtualDiskette(const VirtualDiskette&) = delete;
    VirtualDiskette& operator=(const VirtualDiskette&) = delete;

    DisketteDrive& drive() { return drive_; }
    const DisketteDrive& drive() const { return drive_; }
    // The drive's medium, or null (see DisketteDrive).
    storage::DisketteBackend* medium() { return drive_.medium(); }
    const storage::DisketteBackend* medium() const { return drive_.medium(); }
    bool hasMedium() const { return drive_.hasMedium(); }

    long long readsIssued() const { return readsIssued_; }
    long long recordsRead() const { return recordsRead_; }
    long long writesIssued() const { return writesIssued_; }
    long long formatsIssued() const { return formatsIssued_; }
    long long recordsWritten() const { return recordsWritten_; }
    // Write, write-control-record and format requests answered 45 because
    // the diskette in the drive is write-protected (attached read-only).
    long long protectedWrites() const { return protectedWrites_; }
    // The most recent transfer, so the monitor can show what a read produced.
    const std::vector<uint8_t>& lastRead() const { return lastRead_; }
    bool hasLastRead() const { return hasLastRead_; }
    // How many DE/DF control-storage operations the virtual CSP has
    // acknowledged successfully.
    long long virtualCspOperations() const { return virtualCspOperations_; }

    // Swapping media under a running machine is a CHANGE; the power-on load
    // into an empty drive is not.  How the change reaches the guest depends
    // on the machine (see ChangeDetection).  These are the drive's own
    // insert and eject; the drive tells this device either way.
    void insert(std::unique_ptr<storage::DisketteBackend> medium) { drive_.insert(std::move(medium)); }
    bool eject() { return drive_.eject(); }

    // How a media change is reported.
    //  - HostStamp: the Advanced/36.  The host tells the A/36's diskette driver that
    //    the diskette changed, and the driver compares the label record 3
    //    stamp SSP wrote (see checkStamp).
    //  - ReadyLatch: a System/36 with its own diskette attachment (5360,
    //    5362, 5363, 5364).  Taking the diskette out stops it turning, and
    //    the attachment turns its 'diskette ready' latch off.  Only a
    //    recalibrate turns it on again.  Until then every other command to
    //    the medium is rejected not ready, completion 43 (see
    //    readyLatchRejects).
    enum class ChangeDetection { HostStamp, ReadyLatch };
    void setChangeDetection(ChangeDetection mode) { changeDetection_ = mode; }
    ChangeDetection changeDetection() const { return changeDetection_; }
    // ReadyLatch only: the drive is not ready since a change and has not
    // been recalibrated.
    bool notReadyLatched() const { return changeDetection_ == ChangeDetection::ReadyLatch && mediaChanged_; }

    // The byte written into the guest structure for a device this
    // configuration does not provide: the machine's own decline.
    static constexpr uint8_t kNotInThisConfiguration = 0x20;
    static constexpr int kOffDeviceStatus = 12;

    // Execute the IOB at `iob`.  False when the request was refused; the
    // completion code has been posted either way.
    bool execute(int iob, uint8_t qByte);

    // The diskette leg of SVC 45 (the diskette I/O action's compression
    // service): the same driver on the same IOB, with the command
    // given here instead of iob+0A and, when `data` is not null, a host
    // buffer of `capacity` bytes instead of the guest buffer at iob+0D.  The
    // completion fields go to the IOB as for SVC 41, but nothing is posted:
    // the completion code comes back in `code` (0 for success) for the
    // caller to post when its whole request is done.  False when the request
    // was refused.
    bool executeForCompression(int iob, int command, uint8_t* data, int capacity, int& code);
    // As a new machine has it; what is outside the device stays.
    void powerOn() { static_cast<DisketteDeviceState&>(*this) = DisketteDeviceState(); }

private:
    // Complete a request: posted through the IOB's event control mask, or,
    // for the SVC 45 leg, held for the caller.
    void post(int iob, int code);
    bool seek(int iob, int modifier);
    bool transfer(int iob, int command, int modifier, int bufferField, bool writing);
    bool writeControlRecords(int iob, int modifier, int bufferField);
    bool formatTrack(int iob, int modifier);
    void keepStamp(int bufferField);
    bool checkStamp(int iob);
    bool dispatch(int iob, int command, int modifier, int bufferField);
    bool readyLatchRejects(int iob, int command, int modifier);
    bool isRecalibrate(int iob, int command, int modifier) const;
    bool pastLastIndex(int iob, int c, int h, int r, int n, int records);
    // The first byte of a deleted label, EBCDIC 'D'.
    static constexpr uint8_t kDeletedLabelMarker = 0xC4;
    bool deletedLabelRecord(int h, int r);
    int firstDeletedLabelRecord(int h, int r, int records);
    bool readToDeletedLabel(int iob, int bufferField, int h, int r, int n, int records, int stop, int declared);
    void traceWriteProtected(const char* what);
    bool usesHostBuffer() const { return host_ != nullptr && host_->data != nullptr; }
    void writeBackChrnx(int iob, int c, int h, int r, int n, int records, int residual = 0xFF);
    bool select(int iob);
    bool ejectCommand(int iob);
    bool autoloader(int iob, int command);
    bool acknowledgeVirtualCspOperation(int iob, int command);

    // What the drive's change means to this device's latches.
    void mediumChanged(bool replacedMedium);

    machine::MachineState& m_;
    monitor::Tracer& trace_;
    // Set only when no drive was given; declared before drive_ so it exists
    // when drive_ is bound to it.
    std::unique_ptr<DisketteDrive> ownDrive_;
    DisketteDrive& drive_;
    ChangeDetection changeDetection_ = ChangeDetection::HostStamp;
    // The SVC 45 leg in progress, if any.
    struct HostRequest {
        int command = 0;
        uint8_t* data = nullptr;
        int capacity = 0;
        int code = 0;
    };
    HostRequest* host_ = nullptr;
};

}  // namespace sim36::devices
