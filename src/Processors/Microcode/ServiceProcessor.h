// What answers the CSP's panel functions: the control panel on the 5360,
// 5362 and 5363, the PC on the 5364.  It supplies the IPL status byte and
// the panel display bytes the CSP senses, takes the panel lights, and acts
// on processor wait (F,E), the hardware IPL command (F,C) and the power-off
// request (F,F).
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class ServiceProcessor {
public:
    virtual ~ServiceProcessor() = default;

    virtual uint8_t iplStatusByte() const = 0;     // processor sense 7
    virtual uint8_t displayLow() const = 0;        // processor sense 5
    virtual uint8_t displayHigh() const = 0;       // processor sense 9
    // Processor load E,0 / E,9 / E,A / E,C / E,D: the panel lights.  The
    // state is the CSP's: the service processor may leave it stopped.
    virtual void light(CspState& state, uint8_t subCode) = 0;
    // F,C, F,E, F,F.  The state is the CSP's, to stop it with the right cause.
    virtual void hardwareIpl(CspState& state) = 0;
    virtual void processorWait(CspState& state) = 0;
    virtual void powerOffRequest(CspState& state) = 0;
};

// The control panel of the 5360, 5362 and 5363.  Without a model of the
// panel's own processor it answers from configuration, as P-44 and B-06
// ask: the IPL option (processor sense 5 low byte, 9 high byte) and the IPL
// status byte (sense 7).  The defaults, option 0000 and status 00, are a
// power-on IPL from disk that runs every test (B-09: the ROS then wants the
// disk attachment; status bit 20 would select the other attachment path).
//
// The lights are restarts: the CSP runs on.  The Program Check light (E,0),
// processor wait (F,E) and the power-off request (F,F) leave the CSP
// stopped.  The hardware IPL command (F,C) is a service request this panel
// does not perform: it stops the CSP and says so.  The research
// emulator's panel stand-in answers the same way, so a run here stops where
// it stops.
class PanelCard;

// With the panel card's program present (PanelCard, section 18.10) the
// answers and the actions come from the card instead: each of these
// requests stops the CSP for panel service, the card's program reads the
// instruction, answers, and restarts the CSP or leaves it stopped.
class PanelServiceProcessor final : public ServiceProcessor {
public:
    void attachCard(PanelCard* card) { card_ = card; }
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    explicit PanelServiceProcessor(const CspFamily& family);

    uint8_t iplStatusByte() const override;
    uint8_t displayLow() const override;
    uint8_t displayHigh() const override;
    void light(CspState& state, uint8_t subCode) override;
    void hardwareIpl(CspState& state) override;
    void processorWait(CspState& state) override;
    void powerOffRequest(CspState& state) override;

    void setIplOption(uint16_t option) { iplOption_ = option; }
    void setIplStatusByte(uint8_t status) { iplStatus_ = status; }
    uint16_t iplOption() const { return iplOption_; }

    bool programCheckLight() const { return programCheck_; }
    bool systemInUseLight() const { return systemInUse_; }
    bool consoleCheckLight() const { return consoleCheck_; }
    bool powerOffRequested() const { return powerOff_; }

private:
    const CspFamily& family_;
    uint16_t iplOption_ = 0x0000;
    uint8_t iplStatus_ = 0x00;
    bool programCheck_ = false;
    bool systemInUse_ = false;
    bool consoleCheck_ = false;
    bool powerOff_ = false;
    PanelCard* card_ = nullptr;
};

}  // namespace sim36::processors::microcode
