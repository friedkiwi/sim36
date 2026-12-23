#include "Processors/Microcode/MicrocodeControlProcessor.h"

#include "Configuration/EmulatorConfig.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

MicrocodeControlProcessor::MicrocodeControlProcessor(machine::MachineState& m, const configuration::EmulatorConfig& cfg,
                                                     monitor::Tracer& trace)
    : m_(m),
      cfg_(cfg),
      trace_(trace),
      family_(CspFamily::forModel(cfg.model)),
      cs_(family_.installedControlStoreWords)
{
    msp_ = std::make_unique<MainStorageProcessor>(m_, *this, trace_);
    bridge_ = std::make_unique<MspBridge>(state_, family_, *msp_, m_);
    panel_ = std::make_unique<PanelServiceProcessor>(family_);
    channel_ = std::make_unique<Channel>(state_, family_);
    control_ = std::make_unique<CspProcessorControl>(state_, family_, *bridge_, *panel_);
    core_ = std::make_unique<CspCore>(state_, cs_, family_, *bridge_, *channel_, *control_);
    channel_->setCore(core_.get());
}

MicrocodeControlProcessor::~MicrocodeControlProcessor() = default;

std::string MicrocodeControlProcessor::modelName() const { return "microcode"; }

void MicrocodeControlProcessor::bringUpControlProcessor() { notYet("stage A"); }
void MicrocodeControlProcessor::iplMainProcessor() { notYet("stage B"); }
void MicrocodeControlProcessor::controlStorageTerminate() {}
bool MicrocodeControlProcessor::powerOffRequested() const { return state_.stop == CspStop::PowerOff; }

controlstorage::DispatchClass MicrocodeControlProcessor::classify(uint8_t) const
{
    return controlstorage::DispatchClass::Immediate;
}
bool MicrocodeControlProcessor::svc(controlstorage::SvcRequest&) { notYet("the supervisor call event"); }
std::string MicrocodeControlProcessor::lastRefusal() const { return state_.stopDetail; }
bool MicrocodeControlProcessor::raiseStorageProtection(uint16_t, bool) { notYet("the storage exception event"); }
bool MicrocodeControlProcessor::consumeInvalidOpcodeCheck(uint16_t) { notYet("the invalid instruction event"); }
bool MicrocodeControlProcessor::extendedControlStore(uint8_t, uint8_t, uint16_t) { notYet("the F5 event"); }
MspEventOutcome MicrocodeControlProcessor::onSupervisorCall(controlstorage::SvcRequest&) { notYet("MSP events"); }
MspEventOutcome MicrocodeControlProcessor::onStorageException(uint16_t, bool) { notYet("MSP events"); }
MspEventOutcome MicrocodeControlProcessor::onInvalidInstruction(uint16_t) { notYet("MSP events"); }
MspEventOutcome MicrocodeControlProcessor::onExtendedControlStore(uint8_t, uint8_t, uint16_t) { notYet("MSP events"); }
MspEventOutcome MicrocodeControlProcessor::onHardwareStop(MspStopCause) { notYet("MSP events"); }

uint64_t MicrocodeControlProcessor::run(uint64_t) { notYet("the run loop"); }

}  // namespace sim36::processors::microcode
