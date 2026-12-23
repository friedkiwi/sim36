#include "Processors/Microcode/ServiceProcessor.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

PanelServiceProcessor::PanelServiceProcessor(const CspFamily& family) : family_(family) {}

uint8_t PanelServiceProcessor::iplStatusByte() const { notYet("the panel"); }
uint8_t PanelServiceProcessor::displayLow() const { notYet("the panel"); }
uint8_t PanelServiceProcessor::displayHigh() const { notYet("the panel"); }
void PanelServiceProcessor::light(uint8_t) { notYet("the panel"); }
void PanelServiceProcessor::hardwareIpl(CspState&) { notYet("the panel"); }
void PanelServiceProcessor::processorWait(CspState&) { notYet("the panel"); }
void PanelServiceProcessor::powerOffRequest(CspState&) { notYet("the panel"); }

}  // namespace sim36::processors::microcode
