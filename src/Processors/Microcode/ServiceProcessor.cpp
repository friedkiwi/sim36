#include "Processors/Microcode/ServiceProcessor.h"

namespace sim36::processors::microcode {

namespace {
void stopFor(CspState& s, CspStop cause, const char* detail)
{
    s.stop = cause;
    s.stopDetail = detail;
}
}  // namespace

PanelServiceProcessor::PanelServiceProcessor(const CspFamily& family) : family_(family) { (void)family_; }

uint8_t PanelServiceProcessor::iplStatusByte() const { return iplStatus_; }
uint8_t PanelServiceProcessor::displayLow() const { return static_cast<uint8_t>(iplOption_ & 0xFF); }
uint8_t PanelServiceProcessor::displayHigh() const { return static_cast<uint8_t>(iplOption_ >> 8); }

void PanelServiceProcessor::light(CspState& state, uint8_t subCode)
{
    switch (subCode) {
    case 0x0:
        // The microcode turns the Program Check light on when it gives up;
        // the panel leaves the CSP stopped with the SRC in LSR 0B (P-05).
        programCheck_ = true;
        stopFor(state, CspStop::ProgramCheckLight, "Program Check light on (processor load E,0)");
        break;
    case 0x9: systemInUse_ = true; break;
    case 0xA: systemInUse_ = false; break;
    case 0xC: consoleCheck_ = true; break;
    case 0xD: consoleCheck_ = false; break;
    default: break;
    }
}

void PanelServiceProcessor::hardwareIpl(CspState& state)
{
    stopFor(state, CspStop::ServiceRequest, "hardware IPL command (processor load F,C): not performed by the panel");
}

void PanelServiceProcessor::processorWait(CspState& state)
{
    stopFor(state, CspStop::Wait, "processor wait (processor load F,E)");
}

void PanelServiceProcessor::powerOffRequest(CspState& state)
{
    powerOff_ = true;
    stopFor(state, CspStop::PowerOff, "power-off request (processor load F,F)");
}

}  // namespace sim36::processors::microcode
