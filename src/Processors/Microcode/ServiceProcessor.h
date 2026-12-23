// What answers the CSP's panel functions: the control panel on the 5360,
// 5362 and 5363, the PC on the 5364.  It supplies the IPL status byte and
// the panel display bytes the CSP senses, takes the panel lights, and acts
// on processor wait (F,E), the hardware IPL command (F,C) and the power-off
// request (F,F).
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class ServiceProcessor {
public:
    virtual ~ServiceProcessor() = default;

    virtual uint8_t iplStatusByte() const = 0;     // processor sense 7
    virtual uint8_t displayLow() const = 0;        // processor sense 5
    virtual uint8_t displayHigh() const = 0;       // processor sense 9
    // Processor load E,0 / E,9 / E,A / E,C / E,D: the panel lights.
    virtual void light(uint8_t subCode) = 0;
    // F,C, F,E, F,F.  The state is the CSP's, to stop it with the right cause.
    virtual void hardwareIpl(CspState& state) = 0;
    virtual void processorWait(CspState& state) = 0;
    virtual void powerOffRequest(CspState& state) = 0;
};

// The control panel of the 5360, 5362 and 5363: an IPL from disk, normal
// mode, unless the operator set otherwise.
class PanelServiceProcessor final : public ServiceProcessor {
public:
    explicit PanelServiceProcessor(const CspFamily& family);

    uint8_t iplStatusByte() const override;
    uint8_t displayLow() const override;
    uint8_t displayHigh() const override;
    void light(uint8_t subCode) override;
    void hardwareIpl(CspState& state) override;
    void processorWait(CspState& state) override;
    void powerOffRequest(CspState& state) override;

private:
    const CspFamily& family_;
};

}  // namespace sim36::processors::microcode
