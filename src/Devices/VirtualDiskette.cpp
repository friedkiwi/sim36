#include "Devices/VirtualDiskette.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include <fmt/format.h>

#include "Devices/IoBlock.h"

namespace sim36::devices {

using storage::DisketteBackend;
using storage::DisketteGeometry;

// ---- DisketteIoBlock ----------------------------------------------------------------

int DisketteIoBlock::sectorBytesOf(int n)
{
    switch (n) {
        case 0: return 128;
        case 1: return 256;
        case 2: return 512;
        case 3: return 1024;
        default: return 0;
    }
}

const char* DisketteIoBlock::commandName(int command)
{
    switch (command) {
        case kCommandSeek: return "seek";
        case kCommandReadData: return "read data";
        case kCommandReadDataControlAm: return "read data/control address mark";
        case kCommandReadId: return "read identification field";
        case kCommandWriteData: return "write data";
        case kCommandWriteDataControlAm: return "write data/control address mark";
        case kCommandWriteId: return "write identification field";
        case kCommandSelectDiskette: return "select diskette";
        case kCommandEjectDiskette: return "eject diskette";
        case kCommandOrientAutoloader: return "orient autoloader";
        case kCommandAbortAutoloader: return "abort autoloader";
        case kCommandControlStorageDe: return "virtual CSP operation DE";
        case kCommandControlStorageDf: return "virtual CSP operation DF";
        default: return "unknown";
    }
}

const char* DisketteIoBlock::knownCommands()
{
    return "D0 seek, D1/D2 read, D5 write, D6 write control records, D7 format, D8 select, D9 eject, DA orient, DB "
           "abort";
}

std::string DisketteIoBlock::modifierText(int modifier)
{
    std::string s;
    if ((modifier & kModifierMfm) != 0) s += "MFM ";
    if ((modifier & kModifierReturnOnNotReady) != 0) s += "return-on-not-ready ";
    s += (modifier & kModifierChrnx) != 0 ? "CHRNX" : "sequential-sector";
    if ((modifier & kModifierReturnOnEndOfTrack) != 0) s += " return-on-end-of-track";
    int n = modifier & 0x03;
    s += fmt::format(" N={} ({} B)", n, sectorBytesOf(n));
    return s;
}

DisketteIoBlock::ChrnxCompletion DisketteIoBlock::chrnxCompletion(int c, int h, int r, int n, int records, int sides)
{
    ChrnxCompletion out;
    const int perSide = n < 2 ? 26 : 8;
    const bool twoSided = sides == kSidesTwo;
    const int next = chrnxIndex(c, h, r, n, sides) + records;

    if (!twoSided && sides != kSidesOne) {
        // ffffffffc17164cc: any other sides byte falls into the
        // sequential-sector completion, which posts the index + 1.
        out.chr = false;
        out.nextSequential = next + 1;
        return out;
    }
    if (c == 0) {
        // The label cylinder: 26 records a side, and anything past it is
        // the first record of cylinder 1 however far past it is.
        const int sideCount = twoSided ? 2 : 1;
        if (next > 26 * sideCount - 1) {
            out.cylinder = 1;
            out.record = 1;
        } else if (next > 25) {
            out.head = 1;
            out.record = next - 25;
        } else {
            out.record = next + 1;
        }
        return out;
    }
    const int perCylinder = twoSided ? 2 * perSide : perSide;
    const int within = next % perCylinder;
    out.head = within / perSide;
    out.record = within % perSide + 1;
    // Two-sided (ffffffffc17163e8, ffffffffc171644c) adds back the 1 the
    // index took off the cylinder.  One-sided (ffffffffc1716510,
    // ffffffffc1716550) does not, so it posts a cylinder one lower than the
    // record it means; that is the driver's arithmetic and it is kept.
    out.cylinder = next / perCylinder + (twoSided ? 1 : 0);
    return out;
}

int DisketteIoBlock::chrnxIndex(int c, int h, int r, int n, int sides)
{
    // The request's first record as a linear index.  Cylinder 0 is tested
    // first, before the sides byte (ffffffffc17158d0); a one-sided medium has
    // no head term (ffffffffc17159a4).
    const int perSide = n < 2 ? 26 : 8;
    if (c == 0) return h * 26 + r - 1;
    if (sides == kSidesTwo) return (c - 1) * 2 * perSide + h * perSide + r - 1;
    return (c - 1) * perSide + r - 1;
}

// ---- VirtualDiskette -----------------------------------------------------------------

void VirtualDiskette::insert(std::unique_ptr<DisketteBackend> medium)
{
    bool change = medium_ != nullptr;
    medium_ = std::move(medium);
    if (change) mediaChanged_ = true;
    formatState_ = FormatState::Idle;
}

bool VirtualDiskette::eject()
{
    if (!medium_) return false;
    medium_.reset();
    mediaChanged_ = true;
    formatState_ = FormatState::Idle;
    return true;
}

void VirtualDiskette::post(int iob, int code)
{
    if (host_ != nullptr) host_->code = code;
    else IoBlock::complete(m_, iob, code);
}

bool VirtualDiskette::executeForCompression(int iob, int command, uint8_t* data, int capacity, int& code)
{
    HostRequest request;
    request.command = command;
    request.data = data;
    request.capacity = capacity;
    host_ = &request;
    const bool accepted = execute(iob, 0);
    host_ = nullptr;
    code = request.code;
    return accepted;
}

bool VirtualDiskette::execute(int iob, uint8_t qByte)
{
    int command = host_ != nullptr ? host_->command : m_.readByte(iob + DisketteIoBlock::kOffCommand);
    int modifier = m_.readByte(iob + DisketteIoBlock::kOffCommandModifier);
    int bufferField = m_.readAddr24(iob + DisketteIoBlock::kOffDataBuffer);
    uint16_t eye = m_.readHalf(iob);

    if (host_ == nullptr)
        trace_.diskIo("SVC 41 iob={:06X} eye={:04X} cmd={:02X} ({}) mod={:02X} [{}] buffer={:06X} Q={:02X}", iob, eye,
                      command, DisketteIoBlock::commandName(command), modifier, DisketteIoBlock::modifierText(modifier),
                      bufferField, qByte);
    else
        trace_.diskIo("  SVC 45 diskette leg iob={:06X} cmd={:02X} ({}) mod={:02X} [{}] buffer={}", iob, command,
                      DisketteIoBlock::commandName(command), modifier, DisketteIoBlock::modifierText(modifier),
                      host_->data != nullptr ? std::string("the assist's own") : fmt::format("{:06X}", bufferField));

    // These operate on the control processor, not on the removable medium.
    // Dispatch them before the ready/change checks so the virtual CSP's
    // success does not depend on a diskette being present or recalibrated.
    if (command == DisketteIoBlock::kCommandControlStorageDe ||
        command == DisketteIoBlock::kCommandControlStorageDf)
        return acknowledgeVirtualCspOperation(iob, command);

    if (!hasMedium()) {
        // An empty drive is a normal machine state, not an emulator gap, so
        // the request is ANSWERED rather than refused: the guest is told the
        // drive is not ready and decides what to do.  SA21-9243-4 8-7 gives
        // 43 as "not ready or empty slot if an autoloader command", and IPL
        // phase 1's diskette wrapper tests the posted byte for hex 43 by
        // name with a distinct arm for it.
        m_.writeByte(iob + kOffDeviceStatus, kNotInThisConfiguration);
        post(iob, DisketteIoBlock::kNotReady);
        trace_.diskIo("  no diskette in the drive - iob+{} = {:02X}, completion {:02X} (SA21-9243-4 8-7: 43 = not ready or "
                      "empty slot). `diskette insert <image>` puts one in",
                      kOffDeviceStatus, kNotInThisConfiguration, 0x40 | DisketteIoBlock::kNotReady);
        return true;
    }

    // A System/36 diskette attachment: after a change the drive is not
    // ready until it is recalibrated.  See readyLatchRejects.
    if (changeDetection_ == ChangeDetection::ReadyLatch) {
        if (mediaChanged_ && readyLatchRejects(iob, command, modifier)) return true;
        return dispatch(iob, command, modifier, bufferField);
    }

    // The Advanced/36: a media change is reported by the next request that
    // goes to the medium, and only that request is checked.  Before the
    // guest has kept a stamp it just goes ahead; with one kept the drive
    // compares the stamp with record 3 of the diskette now in the drive.
    // See checkStamp.
    const bool toMedium = command == DisketteIoBlock::kCommandReadData ||
                          command == DisketteIoBlock::kCommandReadDataControlAm ||
                          command == DisketteIoBlock::kCommandWriteData ||
                          command == DisketteIoBlock::kCommandWriteDataControlAm ||
                          command == DisketteIoBlock::kCommandWriteId;
    if (mediaChanged_ && toMedium) {
        mediaChanged_ = false;
        if (stampState_ == StampState::Kept) {
            if (!checkStamp(iob)) return true;
        } else {
            trace_.diskIo("  the diskette was changed; no stamp is kept, so the request goes ahead on the new one "
                          "(NuRdDskt retries it: ffffffffc1716a78, ffffffffc1716f64)");
        }
    }
    return dispatch(iob, command, modifier, bufferField);
}

bool VirtualDiskette::dispatch(int iob, int command, int modifier, int bufferField)
{
    switch (command) {
        case DisketteIoBlock::kCommandSeek: return seek(iob, modifier);
        case DisketteIoBlock::kCommandReadData:
        case DisketteIoBlock::kCommandReadDataControlAm: return transfer(iob, command, modifier, bufferField, false);
        case DisketteIoBlock::kCommandWriteData: return transfer(iob, command, modifier, bufferField, true);
        case DisketteIoBlock::kCommandWriteDataControlAm: return writeControlRecords(iob, modifier, bufferField);
        case DisketteIoBlock::kCommandWriteId: return formatTrack(iob, modifier);
        case DisketteIoBlock::kCommandSelectDiskette: return select(iob);
        case DisketteIoBlock::kCommandEjectDiskette: return ejectCommand(iob);
        case DisketteIoBlock::kCommandOrientAutoloader:
        case DisketteIoBlock::kCommandAbortAutoloader: return autoloader(iob, command);
        default:
            // Refused, not answered: a command this model cannot perform on a
            // diskette that IS present is an emulator gap, and answering
            // would let the guest run on believing a transfer happened.
            trace_.diskIo("  command {:02X} ({}) is NOT IMPLEMENTED. The decoded set is {}. SA21-9243-4 figure 8-3 (8-8) "
                          "lists the device's commands; this model implements the ones MSIPL phase 1 issues plus read "
                          "and write",
                          command, DisketteIoBlock::commandName(command), DisketteIoBlock::knownCommands());
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
    }
}

// THE 'DISKETTE READY' LATCH, on a System/36 with its own diskette
// attachment.  The 5360 theory of operation (33FD/53FD diskette attachment,
// "Not Ready"): the attachment turns its 'diskette running' and 'diskette
// ready' latches off when index pulses stop coming, which is what taking
// the diskette out does; and only a recalibrate turns 'diskette ready' on
// again ("Seek Operation": "The control storage program issues a
// recalibrate operation ... Diskette ready is activated if the diskette
// speed is OK").  SA21-9243-4, whose diskette IOB SSP still uses, says the
// same from the program's side: "A recalibrate is the only way to clear a
// not ready condition" (8-13); a command other than a recalibrate is
// rejected while the drive is not ready (status byte 0, "Not ready-not seek
// operation" and "Not ready-seek is not a recalibrate", 8-14); and it
// completes 43, not ready (8-7).  The corrective action for not ready is
// "do a recalibrate operation and verify that the correct diskette is in
// the drive".
//
// SSP depends on it to see a diskette change.  #CSVJ, which every diskette
// file allocation calls, reads VOL1 with "return on not ready" (modifier 40)
// and keeps the volume ID and its record 3 stamp at 0856..0860.  On 43 it
// recalibrates, reads VOL1 again and writes a new stamp (R3 #CSVJ +1160,
// +1199..+1356).  On 40 with 08AB bit 01 off it takes the diskette to be the
// one it already knows and returns (+1166, +117A..+1195), so a change it is
// not told about leaves the previous volume's ID in 0856, and #CAR1's check
// of the FILE statement's PACK parameter (+12C9) fails with SYS-1493.
bool VirtualDiskette::isRecalibrate(int iob, int command, int modifier) const
{
    if (command != DisketteIoBlock::kCommandSeek) return false;
    if ((modifier & DisketteIoBlock::kModifierChrnx) != 0)
        return m_.readByte(iob + DisketteIoBlock::kOffCylinder) == DisketteIoBlock::kChrnxRecalibrate;
    return m_.readHalf(iob + DisketteIoBlock::kOffSequentialSector) == DisketteIoBlock::kSequentialRecalibrate;
}

bool VirtualDiskette::readyLatchRejects(int iob, int command, int modifier)
{
    const bool toDrive = command >= DisketteIoBlock::kCommandSeek && command <= DisketteIoBlock::kCommandWriteId;
    if (!toDrive) return false;
    if (isRecalibrate(iob, command, modifier)) {
        mediaChanged_ = false;
        trace_.diskIo("  the recalibrate turns the 'diskette ready' latch on again: the drive is ready (5360 theory, "
                      "diskette seek operation; SA21-9243-4 8-13)");
        return false;
    }
    trace_.diskIo("  the diskette was changed and the drive has not been recalibrated since: not ready, the command is "
                  "rejected without touching the medium - completion 43 (SA21-9243-4 8-7, 8-13, 8-14)");
    post(iob, DisketteIoBlock::kNotReady);
    return true;
}

// THE MEDIA-CHANGE STAMP.  Every write of label record 3 (cylinder 0, head
// 0, CHRNX) hands the driver four bytes: NuRdDskt::EatTheAction keeps the
// first word of the buffer (ffffffffc1715d48..d64, r28+120) and, once the
// write completes, holds it as the diskette's stamp (r28+0x148 = 3,
// ...5d94..da4).  SSP rewrites record 3 at the start of every diskette job,
// between a DE (or DA), which arms the state (...5dac, ...6344), and the
// DF that ends the job and forgets it (...5e10).
//
// When the host reports the diskette changed while a stamp is held, the
// read and write error-recovery handlers re-read record 3 (...16f08,
// ...16a1c): the same word means the same diskette and the request is
// retried as if nothing happened; another word completes that one request
// 43 and marks the state changed (+0x100, ...16f54, ...16a68).  Without a
// stamp, or with the state already marked changed, the handlers only test
// for 3 (...16ec0, ...169d4) and retry the request with no check at all.
//
// EatTheAction re-checks a changed state before every request
// (...5b44..bec), but only for an action whose +0xC8 is 256.  The
// NuDsktIoAction constructor clears that field (ffffffffc186f4a8) and only
// NuEmul::nurderp, the diskette ERP transient (04), sets it to 256
// (ffffffffc18e0dd8..de0); the SVC 41 actions NuEmul::nusvc builds
// (ffffffffc18e3f98) keep 0.  So after the one 43 the guest's next SVC 41
// request, typically the operator's retry, runs on the new diskette.  DE,
// DF and DA are never checked, so the guest can always end the job.
void VirtualDiskette::keepStamp(int bufferField)
{
    uint8_t word[4] = {};
    if (host_ != nullptr && host_->data != nullptr) {
        if (host_->capacity < 4) return;
        std::memcpy(word, host_->data, 4);
    } else if (!m_.readDeviceBuffer(bufferField, word, 4)) {
        return;
    }
    std::copy(std::begin(word), std::end(word), stamp_.begin());
    stampState_ = StampState::Saving;
    trace_.diskIo("  record 3 write: media-change stamp {:02X}{:02X}{:02X}{:02X} kept (ffffffffc1715d48)", word[0], word[1],
                  word[2], word[3]);
}

bool VirtualDiskette::checkStamp(int iob)
{
    std::vector<uint8_t> rec;
    if (!medium_->formatted() || !medium_->readRecord(0, 0, kStampRecord, rec) || rec.size() < 4) {
        trace_.diskIo("  the diskette was changed and its record 3 cannot be read - completion 41");
        post(iob, DisketteIoBlock::kPermanentError);
        return false;
    }
    if (!std::equal(stamp_.begin(), stamp_.end(), rec.begin())) {
        trace_.diskIo("  the diskette was changed: record 3 holds {:02X}{:02X}{:02X}{:02X}, not the kept stamp "
                      "{:02X}{:02X}{:02X}{:02X} - completion 43 (ffffffffc1715bc0, ffffffffc1716f4c)",
                      rec[0], rec[1], rec[2], rec[3], stamp_[0], stamp_[1], stamp_[2], stamp_[3]);
        post(iob, DisketteIoBlock::kNotReady);
        stampState_ = StampState::Changed;
        return false;
    }
    trace_.diskIo("  the diskette was changed but record 3 holds the kept stamp: the same diskette, request goes ahead");
    stampState_ = StampState::Kept;
    return true;
}

// Command D0, seek.  It moves the carriage and transfers nothing, and this
// model has no carriage: a flat image is addressed absolutely on every
// access, so a seek has nothing to change and completes.  The address is
// only checked when the IOB says it has one: IPL phase 1 seeks with an IOB
// whose modifier bit 2 is CLEAR and whose block is 0x24 bytes long, so it
// has no CHRNX field at all.
bool VirtualDiskette::seek(int iob, int modifier)
{
    if ((modifier & DisketteIoBlock::kModifierChrnx) == 0) {
        int ss = m_.readHalf(iob + DisketteIoBlock::kOffSequentialSector);
        if (ss == DisketteIoBlock::kSequentialRecalibrate) {
            // SA21-9243-4 8-13: FFFF in the sequential sector address IS the
            // recalibrate, the only way to clear a not-ready condition.  It
            // is the only seek phase 1 and the reload module ever issue.
            trace_.diskIo("  seek: sequential sector address FFFF is a RECALIBRATE (SA21-9243-4 8-13). No carriage to move "
                          "on a flat image");
            post(iob, 0);
            return true;
        }

        int sc, sh, sr;
        if (!medium_->geometry().sequentialToRecord(ss, sc, sh, sr)) {
            trace_.diskIo("  seek: sequential sector {} is not on this volume ({})", ss, medium_->geometry().toString());
            post(iob, DisketteIoBlock::kPermanentError);
            return true;
        }
        trace_.diskIo("  seek: sequential sector {} = C/H/R {}/{}/{}. A flat image has no carriage to move, so there is "
                      "nothing to do",
                      ss, sc, sh, sr);
        post(iob, 0);
        return true;
    }

    int c = m_.readByte(iob + DisketteIoBlock::kOffCylinder);
    if (c == DisketteIoBlock::kChrnxRecalibrate) {
        trace_.diskIo("  seek: CHRNX cylinder FF is a RECALIBRATE (SA21-9243-4 8-12, 8-13). No carriage to move on a "
                      "flat image");
        post(iob, 0);
        return true;
    }
    const DisketteGeometry& g = medium_->geometry();
    if (c >= g.cylinders()) {
        trace_.diskIo("  seek to cylinder {}: this volume has {}", c, g.cylinders());
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    if (pastLastIndex(iob, c, m_.readByte(iob + DisketteIoBlock::kOffHead), m_.readByte(iob + DisketteIoBlock::kOffRecord),
                      m_.readByte(iob + DisketteIoBlock::kOffRecordLength),
                      m_.readByte(iob + DisketteIoBlock::kOffRecordCount) + 1))
        return true;
    trace_.diskIo("  seek to cylinder {} of {}", c, g.cylinders());
    writeBackChrnx(iob, c, m_.readByte(iob + DisketteIoBlock::kOffHead), m_.readByte(iob + DisketteIoBlock::kOffRecord),
                   m_.readByte(iob + DisketteIoBlock::kOffRecordLength),
                   m_.readByte(iob + DisketteIoBlock::kOffRecordCount) + 1);
    post(iob, 0);
    return true;
}

// The completion fields of a successful CHRNX request, which the device
// writes and the caller reads: the address after the last record processed
// at iob+10..12, its cylinder and head again at iob+1E..1F, and the residual
// FF.  This is NuRdDskt's own arithmetic (see chrnxCompletion), applied by
// the driver to every command from D0 to D7 that carries a CHRNX field,
// a seek included.  The CHRNX field itself (iob+24..28) is NOT written back:
// nurdsetup copies it in and nurdback never copies it out, so X is not
// decremented and the caller's request survives.  A request that fails is
// left alone; what the driver leaves behind on an error is not decoded.
void VirtualDiskette::writeBackChrnx(int iob, int c, int h, int r, int n, int records, int residual)
{
    int sides = m_.readByte(iob + DisketteIoBlock::kOffSides);
    auto done = DisketteIoBlock::chrnxCompletion(c, h, r, n, records, sides);
    m_.writeByte(iob + DisketteIoBlock::kOffResidualSectorCount, static_cast<uint8_t>(residual & 0xFF));
    if (!done.chr) {
        m_.writeHalf(iob + DisketteIoBlock::kOffNextSequentialSector, static_cast<uint16_t>(done.nextSequential));
        trace_.diskIo("  completion: sides byte iob+18 = {:02X} is neither 00 nor 80, so the driver posts a sequential "
                      "completion: iob+1C..1D -> {}, residual {:02X}",
                      sides, done.nextSequential, residual & 0xFF);
        return;
    }
    m_.writeByte(iob + DisketteIoBlock::kOffNextCylinder, static_cast<uint8_t>(done.cylinder));
    m_.writeByte(iob + DisketteIoBlock::kOffNextHead, static_cast<uint8_t>(done.head));
    m_.writeByte(iob + DisketteIoBlock::kOffNextRecord, static_cast<uint8_t>(done.record));
    m_.writeHalf(iob + DisketteIoBlock::kOffSequentialSector,
                 static_cast<uint16_t>(((done.cylinder & 0xFF) << 8) | (done.head & 0xFF)));
    trace_.diskIo("  completion: iob+10..12 next C/H/R -> {}/{}/{}, iob+1E..1F -> {:02X}{:02X}, residual {:02X}",
                  done.cylinder, done.head, done.record, done.cylinder & 0xFF, done.head & 0xFF, residual & 0xFF);
}

// Read (D1, D2) and write (D5; D6 is writeControlRecords).  Modifier bit 2 selects CHRNX
// addressing (the five bytes the supervisor forwards one at a time) or
// sequential-sector addressing (no CHRNX at all: the address at iob+0x1E,
// the size from the modifier's own bits 6-7).
bool VirtualDiskette::transfer(int iob, int command, int modifier, int bufferField, bool writing)
{
    const DisketteGeometry& g = medium_->geometry();
    int c, h, r, records, declared;
    int ss = 0;
    bool sequential = (modifier & DisketteIoBlock::kModifierChrnx) == 0;

    if (sequential) {
        ss = m_.readHalf(iob + DisketteIoBlock::kOffSequentialSector);
        int sx = m_.readHalf(iob + DisketteIoBlock::kOffSequentialSectorCount);
        // Address zero is NOT a request to continue from a device-held
        // position; it falls through to the "not a data address" refusal
        // below and says so.
        records = sx + 1;
        declared = DisketteIoBlock::sectorBytesOf(modifier & DisketteIoBlock::kModifierSectorSize);

        // END OF VOLUME.  The boundary comes from the Advanced/36's own
        // driver, which forms the LAST sector a request would touch (start +
        // count - 1) and tests it against the literal 1184 when the sector
        // size is 1024: exactly lastSequentialSector() for 8-inch 1024-byte
        // media.  Testing the END of the transfer is why a request straddling
        // the boundary transfers nothing rather than part of itself.  A
        // well-behaved reader never sees this: the reload module bounds its
        // loop by the HDR1 end of extent.  The measured-silent answer is 40
        // with residual FF and nothing transferred, traced loudly.
        if (ss >= 1 && ss + records - 1 > g.lastSequentialSector() && declared == 1024) {
            trace_.diskIo("  sequential sector {}..{} runs past the last sequential sector of this volume ({}) - end of "
                          "volume; residual FF, nothing transferred",
                          ss, ss + records - 1, g.lastSequentialSector());
            m_.writeByte(iob + DisketteIoBlock::kOffResidualSectorCount, 0xFF);
            post(iob, 0);
            return true;
        }

        if (!g.sequentialToRecord(ss, c, h, r)) {
            if (ss >= 1) {
                // Past the last sequential sector but below the 1184 test
                // above: nothing transferred, completion 40, the residual
                // saying how much was not moved.  SA21-9243-4 8-11 defines
                // the residual as "either a hex FF which indicates that all
                // data sectors were transferred or ... the number of sectors
                // that were not transferred, -1".  Measured: 42 here produced
                // SYS-3900, 43 SYS-3906, and 40 + residual is silent.
                trace_.diskIo("  sequential sector {} is past the last sector of this volume ({}) - nothing transferred, "
                              "residual {}, completion 40. The caller learns the diskette is finished from the short "
                              "count, not from an error",
                              ss, g.toString(), records - 1);
                m_.writeByte(iob + DisketteIoBlock::kOffResidualSectorCount, static_cast<uint8_t>(records - 1));
                post(iob, 0);
                return true;
            }
            // Address zero, the only way to get here.  Cylinder 0 is outside
            // this address space by SA21-9243-4 8-12.
            trace_.diskIo("  sequential sector {:04X} is not a data address on this volume ({}); SA21-9243-4 8-12 starts "
                          "at 0001 = cylinder 1 head 0 record 1 and cylinder 0 cannot be addressed this way",
                          ss, g.toString());
            post(iob, DisketteIoBlock::kPermanentError);
            return true;
        }
        trace_.diskIo("  sequential sector {} ({} record(s) of {} B) = C/H/R {}/{}/{}; count from iob+11..12, and the "
                      "System/34's +7 position iob+23 reads {:02X}",
                      ss, records, declared, c, h, r, m_.readByte(iob + DisketteIoBlock::kOffSequentialCountS34));
    } else {
        c = m_.readByte(iob + DisketteIoBlock::kOffCylinder);
        h = m_.readByte(iob + DisketteIoBlock::kOffHead);
        r = m_.readByte(iob + DisketteIoBlock::kOffRecord);
        int n = m_.readByte(iob + DisketteIoBlock::kOffRecordLength);
        int x = m_.readByte(iob + DisketteIoBlock::kOffRecordCount);
        records = x + 1;
        declared = DisketteIoBlock::sectorBytesOf(n);
        trace_.diskIo("  CHRNX C={} H={} R={} N={} ({} B) X={} ({} record(s))", c, h, r, n, declared, x, records);
        if (pastLastIndex(iob, c, h, r, n, records)) return true;
        if (writing && c == 0 && h == 0 && r == kStampRecord) keepStamp(bufferField);
    }

    if (declared == 0) {
        trace_.diskIo("  the record length code is not one of 0=128 1=256 2=512 3=1024 (SA21-9243-4 8-11)");
        post(iob, DisketteIoBlock::kPermanentError);
        return false;
    }
    if (!g.isValid(c, h, r)) {
        trace_.diskIo("  C/H/R {}/{}/{} is not on this volume ({})", c, h, r, g.toString());
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    if (writing && medium_->readOnly()) {
        // WRITE PROTECTED.  Nothing is written and the request completes 45;
        // the driver leaves the IOB's completion fields as for a write that
        // worked, because NuRdDskt::EatTheAction goes from the write error
        // routine (ffffffffc1715d88) to the same completion code
        // (ffffffffc1716358) as a successful write (ffffffffc1715da8), and
        // that code posts the address after the request (r28+0x180, formed
        // before the write) with the residual FF set at ffffffffc1715a90.
        // A record 3 write keeps its stamp unsaved (r28+0x148 stays 2: the
        // 2 -> 3 step at ffffffffc1715d94 is on the success path only).
        // The drive senses the tab before it searches for a sector, so this
        // comes before the formatted check; which of the two a protected
        // unformatted diskette reports is not decoded.
        traceWriteProtected(usesHostBuffer() ? "SVC 45 write" : "write");
        if (sequential) {
            m_.writeHalf(iob + DisketteIoBlock::kOffNextSequentialSector, static_cast<uint16_t>(ss + records));
            m_.writeByte(iob + DisketteIoBlock::kOffResidualSectorCount, 0xFF);
        } else {
            writeBackChrnx(iob, c, h, r, m_.readByte(iob + DisketteIoBlock::kOffRecordLength), records);
        }
        post(iob, DisketteIoBlock::kWriteProtected);
        return true;
    }
    if (!medium_->formatted()) {
        trace_.diskIo("  C/H/R {}/{}/{}: NO RECORD FOUND - the diskette is not formatted, so no sector has an ID to "
                      "match. Completion 41; SSP's INIT ...,FORMAT formats it",
                      c, h, r);
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }

    // A RECORD may be shorter than the SECTOR that holds it.  The 128-byte
    // label is the portable unit (SA21-9243-4 8-1: cylinder 0 exists in that
    // form "to ensure compatibility between systems") and the physical
    // sector size is a property of the medium: on 5 1/4-inch media the label
    // track is 26 x 256 with the SAME 128-byte label left-justified in each
    // sector.  What is still an error is asking for MORE than the sector
    // holds.
    int actual = g.trackSectorBytes(c, h);
    if (actual < declared) {
        trace_.diskIo("  the IOB asks for {}-byte records but cylinder {} head {} of this volume is recorded {} bytes per "
                      "sector, which cannot hold one. The volume declares its own geometry (VOL1+75) and this model "
                      "believes the volume.",
                      declared, c, h, actual);
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    if (actual != declared)
        trace_.diskIo("  {}-byte records in {}-byte sectors: the record is the first {} bytes of each sector", declared,
                      actual, declared);

    // A transfer that runs off the end of the track continues into the next
    // one, head first then cylinder, the order HDR1 extents are written in.
    // It may NOT continue into a track whose sector size differs, because
    // the caller asked for records of one size.
    int cc = c, hh = h, rr = r;
    for (int i = 0; i < records; i++) {
        if (g.trackSectorBytes(cc, hh) < declared) {
            trace_.diskIo("  record {} of {} falls on cylinder {} head {}, which is recorded {} bytes per sector and cannot "
                          "hold a {}-byte record. A transfer does not cross into a track too small for it; SA21-9243-4 8-9 "
                          "has a 'return control on end of track' modifier bit for callers that care, and nothing in this "
                          "corpus exercises it",
                          i + 1, records, cc, hh, g.trackSectorBytes(cc, hh), declared);
            post(iob, DisketteIoBlock::kEndOfTrack);
            return true;
        }
        if (i + 1 < records && !medium_->next(cc, hh, rr)) {
            trace_.diskIo("  {} record(s) from C/H/R {}/{}/{} runs past the end of the volume", records, c, h, r);
            post(iob, DisketteIoBlock::kEndOfVolume);
            return true;
        }
    }

    // D1 does not read a record that carries a deleted-data address mark
    // (SA21-9243-4 8-8).  On the label cylinder the Advanced/36's driver
    // ends such a read with completion 44, end of track (NuRdERP::read,
    // ffffffffc1716dd4).
    if (!writing && command == DisketteIoBlock::kCommandReadData && c == 0) {
        const int stop = firstDeletedLabelRecord(h, r, records);
        if (stop >= 0)
            return readToDeletedLabel(iob, bufferField, h, r, m_.readByte(iob + DisketteIoBlock::kOffRecordLength),
                                      records, stop, declared);
    }

    int length = records * declared;
    // The SVC 45 leg may name one of the assist's own buffers instead.
    const bool hostBuffer = usesHostBuffer();
    if (hostBuffer && length > host_->capacity) {
        trace_.diskIo("  {} record(s) of {} B do not fit the assist's {}-byte buffer", records, declared,
                      host_->capacity);
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    std::vector<std::pair<int, int>> extents;
    if (!hostBuffer && !m_.deviceBufferExtents(bufferField, length, !writing, extents)) {
        post(iob, DisketteIoBlock::kPermanentError);
        return false;
    }
    const int addr = extents.empty() ? 0 : extents.front().first;

    std::vector<uint8_t> buffer(static_cast<std::size_t>(length));
    if (writing && hostBuffer) std::memcpy(buffer.data(), host_->data, static_cast<std::size_t>(length));
    else if (writing && !m_.readDeviceBuffer(bufferField, buffer.data(), length)) {
        post(iob, DisketteIoBlock::kPermanentError);
        return false;
    }

    cc = c;
    hh = h;
    rr = r;
    for (int i = 0; i < records; i++) {
        if (writing) {
            std::string why;
            if (!medium_->writeRecord(cc, hh, rr, buffer.data() + static_cast<std::ptrdiff_t>(i) * declared, declared, why)) {
                // The host image could not be written; the medium answers a
                // permanent error rather than the guest running on.
                trace_.diskIo("  write of C/H/R {}/{}/{} failed on the host: {}", cc, hh, rr, why);
                post(iob, DisketteIoBlock::kPermanentError);
                return false;
            }
        } else {
            std::vector<uint8_t> rec;
            if (!medium_->readRecord(cc, hh, rr, rec)) {
                trace_.diskIo("  read of C/H/R {}/{}/{} failed on the host: the image is shorter than its geometry declares",
                              cc, hh, rr);
                post(iob, DisketteIoBlock::kPermanentError);
                return false;
            }
            std::memcpy(buffer.data() + static_cast<std::ptrdiff_t>(i) * declared, rec.data(),
                        static_cast<std::size_t>(declared));
        }
        if (i + 1 < records) medium_->next(cc, hh, rr);
    }

    if (writing) {
        writesIssued_++;
        recordsWritten_ += records;
        // A write that completes while the stamp is being saved makes it the
        // one the drive compares against (ffffffffc1715d94..da4).
        if (stampState_ == StampState::Saving) stampState_ = StampState::Kept;
        if (hostBuffer)
            trace_.diskIo("  wrote {} record(s) of {} B from the assist's buffer, C/H/R {}/{}/{} through {}/{}/{}", records,
                          declared, c, h, r, cc, hh, rr);
        else
            trace_.diskIo("  wrote {} record(s) of {} B from guest {:06X}, C/H/R {}/{}/{} through {}/{}/{}", records,
                          declared, addr, c, h, r, cc, hh, rr);
    } else {
        if (hostBuffer) std::memcpy(host_->data, buffer.data(), static_cast<std::size_t>(length));
        else if (!m_.writeDeviceBuffer(bufferField, buffer.data(), length)) {
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
        }
        lastRead_ = buffer;
        hasLastRead_ = true;
        readsIssued_++;
        recordsRead_ += records;
        if (hostBuffer)
            trace_.diskIo("  read {} record(s) of {} B to the assist's buffer, C/H/R {}/{}/{} through {}/{}/{}", records,
                          declared, c, h, r, cc, hh, rr);
        else
            trace_.diskIo("  read {} record(s) of {} B to guest {:06X}, C/H/R {}/{}/{} through {}/{}/{}", records, declared,
                          addr, c, h, r, cc, hh, rr);
    }

    // Sequential-sector transfers write their completion fields back.
    // SA21-9243-4 8-11: after an error-free read or write "this field
    // contains the SS of the last sector processed +1"; the residual is
    // "either a hex FF which indicates that all data sectors were
    // transferred or ... the number of sectors that were not transferred,
    // -1".  This write is what ends a volume for the reload module.  The
    // request field iob+1E..1F is left as the caller wrote it.  A CHRNX
    // transfer posts the next cylinder, head and record instead.
    if (sequential) {
        m_.writeHalf(iob + DisketteIoBlock::kOffNextSequentialSector, static_cast<uint16_t>(ss + records));
        m_.writeByte(iob + DisketteIoBlock::kOffResidualSectorCount, 0xFF);
        trace_.diskIo("  completion: iob+1C..1D next sequential sector -> {} (last processed + 1), residual FF (all "
                      "transferred)",
                      ss + records);
    } else {
        writeBackChrnx(iob, c, h, r, m_.readByte(iob + DisketteIoBlock::kOffRecordLength), records);
    }
    post(iob, 0);
    return true;
}

// Whether label-cylinder record (0, h, r) carries a deleted-data address
// mark.  A flat image has no address marks, so the mark is read from the
// record: on 8-inch media it is the EBCDIC 'D' (C4) the record starts with.
// That is the deleted label's own marker, the one SSP tests for, and on
// 8-inch media the two agree on every label-cylinder record of the 377
// ImageDisk captures in the release corpus: 13532 records carry the mark and
// every one starts with 'D', and no record without the mark does.  SSP
// writes the deleted labels itself with D6, which writes control records,
// and they start with 'D' too.  The 5 1/4-inch captures record their 'D'
// labels without the mark, so on 5 1/4-inch media no record is marked.
bool VirtualDiskette::deletedLabelRecord(int h, int r)
{
    if (!medium_->geometry().isEightInch()) return false;
    std::vector<uint8_t> rec;
    return medium_->readRecord(0, h, r, rec) && !rec.empty() && rec[0] == kDeletedLabelMarker;
}

// The position, within a D1 request of `records` records from label
// record (0, h, r), of the first one that carries a deleted-data mark; -1
// when none does.
int VirtualDiskette::firstDeletedLabelRecord(int h, int r, int records)
{
    int cc = 0, hh = h, rr = r;
    for (int i = 0; i < records; ++i) {
        if (cc != 0) break;
        if (deletedLabelRecord(hh, rr)) return i;
        if (i + 1 < records && !medium_->next(cc, hh, rr)) break;
    }
    return -1;
}

// A D1 read on the label cylinder that reaches a record with a deleted-data
// mark.  The records before it are transferred.  The Advanced/36's driver
// gets the drive's 00/43 status for the rest and, on the label cylinder
// (r28+0x100 = 16, set at ffffffffc17158e4 for C = 0), completes the request
// 44, end of track (NuRdERP::read, ffffffffc1716dd4..6e30): the completion
// address becomes the first record after the request's track (linear index
// 26 after head 0, 52 after head 1) and the residual byte is X less the
// records from the request's first record to that point.  Deleted labels run
// from the first one to the end of the track (D6 writes them that way), so
// SA21-9243-4 8-8's "bypassed" and this end of track are the same answer.
// SSP reads its labels one record at a time and takes 44 as the end of a
// label track (#CSVJ +04C4).
bool VirtualDiskette::readToDeletedLabel(int iob, int bufferField, int h, int r, int n, int records, int stop,
                                         int declared)
{
    std::vector<uint8_t> buffer(static_cast<std::size_t>(stop) * static_cast<std::size_t>(declared));
    int cc = 0, hh = h, rr = r;
    for (int i = 0; i < stop; ++i) {
        std::vector<uint8_t> rec;
        if (!medium_->readRecord(cc, hh, rr, rec)) {
            trace_.diskIo("  read of C/H/R {}/{}/{} failed on the host: the image is shorter than its geometry declares",
                          cc, hh, rr);
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
        }
        std::memcpy(buffer.data() + static_cast<std::ptrdiff_t>(i) * declared, rec.data(),
                    static_cast<std::size_t>(declared));
        medium_->next(cc, hh, rr);
    }
    if (stop > 0) {
        if (host_ != nullptr && host_->data != nullptr) {
            if (static_cast<int>(buffer.size()) > host_->capacity) {
                post(iob, DisketteIoBlock::kPermanentError);
                return true;
            }
            std::memcpy(host_->data, buffer.data(), buffer.size());
        } else if (!m_.writeDeviceBuffer(bufferField, buffer.data(), static_cast<int>(buffer.size()))) {
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
        }
        lastRead_ = buffer;
        hasLastRead_ = true;
        recordsRead_ += stop;
    }
    readsIssued_++;

    const int sides = m_.readByte(iob + DisketteIoBlock::kOffSides);
    const int first = DisketteIoBlock::chrnxIndex(0, h, r, n, sides);
    const int end = h == 0 ? DisketteIoBlock::kLabelTrackRecords : 2 * DisketteIoBlock::kLabelTrackRecords;
    const int x = records - 1;
    trace_.diskIo("  C/H/R {}/{}/{} starts with 'D' and carries a deleted-data mark: D1 does not read it "
                  "(SA21-9243-4 8-8). {} record(s) read before it; on the label cylinder the request ends 44, end of "
                  "track (NuRdERP::read ffffffffc1716dd4)",
                  cc, hh, rr, stop);
    writeBackChrnx(iob, 0, h, r, n, end - first, x - (end - first));
    post(iob, DisketteIoBlock::kEndOfTrack);
    return true;
}

// NuRdDskt::EatTheAction's end-of-volume test for 1024-byte records, which
// runs for every command D0..D7 before the command is looked at: the index
// after the request's last record past 1184 completes 42 with nothing done,
// unless a format is in progress (the driver's format state, r28+0x138, is
// part of the test).  The completion address is posted as for any CHRNX
// request.
bool VirtualDiskette::pastLastIndex(int iob, int c, int h, int r, int n, int records)
{
    // Before that test, a CHRNX request for cylinder 75 or 76 (the alternate
    // cylinders) goes straight to completion with 40 and nothing done
    // (ffffffffc1715910..ffffffffc171591c), a read, a write, a seek and a
    // format alike.  Its completion address is whatever the driver last
    // computed, so this model leaves the IOB's completion fields alone.
    if (c == DisketteIoBlock::kFirstAlternateCylinder || c == DisketteIoBlock::kFirstAlternateCylinder + 1) {
        trace_.diskIo("  cylinder {} is an alternate cylinder: the driver completes the request 40 without doing it "
                      "(NuRdDskt ffffffffc1715910) - nothing transferred, completion fields left as they were",
                      c);
        post(iob, 0);
        return true;
    }
    if (n != 3 || formatState_ != FormatState::Idle) return false;
    const int sides = m_.readByte(iob + DisketteIoBlock::kOffSides);
    const int next = DisketteIoBlock::chrnxIndex(c, h, r, n, sides) + records;
    if (next <= DisketteIoBlock::kLastIndex1024) return false;
    trace_.diskIo("  C/H/R {}/{}/{}, {} record(s) of 1024 B, ends at linear record {}, past {} (the last record of "
                  "cylinder 74): END OF VOLUME, completion 42, nothing transferred (NuRdDskt ffffffffc1715ab0)",
                  c, h, r, records, next, DisketteIoBlock::kLastIndex1024);
    writeBackChrnx(iob, c, h, r, n, records);
    post(iob, DisketteIoBlock::kEndOfVolume);
    return true;
}

// A write that reaches a write-protected diskette: SIM/36's read-only
// attach is the write-protect tab.  The guest is answered 45 and decides;
// SSP shows its own message: SSP 7.5 reports an output file to such a
// diskette with SYS-1468, "Cannot output to a write protected diskette".
void VirtualDiskette::traceWriteProtected(const char* what)
{
    protectedWrites_++;
    trace_.diskIo("  WRITE PROTECTED - {} is attached read-only, which the drive presents as a write-protected "
                  "diskette: {} refused by the drive, nothing written, completion 45 (the IOP's 02/88, NuRdERP "
                  "ffffffffc1716914). `attach diskette0 <image> rw` makes it writable",
                  medium_->path(), what);
}

// Command D6, write data with a control (deleted-data) address mark.  The
// Advanced/36's driver gives it one meaning, the one SSP uses it for:
// deleting the unused data-set labels on the label cylinder.  With iob+07
// bit 6 set and C = 0, the FIRST record of the buffer is written to every
// sector from R to the end of the track (record 26 of head 0, or of head 1),
// the same record each time; completion is 44, end of track, when X is 26
// and 40 otherwise; the completion address is the first record after the
// track; and the residual byte iob+20 is X less the number of records
// written (ffffffffc1715c40..ffffffffc1715d34).  Without that bit, or off
// the label cylinder, the driver writes nothing: its record loop runs only
// under the bit.  A flat image has no address marks, so the record is
// written as data; SSP tells a deleted label by its leading 'D' anyway.
bool VirtualDiskette::writeControlRecords(int iob, int modifier, int bufferField)
{
    if ((modifier & DisketteIoBlock::kModifierChrnx) == 0) {
        trace_.diskIo("  write control records with sequential-sector addressing: the driver's record loop runs only "
                      "on the label cylinder, which sequential addressing cannot reach - nothing written, completion 40");
        post(iob, 0);
        return true;
    }
    const int c = m_.readByte(iob + DisketteIoBlock::kOffCylinder);
    const int h = m_.readByte(iob + DisketteIoBlock::kOffHead);
    const int r = m_.readByte(iob + DisketteIoBlock::kOffRecord);
    const int n = m_.readByte(iob + DisketteIoBlock::kOffRecordLength);
    const int x = m_.readByte(iob + DisketteIoBlock::kOffRecordCount);
    const int flags = m_.readByte(iob + DisketteIoBlock::kOffFlags);
    const int declared = DisketteIoBlock::sectorBytesOf(n);
    trace_.diskIo("  CHRNX C={} H={} R={} N={} ({} B) X={}, iob+07 = {:02X}", c, h, r, n, declared, x, flags);
    if (pastLastIndex(iob, c, h, r, n, x + 1)) return true;

    if (c != 0) {
        trace_.diskIo("  off the label cylinder the driver writes no control record (its loop needs C = 0 and iob+07 bit "
                      "6) - nothing written, completion 40");
        writeBackChrnx(iob, c, h, r, n, x + 1);
        post(iob, 0);
        return true;
    }

    const int sides = m_.readByte(iob + DisketteIoBlock::kOffSides);
    const int first = DisketteIoBlock::chrnxIndex(0, h, r, n, sides);
    const int end = h == 0 ? DisketteIoBlock::kLabelTrackRecords : 2 * DisketteIoBlock::kLabelTrackRecords;
    const int count = std::max(0, end - first);
    const int completion = x == DisketteIoBlock::kRecordCountToEndOfTrack ? DisketteIoBlock::kEndOfTrack : 0;
    auto finish = [&]() {
        writeBackChrnx(iob, 0, h, r, n, count, x - count);
        post(iob, completion);
    };

    if ((flags & DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0) {
        trace_.diskIo("  iob+07 bit 6 is clear: the driver's record loop does not run - nothing written, completion "
                      "{:02X}",
                      0x40 | completion);
        finish();
        return true;
    }

    const DisketteGeometry& g = medium_->geometry();
    if (declared == 0 || !g.isValid(0, h, r) || g.trackSectorBytes(0, h) < declared) {
        trace_.diskIo("  C/H/R 0/{}/{} with {}-byte records is not on this volume ({})", h, r, declared, g.toString());
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    if (medium_->readOnly()) {
        // The record loop runs on regardless: NuRdERP::writecn posts 45 for
        // each record (ffffffffc1716b30..b4c) and nothing ends the loop
        // early (ffffffffc1715ce4..d2c), so the request completes 45 with
        // the completion address and residual the driver formed before the
        // loop, and nothing written.
        traceWriteProtected("write control records");
        writeBackChrnx(iob, 0, h, r, n, count, x - count);
        post(iob, DisketteIoBlock::kWriteProtected);
        return true;
    }
    if (!medium_->formatted()) {
        trace_.diskIo("  NO RECORD FOUND - the diskette is not formatted. Completion 41");
        post(iob, DisketteIoBlock::kPermanentError);
        return true;
    }
    std::vector<uint8_t> record(static_cast<std::size_t>(declared));
    if (!m_.readDeviceBuffer(bufferField, record.data(), declared)) {
        post(iob, DisketteIoBlock::kPermanentError);
        return false;
    }
    for (int rr = r; rr < r + count; rr++) {
        std::string why;
        if (!medium_->writeRecord(0, h, rr, record.data(), declared, why)) {
            trace_.diskIo("  write of C/H/R 0/{}/{} failed on the host: {}", h, rr, why);
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
        }
    }
    writesIssued_++;
    recordsWritten_ += count;
    trace_.diskIo("  wrote the buffer's first {}-byte record as a control record to C/H/R 0/{}/{} through 0/{}/{} ({} "
                  "record(s), one buffer record repeated), completion {:02X}",
                  declared, h, r, h, r + count - 1, count, 0x40 | completion);
    finish();
    return true;
}

// Command D7, write identification field: SSP's INIT formats a track with
// it.  The request carries C, H, N and X (sectors per track - 1) in CHRNX,
// R = B7 that nothing reads, MFM in modifier bit 0, and a buffer nothing
// reads either.  INIT ...,FORMAT2 on a 2D diskette sends, in order: C0 H0
// N0 X25 FM; C0 H1 N1 X25 MFM; then for each cylinder 1..76 a seek and one
// request per head, N3 X7 MFM.
//
// The Advanced/36's driver does not format track by track
// (ffffffffc1715ec0..ffffffffc1716334).  It walks a state machine:
// C0 H0 N0 FM starts it; C0 H1 N1 MFM is the 2D label cylinder's back;
// then the first data track, C1 H0, issues ONE format of the whole
// diskette, 77 cylinders, its layout chosen by density and N alone:
//   MFM N3: two sides, 8 x 1024      MFM N1: two sides, 26 x 256
//   FM  N2: one side,  8 x 512       FM  N0: one side,  26 x 128
// (the FM layouts after C0 H0 only; MFM ones after C0 H1).  Every later
// track request is counted and completes, and C74 on the last side (head 1
// for sides byte 00, head 0 for 80) ends the sequence.  A request that fits
// none of this formats nothing and completes 40.  This model does the
// same, with one deliberate difference: C0 H0 always starts a new sequence,
// where the driver would ignore it until the last one ended, so an INIT
// that was cancelled half way can be run again.  The driver tests the whole
// modifier byte (64 and EC exactly); this model tests the density bit.
//
// The whole-diskette format rewrites the image (DisketteBackend::reformat):
// every sector of the new layout holds the format fill, and the label track
// keeps the medium's head-0 sector size.
bool VirtualDiskette::formatTrack(int iob, int modifier)
{
    const int c = m_.readByte(iob + DisketteIoBlock::kOffCylinder);
    const int h = m_.readByte(iob + DisketteIoBlock::kOffHead);
    const int r = m_.readByte(iob + DisketteIoBlock::kOffRecord);
    const int n = m_.readByte(iob + DisketteIoBlock::kOffRecordLength);
    const int x = m_.readByte(iob + DisketteIoBlock::kOffRecordCount);
    const int sides = m_.readByte(iob + DisketteIoBlock::kOffSides);
    const bool mfm = (modifier & DisketteIoBlock::kModifierMfm) != 0;
    trace_.diskIo("  format C={} H={} N={} ({} B) X={} ({} sectors) {}", c, h, n, DisketteIoBlock::sectorBytesOf(n), x,
                  x + 1, mfm ? "MFM" : "FM");
    if ((modifier & DisketteIoBlock::kModifierChrnx) == 0) {
        trace_.diskIo("  a format request without a CHRNX field names no track - nothing formatted, completion 40");
        post(iob, 0);
        return true;
    }
    if (pastLastIndex(iob, c, h, r, n, x + 1)) return true;

    auto done = [&]() {
        writeBackChrnx(iob, c, h, r, n, x + 1);
        post(iob, 0);
        return true;
    };

    if (c == 0 && h == 0 && n == 0 && !mfm) {
        formatState_ = FormatState::LabelHead0;
        trace_.diskIo("  label track head 0: a format sequence begins; the whole diskette is formatted when the first "
                      "data track's request arrives");
        return done();
    }
    if (formatState_ == FormatState::LabelHead0 && c == 0 && h == 1 && n == 1 && mfm) {
        formatState_ = FormatState::LabelHead1;
        trace_.diskIo("  label track head 1 (the 2D label cylinder's back)");
        return done();
    }
    if (c == 1 && h == 0 &&
        ((formatState_ == FormatState::LabelHead1 && mfm && (n == 3 || n == 1)) ||
         (formatState_ == FormatState::LabelHead0 && !mfm && (n == 2 || n == 0)))) {
        if (medium_->readOnly()) {
            // The one step that reaches the drive (NuRdDskt::format,
            // ffffffffc1716028 / ffffffffc1716304); the label-track steps
            // before it only move the sequence on, so a protected diskette
            // answers them 40.  NuRdERP::format posts 45 for the IOP's
            // 02/88 and adds 256 to the format state (ffffffffc1716694),
            // which no later track request matches.
            traceWriteProtected("whole-diskette format");
            formatState_ = FormatState::Failed;
            writeBackChrnx(iob, c, h, r, n, x + 1);
            post(iob, DisketteIoBlock::kWriteProtected);
            return true;
        }
        const DisketteGeometry& old = medium_->geometry();
        DisketteGeometry g;
        const int bytes = DisketteIoBlock::sectorBytesOf(n);
        const int heads = mfm ? 2 : 1;
        if (!DisketteGeometry::forLayout(old.labelSectorBytes(), bytes, heads, g)) {
            trace_.diskIo("  no {}-sided layout of {}-byte sectors", heads == 2 ? "two" : "one", bytes);
            post(iob, DisketteIoBlock::kPermanentError);
            return true;
        }
        std::string why;
        if (!medium_->reformat(g, why)) {
            trace_.diskIo("  the whole-diskette format failed on the host: {}", why);
            post(iob, DisketteIoBlock::kPermanentError);
            return false;
        }
        formatState_ = FormatState::Formatted;
        formatsIssued_++;
        trace_.diskIo("  first data track: the WHOLE DISKETTE is formatted, {} ({}; every sector {:02X})", g.toString(),
                      medium_->path(), DisketteGeometry::kFormatFill);
        if (x + 1 != g.dataSectorsPerTrack())
            trace_.diskIo("  note: the request names {} sectors a track and the layout has {}; the driver does not read "
                          "X for a format",
                          x + 1, g.dataSectorsPerTrack());
        return done();
    }
    if (formatState_ == FormatState::Formatted && c != 0) {
        const bool last = c == 74 && ((h == 1 && sides == DisketteIoBlock::kSidesTwo) ||
                                      (h == 0 && sides == DisketteIoBlock::kSidesOne));
        if (last) formatState_ = FormatState::Idle;
        trace_.diskIo("  track {}/{} was formatted with the whole diskette{}", c, h,
                      last ? "; the last primary track ends the format sequence" : "");
        return done();
    }
    trace_.diskIo("  this request fits no step of a format sequence (state {}), so the driver formats nothing and "
                  "completes 40",
                  static_cast<int>(formatState_));
    return done();
}

// Command D8, select diskette.  The slot number is iob+0x14, which IPL phase
// 1 writes from guest 0x0861 immediately before issuing the command.  This
// drive has one slot, 01 (SA21-9243-4 8-10's "I/O slot 1 (carriage orient
// position)"); a magazine slot is refused rather than silently treated as
// the one drive.
bool VirtualDiskette::select(int iob)
{
    int slot = m_.readByte(iob + DisketteIoBlock::kOffAutoloaderSlot);
    if (slot != DisketteIoBlock::kIoSlot1 && slot != 0) {
        trace_.diskIo("  select slot {:02X}: this model is a single-slot drive, so only slot 01 (I/O slot 1, SA21-9243-4 "
                      "8-10) exists. Slots 02 and up are the 72MD magazine's and there is no magazine here",
                      slot);
        post(iob, DisketteIoBlock::kNotReady);
        return true;
    }
    trace_.diskIo("  select slot {:02X} -> {} ({})", slot, medium_->path(), medium_->geometry().toString());
    post(iob, 0);
    return true;
}

// Command D9, eject diskette: the one device command whose effect on the
// host is real.
bool VirtualDiskette::ejectCommand(int iob)
{
    trace_.diskIo("  eject {}", medium_->path());
    eject();
    post(iob, 0);
    return true;
}

// Commands DA orient and DB abort, the autoloader pair.  SA21-9243-4 marks
// both "72MD only": they move a picker arm this drive does not have, so on a
// single-slot drive there is nothing to do and they complete.  Whether real
// hardware without a magazine answers 40 or 43 is not established.
bool VirtualDiskette::autoloader(int iob, int command)
{
    // DA arms the stamp as DE does (ffffffffc1716344).
    if (command == DisketteIoBlock::kCommandOrientAutoloader) stampState_ = StampState::Armed;
    trace_.diskIo("  {} ({:02X}) is a 72MD autoloader command (SA21-9243-4 8-8); this drive has one slot and no picker, so "
                  "there is nothing to move. Completed 40; that answer on real hardware without a magazine is not certain",
                  DisketteIoBlock::commandName(command), command);
    post(iob, 0);
    return true;
}

// A virtual Advanced/36 implements the control-processor side of the
// machine directly. There is consequently no control store to prepare,
// load or verify. DE/DF retain their lifecycle contract for old SSP code:
// each request completes successfully, without a module catalogue or an
// on-disk microcode representation.
bool VirtualDiskette::acknowledgeVirtualCspOperation(int iob, int command)
{
    virtualCspOperations_++;
    // DF also clears the driver's format sequence (ffffffffc1715e08).
    if (command == DisketteIoBlock::kCommandControlStorageDf) formatState_ = FormatState::Idle;
    // DE arms the stamp (ffffffffc1715dac) and DF forgets it (ffffffffc1715e10).
    stampState_ = command == DisketteIoBlock::kCommandControlStorageDf ? StampState::Off : StampState::Armed;
    // Do not allow status left by an earlier physical-media operation to be
    // mistaken for the result of this successful no-op.
    for (int n = 0; n < 4; ++n) m_.writeByte(iob + DisketteIoBlock::kOffStatus0 + n, 0);
    trace_.csp("virtual Advanced/36 CSP: control-storage operation {:02X} acknowledged successfully; no physical "
               "microcode is loaded or retained (acknowledgement {})",
               command, virtualCspOperations_);
    post(iob, 0);
    return true;
}

}  // namespace sim36::devices
