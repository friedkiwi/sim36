#include "Processors/Microcode/Attachments/Tape6157.h"

#include <fmt/format.h>

#include "Devices/MediaSet.h"

namespace sim36::processors::microcode {

namespace {

constexpr uint8_t kReady = 0x10;
constexpr uint8_t kException = 0x04;
constexpr uint8_t kTaken = 0x08;
constexpr uint8_t kReadyEnd = 0x02;
constexpr uint8_t kReset = 0x10;
constexpr uint8_t kRequest = 0x08;
constexpr uint8_t kOnline = 0x04;
// 47 causes.
constexpr uint8_t kCauseReadCheck = 0x01;
constexpr uint8_t kCauseBufferReady = 0x02;
constexpr uint8_t kCauseWritten = 0x08;
constexpr uint8_t kCauseParity = 0x10;
constexpr uint8_t kCauseInterrupts = 0x16;
// The adapter's timed events on the drive's clock.
constexpr uint8_t kEventBufferReady = 1;
constexpr uint8_t kEventWrite = 2;
constexpr uint8_t kEventRead = 3;

}  // namespace

Tape6157::Tape6157(StorageDataPath& path, devices::TapeDrive* drive) : path_(path), drive_(drive), tape_(drive)
{
    reg_[0x8] = kAttachmentId;
    readyWas_ = drive_.ready();
    exceptionWas_ = drive_.exception();
    drive_.setLog([this](const std::string& text) { note("drive: " + text); });
    drive_.setDataHook([this] { go(); });
    drive_.setAdapterHook([this](uint8_t code) { adapterEvent(code); });
}

void Tape6157::note(const std::string& text)
{
    if (path_.eventsOn()) path_.event("tape 6157: " + text);
}

// The drive's lines, sampled: a rise of Ready latches 08 when Request is on
// (the byte was taken) and 02 when it is off (the command or block is done);
// a rise of Exception latches 04.  Each latch raises its request.
void Tape6157::poll()
{
    drive_.step(path_.clockTime());
    if (plugged()) {
        // The drive is not on the cable: its edges are not seen, and none
        // is left over for when it is plugged back.
        exceptionWas_ = drive_.exception();
        readyWas_ = drive_.ready();
        return;
    }
    const bool e = drive_.exception();
    // Exception rising while the host holds Reset is the drive answering
    // the reset, not an event: it is seen on the line, not latched.  A
    // checkout transient resets a drive whose status it has already read
    // and must then see only the line, which falls when the status is read.
    if (e && !exceptionWas_ && (control_ & kReset) == 0) {
        latch_ |= kException;
        requests_ |= kException;
    }
    exceptionWas_ = e;
    const bool r = drive_.ready();
    if (r && !readyWas_) {
        const uint8_t bit = drive_.request() ? kTaken : kReadyEnd;
        latch_ |= bit;
        requests_ |= bit;
    }
    readyWas_ = r;
}

void Tape6157::advance(uint64_t) { poll(); }

bool Tape6157::requestLine()
{
    // In wrap mode 44's 08 (check / normal end) and 02 (select alert) stand
    // for the drive's interrupt lines.
    if (wrapMode()) return (wrap44_ & 0x0A) != 0 || (causes_ & kCauseInterrupts) != 0;
    poll();
    if (plugged()) return (causes_ & kCauseInterrupts) != 0;
    return requests_ != 0 || (causes_ & kCauseInterrupts) != 0;
}

bool Tape6157::plugged() const { return tape_ != nullptr && tape_->wrapPlugged(); }

// The wrap connector plugged in loops the host's lines back: Request
// comes back as Ready, Reset as Exception, Online as 44 bit 20, and 45 bit 02
// as 44 bits 02 and 01.  44 shows the looped lines alone, with no latches.
uint8_t Tape6157::plugLines() const
{
    uint8_t v = 0;
    if ((control_ & kRequest) != 0) v |= kReady;
    if ((control_ & kReset) != 0) v |= kException;
    if ((control_ & kOnline) != 0) v |= 0x20;
    if ((control_ & 0x02) != 0) v |= 0x03;
    return v;
}

uint8_t Tape6157::status()
{
    if (wrapMode()) return wrap44_;
    poll();
    if (plugged()) return plugLines();
    return static_cast<uint8_t>(latch_ | (drive_.ready() ? kReady : 0) | (drive_.exception() ? kException : 0));
}

uint8_t Tape6157::readRegister(uint8_t reg)
{
    reg &= 0x1F;
    uint8_t v = 0;
    switch (reg) {
    case 0x4: v = status(); break;
    case 0x5:
        if (!wrapMode()) {
            v = static_cast<uint8_t>((control_ & 0x1E) | recycle_);
        } else {
            // Whole in wrap mode; 02 is the sequencer's acknowledge while a
            // sequence runs.
            v = control_;
            if (sequencer_ != 0)
                v = static_cast<uint8_t>((v & ~0x02) | (sequencer_ == 3 || sequencer_ == 7 ? 0x02 : 0));
        }
        break;
    case 0x6: v = wrapMode() ? dataIn_ : data_; break;
    case 0x7: v = causes_; break;
    // 48 is the attachment ID and does not take writes: the setup's disk
    // probe writes FF and 00 to 48 and must not see them back, and its tape
    // probe, run after it, must still read 1F (section 18.7).
    case 0x8: v = kAttachmentId; break;
    case 0xA: v = wrapMode() ? sequencer_ : reg_[reg]; break;
    case 0xB: {
        const uint8_t w = reg_[reg];
        v = written4B_ ? static_cast<uint8_t>((w & 0x8F) | ((w & 0x80) != 0 ? 0 : 0x10)) : 0;
        break;
    }
    default: v = reg_[reg]; break;
    }
    return v;
}

void Tape6157::writeRegister(uint8_t reg, uint8_t value)
{
    reg &= 0x1F;
    const uint64_t now = path_.clockTime();
    reg_[reg] = value;
    switch (reg) {
    case 0x4: {
        if ((value & 0x20) != 0) requests_ &= static_cast<uint8_t>(~kReadyEnd);
        if ((value & 0x10) != 0) {
            requests_ &= static_cast<uint8_t>(~(kTaken | kException));
            latch_ &= static_cast<uint8_t>(~(kTaken | kException));
        }
        const uint8_t old = wrap44_;
        wrap44_ = static_cast<uint8_t>(value & 0x3F);
        if (wrapMode()) {
            if ((old & 0x08) != 0 && ((old ^ value) & 0x01) != 0) sequencerEdge((value & 0x01) != 0);
        } else {
            if ((value & kReadyEnd) != 0) {
                latch_ |= kReadyEnd;
                requests_ |= kReadyEnd;
            }
            if ((value & kException) != 0) latch_ |= kException;
        }
        break;
    }
    case 0x5: {
        const uint8_t old = control_;
        control_ = value;
        if (wrapMode()) {
            // The waiting states go on when 08 is on.
            if ((sequencer_ == 1 || sequencer_ == 5) && (value & 0x08) != 0) ++sequencer_;
            return;
        }
        if (plugged()) return;   // the lines go to the plug, not the drive
        if ((value & kRequest) != 0 && (old & kRequest) == 0) {
            // A new handshake ends the last ready end.
            latch_ &= static_cast<uint8_t>(~kReadyEnd);
            requests_ &= static_cast<uint8_t>(~kReadyEnd);
        }
        if ((old & kRequest) != 0 && (value & kRequest) == 0) latch_ &= static_cast<uint8_t>(~kTaken);
        drive_.step(now);
        drive_.setReset((value & kReset) != 0, now);
        drive_.setOnline((value & kOnline) != 0, now);
        drive_.setRequest((value & kRequest) != 0, data_, now);
        break;
    }
    case 0x6: data_ = value; break;
    case 0x7: causes_ = static_cast<uint8_t>(value & 0x1F); break;
    case 0x9:
        if (wrapMode())
            wrapStrobe();
        else if (plugged())
            plugStrobe();
        else {
            poll();
            data_ = drive_.bus();
        }
        break;
    case 0xA:
        causes_ &= static_cast<uint8_t>(~(kCauseReadCheck | kCauseWritten));
        sequencer_ = 0;
        break;
    case 0xB: written4B_ = true; break;
    case 0xC: latch_ &= static_cast<uint8_t>(~0x0E); break;
    case 0x1:
        if (wrapMode()) sequencer_ = 5;
        else arm(true);
        break;
    case 0x2:
        if (wrapMode()) sequencer_ = 2;
        else arm(false);
        break;
    case 0x3: recycle_ = (control_ & kReset) != 0 ? 1 : 0; break;
    default: break;
    }
    poll();
}

// The wrap-mode sequencer (4A): 44 bit 01 stands for the drive's byte
// strobe.  Read: 2 -rise-> 3 (the byte latched, acknowledge on) -fall-> 1
// when 45 10 (transfer ready) is on, else 2 with a read check.  Write: 6
// -rise-> 7 -fall-> 5, else 6 with a write check.  A rise in 1 or 5 is the
// error state 4.
void Tape6157::sequencerEdge(bool rise)
{
    const uint8_t s = sequencer_;
    if (rise) {
        if (s == 2) {
            sequencer_ = 3;
            dataIn_ = data_;
        } else if (s == 6) {
            sequencer_ = 7;
        } else if (s == 1 || s == 5) {
            sequencer_ = 4;
        }
    } else if (s == 3 || s == 7) {
        if ((control_ & 0x10) != 0) {
            sequencer_ = static_cast<uint8_t>(s - 2);
        } else {
            sequencer_ = static_cast<uint8_t>(s - 1);
            causes_ |= s == 3 ? kCauseReadCheck : kCauseWritten;
        }
    }
}

// The 49 strobe in wrap mode: data out to data in; 44 02 sends it with bad
// parity unless 44 01 turns the check off.  While a sequence runs the
// strobe takes the idle bus.
void Tape6157::wrapStrobe()
{
    if (sequencer_ != 0) {
        dataIn_ = 0;
        return;
    }
    dataIn_ = data_;
    if ((wrap44_ & 0x02) != 0 && (wrap44_ & 0x01) == 0) causes_ |= kCauseParity;
}

// The 49 strobe through the wrap connector: the byte the adapter drives
// comes back as data in, unchanged.  The plug does not loop the bus's parity
// line; the adapter sees it held up, so a byte with an odd number of ones
// arrives with bad parity (47 bit 10).
void Tape6157::plugStrobe()
{
    unsigned ones = 0;
    for (uint8_t b = data_; b != 0; b &= static_cast<uint8_t>(b - 1)) ++ones;
    if ((ones & 1U) != 0) causes_ |= kCauseParity;
}

void Tape6157::attachmentControl(uint8_t m, uint8_t value) { controlLoads_[m & 0xF] = value; }

// IOL 7 01 resets the adapter's registers (not the drive) and puts the
// attachment ID back in 48; IOL 8 00 with
// IOCL E 20, device 2 selected, prepares a block's storage side and answers
// 47 02.
void Tape6157::attachmentLoad(uint8_t m, uint8_t value)
{
    if (m == 0x7 && (value & 0x01) != 0) {
        latch_ = 0;
        causes_ = 0;
        requests_ = 0;
        wrap44_ = 0;
        sequencer_ = 0;
        dataIn_ = 0;
        recycle_ = 0;
        control_ = 0;
        written4B_ = false;
        reg_[0xB] = 0;
        reg_[0x8] = kAttachmentId;
    }
    // Only while the select byte names device 2: the other devices' programs
    // load IOCL E 20 and IOL 8 00 too.
    if (m == 0x8 && value == 0x00 && controlLoads_[0xE] == 0x20 && (controlLoads_[0x0] >> 5) == kDevice) {
        const std::size_t n = path_.transferLength();
        if ((controlLoads_[0xC] & 0x04) != 0) {
            buffer_.assign(n, 0);
            buffer_.resize(path_.fromStorage(buffer_.data(), n));
        }
        path_.transferEnded();
        drive_.at(path_.clockTime() + Qic02Drive::kHandshake, Qic02Drive::Event::Adapter, kEventBufferReady);
        note(fmt::format("block of {} bytes prepared{}", n, (controlLoads_[0xC] & 0x04) != 0 ? " from storage" : ""));
    }
}

// ---- block transfer -----------------------------------------------------------

void Tape6157::arm(bool write)
{
    armed_ = write ? 1 : 0;
    if (drive_.inDataPhase()) go();
}

// One block per strobe: Ready is down while it moves, and up again when the
// drive can take or give the next.
void Tape6157::go()
{
    if (armed_ < 0) return;
    const bool write = armed_ == 1;
    armed_ = -1;
    drive_.setReady(false);
    poll();
    drive_.at(path_.clockTime() + Qic02Drive::kBlock, Qic02Drive::Event::Adapter, write ? kEventWrite : kEventRead);
}

void Tape6157::adapterEvent(uint8_t code)
{
    switch (code) {
    case kEventBufferReady: causes_ |= kCauseBufferReady; break;
    case kEventWrite: moveWrite(); break;
    case kEventRead: moveRead(); break;
    default: break;
    }
}

void Tape6157::moveWrite()
{
    if (drive_.writeBlock(buffer_)) {
        causes_ |= kCauseWritten;
        note("block written");
    }
    drive_.setReady(true);
}

void Tape6157::moveRead()
{
    std::vector<uint8_t> block;
    if (drive_.readBlock(block)) {
        const std::size_t n = std::min(block.size(), path_.transferLength());
        path_.intoStorage(block.data(), n);
        path_.transferEnded();
        note(fmt::format("block read, {} bytes to storage", n));
    }
    drive_.setReady(true);
}

std::vector<std::string> Tape6157::describe()
{
    poll();
    return {fmt::format("6157 tape adapter: 44 {:02X} 45 {:02X} 46 {:02X} 47 {:02X} requests {:02X}{}{}", status(),
                        control_, data_, causes_, requests_,
                        wrapMode() ? fmt::format(", wrap mode, sequencer {}", sequencer_) : "",
                        plugged() ? ", wrap connector plugged in" : ""),
            drive_.describe()};
}

}  // namespace sim36::processors::microcode
