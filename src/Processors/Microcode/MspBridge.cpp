#include "Processors/Microcode/MspBridge.h"

#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

MspBridge::MspBridge(CspState& state, const CspFamily& family, MainStorageProcessor& msp, machine::MachineState& m)
    : s_(state), family_(family), msp_(msp), m_(m), hw_(msp.enableHardwareSurfaces(family.mspGeneration))
{
}

uint8_t MspBridge::readMspRegister(uint16_t) { notYet("the MSP bridge"); }
void MspBridge::writeMspRegister(uint16_t, uint8_t) { notYet("the MSP bridge"); }
uint16_t MspBridge::readMspRegisterPair(uint16_t) { notYet("the MSP bridge"); }
void MspBridge::writeMspRegisterPair(uint16_t, uint16_t) { notYet("the MSP bridge"); }
bool MspBridge::readMain(uint16_t, uint8_t&) { notYet("the MSP bridge"); }
bool MspBridge::writeMain(uint16_t, uint8_t) { notYet("the MSP bridge"); }
void MspBridge::resetMsp() { notYet("the MSP bridge"); }
void MspBridge::startMsp() { notYet("the MSP bridge"); }
void MspBridge::setStopLatch(bool) { notYet("the MSP bridge"); }
void MspBridge::setTemporaryStopRequest(bool) { notYet("the MSP bridge"); }
void MspBridge::setStepMode(bool) { notYet("the MSP bridge"); }
bool MspBridge::mspRunning() const { notYet("the MSP bridge"); }

}  // namespace sim36::processors::microcode
