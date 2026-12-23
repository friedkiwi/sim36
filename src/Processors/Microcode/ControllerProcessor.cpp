#include "Processors/Microcode/ControllerProcessor.h"

namespace sim36::processors::microcode {

namespace {

void stopWith(CspState& s, CspStop why, const char* detail)
{
    s.stop = why;
    s.stopDetail = detail;
}

}  // namespace

void ControllerProcessor::NoPanel::hardwareIpl(CspState& s)
{
    stopWith(s, CspStop::ServiceRequest, "service request (processor load F,C) on a controller processor");
}
void ControllerProcessor::NoPanel::processorWait(CspState& s)
{
    stopWith(s, CspStop::Wait, "processor wait (processor load F,E)");
}
void ControllerProcessor::NoPanel::powerOffRequest(CspState& s)
{
    stopWith(s, CspStop::PowerOff, "power-off request (processor load F,F) on a controller processor");
}

CspFamily ControllerProcessor::controllerFamily()
{
    CspFamily f;
    f.model = "CSP/I";
    f.convention = CspConvention::P3;
    f.installedControlStoreWords = kControlStoreWords;
    f.absentDevicePeb = 0x00;
    f.evenParitySensePeb = 0x00;
    f.evenParityLoadCheck = false;
    return f;
}

ControllerProcessor::ControllerProcessor() : family_(controllerFamily()), cs_(kControlStoreWords)
{
    channel_ = std::make_unique<Channel>(state_, family_);
    control_ = std::make_unique<CspProcessorControl>(state_, family_, static_cast<CspMspControl&>(msp_), panel_);
    core_ = std::make_unique<CspCore>(state_, cs_, family_, msp_, *channel_, *control_);
    channel_->setCore(core_.get());
    control_->setDeviceClock([this](uint64_t n) { channel_->advance(n); });
    core_->reset();
    cs_.clear();
}

ControllerProcessor::~ControllerProcessor() = default;

void ControllerProcessor::resetAndHold()
{
    core_->reset();
    state_.lsr[kLoadAddressLsr] = 0;
    held_ = true;
}

void ControllerProcessor::release()
{
    held_ = false;
    if (state_.stop == CspStop::Wait) {
        // The MAR is past the F,E: it goes on from there.
        state_.stop = CspStop::None;
        state_.stopAddress = 0;
        state_.stopDetail.clear();
    }
}

bool ControllerProcessor::step()
{
    if (held_) return false;
    if (state_.stop != CspStop::None && !core_->atDebugStop()) return false;
    return core_->step();
}

std::string ControllerProcessor::runText() const
{
    if (held_) return "held";
    if (state_.stop == CspStop::None) return "running";
    if (state_.stop == CspStop::Wait) return "waiting";
    return "stopped: " + state_.stopDetail;
}

}  // namespace sim36::processors::microcode
