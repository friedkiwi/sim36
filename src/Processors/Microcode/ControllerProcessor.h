// The controller processor (IBM: CSP/I) on an I/O controller card behind a
// bus coupler: a second CSP with the same instruction set, its own 64K words
// of control storage, its own local storage registers and levels, and its
// own channel, on which it sees the bus coupler's controller side at F0 and
// its adapter card (the twinax adapter on a work station controller).
//
// It has no MSP and no control panel.  The system CSP (CSP/S) controls it
// through the bus coupler: reset and hold, load, start (BusCoupler).  It
// waits with processor load F,E until the CSP/S starts it again.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/ServiceProcessor.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class ControllerProcessor {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    // Installed control storage: 64K words.
    static constexpr uint32_t kControlStoreWords = 0x10000;
    // Its cycle-steal address register for the CSP/S's blocks (LSR 14).
    static constexpr uint8_t kLoadAddressLsr = 0x14;

    // The family of every controller processor: the P3 rules, no
    // channel-check bit for an absent device.
    static CspFamily controllerFamily();

    ControllerProcessor();
    ~ControllerProcessor();
    ControllerProcessor(const ControllerProcessor&) = delete;
    ControllerProcessor& operator=(const ControllerProcessor&) = delete;

    // IOCL 1 bit 80: reset and hold.  The main level's MAR and the load
    // address register go to 0; the PCR has Equal on; nothing runs.
    void resetAndHold();
    // IOCL 1 bit 20: run from where it is, out of the hold or past its wait.
    void release();

    bool held() const { return held_; }
    bool waiting() const { return !held_ && state_.stop == CspStop::Wait; }
    bool running() const { return !held_ && state_.stop == CspStop::None; }
    // One instruction, when it runs or is resuming from a debug stop.  False
    // when nothing ran.
    bool step();

    CspState& state() { return state_; }
    const CspState& state() const { return state_; }
    ControlStore& controlStore() { return cs_; }
    CspCore& core() { return *core_; }
    const CspFamily& family() const { return family_; }
    Channel& channel() { return *channel_; }
    CspProcessorControl& control() { return *control_; }

    // `held`, `waiting`, `running`, or the stop's detail.
    std::string runText() const;

private:
    // The CSP/I's storage beyond its control storage: none on the
    // hardware.  A scratch 64K bytes answers its main storage forms, and
    // its MSP register forms read 00 (section 18.2, ASSUMED).
    struct NoMsp final : CspMspPort, CspMspControl {
        std::vector<uint8_t> scratch = std::vector<uint8_t>(0x10000, 0);
        uint8_t readMspRegister(uint16_t) override { return 0; }
        void writeMspRegister(uint16_t, uint8_t) override {}
        uint16_t readMspRegisterPair(uint16_t) override { return 0; }
        void writeMspRegisterPair(uint16_t, uint16_t) override {}
        bool readMain(uint16_t a, uint8_t& v) override { v = scratch[a]; return true; }
        bool writeMain(uint16_t a, uint8_t v) override { scratch[a] = v; return true; }
        void resetMsp() override {}
        void startMsp() override {}
        void setStopLatch(bool) override {}
        void setTemporaryStopRequest(bool) override {}
        void setStepMode(bool) override {}
        uint8_t readRegister(uint16_t) override { return 0; }
        void writeRegister(uint16_t, uint8_t) override {}
    };
    // No panel: the lights do nothing, the wait and the other requests stop it.
    struct NoPanel final : ServiceProcessor {
        uint8_t iplStatusByte() const override { return 0; }
        uint8_t displayLow() const override { return 0; }
        uint8_t displayHigh() const override { return 0; }
        void light(CspState&, uint8_t) override {}
        void hardwareIpl(CspState& s) override;
        void processorWait(CspState& s) override;
        void powerOffRequest(CspState& s) override;
    };

    CspFamily family_;
    CspState state_;
    ControlStore cs_;
    NoMsp msp_;
    NoPanel panel_;
    std::unique_ptr<Channel> channel_;
    std::unique_ptr<CspProcessorControl> control_;
    std::unique_ptr<CspCore> core_;
    bool held_ = true;
};

}  // namespace sim36::processors::microcode
