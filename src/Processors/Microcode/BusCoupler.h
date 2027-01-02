// The bus coupler: the system CSP's (CSP/S) side of an I/O controller card
// with its own processor (CSP/I).  On the 5362 it is the work station
// controller at C0.  It also answers the controller initialisation
// broadcast at F0.
//
// What the CSP/S sees through it (docs/hardware-csp.md section 18.2):
//   - two data buffers (DB1, DB2) and an 11-bit counter;
//   - the configuration (SILSB bit, IOS 4 bit) and the interrupt level;
//   - system interrupt conditions (op end, the CSP/I's conditions A and B),
//     their enables and the request latch; IOS 2 reads them;
//   - processor control of the CSP/I: reset and hold, load, start
//     (IOCL 1 80 / 40 / 20), and senses of its error and channel registers;
//   - cycle steal between the CSP/S's storage and the CSP/I's, started from
//     either side; the address register on the CSP/S side is an
//     interrupt-level work register the tag names;
//   - transparent mode: every other command goes to the adapter card, the
//     one DB1 named when the mode was entered.
//
// The CSP/I sees the same coupler on its own channel at F0: the data
// buffers, its conditions for the CSP/S, its own conditions and requests,
// and its side of the cycle steal.  The adapter is the CSP/I's device C0.
//
// The interleave: the CSP/S's IOCL 1 20 runs the CSP/I at once until it
// waits (F,E), stops, or has run kStartBudget instructions; the CSP/S's
// clock then moves on by what the CSP/I ran.  A CSP/I still running after
// that, or released without a start, runs one instruction per CSP/S
// instruction from the run loop (advance()), once the CSP/S's clock has
// caught up with it.  Deterministic: no host thread.
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/ControllerProcessor.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/TwinaxAdapter.h"
#include "Processors/Microcode/TwinaxStation.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

// What the bus coupler reaches of the CSP/S.
struct BusCouplerHost {
    CspState* state = nullptr;
    ControlStore* controlStore = nullptr;
    const CspFamily* family = nullptr;
    // Main storage, for blocks whose tag names it.
    CspMspPort* mainStorage = nullptr;
    // A block to or from main storage is a cycle steal: it goes through
    // the I/O ATR group, as every attachment's does (section 18.2).
    CspCycleStealPort* cycleSteal = nullptr;
    // The CSP/S's processor control: its clock moves on by the instructions
    // a synchronous CSP/I start ran.
    CspProcessorPort* clock = nullptr;
    // A machine check on the CSP/S (an adapter command in transparent mode
    // to an adapter that does not answer).
    std::function<void(uint8_t pebBits)> machineCheck;
    // CspCore::settle on the CSP/S: a block is about to use its registers and
    // storage.
    std::function<void()> settle;
};

class BusCoupler final : public CspAttachment {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a) override;
    static constexpr uint8_t kBroadcast = 0xF0;
    // The DB1 value that names the twinax adapter in transparent mode.
    static constexpr uint8_t kAdapterSelect = 0xC8;
    // How far a CSP/I start runs inside the CSP/S's IOCL 1 20.
    static constexpr uint64_t kStartBudget = 200000;

    BusCoupler(uint8_t address, const BusCouplerHost& host, TwinaxCabling* stations);
    ~BusCoupler() override;

    // ---- CspAttachment (the CSP/S's channel) -------------------------------
    bool answers(uint8_t device) const override { return device == address_ || device == kBroadcast; }
    void ioLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioSense(uint8_t device, uint8_t m) override;
    void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioControlSense(uint8_t device, uint8_t m) override;
    bool ioCondition(uint8_t device, uint8_t m) override;
    void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) override;
    uint8_t interruptStatus(uint8_t interruptAddress) const override;
    std::vector<std::string> describe() const override { return {statusText()}; }
    void connect(CspChannelHost& host) override { channel_ = &host; }
    // The CSP/I runs one instruction per CSP/S instruction (once it is no
    // longer ahead), the adapter and a paced op end catch up with the
    // clock.
    void advance(uint64_t clockTime, uint64_t cspInstructions) override;
    // Always while the CSP/I runs or is ahead; else, as when it sleeps in a
    // waiting loop, the next event: the CSP/I's, the adapter's or the paced
    // op end.
    uint64_t nextDue() const override;
    // Not for the adapter's timer and the polls, which never stop.
    bool working() const override { return ahead_ != 0 || opEndDue_ != 0; }
    void passSteps(uint64_t steps) override;
    void noteTime(uint64_t clockTime) override;
    uint8_t interruptLines() const override;
    // Look at everything again at the next advance (Channel::askAll), on the
    // CSP/I's channel too.
    void askAll()
    {
        changed_ = true;
        cspi_->channel().askAll();
    }

    uint8_t address() const { return address_; }
    ControllerProcessor& controller() { return *cspi_; }
    TwinaxAdapter& adapter() { return *adapter_; }
    // One line for `show csp`: the coupler's buffers, conditions, request,
    // mode and the CSP/I's state.
    std::string statusText() const;
    uint8_t interruptStatusByte() const;   // IOS 2 as the CSP/S reads it

private:
    class ControllerSide;
    class AdapterPort;
    struct LinesAfter;

    // Condition bits as IOS 2 shows them.
    static constexpr uint8_t kOpEnd = 0x80;
    static constexpr uint8_t kConditionA = 0x20;
    static constexpr uint8_t kConditionB = 0x10;

    void updateRequest();
    void startCspi();
    void hostBlock(uint8_t countLow);
    // One block between the CSP/S and the CSP/I.  `cspiAddress` is the
    // CSP/I's word address; the CSP/S's register comes from the tag.
    // Returns whether the block ran (none on the CSP/S's machine-check level).
    bool transfer(bool toHost, uint16_t count, uint8_t tag, uint8_t countHigh, bool lowByteStart,
                  uint16_t cspiAddress, bool cspiStarted);
    void opEndAfterPacer(uint16_t count);
    void transparentCommand(int function, uint8_t m, uint8_t& value);
    uint64_t hostClock() const { return host_.state->clockTime; }
    // The adapter's time: the later of its two processors' clocks.
    uint64_t adapterTime() const { return std::max(hostClock(), cspi_->channel().told()); }
    // After every command and advance: a line that has fallen resets its
    // level's request latch (the device's reset of its request, TM-10).  A
    // line that is up sets the latch at the channel's next sample.
    void followLines();
    uint8_t heldLines() const;
    TwinaxHost hostAsTwinax() const;
    TwinaxHost cspiAsTwinax();

    uint8_t address_;
    BusCouplerHost host_;
    CspChannelHost* channel_ = nullptr;
    std::unique_ptr<ControllerProcessor> cspi_;
    std::unique_ptr<TwinaxAdapter> adapter_;
    ControllerSide* side_ = nullptr;   // owned by the CSP/I's channel

    // ---- the CSP/S side ---------------------------------------------------
    uint8_t db1_ = 0;
    uint8_t db2_ = 0;
    uint16_t counter_ = 0;
    bool counterMode_ = false;
    uint8_t config_ = 0;           // IOCL 3
    int level_ = 4;                // IOCL 5 08 / 04
    uint8_t conditions_ = 0;       // kOpEnd, kConditionA, kConditionB
    uint8_t enables_ = 0;          // IOL 6 / IOL 7
    bool request_ = false;
    uint8_t tag_ = 0;              // IOL 0
    uint8_t countHigh_ = 0;        // IOL 5
    int pacer_ = -1;               // IOL 4; -1 never loaded
    uint64_t opEndDue_ = 0;        // a paced block's op end, host clock; 0 none
    uint8_t processorControl_ = 0; // IOCL 1, the last value
    uint8_t diagnostic_ = 0;       // IOCL E
    bool diagnosticLoaded_ = false;
    bool transparent_ = false;
    uint8_t transparentTarget_ = 0;
    // CSP/I instructions run ahead of the CSP/S's clock.
    uint64_t ahead_ = 0;
    uint8_t lines_ = 0;
    // Something the request or the lines come from may have changed since the
    // last advance: a command from either side, an adapter event, an op end.
    bool changed_ = true;
};

}  // namespace sim36::processors::microcode
