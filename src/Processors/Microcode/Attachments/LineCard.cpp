#include "Processors/Microcode/Attachments/LineCard.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

constexpr uint8_t kReceiveLsr = 0x34;
constexpr uint8_t kTransmitLsr = 0x37;
constexpr uint8_t kAtrGroup = 0xE0;

// IOCS 0.
constexpr uint8_t kReceiveSegment = 0x80, kTransmitSegment = 0x40, kRequest = 0x20, kTransmitSummary = 0x04,
                  kReceiveSummary = 0x02, kModemSummary = 0x01;
// IOCS 1.
constexpr uint8_t kFrameSent = 0x01, kNotAscii = 0x04, kUnderrun = 0x08, kDataLate = 0x40;
// IOCS 2.
constexpr uint8_t kAddressAccepted = 0x80, kOverrun = 0x40, kIdle = 0x20, kIdleInFrame = 0x10, kAbort = 0x08,
                  kResidual = 0x04, kCheckError = 0x02, kFrameEnd = 0x01;
// IOCS 3.
constexpr uint8_t kClocksLost = 0x0C, kTimer2 = 0x02, kTimer1 = 0x01;
// IOL D.
constexpr uint8_t kNewFrame = 0x80, kAnotherFollows = 0x20, kLastSegment = 0x10;
// Modem out, IOCL B; modem in, IOCS B.
constexpr uint8_t kDtr = 0x80, kRts = 0x40, kCarrier = 0x10, kStep = 0x01;

// Modem control, IOCL F: IOCL B, IOCS B and IOCS 3 reach the second set of
// lines.  Only their wrap is modelled; no device is on them.
constexpr uint8_t kSecondLines = 0x40;

constexpr uint8_t kAllStations = 0xFF;
constexpr int kIdleBits = 15;
// The line control characters: those both codes share, and the others in
// EBCDIC or, with bit 08 of IOCL D or E, ASCII.
constexpr uint8_t kSoh = 0x01, kStx = 0x02, kEtx = 0x03, kDle = 0x10;
struct LineCode {
    uint8_t syn, etb, enq, nak, eot;
};
constexpr LineCode kEbcdic{0x32, 0x26, 0x2D, 0x3D, 0x37}, kAscii{0x16, 0x17, 0x05, 0x15, 0x04};
constexpr bool isAscii(uint8_t mode) { return (mode & 0x08) != 0; }
// IOCL E 09: X.21 call control, whose signals end with a plus sign and have
// no other control characters.
constexpr bool isCallControl(uint8_t mode) { return (mode & 0x19) == 0x09; }
constexpr uint8_t kCallEnd = 0x2B;
constexpr const LineCode& lineCode(uint8_t mode) { return isAscii(mode) ? kAscii : kEbcdic; }
// ASCII has seven bits and an odd parity bit on the line.
constexpr uint8_t oddParity(uint8_t v)
{
    uint8_t p = 0x80;
    for (int i = 0; i < 7; i++) p ^= static_cast<uint8_t>((v >> i & 1) << 7);
    return static_cast<uint8_t>((v & 0x7F) | p);
}
constexpr std::size_t kReceiveFifo = 4;   // ASSUMED: IBM's tests bound it at 4 and 5
// In wrap, data set ready follows data terminal ready after this many fast
// timer 1 units, and a stopped clock is lost after five (ASSUMED).
constexpr uint64_t kReadyDelay = 60, kClockLossDelay = 5;

}  // namespace

LineCard::LineCard(uint8_t address, std::unique_ptr<devices::SdlcLine> line)
    : address_(address), line_(std::move(line))
{
    fullReset();
}

void LineCard::note(const std::string& text) const
{
    if (logOn_ && logOn_()) log_(text);
}

// ---- resets -----------------------------------------------------------------

void LineCard::fullReset()
{
    control_.fill(0);
    control_[0xC] = 0x81;
    segments_ = transmitStatus_ = receiveStatus_ = latches_ = 0;
    dataSetReady_ = false;
    timer1Due_ = timer2Due_ = readyDue_ = clockLossDue_ = kNever;
    transmitCount_ = receiveCount_ = 0;
    lineLevel_ = false;
    addressSearch_ = true;
    resetTransmitter();
    resetReceiver();
    if (line_) {
        line_->setDataTerminalReady(false);
        line_->setGuestAddress(-1);
    }
    resetRequest();
}

void LineCard::resetTransmitter()
{
    out_.clear();
    sending_ = startFrame_ = flagFill_ = betweenFrames_ = sentDue_ = false;
    startDelay_ = 0;
    end_ = 0;
    transmitOnes_ = 0;
    transmitLevel_ = true;
}

void LineCard::resetReceiver()
{
    ones_ = 0;
    inFrame_ = accepted_ = haveAddress_ = false;
    in_.clear();
    frame_.clear();
    waiting_.clear();
    endPending_ = false;
    receiveLevel_ = true;
    character_ = 0;
    characterBits_ = previous_ = -1;
    receiveText_ = {};
    checkCharacters_ = 0;
    padBits_ = 0;
}

// ---- the interrupt request ----------------------------------------------------

uint8_t LineCard::modemStatus() const
{
    if (wrapped() && (control_[0xF] & kSecondLines) != 0) {
        const uint8_t out = control_[0xB];
        auto r = static_cast<uint8_t>(latches_ & (kTimer2 | kTimer1));
        if (dataSetReady_) r |= 0x80;
        if ((out & 0x04) == 0) r |= 0x40;
        r |= (out & 0x40) != 0 ? 0x20 : 0x10;
        r |= (out & 0x20) != 0 ? 0x08 : 0x04;
        if ((out & 0x08) != 0) r |= 0x02;
        return r;
    }
    return static_cast<uint8_t>(latches_ | (dataSetReady_ ? 0x80 : 0x40) |
                                ((control_[0xB] & kRts) != 0 ? 0x20 : 0x10));
}

uint8_t LineCard::summary() const
{
    uint8_t s = segments_;
    if (request_) s |= kRequest;
    if (transmitStatus_ != 0) s |= kTransmitSummary;
    if ((receiveStatus_ & control_[0x2]) != 0) s |= kReceiveSummary;
    if ((modemStatus() & control_[0x3]) != 0) s |= kModemSummary;
    return s;
}

uint8_t LineCard::enabledConditions() const
{
    const uint8_t s = summary();
    auto c = static_cast<uint8_t>(s & (kReceiveSummary | kModemSummary));
    if ((transmitStatus_ & (kFrameSent | kUnderrun)) != 0) c |= kTransmitSummary;
    if ((control_[0x0] & 0x80) != 0) c |= s & kReceiveSegment;
    if ((control_[0x0] & 0x40) != 0) c |= s & kTransmitSegment;
    return c;
}

void LineCard::follow()
{
    const uint8_t up = enabledConditions();
    const auto fresh = static_cast<uint8_t>(up & ~seen_);
    seen_ = up;
    if (fresh == 0) return;
    if (request_) unsensed_ |= fresh;
    request_ = true;
}

void LineCard::resetRequest()
{
    request_ = (unsensed_ & enabledConditions()) != 0;
    unsensed_ = 0;
    // A request still up is seen again at the next sample.
    if (host_ != nullptr) host_->resetInterruptRequest(2);
}

// ---- the CSP's side -------------------------------------------------------------

void LineCard::ioLoad(uint8_t, uint8_t m, uint8_t v)
{
    if (host_ != nullptr) runTo(host_->clockTime());
    switch (m & 0xF) {
    case 0x0:
        segments_ &= static_cast<uint8_t>(~(v & (kReceiveSegment | kTransmitSegment)));
        if ((v & kRequest) != 0) resetRequest();
        break;
    case 0x1: transmitStatus_ &= static_cast<uint8_t>(~v); break;
    case 0x2: receiveStatus_ &= static_cast<uint8_t>(~v); break;
    case 0x3:
        latches_ &= static_cast<uint8_t>(~v);
        seen_ &= static_cast<uint8_t>(~kModemSummary);   // a level still up asks again
        break;
    case 0x4:
        receiveCount_ = v;
        receiveAddress_.low = false;   // a count starts at a word's high byte
        deliver();
        break;
    case 0x8:
        transmitCount_ = v;
        transmitAddress_.low = false;
        break;
    case 0xD:
        if ((v & kNewFrame) != 0) {
            sending_ = startFrame_ = true;
            sentDue_ = false;
            startDelay_ = kStartBits;
            out_.clear();
            // Leading pads, then for characters two syncs.
            for (int i = 0; i < (transmitsStartStop() ? 0 : (control_[0xD] & 0x01) != 0 ? 3 : 2); i++)
                for (int k = 0; k < 4; k++) {
                    out_.push_back(0);
                    out_.push_back(1);
                }
            if (!transmitsSdlc() && !transmitsStartStop()) {
                queueByte(lineCode(control_[0xD]).syn);
                queueByte(lineCode(control_[0xD]).syn);
            }
            flagFill_ = false;
        }
        end_ = v & (kAnotherFollows | kLastSegment);
        transmitStatus_ &= static_cast<uint8_t>(~kDataLate);
        break;
    default: break;
    }
    follow();
}

void LineCard::ioControlLoad(uint8_t, uint8_t m, uint8_t v)
{
    if (host_ != nullptr) runTo(host_->clockTime());
    m &= 0xF;
    if (m == 0x4) {
        if ((v & 0x80) != 0) {
            fullReset();
            note("line card: reset");
        }
        if ((v & 0x40) != 0) resetTransmitter();
        if ((v & 0x20) != 0) {
            const bool ended = endPending_;
            resetReceiver();
            if (ended) receiveStatus_ |= endStatus_;
        }
        // The next bytes start at the high half of their words, or the low one.
        transmitAddress_.low = receiveAddress_.low = false;
        transmitAddress_.odd = (v & 0x08) != 0;
        receiveAddress_.odd = (v & 0x04) != 0;
    } else {
        const uint8_t before = control_[m];
        control_[m] = v;
        switch (m) {
        case 0x0:
            if (!requesting() && host_ != nullptr) host_->resetInterruptRequest(2);
            break;
        case 0x3: seen_ &= static_cast<uint8_t>(~kModemSummary); break;
        case 0x5: timer2Due_ = (v >> 1) == 0 ? kNever : now() + (v >> 1) * timer2Unit(v); break;
        case 0x7: timer1Due_ = (v >> 1) == 0 ? kNever : now() + (v >> 1) * timer1Unit(v); break;
        case 0xA: haveAddress_ = false; break;
        case 0xB:
            control_[m] = before;
            loadModemOut(v);
            break;
        case 0xD:
            if ((v & 0x80) == 0) resetTransmitter();
            break;
        case 0xE:
            if ((v & 0x80) == 0 || (before & 0x80) == 0) resetReceiver();
            if ((v & 0x80) == 0) receiveStatus_ = 0;
            break;
        case 0xF:
            if (line_) line_->setDataTerminalReady((control_[0xB] & kDtr) != 0 && !wrapped());
            break;
        default: break;
        }
        if (line_ && (m == 0xA || m == 0xE))
            line_->setGuestAddress((control_[0xE] & 0x02) != 0 ? control_[0xA] : -1);
    }
    schedule();
    follow();
}

void LineCard::loadModemOut(uint8_t v)
{
    const auto changed = static_cast<uint8_t>(control_[0xB] ^ v);
    control_[0xB] = v;
    if ((changed & kDtr) != 0) {
        if (!wrapped() && line_) line_->setDataTerminalReady((v & kDtr) != 0);
        if ((v & kDtr) == 0) {
            dataSetReady_ = false;
            readyDue_ = kNever;
        } else if (wrapped() || line_) {
            readyDue_ = now() + ((control_[0xF] & 0x80) != 0 ? 0 : kReadyDelay * kTimer1FastUnit);
        }
    }
    if ((changed & kStep) != 0 && wrapped() && !internalClock()) {
        clockLossDue_ = now() + kClockLossDelay * kTimer1FastUnit;
        if ((v & kStep) != 0) bit();
    }
    schedule();
    runTo(clock_);
}

uint8_t LineCard::ioSense(uint8_t, uint8_t m)
{
    if (host_ != nullptr) runTo(host_->clockTime());
    switch (m & 0xF) {
    case 0x1: return kEiaCard;
    case 0xA: return haveAddress_ ? receivedAddress_ : control_[0xA];
    default: return 0x00;
    }
}

uint8_t LineCard::timerCount(uint64_t due, uint8_t load, uint64_t unit) const
{
    const auto range = static_cast<uint8_t>(load & 1);
    if (due == kNever || due <= clock_) return range;
    return static_cast<uint8_t>((((due - clock_ + unit - 1) / unit) << 1) | range);
}

uint8_t LineCard::modemIn() const
{
    const uint8_t b = control_[0xB];
    const uint8_t f = control_[0xF];
    if (!wrapped()) {
        auto r = static_cast<uint8_t>((dataSetReady_ ? 0x80 : 0) | ((b & kRts) != 0 && line_ ? 0x40 : 0));
        if (line_ && line_->carrier()) r |= kCarrier;
        return r;
    }
    if ((f & kSecondLines) != 0) {
        // Each line out comes back on a line in; a running clock takes two.
        auto r = static_cast<uint8_t>((dataSetReady_ ? 0x80 : 0) | (b & 0x60) | ((b & 0x08) << 1) | ((b & 0x04) << 1) | ((b & 0x02) << 1));
        if (!internalClock()) return static_cast<uint8_t>(r | ((b & 0x01) << 1) | ((b & 0x10) >> 4));
        if (bitDue_ != kNever && bitDue_ - clock_ > bitTime() / 2) r |= 0x03;
        return r;
    }
    auto r = static_cast<uint8_t>((dataSetReady_ ? 0x80 : 0) | (b & kRts));
    if (((f & 0x03) == 0x03 && (f & 0x04) == 0) || internalClock()) {
        if ((b & 0x08) != 0) r |= 0x20;
        if ((b & 0x04) != 0) r |= kCarrier;
        if ((b & 0x02) != 0) r |= 0x08;
    }
    if (!internalClock()) r |= (b & kStep) != 0 ? 0x02 : 0x01;
    if (lineLevel_) r |= 0x04;
    return r;
}

uint8_t LineCard::ioControlSense(uint8_t, uint8_t m)
{
    if (host_ != nullptr) runTo(host_->clockTime());
    switch (m & 0xF) {
    case 0x0: {
        const uint8_t s = summary();
        unsensed_ = 0;
        return s;
    }
    case 0x1: return transmitStatus_;
    case 0x2: return receiveStatus_;
    case 0x3: return modemStatus();
    case 0x7: return timerCount(timer1Due_, control_[0x7], timer1Unit(control_[0x7]));
    case 0xB: return modemIn();
    case 0xF: return timerCount(timer2Due_, control_[0x5], timer2Unit(control_[0x5]));
    default: return 0x00;
    }
}

// The microcode uses neither form with this card; nothing moves.
bool LineCard::ioCondition(uint8_t, uint8_t) { return false; }
void LineCard::ioStorage(uint8_t, uint8_t, bool, uint8_t&) {}

// ---- time ---------------------------------------------------------------------------

uint64_t LineCard::bitTime() const
{
    if ((control_[0xF] & 0x20) != 0) return 1'000'000 * kMicrosecond / (9600U >> ((control_[0xF] & 0x1C) >> 2));
    if (wrapped() || line_ == nullptr) return kWrapBit;
    return 1'000'000 * kMicrosecond / static_cast<uint64_t>(line_->bitsPerSecond());
}

void LineCard::schedule()
{
    if (!clocked())
        bitDue_ = kNever;
    else if (bitDue_ == kNever)
        bitDue_ = clock_;
    // A station at the far end looks at its link while no bits pass, too.
    if (bitDue_ != kNever || !line_ || line_->farEnd() == nullptr)
        linkDue_ = kNever;
    else if (linkDue_ == kNever)
        linkDue_ = clock_ + kLinkInterval;
    due_ = std::min({timer1Due_, timer2Due_, readyDue_, clockLossDue_, bitDue_, linkDue_});
}

void LineCard::advance(uint64_t clockTime, uint64_t)
{
    if (clockTime >= due_) {
        runTo(clockTime);
        follow();
    } else {
        clock_ = clockTime;
    }
}

void LineCard::runTo(uint64_t clockTime)
{
    while (due_ <= clockTime) {
        clock_ = std::max(clock_, due_);
        if (timer1Due_ <= clock_) {
            timer1Due_ = kNever;
            latches_ |= kTimer1;
        }
        if (timer2Due_ <= clock_) {
            // It starts again with the same count, until IOCL 5 stops it.
            timer2Due_ += (control_[0x5] >> 1) * timer2Unit(control_[0x5]);
            if (timer2Held())
                addressSearch_ = false;
            else
                latches_ |= kTimer2;
        }
        if (readyDue_ <= clock_) {
            readyDue_ = kNever;
            dataSetReady_ = true;
        }
        if (clockLossDue_ <= clock_) {
            clockLossDue_ = kNever;
            if ((control_[0xF] & 0x88) == 0) latches_ |= kClocksLost;
        }
        if (bitDue_ <= clock_) {
            bitDue_ += bitTime();
            bit();
        }
        if (linkDue_ <= clock_) {
            linkDue_ += kLinkInterval;
            line_->idle(static_cast<long long>(clock_ / 10));
        }
        schedule();
    }
    clock_ = std::max(clock_, clockTime);
}

// ---- the transmitter -------------------------------------------------------------------

// A start-stop character: a start bit, eight bits, and one stop bit or two
// (IOCL D 01).  IOCL D 02 makes the eighth a parity bit, odd or by 20 even.
void LineCard::queueStartStop(uint8_t value)
{
    const uint8_t mode = control_[0xD];
    if ((mode & 0x02) != 0) value = static_cast<uint8_t>(oddParity(value) ^ ((mode & 0x20) != 0 ? 0x80 : 0));
    out_.push_back(0);
    for (int i = 0; i < 8; i++) out_.push_back(static_cast<uint8_t>((value >> i) & 1));
    for (int i = 0; i < ((mode & 0x01) != 0 ? 2 : 1); i++) out_.push_back(1);
}

void LineCard::queueByte(uint8_t value)
{
    if (!transmitsSdlc() && isAscii(control_[0xD])) value = oddParity(value);
    for (int i = 0; i < 8; i++) {
        const auto b = static_cast<uint8_t>((value >> i) & 1);
        out_.push_back(b);
        if (!transmitsSdlc()) continue;
        transmitOnes_ = b != 0 ? transmitOnes_ + 1 : 0;
        if (transmitOnes_ == 5) {
            out_.push_back(0);
            transmitOnes_ = 0;
        }
    }
}

void LineCard::queueFlag()
{
    for (const uint8_t b : devices::kSdlcFlagBits) out_.push_back(b);
    transmitOnes_ = 0;
}

// What follows the last character: a text's check, then pads of ones.
void LineCard::endCharacters()
{
    if (transmitText_.inText && transmitText_.last != lineCode(control_[0xD]).enq) {
        const uint8_t damage = damageChecks_ ? 0x01 : 0x00;
        if (isAscii(control_[0xD])) {
            queueByte(transmitText_.lrc ^ damage);
        } else {
            queueByte(static_cast<uint8_t>((transmitText_.crc & 0xFF) ^ damage));
            queueByte(static_cast<uint8_t>(transmitText_.crc >> 8));
        }
    }
    for (int i = 0; i < ((control_[0xD] & 0x01) != 0 ? 16 : 8); i++) out_.push_back(1);
}

// With no character to send the line rests at ones.
void LineCard::refillStartStop()
{
    startFrame_ = false;
    if (transmitCount_ != 0) {
        queueStartStop(steal());
        if (--transmitCount_ == 0 && end_ == 0) segments_ |= kTransmitSegment;
    } else if (end_ != 0) {
        sending_ = false;
        sentDue_ = true;
        end_ = 0;
    }
}

// The next bits, when the last ones have gone.
void LineCard::refill()
{
    if (!sending_) return;
    if (transmitsStartStop()) {
        refillStartStop();
        return;
    }
    const bool sdlc = transmitsSdlc();
    if (startFrame_) {
        startFrame_ = false;
        transmitText_ = {};
        syncDue_ = clock_ + syncInterval();
        if (sdlc) {
            queueFlag();
            transmitCheck_.reset();
            transmitCheck_.add(control_[0x9]);
            queueByte(control_[0x9]);
            return;
        }
    }
    if (transmitCount_ != 0) {
        if (syncDue_ == kNever) syncDue_ = clock_ + syncInterval();   // from the last two
        if (!sdlc && transmitText_.inText && clock_ >= syncDue_) {
            queueByte(transmitText_.transparent ? kDle : lineCode(control_[0xD]).syn);
            queueByte(lineCode(control_[0xD]).syn);
            syncDue_ = kNever;
            return;
        }
        const uint8_t b = steal();
        if (!sdlc && isAscii(control_[0xD]) && (b & 0x80) != 0) transmitStatus_ |= kNotAscii;
        transmitCount_--;
        transmitCheck_.add(b);
        // A transparent text: a DLE before its own DLEs and before its end.
        if (!sdlc && transmitText_.transparent && (b == kDle || (transmitCount_ == 0 && (end_ & kLastSegment) != 0)))
            queueByte(kDle);
        queueByte(b);
        // A sync does not count in the check, but in a transparent text it is data.
        if (!sdlc && (transmitText_.transparent || b != lineCode(control_[0xD]).syn))
            transmitText_.add(b, lineCode(control_[0xD]).etb);
        if (transmitCount_ == 0 && end_ == 0) segments_ |= kTransmitSegment;
        if (sdlc || transmitCount_ != 0 || end_ == 0) return;
    }
    if (end_ != 0) {
        if (sdlc) {
            const auto check = static_cast<uint16_t>(transmitCheck_.value() ^ (damageChecks_ ? 0x0100 : 0));
            queueByte(static_cast<uint8_t>(check & 0xFF));
            queueByte(static_cast<uint8_t>(check >> 8));
            queueFlag();
            framesSent_++;
        } else if (!receivesSdlc()) {
            endCharacters();
        }
        if ((end_ & kAnotherFollows) != 0) {
            segments_ |= kTransmitSegment;
            startFrame_ = betweenFrames_ = true;
        } else {
            sending_ = false;
            sentDue_ = true;
        }
        end_ = 0;
        return;
    }
    // Nothing to send: an SDLC frame is aborted, characters are filled.
    if (sdlc) {
        transmitStatus_ |= kDataLate | kUnderrun;
        for (int i = 0; i < 8; i++) out_.push_back(1);
        sending_ = false;
        note("line card: transmit underrun");
    } else {
        transmitStatus_ |= kDataLate;
        queueByte(lineCode(control_[0xD]).syn);
    }
}

bool LineCard::transmitBit()
{
    // With nothing to send the line rests at ones, or at zeros by IOCL D 04.
    bool b = !transmitterOn() || sending_ || (control_[0xD] & 0x04) == 0;
    if (transmitterOn()) {
        if (startDelay_ != 0) {
            startDelay_--;
        } else {
            if (out_.empty()) {
                if (betweenFrames_ && end_ == 0) {
                    queueFlag();
                } else {
                    betweenFrames_ = false;
                    refill();
                }
            }
            if (out_.empty() && transmitsSdlc() && flagFill_) queueFlag();
            if (!out_.empty()) {
                b = out_.front() != 0;
                out_.pop_front();
            }
        }
        // Characters: `sent` comes with the first bit of the last one.
        if (sentDue_ && (out_.empty() || (!transmitsSdlc() && !transmitsStartStop() && out_.size() <= 8))) {
            sentDue_ = false;
            transmitStatus_ |= kFrameSent;
            flagFill_ = true;
        }
    }
    if ((control_[0xD] & 0x20) == 0 || transmitsStartStop()) return b;
    if (!b) transmitLevel_ = !transmitLevel_;
    return transmitLevel_;
}

void LineCard::bit()
{
    const bool sent = transmitBit();
    // INFERRED: without IOCL F 80 the wrapped data comes late, as data set
    // ready does.  Setup's tests pass with 6 to 10 bits.
    late_ = static_cast<uint8_t>((late_ << 1) | (sent ? 1 : 0));
    bool arriving = sent;
    if (wrapped() && (control_[0xF] & 0xA8) == 0x08) {
        arriving = (lateOut_ & 0x80) != 0;
        lateOut_ = late_;
    }
    if (wrapped()) lineLevel_ = sent;
    if (!wrapped() && line_) {
        const bool nrzi = ((control_[0xD] | control_[0xE]) & 0x20) != 0;
        arriving = line_->exchange(transmitterOn(), sent, nrzi, static_cast<long long>(clock_ / 10));
    }
    if (receiverOn()) receiveBit(arriving);
}

// ---- the receiver -------------------------------------------------------------------------

// A start-stop character.  Its eight bits are stored as they came; 02 shows
// when they hold an even number of ones, whatever the sender's mode, and 04
// when no stop bit followed.  After that a character starts only from a one.
void LineCard::receiveStartStop(bool b)
{
    if (characterBits_ < 0) {
        if (!b && ones_ != 0) {
            characterBits_ = 0;
            character_ = 0;
        }
        ones_ = b ? 1 : 0;
        return;
    }
    if (characterBits_ < 8) {
        if (b) character_ = static_cast<uint16_t>(character_ | (1 << characterBits_));
        characterBits_++;
        return;
    }
    const auto v = static_cast<uint8_t>(character_);
    characterBits_ = -1;
    ones_ = b ? 1 : 0;
    waiting_.push_back(v);
    deliver();
    if (!b) receiveStatus_ |= kResidual;
    if (v != oddParity(v)) receiveStatus_ |= kCheckError;
}

void LineCard::receiveBit(bool b)
{
    if (receivesStartStop()) {
        receiveStartStop(b);
        return;
    }
    if ((control_[0xE] & 0x20) != 0) {
        const bool level = b;
        b = level == receiveLevel_;
        receiveLevel_ = level;
    }
    if ((control_[0xE] & 0x10) != 0)
        receiveSdlc(b);
    else
        receiveCharacters(b);
}

// Characters, as far as IBM's wrap tests use them: two syncs start a
// sequence and syncs in it are dropped.  A text ends with ETX or ETB; a
// control sequence with NAK, EOT or the character after a DLE; an ENQ ends
// both, as aborted.  As a station of a multipoint line (IOCL E 02) the
// receiver takes one sequence after a reset or an EOT, and only if it starts
// with its address twice; the EOT itself shows as idle.  The block check is
// compared and not stored.  No parity check but in call control, and no
// intermediate block (section 18.12).
void LineCard::receiveCharacters(bool b)
{
    const LineCode& code = lineCode(control_[0xE]);
    if (padBits_ != 0) {
        if (--padBits_ == 0) frameEnded(padStatus_);
        return;
    }
    character_ = static_cast<uint16_t>((character_ >> 1) | (b ? 0x8000 : 0));
    if (characterBits_ < 0) {
        if (character_ != (code.syn << 8 | code.syn)) return;
        characterBits_ = 0;
        previous_ = -1;
        accepted_ = false;
        receiveText_ = {};
        checkCharacters_ = 0;
        return;
    }
    if (++characterBits_ < 8) return;
    characterBits_ = 0;
    const uint8_t mode = control_[0xE];
    const auto received = static_cast<uint8_t>(character_ >> 8);
    const auto v = static_cast<uint8_t>(isAscii(mode) ? received & 0x7F : received);
    if (checkCharacters_ != 0) {
        receivedCheck_ = static_cast<uint16_t>((receivedCheck_ >> 8) | (v << 8));
        if (--checkCharacters_ != 0) return;
        const bool good = isAscii(mode) ? receivedCheck_ >> 8 == receiveText_.lrc : receivedCheck_ == receiveText_.crc;
        endCharacterFrame(good ? kFrameEnd : kFrameEnd | kCheckError);
        return;
    }
    if (receiveText_.transparent) {
        receiveTransparent(v);
        return;
    }
    if (v == code.syn) return;
    // Setup's test: characters while the last frame's end still shows are lost.
    if (previous_ < 0 && (receiveStatus_ & kFrameEnd) != 0) receiveStatus_ |= kOverrun;
    if (isCallControl(mode)) {
        // Setup's test: wrong parity drops the signal, and it has no end.
        if (received != oddParity(v)) {
            receiveStatus_ |= kCheckError;
            characterBits_ = -1;
            character_ = 0;
            return;
        }
        previous_ = v;
        waiting_.push_back(v);
        deliver();
        if (v == kCallEnd) endCharacterFrame(kFrameEnd);
        return;
    }
    if ((mode & 0x02) != 0 && !accepted_) {
        // The address: bit 20 is not compared, it tells a poll from a selection.
        const auto differ = static_cast<uint8_t>((v ^ control_[0xA]) & (isAscii(mode) ? 0x5F : 0xDF));
        const bool first = previous_ < 0;
        if (first && addressSearch_ && differ == 0) {
            previous_ = v;
            return;
        }
        addressSearch_ = first && v == code.eot;
        if (addressSearch_) receiveStatus_ |= kIdle;
        if (first || v != previous_) {
            characterBits_ = -1;
            character_ = 0;
            return;
        }
        accepted_ = haveAddress_ = true;
        receivedAddress_ = received;
        receiveStatus_ |= kAddressAccepted;
        waiting_.push_back(v);
    }
    waiting_.push_back(v);
    deliver();
    const bool afterDle = previous_ == kDle;
    previous_ = v;
    if (v == code.enq)
        endCharacterFrame(kAbort);
    else if (receiveText_.add(v, code.etb))
        checkCharacters_ = isAscii(mode) ? 1 : 2;
    else if (!receiveText_.inText && (afterDle || v == code.nak || v == code.eot))
        endCharacterFrame(kFrameEnd);
}

// IOCL E 04: the end shows after the pad that follows, for an ENQ too
// (IBM's wrap tests 08 and 0B).
void LineCard::endCharacterFrame(uint8_t status)
{
    characterBits_ = -1;
    character_ = 0;
    if ((control_[0xE] & 0x04) == 0) {
        frameEnded(status);
        return;
    }
    receiveStatus_ |= status & kAbort;
    padBits_ = 8;
    padStatus_ = static_cast<uint8_t>(status | kFrameEnd);
}

// After DLE STX only a DLE makes a character control: the card takes out the
// DLE the sender put in.
void LineCard::receiveTransparent(uint8_t v)
{
    const LineCode& code = lineCode(control_[0xE]);
    if (previous_ != kDle && v == kDle) {
        previous_ = kDle;
        return;
    }
    const bool control = previous_ == kDle;
    previous_ = -1;
    if (control && v == code.syn) return;
    waiting_.push_back(v);
    deliver();
    if (control && v == code.enq) {
        endCharacterFrame(kAbort);
        return;
    }
    receiveText_.add(v, code.etb);
    if (control && (v == kEtx || v == code.etb)) {
        receiveText_.transparent = false;
        checkCharacters_ = isAscii(control_[0xE]) ? 1 : 2;
    }
}
bool LineCard::TextCheck::add(uint8_t v, uint8_t etb)
{
    const bool afterDle = last == kDle;
    last = v;
    if (!inText) {
        inText = v == kSoh || v == kStx;
        transparent = v == kStx && afterDle;
        return false;
    }
    crc ^= v;
    for (int i = 0; i < 8; i++) crc = static_cast<uint16_t>((crc & 1) != 0 ? (crc >> 1) ^ 0xA001 : crc >> 1);
    lrc ^= v;
    return v == kEtx || v == etb;
}

void LineCard::receiveSdlc(bool b)
{
    if (b) {
        if (ones_ < kIdleBits && ++ones_ == kIdleBits) {
            receiveStatus_ |= kIdle;
            if (inFrame_ && accepted_) receiveStatus_ |= kIdleInFrame;
            inFrame_ = false;
            in_.clear();
        }
        if (inFrame_) in_.push_back(1);
        return;
    }
    const int ones = ones_;
    ones_ = 0;
    if (ones == 5) return;   // an inserted zero
    if (ones == 6) {         // a flag, and the next frame's start
        if (inFrame_ && accepted_) {
            uint8_t status = kFrameEnd;
            // The flag's zero and six ones are in in_ after what is left.
            const int left = static_cast<int>(in_.size()) - 7;
            if (left != 0) status |= kResidual;
            if (frame_.size() < 3 || !devices::SdlcFrameCheck::good(frame_)) status |= kCheckError;
            framesReceived_++;
            frameEnded(status);
        }
        inFrame_ = true;
        accepted_ = false;
        in_.clear();
        frame_.clear();
        return;
    }
    if (ones > 6) {
        if (ones < kIdleBits && inFrame_ && accepted_) frameEnded(kAbort);
        inFrame_ = false;
        in_.clear();
        return;
    }
    if (!inFrame_) return;
    in_.push_back(0);
    while (in_.size() >= 8 && inFrame_) {
        uint8_t v = 0;
        for (int i = 0; i < 8; i++) {
            if (in_.front() != 0) v = static_cast<uint8_t>(v | (1 << i));
            in_.pop_front();
        }
        receivedByte(v);
    }
}

void LineCard::receivedByte(uint8_t v)
{
    if (!accepted_) {
        const uint8_t mode = control_[0xE];
        const bool mine = (mode & 0x02) == 0 || v == control_[0xA] || (v == kAllStations && (mode & 0x04) == 0);
        if (!mine) {
            inFrame_ = false;
            in_.clear();
            return;
        }
        // Setup's test: a frame that starts while the last one's end still shows.
        if ((receiveStatus_ & kFrameEnd) != 0) receiveStatus_ |= kOverrun;
        accepted_ = haveAddress_ = true;
        receivedAddress_ = v;
        frame_.assign(1, v);
        receiveStatus_ |= kAddressAccepted;
        return;
    }
    frame_.push_back(v);
    waiting_.push_back(v);
    deliver();
}

void LineCard::frameEnded(uint8_t status)
{
    endPending_ = true;
    endStatus_ = status;
    deliver();
}

// Bytes to storage as the count allows; the frame's end shows after them.
void LineCard::deliver()
{
    while (!waiting_.empty() && receiveCount_ != 0) {
        store(waiting_.front());
        waiting_.pop_front();
        if (--receiveCount_ == 0) segments_ |= kReceiveSegment;
    }
    // The rest of an overrun frame is lost; its end still shows.
    if (waiting_.size() > kReceiveFifo) receiveStatus_ |= kOverrun;
    if ((receiveStatus_ & kOverrun) != 0) waiting_.clear();
    if (endPending_ && waiting_.empty()) {
        receiveStatus_ |= endStatus_;
        endPending_ = false;
        note(fmt::format("line card: frame received at address {:02X}, status {:02X}", receivedAddress_, endStatus_));
    }
}

// ---- cycle steal --------------------------------------------------------------------------

// A control storage address counts words: two bytes, the high one first.
bool LineCard::lowByte(StealAddress& at, uint16_t address)
{
    const bool low = at.low && at.word == address ? true : at.odd;
    at.odd = false;
    return low;
}

void LineCard::stolen(StealAddress& at, uint16_t address, bool low, uint8_t lsr)
{
    if (low) host_->setLsr(lsr, static_cast<uint16_t>(address + 1));
    at.word = address;
    at.low = !low;
}

uint8_t LineCard::steal()
{
    if (host_ == nullptr) return 0;
    const uint16_t a = host_->lsr(kTransmitLsr);
    if ((control_[0xC] & 0x20) == 0) {
        uint8_t v = 0;
        host_->cycleStealMain(a, kAtrGroup, false, v);
        host_->setLsr(kTransmitLsr, static_cast<uint16_t>(a + 1));
        return v;
    }
    const bool low = lowByte(transmitAddress_, a);
    uint16_t w = 0;
    host_->cycleStealControl(a, false, w);
    stolen(transmitAddress_, a, low, kTransmitLsr);
    return static_cast<uint8_t>(low ? w & 0xFF : w >> 8);
}

void LineCard::store(uint8_t v)
{
    if (host_ == nullptr) return;
    const uint16_t a = host_->lsr(kReceiveLsr);
    if ((control_[0xC] & 0x10) == 0) {
        host_->cycleStealMain(a, kAtrGroup, true, v);
        host_->setLsr(kReceiveLsr, static_cast<uint16_t>(a + 1));
        return;
    }
    const bool low = lowByte(receiveAddress_, a);
    uint16_t w = 0;
    if (host_->cycleStealControl(a, false, w)) {
        w = static_cast<uint16_t>(low ? (w & 0xFF00) | v : (w & 0x00FF) | (v << 8));
        host_->cycleStealControl(a, true, w);
    }
    stolen(receiveAddress_, a, low, kReceiveLsr);
}

// ---- show and checkpoint --------------------------------------------------------------------

std::vector<std::string> LineCard::describe() const
{
    const char* mode = wrapped() ? "wrap" : "line";
    std::vector<std::string> out;
    out.push_back(fmt::format("{:02X} communications line card: {}, transmitter {}, receiver {}, IOCS 0 {:02X} 1 {:02X} "
                              "2 {:02X} 3 {:02X}, modem out {:02X}{}, {} frames sent, {} received",
                              address_, mode, transmitterOn() ? "on" : "off", receiverOn() ? "on" : "off", summary(),
                              transmitStatus_, receiveStatus_, modemStatus(), control_[0xB],
                              request_ ? ", level 2 request" : "", framesSent_, framesReceived_));
    out.push_back(line_ ? "  " + line_->describe() : std::string("  no modem"));
    return out;
}

void LineCard::checkpoint(CspArchive& a)
{
    a.section("line card");
    a.expect(address_, "the line card's address");
    a.expect(line_ != nullptr, "the line card's modem");
    if (line_) line_->checkpoint(a);
    a.io(control_);
    a.io(segments_);
    a.io(transmitStatus_);
    a.io(receiveStatus_);
    a.io(latches_);
    a.io(dataSetReady_);
    a.io(request_);
    a.io(seen_);
    a.io(unsensed_);
    a.io(clock_);
    a.io(due_);
    a.io(timer1Due_);
    a.io(timer2Due_);
    a.io(readyDue_);
    a.io(clockLossDue_);
    a.io(bitDue_);
    a.io(out_);
    a.io(sending_);
    a.io(startFrame_);
    a.io(flagFill_);
    a.io(betweenFrames_);
    a.io(sentDue_);
    a.io(late_);
    a.io(lateOut_);
    a.io(end_);
    a.io(transmitCount_);
    a.io(transmitOnes_);
    a.io(startDelay_);
    transmitCheck_.checkpoint(a);
    a.io(transmitLevel_);
    a.io(lineLevel_);
    a.io(ones_);
    a.io(character_);
    a.io(characterBits_);
    a.io(previous_);
    receiveText_.checkpoint(a);
    transmitText_.checkpoint(a);
    a.io(syncDue_);
    a.io(checkCharacters_);
    a.io(receivedCheck_);
    a.io(padBits_);
    a.io(padStatus_);
    a.io(addressSearch_);
    a.io(inFrame_);
    a.io(accepted_);
    a.io(haveAddress_);
    a.io(receivedAddress_);
    a.io(in_);
    a.io(frame_);
    a.io(waiting_);
    a.io(endPending_);
    a.io(endStatus_);
    a.io(receiveCount_);
    a.io(receiveLevel_);
    for (StealAddress* at : {&transmitAddress_, &receiveAddress_}) {
        a.io(at->word);
        a.io(at->low);
        a.io(at->odd);
    }
    a.io(framesSent_);
    a.io(framesReceived_);
    if (a.loading()) schedule();   // linkDue_ is not carried
}

}  // namespace sim36::processors::microcode
