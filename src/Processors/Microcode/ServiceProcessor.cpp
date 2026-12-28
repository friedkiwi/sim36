#include "Processors/Microcode/ServiceProcessor.h"

#include "Processors/Microcode/PanelCard.h"

namespace sim36::processors::microcode {

namespace {
void stopFor(CspState& s, CspStop cause, const char* detail)
{
    s.stop = cause;
    s.stopDetail = detail;
}
}  // namespace

PanelServiceProcessor::PanelServiceProcessor(const CspFamily& family) : family_(family) { (void)family_; }

// The instruction words the card sees latched for each request: processor
// sense 5, 7, 9 into register 0 (the card computes the register from the
// word; its answer is taken from its register write), processor load E,x
// and F,x.
uint8_t PanelServiceProcessor::iplStatusByte() const
{
    if (card_ != nullptr) return card_->serviceRequest(0xB760).value.value_or(iplStatus_);
    return iplStatus_;
}
uint8_t PanelServiceProcessor::displayLow() const
{
    const auto fallback = static_cast<uint8_t>(iplOption_ & 0xFF);
    if (card_ != nullptr) return card_->serviceRequest(0xB560).value.value_or(fallback);
    return fallback;
}
uint8_t PanelServiceProcessor::displayHigh() const
{
    const auto fallback = static_cast<uint8_t>(iplOption_ >> 8);
    if (card_ != nullptr) return card_->serviceRequest(0xB960).value.value_or(fallback);
    return fallback;
}

void PanelServiceProcessor::light(CspState& state, uint8_t subCode)
{
    if (card_ != nullptr) {
        // The card's program decides: E,0 Program light and E,3 Processor
        // light with the SRC shown, the CSP left stopped; E,9/E,A restart;
        // E,C/E,D set or clear the Console light and restart.
        const PanelCard::Answer a = card_->serviceRequest(static_cast<uint16_t>(0xBEA0 | (subCode & 0xF)));
        if (subCode == 0xC) consoleCheck_ = true;
        if (subCode == 0xD) consoleCheck_ = false;
        if (subCode == 0x9) systemInUse_ = true;
        if (subCode == 0xA) systemInUse_ = false;
        if (a.resumed) return;
        if (subCode == 0x0) {
            programCheck_ = true;
            stopFor(state, CspStop::ProgramCheckLight, "Program Check light on (processor load E,0)");
        } else {
            stopFor(state, CspStop::Wait, "stopped by the control panel");
        }
        return;
    }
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
    // The card's program acknowledges F,C and restarts the CSP.
    if (card_ != nullptr && card_->serviceRequest(0xBFAC).resumed) return;
    stopFor(state, CspStop::ServiceRequest, "hardware IPL command (processor load F,C): not performed by the panel");
}

void PanelServiceProcessor::processorWait(CspState& state)
{
    // With the card the SRC (LSR 0B) is on the display and the CSP stays stopped.
    if (card_ != nullptr && card_->serviceRequest(0xBFAE).resumed) return;
    stopFor(state, CspStop::Wait, "processor wait (processor load F,E)");
}

void PanelServiceProcessor::powerOffRequest(CspState& state)
{
    if (card_ != nullptr && card_->serviceRequest(0xBFAF).resumed) return;
    powerOff_ = true;
    stopFor(state, CspStop::PowerOff, "power-off request (processor load F,F)");
}

}  // namespace sim36::processors::microcode
