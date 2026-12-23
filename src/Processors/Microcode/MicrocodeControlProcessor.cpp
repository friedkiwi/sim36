#include "Processors/Microcode/MicrocodeControlProcessor.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <system_error>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Devices/MediaSet.h"
#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareLocator.h"
#include "Firmware/FirmwareTable.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/Dlc6Diskette.h"
#include "Processors/Microcode/Bootstrap.h"
#include "Processors/Microcode/CspTrace.h"

namespace sim36::processors::microcode {

namespace {

// Where the well-known firmware files live: the current folder, as for the
// `firmware` commands.
std::string firmwareFolder()
{
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    return ec ? std::string(".") : here.u8string();
}

constexpr const char* kLevelFiveAnswer =
    "the microcode control storage processor serves MSP events through level 5, not as host calls";

}  // namespace

MicrocodeControlProcessor::MicrocodeControlProcessor(machine::MachineState& m, const configuration::EmulatorConfig& cfg,
                                                     monitor::Tracer& trace, devices::MediaSet* media)
    : m_(m),
      cfg_(cfg),
      trace_(trace),
      media_(media),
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
    channel_->connectStorage(cs_, *bridge_);
    control_->setChannel(channel_.get());
    configureAttachments();
    configurePanel();
    // The MSP begins stopped, as after an MSP reset: only the CSP starts it.
    bridge_->resetMsp();
}

MicrocodeControlProcessor::~MicrocodeControlProcessor() = default;

// The data storage attachment at B0 is on the channel when the machine has
// a device for it: today the diskette, when the definition attaches
// diskette0 (DT-10a: device 6 of DSA 1 on a base 5362).  The drive may be
// emptied and filled again while the machine runs; the card stays.  With no
// diskette attached the channel stays empty, as the csp_ros_5362 gate's
// machine needs.  The fixed disk joins the same card as device 1 later.
void MicrocodeControlProcessor::configureAttachments()
{
    if (media_ == nullptr || cfg_.diskettePath.empty()) return;
    auto dsa = std::make_unique<DataStorageAttachment>(0xB0);
    devices::DisketteDrive* drive = &media_->diskette;
    dsa->addDevice(DataStorageAttachment::kDisketteDevice, [drive](StorageDataPath& path) {
        return std::make_unique<Dlc6Diskette>(path, drive);
    });
    // `trace disk`: the card's commands, transfers and the diskette's bytes.
    dsa->setEventLog([this] { return trace_.on(monitor::TraceDisk); },
                     [this](const std::string& text) { trace_.diskIo("{} [{}]", text, state_.instructions); });
    channel_->attach(std::move(dsa));
}

// The panel's IPL selection.  An IPL from diskette is the IPL status byte's
// bit 20, which sends the ROS down its diskette path (B-09, ROS step 4-5:
// the probe takes C0B0, device 6 at B0).  INFERRED from the research's runs;
// the panel's own IPL option stays 0000.
void MicrocodeControlProcessor::configurePanel()
{
    panel_->setIplStatusByte(cfg_.loadsFromDiskette() ? 0x20 : 0x00);
}

std::string MicrocodeControlProcessor::modelName() const { return "microcode"; }

void MicrocodeControlProcessor::powerOnReset(const std::function<void()>& clearScheduledEvents)
{
    msp_->reset();
    bridge_->resetMsp();
    clearScheduledEvents();
    // Power-on only: on the hardware nothing follows but the CSP running,
    // which is the run loop's work.  So `ipl pause` stops before the CSP's
    // first instruction, and `step` and `start` run it.
    bringUpControlProcessor();
}

// Stage A.  The ROS is found the way `firmware status` finds it, without
// asking: a ROS that is missing is an error that names the file and the
// commands that fetch it, and nothing is downloaded at power-on.
void MicrocodeControlProcessor::bringUpControlProcessor()
{
    const firmware::RosImage* image = firmware::findRosImage(family_.firmwareModel);
    if (image == nullptr)
        throw firmware::FirmwareError("the microcode CSP knows no IPL ROS for machine model " + family_.model);
    const firmware::FirmwareLocator locator(firmwareFolder());
    const auto configured = cfg_.firmwarePaths.find(image->model);
    const firmware::RosLookup found =
        locator.locate(*image, configured == cfg_.firmwarePaths.end() ? std::string() : configured->second);
    if (found.source == firmware::RosSource::Missing) throw firmware::FirmwareError(locator.missingMessage(*image));
    const firmware::RosLoad ros = firmware::FirmwareLocator::load(found);

    state_ = CspState{};
    mspStepFirst_ = false;
    // The cards come up in their power-on state with the CSP.
    channel_->detachAll();
    configureAttachments();
    Bootstrap::powerOn(cs_, family_, ros);
    bridge_->resetMsp();
    core_->reset();
}

void MicrocodeControlProcessor::iplMainProcessor() { runLoop(kIplInstructionCap, true); }

void MicrocodeControlProcessor::controlStorageTerminate() {}
bool MicrocodeControlProcessor::powerOffRequested() const { return state_.stop == CspStop::PowerOff; }

// ---- MSP events ----------------------------------------------------------------
// With its hardware surfaces on, the MSP stops itself, latches the cause and
// raises level 5 for every event, and asks only onHardwareStop().  The
// native-model forms are answered as the hardware would: by level 5.

controlstorage::DispatchClass MicrocodeControlProcessor::classify(uint8_t) const
{
    return controlstorage::DispatchClass::Immediate;
}
bool MicrocodeControlProcessor::svc(controlstorage::SvcRequest&) { return false; }
std::string MicrocodeControlProcessor::lastRefusal() const
{
    return state_.stopDetail.empty() ? std::string(kLevelFiveAnswer) : state_.stopDetail;
}
bool MicrocodeControlProcessor::raiseStorageProtection(uint16_t, bool, StorageExceptionCause) { return false; }
bool MicrocodeControlProcessor::consumeInvalidOpcodeCheck(uint16_t) { return true; }
bool MicrocodeControlProcessor::extendedControlStore(uint8_t, uint8_t, uint16_t) { return false; }
MspEventOutcome MicrocodeControlProcessor::onSupervisorCall(controlstorage::SvcRequest&)
{
    return MspEventOutcome::Level5Pending;
}
// Both causes latch the same storage exception (SB5 01, SB2 02) and raise
// level 5: the cause matters only to the native model's report.
MspEventOutcome MicrocodeControlProcessor::onStorageException(uint16_t, bool, StorageExceptionCause)
{
    return MspEventOutcome::Level5Pending;
}
MspEventOutcome MicrocodeControlProcessor::onInvalidInstruction(uint16_t) { return MspEventOutcome::Level5Pending; }
MspEventOutcome MicrocodeControlProcessor::onExtendedControlStore(uint8_t, uint8_t, uint16_t)
{
    return MspEventOutcome::Level5Pending;
}
MspEventOutcome MicrocodeControlProcessor::onHardwareStop(MspStopCause) { return MspEventOutcome::Level5Pending; }

// ---- the run loop ----------------------------------------------------------------

// The request each level 1-5 sees, the 8-ms timer's latch included: a change
// is a point where the CSP and the MSP synchronise.
std::array<bool, 6> MicrocodeControlProcessor::pendingRequests() const
{
    std::array<bool, 6> r{};
    for (int k = 1; k <= 5; ++k) r[k] = state_.levelRequest(k);
    return r;
}

namespace {

const char* stopName(CspStop stop)
{
    switch (stop) {
    case CspStop::None: return "running";
    case CspStop::ProcessorCheckHalt: return "processor check halt";
    case CspStop::UndefinedOperation: return "undefined operation";
    case CspStop::NestedMachineCheck: return "machine check on the machine-check level";
    case CspStop::Wait: return "wait";
    case CspStop::PowerOff: return "power off";
    case CspStop::Breakpoint: return "breakpoint";
    case CspStop::ProgramCheckLight: return "program check light";
    case CspStop::ServiceRequest: return "service request not performed";
    }
    return "unknown";
}

}  // namespace

std::string MicrocodeControlProcessor::statusText()
{
    const CspState& s = state();
    std::string line = fmt::format("CSP: {} instructions, level {}, SRC {:04X}", s.instructions,
                                   CspTraceFile::levelChar(s.level), s.lsr[0x0B]);
    if (s.stop == CspStop::None) return line + ", running";
    // The detail, when there is one, names the stop and its address itself.
    if (!s.stopDetail.empty()) return line + ", stopped: " + s.stopDetail;
    return line + fmt::format(", stopped: {} at {:04X}", stopName(s.stop), s.stopAddress);
}

void MicrocodeControlProcessor::TracerSink::instruction(const CspTraceRecord& record)
{
    tracer.csp("{}", CspTraceFile::format(record));
}

uint64_t MicrocodeControlProcessor::run(uint64_t cspInstructions)
{
    // `trace csp`: one line per CSP instruction (CspTrace.h has the format).
    // Checked once per slice, so turning it on or off takes effect at the
    // run loop's next slice.
    core_->setTraceSink(trace_.on(monitor::TraceCsp) ? &tracerSink_ : nullptr);
    return runLoop(cspInstructions, false);
}

// One guest thread, one clock in CSP instruction units (spec 00 section 5).
// While the MSP runs, each MSP instruction follows a quantum of up to
// kCspPerMspInstruction CSP instructions.  A quantum ends early at a point
// where the two synchronise: a CSP access to the MSP (a register, a run
// control, main storage), the MSP's level 5 request, or a newly raised
// interrupt request (a device completion).  The MSP instruction that
// follows then sees what the CSP just did.  An MSP held by a temporary stop
// request at a preemption point does not run.
void MicrocodeControlProcessor::resume()
{
    if (!core_->atDebugStop()) return;
    core_->resume();
    // The MSP stopped itself at its breakpoint; the microcode still has it
    // started, so letting it go is no run control of the CSP's.
    if (msp_->stoppedAtBreakpoint()) {
        msp_->start();
        mspStepFirst_ = true;
    }
}

// The MSP's instruction in the run loop.  False when the MSP stopped at one
// of its breakpoints: the CSP stops with it, as at one of its own.
bool MicrocodeControlProcessor::stepMsp()
{
    msp_->step();
    ++mspLastRun_;
    bridge_->sampleLevelFive();
    if (!msp_->stoppedAtBreakpoint()) return true;
    core_->stopForBreakpoint("MSP " + msp_->stopReason());
    return false;
}

uint64_t MicrocodeControlProcessor::runLoop(uint64_t limit, bool untilMspStarts)
{
    uint64_t ran = 0;
    mspLastRun_ = 0;
    if (mspStepFirst_) {
        mspStepFirst_ = false;
        if (bridge_->mspRunning() && !bridge_->mspHeld() && !stepMsp()) return 0;
    }
    while (ran < limit) {
        if (untilMspStarts && bridge_->mspRunning()) break;
        const bool mspRuns = bridge_->mspRunning() && !bridge_->mspHeld();
        const uint64_t quantum = mspRuns ? std::min<uint64_t>(kCspPerMspInstruction, limit - ran) : limit - ran;
        bridge_->takeSynchronisation();
        bool cspStopped = false;
        for (uint64_t i = 0; i < quantum; ++i) {
            bridge_->sampleLevelFive();
            const std::array<bool, 6> requests = pendingRequests();
            if (!core_->step()) {
                if (core_->stepRanBeforeStop()) ++ran;
                cspStopped = true;
                break;
            }
            ++ran;
            if (bridge_->takeSynchronisation() || pendingRequests() != requests) break;
            // While the MSP is stopped there is nothing to interleave, but
            // the stage B search still ends at its start.
            if (!mspRuns && (bridge_->mspRunning() || ran >= limit)) break;
        }
        if (cspStopped) break;
        if (mspRuns && !stepMsp()) break;
    }
    return ran;
}

}  // namespace sim36::processors::microcode
