// The work station adapter card of the 5362's work station controller: the
// twinax side of the controller, below the controller processor (CSP/I).
// The CSP/I drives it as its device C0; the system CSP (CSP/S) reaches the
// same card through the bus coupler in transparent mode, as the adapter
// tests of the diagnostics do.
//
// What it holds (docs/hardware-csp.md section 18.2 grades each rule):
//   - the control latches, adapter status 1 and 2, and the receive buffer;
//   - the serializer/deserializer (SERDES) path the wrap tests use;
//   - the 1-ms timer and the two interrupt requests (level 3 and level 4 of
//     the processor that drives it), with their mask and enables;
//   - station I/O command block (SICB) chains: the adapter reads a chain
//     from the driving processor's control storage, sends each block's
//     frames to a station and stores what the station answers after the
//     block, then posts op end.
//
// The stations themselves are behind TwinaxCabling (TwinaxStation.h).
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/TwinaxStation.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

// The processor that drives the adapter for one access: its state (the
// interrupt-level work registers that address command block chains) and
// its control storage (where the chains and the received data are).
struct TwinaxHost {
    CspState* state = nullptr;
    ControlStore* controlStore = nullptr;
    const CspFamily* family = nullptr;
};

class TwinaxAdapter {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    // The register layout of the card.  The 5362's adapter has no
    // transmit-low and receive registers on IOL 5 / IOL 4: it loads the
    // SERDES directly (`variant B` in section 18.2).
    enum class Variant : uint8_t { TransmitBuffer, DirectSerdes };

    TwinaxAdapter(Variant variant, TwinaxCabling* stations);

    // Adapter reset (IOCL F): every latch and status bit, the pending
    // operation.  The stations keep their state.
    void reset();
    // The reset of the controller's processor (IOCL 1 80), which reaches the
    // adapter: all of it but the 1-ms timer's latch.
    void processorReset();

    // Guest time, in tenths of a nanosecond, as the processor that drives
    // the adapter has it; the adapter keeps the latest it has been told.
    // Runs the pending operation's events that are due and the 1-ms timer.
    void advanceTo(uint64_t now);
    // When the 1-ms timer or the first pending event is due (CspAttachment's
    // nextDue); 0 when it is already.
    uint64_t nextDue() const
    {
        const uint64_t due = pending_.empty() ? timerDue_ : std::min(timerDue_, pending_.front().at);
        return due <= now_ ? 0 : due;
    }
    // advanceTo() for a time before nextDue().
    void noteTime(uint64_t now) { now_ = std::max(now_, now); }

    // The I/O commands, from either side.  `host` is the processor issuing
    // them.
    void ioLoad(const TwinaxHost& host, uint8_t m, uint8_t value);
    uint8_t ioSense(uint8_t m);
    void ioControlLoad(const TwinaxHost& host, uint8_t m, uint8_t value);

    // The interrupt requests: level 3 (program request, op end) and level 4
    // (op end, the 1-ms timer).
    bool level3Request() const { return req3_; }
    bool level4Request() const { return req4_; }

    void setStations(TwinaxCabling* stations) { stations_ = stations; }

    // For the monitor and tests.
    uint8_t controlLatches() const;
    uint8_t status1() const { return st1_; }
    uint8_t status2() const;

    // Event times (tenths of a nanosecond): one frame on the line, and a
    // station's answer time-out.
    static constexpr uint64_t kFrameTime = 120000;        // 12 us
    static constexpr uint64_t kTimeout = 600000;          // 60 us
    static constexpr uint64_t kTimerPeriod = 10000000;    // 1 ms

    // The bytes a receive block stores for a station's answer frames.
    static std::vector<uint8_t> storedAnswer(const std::vector<TwinaxFrame>& frames);

private:
    struct Event {
        uint64_t at;
        uint64_t sequence;
        std::function<void()> action;
    };

    void updateRequests();
    void schedule(uint64_t at, std::function<void()> action);
    void startChain(const TwinaxHost& host, uint8_t select);
    void wrapChain(const TwinaxHost& host, uint8_t chainLsr);
    // The LSR of the driving processor's level 4 work register 4 + k.
    static uint8_t chainRegister(const TwinaxHost& host, int k);
    // The station a block addresses, if one is plugged in and answers (none in diagnostic mode).
    TwinaxStation* station(uint8_t port, uint8_t address) const;

    Variant variant_;
    TwinaxCabling* stations_;
    uint64_t now_ = 0;
    uint64_t timerDue_ = 0;   // 0: not started; set at the first advanceTo
    uint64_t sequence_ = 0;
    std::vector<Event> pending_;

    uint8_t ctl_ = 0;        // control latches: 80 spare, 40 diagnostic mode, 03 sampled/delayed enables
    uint8_t st1_ = 0;        // adapter status 1
    uint8_t st2_ = 0;        // adapter status 2, without the timer, check and carry bits
    uint16_t tx_ = 0;        // transmit buffer, 11 bits
    uint16_t serdes_ = 0;    // the shift register
    uint16_t rx_ = 0;        // receive buffer, 11 bits
    uint16_t count_ = 0;     // 9-bit byte counter (diagnostic mode)
    uint8_t mask_ = 0xF0;    // interrupt mask: a 1 inhibits
    bool enable3_ = false;
    bool enable4_ = false;
    bool req3_ = false;
    bool req4_ = false;
    bool timer_ = false;
    bool receiving_ = false;
    uint8_t receiveErrors_ = 0;
};

}  // namespace sim36::processors::microcode
