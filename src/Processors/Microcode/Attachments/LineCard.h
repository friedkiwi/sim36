// The communications line card of the 5362 (the EIA/V.24 card), as the
// single line adapter SLCA-E puts it on the CSP's own channel at address 40.
// IBM's SDLC primary and secondary modules drive it; section 18.12 of
// docs/hardware-csp.md grades each rule.
//
// Loads (IOL): 0 resets the segment bits of IOCS 0 (80, 40) and the
// interrupt request (20); 1, 2, 3 reset the named bits of IOCS 1, 2, 3; 4 / 8
// the receive / transmit segment byte count; D starts a transmit segment (80
// a new frame, 10 its last segment, 20 the frame's end with another to
// follow).
// Control loads (IOCL): 0 the interrupt enable (20); 2 / 3 interrupt masks of
// IOCS 2 / 3; 4 resets (80 all, 40 transmit, 20 receive; 08 / 04 the transmit
// / receive address starts at the odd byte); 5 / 7 timers 2 / 1; 9 / A the
// address sent / compared; B modem out (80 DTR, 40 RTS, 01 the stepped clock
// in wrap); C the storages; D / E transmitter / receiver mode; F wrap and
// clock.
// Senses: IOS 1 the card type, IOS A the received address; IOCS 0 the
// summary, 1 transmit, 2 receive, 3 modem and timer status, 7 / F the timers'
// counts, B modem in.
//
// The card works a bit at a time.  In wrap mode its transmitter feeds its
// receiver, on its own clock (IOCL F 08) or stepped by the program; else the
// bits go to the line (devices::SdlcLine) at the modem's clock.  The data
// moves by cycle steal: LSR 34 is the receive address, LSR 37 the transmit
// address.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Devices/SdlcFraming.h"
#include "Devices/SdlcLine.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class LineCard final : public CspAttachment {
public:
    static constexpr uint8_t kSlcaEAddress = 0x40;
    static constexpr uint8_t kEiaCard = 0x30;   // IOS 1, bits 70

    // Guest time in tenths of a nanosecond.
    static constexpr uint64_t kMicrosecond = 10'000;
    // The timers' ranges, INFERRED: bit 01 of a load picks the fast one of
    // timer 1 and the long one of timer 2.
    static constexpr uint64_t kTimerUnit = 131'072 * kMicrosecond;
    static constexpr uint64_t kTimer1FastUnit = kTimerUnit / 128;
    static constexpr uint64_t kTimer2LongUnit = kTimerUnit * 8;
    // BSC's two syncs each second in a text; setup's tests find them.  With
    // IOCL D 03 they must come within 0.6 s: half a second is ASSUMED.
    static constexpr uint64_t kSyncInterval = 1'000'000 * kMicrosecond;
    uint64_t syncInterval() const { return (control_[0xD] & 0x03) == 0x03 ? kSyncInterval / 2 : kSyncInterval; }
    static constexpr int kStartBits = 3;   // setup's test samples the line
    // INFERRED: IBM's wrap tests pass from 1.1 to 1.3 ms a bit, and setup's
    // underrun test (107 bits in 123 ms) up to 1.14.
    static constexpr uint64_t kWrapBit = 1'120 * kMicrosecond;
    // How often a far end with a link looks at it while the card has no clock.
    static constexpr uint64_t kLinkInterval = 1'000 * kMicrosecond;

    // `line`: the cable; null for a card with no modem attached.
    LineCard(uint8_t address, std::unique_ptr<devices::SdlcLine> line);

    devices::SdlcLine* line() { return line_.get(); }
    const devices::SdlcLine* line() const { return line_.get(); }

    void connect(CspChannelHost& host) override { host_ = &host; }
    void advance(uint64_t clockTime, uint64_t cspInstructions) override;
    uint64_t nextDue() const override { return due_; }
    // The line's own clock never stops.  With a partner on the line the
    // whole machine runs in real time.
    bool working() const override { return false; }
    void noteTime(uint64_t clockTime) override { clock_ = std::max(clock_, clockTime); }
    uint8_t interruptLines() const override { return requesting() ? 0x04 : 0x00; }
    uint8_t interruptStatus(uint8_t interruptAddress) const override
    {
        return interruptAddress == 0x20 && requesting() ? 0x80 : 0x00;
    }
    bool answers(uint8_t device) const override { return device == address_; }
    void ioLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioSense(uint8_t device, uint8_t m) override;
    void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioControlSense(uint8_t device, uint8_t m) override;
    bool ioCondition(uint8_t device, uint8_t m) override;
    void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) override;
    std::vector<std::string> describe() const override;
    void checkpoint(CspArchive& a) override;

    // `trace comm`: frames sent and received, resets and line state.
    void setEventLog(std::function<bool()> on, std::function<void(const std::string&)> log)
    {
        logOn_ = std::move(on);
        log_ = std::move(log);
    }

    // For tests: every frame check sent is wrong.
    void damageChecks(bool on) { damageChecks_ = on; }

private:
    // ---- the registers (IOCL m) -------------------------------------------
    uint8_t control(uint8_t m) const { return control_[m]; }
    bool wrapped() const { return (control_[0xF] & 0x03) != 0; }
    bool internalClock() const { return (control_[0xF] & 0x28) != 0; }
    bool transmitterOn() const { return (control_[0xD] & 0x80) != 0; }
    bool transmitsSdlc() const { return (control_[0xD] & 0x18) == 0x10; }
    // Start-stop characters: IOCL D 18, IOCL E 50.
    bool transmitsStartStop() const { return (control_[0xD] & 0x18) == 0x18; }
    bool receivesStartStop() const { return (control_[0xE] & 0x50) == 0x50; }
    // Raw bits sent to an SDLC receiver get no text check: setup's tests.
    bool receivesSdlc() const { return (control_[0xE] & 0x50) == 0x10; }
    bool receiverOn() const { return (control_[0xE] & 0x80) != 0; }

    void fullReset();
    void resetTransmitter();
    void resetReceiver();
    void loadModemOut(uint8_t value);
    uint8_t summary() const;
    uint8_t modemStatus() const;
    uint8_t modemIn() const;
    // A timer's load is a count (bits FE) and its range (01).
    static uint64_t timer1Unit(uint8_t load) { return (load & 1) != 0 ? kTimer1FastUnit : kTimerUnit; }
    static uint64_t timer2Unit(uint8_t load) { return (load & 1) != 0 ? kTimer2LongUnit : kTimerUnit; }
    // INFERRED from $SEWR2 and setup: timer 2 is not reported to a character
    // receiver on a multipoint line.  That it ends the address search is
    // ASSUMED: setup shows the search over after a time with nothing sent.
    bool timer2Held() const { return (control_[0xE] & 0x92) == 0x82; }
    uint8_t timerCount(uint64_t due, uint8_t load, uint64_t unit) const;

    // ---- the interrupt request --------------------------------------------
    // IOCL 0 bit 20 lets the request out to the CSP.
    bool requesting() const { return request_ && (control_[0x0] & 0x20) != 0; }
    // An enabled condition that comes up raises the request; IOL 0 20 resets
    // it.  A condition that came up while the request was up, and after the last
    // IOCS 0, raises it again.
    uint8_t enabledConditions() const;
    void follow();
    void resetRequest();

    // ---- time --------------------------------------------------------------
    uint64_t now() const { return clock_; }
    void runTo(uint64_t clockTime);
    bool clocked() const { return wrapped() ? internalClock() : line_ != nullptr; }
    uint64_t bitTime() const;
    void schedule();

    // ---- the serial side ---------------------------------------------------
    void bit();
    bool transmitBit();
    void refill();
    void refillStartStop();
    void queueStartStop(uint8_t value);
    void receiveStartStop(bool bit);
    void endCharacters();
    void receiveTransparent(uint8_t v);
    void endCharacterFrame(uint8_t status);
    void queueByte(uint8_t value);
    void queueFlag();
    void receiveBit(bool bit);
    void receiveSdlc(bool bit);
    void receiveCharacters(bool bit);
    void receivedByte(uint8_t value);
    void frameEnded(uint8_t status);
    void deliver();

    // ---- cycle steal -------------------------------------------------------
    struct StealAddress {
        uint16_t word = 0;    // the control storage word whose high byte moved
        bool low = false;     // the next byte is that word's low byte
        bool odd = false;     // IOCL 4: start at the odd byte
    };
    uint8_t steal();
    void store(uint8_t value);
    bool lowByte(StealAddress& at, uint16_t address);
    void stolen(StealAddress& at, uint16_t address, bool low, uint8_t lsr);

    void note(const std::string& text) const;

    CspChannelHost* host_ = nullptr;
    uint8_t address_;
    std::unique_ptr<devices::SdlcLine> line_;
    std::function<bool()> logOn_;
    std::function<void(const std::string&)> log_;

    std::array<uint8_t, 16> control_{};   // as loaded, by modifier
    uint8_t segments_ = 0;                // IOCS 0: 80 receive, 40 transmit segment done
    uint8_t transmitStatus_ = 0;          // IOCS 1
    uint8_t receiveStatus_ = 0;           // IOCS 2
    uint8_t latches_ = 0;                 // IOCS 3, bits 0F
    bool dataSetReady_ = false;

    bool request_ = false;
    uint8_t seen_ = 0;       // enabled conditions as last followed
    uint8_t unsensed_ = 0;   // came up under a request, since the last IOCS 0

    uint64_t clock_ = 0;
    uint64_t due_ = kNever;         // the earliest of the times below
    uint64_t timer1Due_ = kNever;
    uint64_t timer2Due_ = kNever;
    uint64_t readyDue_ = kNever;    // data set ready comes up
    uint64_t clockLossDue_ = kNever;
    uint64_t bitDue_ = kNever;
    uint64_t linkDue_ = kNever;   // host configuration, not carried by a checkpoint

    // The transmitter.
    std::deque<uint8_t> out_;       // bits to send, before NRZI
    bool sending_ = false;          // a frame, or character text, is going out
    bool startFrame_ = false;       // the address comes next
    bool flagFill_ = false;         // idle flags: a frame has ended
    bool betweenFrames_ = false;    // flags until the next IOL D
    uint8_t late_ = 0xFF;           // the last eight bits sent, in wrap
    uint8_t lateOut_ = 0xFF;
    bool sentDue_ = false;          // `frame sent` when out_ is empty
    uint8_t end_ = 0;               // IOL D 10 / 20 of the current segment
    uint8_t transmitCount_ = 0;
    int transmitOnes_ = 0;
    int startDelay_ = 0;            // clocks before the first bit
    devices::SdlcFrameCheck transmitCheck_;
    bool transmitLevel_ = true;
    bool lineLevel_ = false;
    StealAddress transmitAddress_;

    // The receiver.
    int ones_ = 0;
    bool inFrame_ = false;
    bool accepted_ = false;          // the frame's address was taken
    bool haveAddress_ = false;       // IOS A shows receivedAddress_
    uint8_t receivedAddress_ = 0;
    std::deque<uint8_t> in_;         // bits not yet a byte
    std::vector<uint8_t> frame_;     // the frame so far, for its check
    std::deque<uint8_t> waiting_;    // bytes not yet stolen
    bool endPending_ = false;        // the frame's end waits behind them
    uint8_t endStatus_ = 0;
    uint8_t receiveCount_ = 0;
    bool receiveLevel_ = true;
    uint16_t character_ = 0;         // character mode: the last 16 bits
    int characterBits_ = -1;         // bits of the character so far; -1 hunting
    int previous_ = -1;      // the character before, -1 after the syncs
    // The block check of a character text: CRC-16 in EBCDIC, the exclusive or
    // of the characters in ASCII, over all after the SOH or STX that starts it.
    struct TextCheck {
        bool inText = false;
        bool transparent = false;   // DLE STX started it
        uint8_t last = 0;
        uint16_t crc = 0;
        uint8_t lrc = 0;
        // Counts a character; true when it ends the text and the check follows.
        bool add(uint8_t v, uint8_t etb);
        template <typename Archive>
        void checkpoint(Archive& a)
        {
            a.io(inText);
            a.io(transparent);
            a.io(last);
            a.io(crc);
            a.io(lrc);
        }
    };
    TextCheck receiveText_, transmitText_;
    uint64_t syncDue_ = kNever;   // the next two syncs in a text sent
    int checkCharacters_ = 0;   // block check characters still to come
    uint16_t receivedCheck_ = 0;
    int padBits_ = 0;             // bits of the pad before the end shows
    uint8_t padStatus_ = 0;
    bool addressSearch_ = true;   // multipoint: the next sequence may be ours; an IOCL 4 20 keeps it
    StealAddress receiveAddress_;

    bool damageChecks_ = false;
    uint64_t framesSent_ = 0;
    uint64_t framesReceived_ = 0;
};

}  // namespace sim36::processors::microcode
