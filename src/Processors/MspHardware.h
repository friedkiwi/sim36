// The MSP's hardware surfaces: the state behind MspHardwareControl and the
// rules that act on it.  Owned by the MainStorageProcessor and created only
// when a control processor enables the surfaces.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "Processors/MspHardwareControl.h"

namespace sim36::machine { class MachineState; }

namespace sim36::processors::microcode { class CspArchive; }

namespace sim36::processors {

class MainStorageProcessor;

class MspHardware final : public MspHardwareControl {
public:
    // Its part of a microcode CSP checkpoint (Microcode/CspArchive.h).
    void checkpoint(microcode::CspArchive& a);
    MspHardware(MainStorageProcessor& msp, machine::MachineState& m, MspCardGeneration generation);

    MspCardGeneration generation() const override { return generation_; }

    void resetMsp() override;
    void raiseResetLevelFive() override { raiseLevelFive(MspStopCause::Reset, 0); }
    void markBadParity(uint16_t address) override;
    bool indexRegisterBadParity(int xr) const override;
    bool registerBadParity(uint16_t address) const override;
    void storageDataParityCheck(int real) override
    {
        status_.sb4 |= kSb4SingleBit;
        recordFailingFrame(real);
    }
    void storageEccCheck(int real, bool corrected) override
    {
        status_.sb4 |= corrected ? static_cast<uint8_t>(kSb4SingleBit | kSb4MultipleBit) : kSb4MultipleBit;
        recordFailingFrame(real);
    }
    void recordFailingFrame(int real)
    {
        const int frame = real >> 11;
        other_[0x35] = static_cast<uint8_t>(frame >> 8);
        other_[0x34] = static_cast<uint8_t>(frame);
    }
    void cspAddressParityCheck(bool write, bool lowByte) override
    {
        if (write) status_.sb4 |= lowByte ? static_cast<uint8_t>(kSb4CspWriteParity | 0x03) : kSb4CspWriteParity;
        else status_.sb5 |= kSb5StorageException;
    }
    void startMsp() override;
    void setStopLatch(bool on) override;
    void setStepMode(bool on) override { stepMode_ = on; }
    uint8_t runControl() const override;
    bool mspRunning() const override;

    uint8_t readRegister(uint16_t address) override;
    void writeRegister(uint16_t address, uint8_t value) override;
    uint16_t readRegisterPair(uint16_t address) override;
    void writeRegisterPair(uint16_t address, uint16_t value) override;

    const MspStatusBytes& statusBytes() const override;
    const MspEventLatch& latch() const override { return latch_; }

    bool levelFiveRequest() const override { return levelFive_; }
    double levelFiveDelayMicros() const override { return levelFiveDelay_; }
    void setLevelFiveMicrosPerInstruction(double micros) override { microsPerInstruction_ = micros; }
    void setLevelFiveListener(std::function<void(MspStopCause, double)> listener) override
    {
        levelFiveListener_ = std::move(listener);
    }
    void resetLevelFiveRequest() override { levelFive_ = false; }

    bool cspStorageAccess(uint16_t logical, int real) override;

    void fastTaskSave() override;
    void fastTaskLoad() override;

    bool takeCheckRequest() override
    {
        const bool r = checkRequest_;
        checkRequest_ = false;
        return r;
    }

    // ---- what the MSP asks while it executes -----------------------------
    bool stepMode() const { return stepMode_; }
    bool softStopEnabled() const { return (status_.sb1 & kSb1SoftStop) != 0; }
    // Whether an access at (logical, real) of the given kind (one of the CCR
    // inhibit bits) hits the compare address.
    bool compareHit(uint16_t logical, int real, uint8_t inhibitBit) const;
    // The MSP stopped itself: set SB2 and the error bytes, latch OP/Q/R,
    // run the fast task save when enabled and raise the level 5 request.
    void recordStop(MspStopCause cause, uint8_t op, uint8_t q, uint8_t r, uint16_t instructionIar,
                    bool latchOpcode, long long executedSinceStart);
    long long instructionsAtStart() const { return instructionsAtStart_; }

private:
    uint16_t fold(uint16_t address) const;
    uint16_t atrValue(uint16_t value) const;
    static constexpr uint16_t kRegStorageConfig = 0x36;
    bool atrBeyondStorage(uint16_t value) const;
    bool pactBeyondStorage(uint8_t value) const;
    void storageException();   // what an ATR keeps of a value
    bool isAtrAddress(uint16_t address) const;
    uint16_t& atrAt(uint16_t address);
    void refreshMsp();   // push the group and compare arming into the MSP
    uint8_t readLsr(uint16_t address);
    void writeLsr(uint16_t address, uint8_t value);
    void raiseLevelFive(MspStopCause cause, double delay);
    uint32_t compareAddress() const;
    int saveAreaEnd() const;

    MainStorageProcessor& msp_;
    machine::MachineState& m_;
    MspCardGeneration generation_;
    MspStatusBytes status_;
    mutable MspStatusBytes sensed_;
    MspEventLatch latch_;
    uint8_t ccr_ = 0;
    uint8_t acr_[3] = {0, 0, 0};
    uint8_t q_ = 0;            // 43, the live Q register
    uint16_t psatr_ = 0, psreg_ = 0, dir_ = 0, prpct_ = 0;
    uint8_t lcrrLow_ = 0;      // 6E
    uint32_t badLsr_ = 0;      // bit n: register 60 + n has bad parity
    std::array<uint16_t, 128> extendedAtr_{};   // 100-17F, I/O groups 2-5
    std::array<uint8_t, 0x200> other_{};        // undocumented addresses (R-10)
    bool stopLatch_ = false;
    bool stepMode_ = false;
    bool levelFive_ = false;
    bool forcedCheck_ = false;    // SB1 01: SB2 02 shows until a check reset or MSP reset
    bool checkRequest_ = false;
    double levelFiveDelay_ = 0;
    double microsPerInstruction_ = 0;
    std::function<void(MspStopCause, double)> levelFiveListener_;
    long long instructionsAtStart_ = 0;
};

}  // namespace sim36::processors
