#include "Processors/Microcode/Attachments/Dlc6Diskette.h"

#include <algorithm>

#include <fmt/format.h>

#include "Devices/MediaSet.h"

namespace sim36::processors::microcode {

namespace {

constexpr uint8_t kRegStatus = 0x1;     // C1
constexpr uint8_t kRegData = 0x2;       // C2
constexpr uint8_t kRegSerial = 0x3;     // C3
constexpr uint8_t kRegCard = 0x4;       // C4
constexpr uint8_t kRegControl = 0x5;    // C5
constexpr uint8_t kRegWearLow = 0x7;    // C7
constexpr uint8_t kRegWearHigh = 0x8;   // C8
constexpr uint8_t kRegPhase = 0x9;      // C9
constexpr uint8_t kRegDiagnostic = 0xA; // CA
constexpr uint8_t kRegStrobe = 0xB;     // CB

constexpr uint8_t kControlInterruptEnable = 0x80;
constexpr uint8_t kControlReset = 0x04;
constexpr uint8_t kControlReadStrobe = 0x02;
constexpr uint8_t kCardInterrupt = 0x01;
constexpr uint8_t kCardAtSpeed = 0x08;
constexpr uint8_t kCardForced = 0x11;
constexpr uint8_t kCardFast = 0x02;
constexpr uint8_t kCardSlow = 0x04;
constexpr uint8_t kDiagWrap = 0x80;
constexpr uint8_t kDiagIndex = 0x20;
constexpr uint8_t kDiagTurning = 0x10;

// C9: the stepper phase lines by cylinder mod 4 (DT-11).
constexpr uint8_t kPhases[4] = {0x08, 0x88, 0xC0, 0x48};

}  // namespace

Dlc6Diskette::Dlc6Diskette(StorageDataPath& path, devices::DisketteDrive* drive)
    : path_(path), drive_(drive), medium_(drive), fdc_(*this, medium_)
{
    if (drive_ != nullptr) changesSeen_ = drive_->changes();
}

bool Dlc6Diskette::requestLine()
{
    if ((reg_[kRegControl] & kControlInterruptEnable) == 0) return false;
    return fdc_.interrupt() || (reg_[kRegCard] & kCardForced) != 0;
}

void Dlc6Diskette::advance(uint64_t)
{
    noticeChange();
    fdc_.advance();
}

// IBM's 5362 reference codes name "not at speed" as stopped, slow or fast,
// or no diskette in the drive.  SSP's diskette routine reads C4 at the start
// of each request: 04, or no 08, makes the drive not ready until a
// recalibrate, and it writes C4 to start the check again (DT-27).  That 04
// stays up once the new diskette turns is INFERRED from the wrap, where a C4
// write clears it (DT-16).
void Dlc6Diskette::noticeChange()
{
    if (drive_ == nullptr || drive_->changes() == changesSeen_) return;
    changesSeen_ = drive_->changes();
    if (turning()) stopped_ = true;
}

// IOCL D 01, which resets the attachment's diagnostic requests, clears the
// card's forced request too (INFERRED: the customer setup's head-wear
// segment leaves C4 10 on, and the next segment, after the walker's IOCL D
// 00 / 01, wants C4 & D0 clear while it writes a command).
void Dlc6Diskette::attachmentControl(uint8_t m, uint8_t value)
{
    if (m == 0xD && (value & 0x01) != 0) reg_[kRegCard] = static_cast<uint8_t>(reg_[kRegCard] & ~kCardForced);
}

uint8_t Dlc6Diskette::readRegister(uint8_t reg)
{
    reg &= 0x1F;
    noticeChange();
    switch (reg) {
    case kRegStatus: {
        const uint8_t msr = fdc_.mainStatus();
        armed_ = (msr & FloppyController::kRequestForMaster) != 0;
        armedToProcessor_ = armed_ && (msr & FloppyController::kDataToProcessor) != 0;
        return msr;
    }
    case kRegData:
        // After a C1 read that showed a byte for the processor, a C2 read
        // takes it from the chip, as the C5 02 strobe does: the ROS's
        // diskette loader reads its results so, with no strobe (INFERRED).
        if (armedToProcessor_) {
            armed_ = armedToProcessor_ = false;
            data_ = fdc_.read();
            if (path_.eventsOn()) path_.event(fmt::format("diskette: byte {:02X} from the controller", data_));
        }
        return data_;
    case kRegCard: {
        uint8_t v = reg_[kRegCard];
        if (fdc_.interrupt()) v |= kCardInterrupt;
        // At speed: the drive turning with a diskette in, and not stopped
        // since the last write; in the diagnostic wrap, the last index
        // period inside the window (the ROS's speed test at SRC 2130 expects
        // exactly 08, then 02, then 04, INFERRED).
        if ((reg_[kRegDiagnostic] & kDiagWrap) != 0) {
            if (measuredAtSpeed_) v |= kCardAtSpeed;
        } else if (turning()) {
            v |= stopped_ || !medium_.present() ? kCardSlow : kCardAtSpeed;
        }
        return static_cast<uint8_t>(v | speed_);
    }
    case kRegPhase: {
        const uint8_t c5 = reg_[kRegControl];
        if ((c5 & 0x01) != 0 && (c5 & 0x30) != 0) return 0x00;
        return static_cast<uint8_t>(kPhases[fdc_.cylinder() & 3] | ((c5 & 0x30) != 0 ? 0x04 : 0));
    }
    default: return reg_[reg];
    }
}

void Dlc6Diskette::writeRegister(uint8_t reg, uint8_t value)
{
    reg &= 0x1F;
    noticeChange();
    const uint8_t old = reg_[reg];
    reg_[reg] = value;
    switch (reg) {
    case kRegData:
        data_ = value;
        if (!armed_) return;   // a plain latch (DT-12)
        armed_ = armedToProcessor_ = false;
        fdc_.write(value);
        if (path_.eventsOn()) path_.event(fmt::format("diskette: byte {:02X} to the controller", value));
        return;
    case kRegCard:
        // A write restarts the speed check (TD235, INFERRED) and clears the
        // head-wear counter (INFERRED: the customer setup's counter segment
        // wants 00 in C7 / C8 after another segment's index pulses had
        // counted it up, with only a C4 write between; the register test
        // keeps what it writes to C7 across a CA 80 edge, so the edge does
        // not clear it).
        reg_[kRegWearLow] = 0;
        reg_[kRegWearHigh] = static_cast<uint8_t>(reg_[kRegWearHigh] & 0xF0);
        speed_ = 0;
        indexSeen_ = false;
        measuredAtSpeed_ = false;
        stopped_ = false;
        return;
    case kRegControl:
        if ((value & kControlReset) != 0 && (old & kControlReset) == 0) {
            fdc_.reset();
            if (path_.eventsOn()) path_.event("diskette: controller reset");
        }
        if ((value & kControlReadStrobe) != 0 && (old & kControlReadStrobe) == 0 && armed_) {
            armed_ = armedToProcessor_ = false;
            data_ = fdc_.read();
            if (path_.eventsOn()) path_.event(fmt::format("diskette: byte {:02X} from the controller", data_));
        }
        return;
    case kRegDiagnostic:
        medium_.setWrap((value & kDiagWrap) != 0);
        if ((value & kDiagIndex) != 0 && (old & kDiagIndex) == 0) indexPulse();
        return;
    case kRegStrobe:
        if ((value & 0x0E) != 0) serializerStrobe(value);
        return;
    default: return;
    }
}

// A rising CA 20 with CA 80 on: a diagnostic index pulse.  It steps the
// head-wear counter and is timed against the one before (DT-16, DT-17).
void Dlc6Diskette::indexPulse()
{
    if ((reg_[kRegDiagnostic] & kDiagWrap) == 0) return;
    const int count = (((reg_[kRegWearHigh] & 0x0F) << 8) | reg_[kRegWearLow]) + 1;
    reg_[kRegWearLow] = static_cast<uint8_t>(count & 0xFF);
    reg_[kRegWearHigh] = static_cast<uint8_t>((reg_[kRegWearHigh] & 0xF0) | ((count >> 8) & 0x0F));
    const uint64_t now = path_.clockTime();
    if (indexSeen_) {
        const uint64_t period = now - lastIndex_;
        const bool fast = period + kSpeedWindowTenthNanos < kIndexPeriodTenthNanos;
        const bool slow = period > kIndexPeriodTenthNanos + kSpeedWindowTenthNanos;
        if (fast) speed_ |= kCardFast;
        if (slow) speed_ |= kCardSlow;
        measuredAtSpeed_ = !fast && !slow;
    }
    indexSeen_ = true;
    lastIndex_ = now;
}

void Dlc6Diskette::serializerStrobe(uint8_t value)
{
    uint8_t b = reg_[kRegSerial];
    const bool toDevice = (value & 0x08) != 0;
    if (!path_.serializerStrobe(toDevice, b)) return;
    if (toDevice) reg_[kRegSerial] = b;
}

// ---- the chip's data path ----------------------------------------------------

void Dlc6Diskette::startTransfer()
{
    left_ = path_.transferLength();
    if (path_.eventsOn()) {
        const std::vector<uint8_t>& c = fdc_.lastCommand();
        std::string bytes;
        for (uint8_t b : c) bytes += fmt::format(" {:02X}", b);
        path_.event(fmt::format("diskette: command{} executes at cylinder {}, {} bytes {}", bytes, fdc_.cylinder(),
                                left_, storageToController() ? "from storage" : "to storage"));
    }
}

void Dlc6Diskette::resultReady(const std::vector<uint8_t>& result)
{
    if (!path_.eventsOn() || result.size() < 7) return;
    path_.event(fmt::format("diskette: command ends: ST0 {:02X} ST1 {:02X} ST2 {:02X}, C/H/R/N {:02X}/{:02X}/{:02X}/{:02X}, "
                            "{} bytes left",
                            result[0], result[1], result[2], result[3], result[4], result[5], result[6], left_));
}

void Dlc6Diskette::recordsMoved(bool write, long long records)
{
    if (!medium_.noteCommand(write, records) || !path_.eventsOn()) return;
    const devices::DisketteDrive::Traffic& t = medium_.drive()->controllerTraffic();
    path_.event(fmt::format("diskette: {} {} records; reads {} ({} records), writes {} ({} records)",
                            write ? "wrote" : "read", records, t.readsIssued, t.recordsRead, t.writesIssued,
                            t.recordsWritten));
}

std::size_t Dlc6Diskette::deliver(const uint8_t* data, std::size_t length)
{
    const std::size_t n = path_.intoStorage(data, std::min(length, left_));
    left_ -= std::min(left_, length);
    path_.transferEnded();
    return n;
}

std::size_t Dlc6Diskette::fetch(uint8_t* data, std::size_t length)
{
    const std::size_t n = path_.fromStorage(data, std::min(length, left_));
    left_ -= std::min(left_, length);
    path_.transferEnded();
    return n;
}

std::vector<std::string> Dlc6Diskette::describe()
{
    std::vector<std::string> lines;
    lines.push_back(fmt::format("diskette card: C4 {:02X} C5 {:02X} C6 {:02X} CA {:02X}, data {:02X}{}, {}",
                                readRegister(kRegCard), reg_[kRegControl], reg_[0x6], reg_[kRegDiagnostic], data_,
                                armed_ ? " (armed)" : "", medium_.present() ? "diskette in" : "no diskette"));
    lines.push_back(fdc_.describe());
    return lines;
}

}  // namespace sim36::processors::microcode
