#include "Processors/Microcode/MicrocodeControlProcessor.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <utility>
#include <system_error>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Devices/MediaSet.h"
#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareLocator.h"
#include "Firmware/FirmwareTable.h"
#include "Host/OperatorIo.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/Dlc6Diskette.h"
#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/Microcode/Attachments/Tape6157.h"
#include "Processors/Microcode/Bootstrap.h"
#include "Processors/Microcode/CspTrace.h"

namespace sim36::processors::microcode {

namespace {

// Where the well-known firmware files live: the current folder, as for the
// firmware commands.
std::string firmwareFolder()
{
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    return ec ? std::string(".") : here.u8string();
}

constexpr const char* kPanelHeld = "stopped by the control panel";
constexpr const char* kAddressCompareName = "address compare (control panel)";

constexpr const char* kLevelFiveAnswer =
    "MSP event passed to CSP level 5";

}  // namespace

// The panel card's service interface into this CSP, through the same public
// accessors the monitor's CSP commands use (docs/hardware-csp.md 18.10).
class CardHost final : public PanelCardHost {
public:
    CardHost(CspState& s, ControlStore& cs, CspCore& core, CspProcessorControl& control, MspBridge& bridge)
        : s_(s), cs_(cs), core_(core), control_(control), bridge_(bridge)
    {
    }
    uint16_t lsr(uint8_t n) override { return core_.registers().lsr(n & 0x3F); }
    void setLsr(uint8_t n, uint16_t v) override
    {
        core_.registers().setLsr(n & 0x3F, v);
        s_.lsrBadParity[n & 0x3F] = 0;
    }
    uint16_t controlStore(uint16_t a) override { return cs_.word(a); }
    void setControlStore(uint16_t a, uint16_t v) override { cs_.load(a, std::vector<uint16_t>{v}); }
    uint8_t levelCode() override
    {
        switch (s_.level) {
        case CspLevel::Main: return 0;
        case CspLevel::MachineCheck: return 1;
        case CspLevel::L1: return 2;
        case CspLevel::L2: return 3;
        case CspLevel::L3: return 4;
        case CspLevel::L4: return 6;
        case CspLevel::L5: return 7;
        }
        return 0;
    }
    uint8_t processorErrorByte() override { return s_.processorErrorByte; }
    uint8_t channelErrorByte() override { return s_.channelErrorByte; }
    uint8_t conditionRegister() override { return control_.processorSense(0xB); }
    uint8_t storageErrorByte() override { return s_.storageErrorByte; }
    uint8_t interruptLevelBackup() override { return control_.processorSense(0x3); }
    uint8_t mspRegister(uint16_t a) override { return bridge_.readMspRegister(a); }
    bool hardwareCheck() override { return s_.stop == CspStop::NestedMachineCheck; }
    void hold() override
    {
        if (s_.stop != CspStop::None) return;
        s_.stop = CspStop::Wait;
        s_.stopAddress = core_.registers().marValue();
        s_.stopDetail = kPanelHeld;
    }
    void release() override
    {
        switch (s_.stop) {
        case CspStop::Wait:
        case CspStop::ProgramCheckLight:
        case CspStop::ProcessorCheckHalt:
        case CspStop::ServiceRequest:
            s_.stop = CspStop::None;
            s_.stopAddress = 0;
            s_.stopDetail.clear();
            break;
        default: break;
        }
    }
    void resetCsp() override { core_.reset(); }
    void stepCsp() override
    {
        if (s_.stop == CspStop::Wait) {
            s_.stop = CspStop::None;
            s_.stopDetail.clear();
        }
        core_.step();
        hold();
    }
    void setMachineCheck() override { s_.machineCheckSetRequest = true; }
    void setAddressCompare(bool on, uint16_t addr) override
    {
        if (compare_) {
            auto it = core_.breakpoints().find(*compare_);
            if (it != core_.breakpoints().end() && it->second == kAddressCompareName) core_.clearBreakpoint(*compare_);
            compare_.reset();
        }
        if (on) {
            core_.setBreakpoint(addr, kAddressCompareName);
            compare_ = addr;
        }
    }

private:
    CspState& s_;
    ControlStore& cs_;
    CspCore& core_;
    CspProcessorControl& control_;
    MspBridge& bridge_;
    std::optional<uint16_t> compare_;
};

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
    wireDebug(*core_, "");
    channel_->connectStorage(cs_, *bridge_);
    control_->setChannel(channel_.get());
    configureAttachments();
    // `ipl-source` only sets the panel's run function the machine is built
    // with: diskette is function 3, disk function 1.  From then on the
    // function the panel holds at a Load decides (section 18.10).
    operatorPanel_.setFunction(cfg_.loadsFromDiskette() ? 0x3 : 0x1);
    configurePanel();
    // The MSP begins stopped, as after an MSP reset: only the CSP starts it.
    bridge_->resetMsp();
}

MicrocodeControlProcessor::~MicrocodeControlProcessor() = default;

// The model's standard attachments (`set machine csp-attachments default`;
// docs/hardware-csp.md section 18): on the 5362 the data storage attachment
// at B0 with the machine's drives (the diskette, device 6 of DSA 1 on a base
// 5362, DT-10a, whose drive may be empty and filled while the machine runs;
// the 30 MB fixed disk, device 1, section 18.5), or, with 60 MB drives, the
// diskette at B0 and the drives at A0 (section 18.6), and the work station
// controller at C0.  A real 5362 always has both.  `none` leaves the channel empty, as
// the csp_ros_5362 gate's machine needs.
//
// The cards are built again at each power-on, in their power-on state.  The
// monitor's breakpoints and watchpoints on a controller processor (`break
// cs:c0`, `watch cs:c0`) carry over to the new one, as the CSP's own do.
void MicrocodeControlProcessor::configureAttachments()
{
    struct DebugMarks {
        uint8_t address;
        std::map<uint16_t, std::string> breakpoints;
        std::set<uint16_t> reporting;
        std::vector<std::pair<uint16_t, uint16_t>> watches;
        std::unique_ptr<CspDebug> debug;
    };
    std::vector<DebugMarks> marks;
    for (BusCoupler* c : couplers_)
        marks.push_back({c->address(), c->controller().core().breakpoints(),
                         c->controller().core().reportingBreakpoints(), c->controller().controlStore().watches(),
                         c->controller().core().takeDebug()});
    couplers_.clear();
    lineCard_ = nullptr;
    channel_->detachAll();
    if (!cfg_.standardCspAttachments() || family_.model != "5362") return;

    // The fixed disks follow the disk volume's size (section 18.6), as the
    // native CSP's unit definition table does (docs/machine-models.md): a
    // 60 MB volume is one 60 MB drive, disk A, and a 120 MB volume two, disk A
    // on its first half and disk B on its second.  Those drives are devices 1
    // and 2 of data storage attachment 2 at A0, and attachment 1 at B0 keeps
    // the diskette.  Any other volume, or none, is the 30 MB drive, device 1
    // at B0.  Each drive reads and writes the volume, when there is one, as
    // its attach mode allows; what the volume does not take stays in the
    // drive's store, which lives as long as the machine (section 18.6).
    storage::DiskBackend* volume = media_ != nullptr ? &media_->disk() : nullptr;
    const int sixtyMegabyteDrives = fixedDiskDrives(volume);
    auto dsa = std::make_unique<DataStorageAttachment>(0xB0);
    if (media_ != nullptr) {
        devices::DisketteDrive* drive = &media_->diskette;
        dsa->addDevice(DataStorageAttachment::kDisketteDevice, [drive](StorageDataPath& path) {
            return std::make_unique<Dlc6Diskette>(path, drive);
        });
    }
    // The 6157 tape, device 2 at B0 (section 18.7), when the machine has a
    // tape drive (`attach tape0`); the cartridge in it may come and go.  The
    // 6157 is a feature only of a 5362 with 60 MB or more of disk (the
    // maintenance manuals' card table); a 30 MB machine with a tape was
    // never built, and the setup's tape test halts on it (its unguarded I/O
    // to A0, which only the larger machine has).  So the 30 MB machine
    // leaves the adapter out and says why, once.
    if (media_ != nullptr && cfg_.tape && sixtyMegabyteDrives == 0) {
        if (!tapeNoteShown_)
            host::print("note: this 30 MB 5362 has no tape adapter; the 6157 needs a 60 MB disk0 "
                       "(create disk0 <file> 60M)\n");
        tapeNoteShown_ = true;
    } else if (media_ != nullptr && cfg_.tape) {
        devices::TapeDrive* tape = &media_->tape;
        dsa->addDevice(Tape6157::kDevice, [tape](StorageDataPath& path) {
            return std::make_unique<Tape6157>(path, tape);
        });
    }
    std::unique_ptr<DataStorageAttachment> dsa2;
    if (sixtyMegabyteDrives == 0) {
        FixedDiskStore* store = &fixedDiskStores_[{0xB0, 1}];
        dsa->addDevice(1, [volume, store](StorageDataPath& path) {
            return std::make_unique<Disk21edAdapter>(path, volume, FixedDiskCapacity::kThirtyMegabytes, 0, store);
        });
    } else {
        dsa2 = std::make_unique<DataStorageAttachment>(0xA0);
        for (int unit = 1; unit <= sixtyMegabyteDrives; ++unit) {
            const long long first = (unit - 1) * controlstorage::GuestLowStorage::kSixtyMegabyteSectors;
            FixedDiskStore* store = &fixedDiskStores_[{0xA0, unit}];
            dsa2->addDevice(unit, [volume, first, store](StorageDataPath& path) {
                return std::make_unique<Disk21edAdapter>(path, volume, FixedDiskCapacity::kSixtyMegabytes, first,
                                                         store);
            });
        }
    }
    // `trace disk`: the cards' commands, transfers and the diskette's bytes.
    for (DataStorageAttachment* card : {dsa.get(), dsa2.get()}) {
        if (card == nullptr) continue;
        card->setEventLog([this] { return trace_.on(monitor::TraceDisk); },
                          [this](const std::string& text) { trace_.diskIo("{} [{}]", text, state_.instructions); });
    }
    channel_->attach(std::move(dsa));
    if (dsa2) channel_->attach(std::move(dsa2));

    // The work station controller (section 18.2).
    BusCouplerHost host;
    host.state = &state_;
    host.controlStore = &cs_;
    host.family = &family_;
    host.mainStorage = bridge_.get();
    host.cycleSteal = bridge_.get();
    host.clock = control_.get();
    host.machineCheck = [this](uint8_t peb) { core_->machineCheck(peb); };
    host.settle = [this] { core_->settle(); };
    auto coupler = std::make_unique<BusCoupler>(0xC0, host, &cabling_);
    CspCore& controllerCore = coupler->controller().core();
    controllerCore.setSkipWaiting(skipWaiting_);
    wireDebug(controllerCore, fmt::format("{:02x}", coupler->address()));
    for (DebugMarks& m : marks)
        if (m.address == coupler->address()) {
            for (const auto& [at, name] : m.breakpoints)
                controllerCore.setBreakpoint(at, name, m.reporting.count(at) != 0);
            for (const auto& [first, last] : m.watches) coupler->controller().controlStore().addWatch(first, last);
            if (m.debug) controllerCore.adoptDebug(std::move(m.debug));
        }
    couplers_.push_back(coupler.get());
    channel_->attach(std::move(coupler));

    // The communications line card, SLCA-E (section 18.12), a feature.  Its
    // modem is there when the machine has a line 1.
    if (!cfg_.cspLineCard()) return;
    auto card = std::make_unique<LineCard>(
        LineCard::kSlcaEAddress, cfg_.findCommLine(1) != nullptr ? std::make_unique<devices::SdlcLine>() : nullptr);
    card->setEventLog([this] { return trace_.on(monitor::TraceComm); },
                      [this](const std::string& text) { trace_.comm("{} [{}]", text, state_.instructions); });
    if (card->line() != nullptr && lineFarEnd_) card->line()->setFarEnd(lineFarEnd_());
    lineCard_ = card.get();
    channel_->attach(std::move(card));
}

void MicrocodeControlProcessor::setLineFarEnd(std::function<std::unique_ptr<devices::SdlcFarEnd>()> make)
{
    lineFarEnd_ = std::move(make);
    if (lineCard_ != nullptr && lineCard_->line() != nullptr)
        lineCard_->line()->setFarEnd(lineFarEnd_ ? lineFarEnd_() : nullptr);
}

// The 5362's 60 MB drives a disk volume of `volumeSectors` makes: one for a
// 60 MB volume, two for a 120 MB one, none (the 30 MB drive) otherwise.
int MicrocodeControlProcessor::fixedDiskDrives(const storage::DiskBackend* volume)
{
    if (volume == nullptr) return 0;
    const long long sectors = volume->sectorCount();
    if (controlstorage::GuestLowStorage::isSixtyMegabyteDisk(sectors)) return 1;
    if (sectors == 2 * controlstorage::GuestLowStorage::kSixtyMegabyteSectors) return 2;
    return 0;
}

// The panel's IPL selection.  An IPL from diskette is the IPL status byte's
// bit 20, which sends the ROS down its diskette path (B-09, ROS step 4-5:
// the probe takes C0B0, device 6 at B0).  INFERRED from the research's runs.
// The status byte carries the run function's IPL type: 00 for function 1
// (IPL), 10 for function 2 (Reload), 20 for function 3 (IPL diagnostic
// diskette), as the control panel card's firmware sets it (section 18.8).
// `set machine ipl-source diskette` is function 3 whatever the panel shows.
// The IPL option is what the person keyed (`set machine ipl-option`); the
// ROS senses it as processor sense 9 (high byte) and 5 (low byte).
uint8_t MicrocodeControlProcessor::iplStatusFor(uint8_t panelFunction)
{
    if (panelFunction == 0x3) return 0x20;
    if (panelFunction == 0x2) return 0x10;
    return 0x00;
}

void MicrocodeControlProcessor::configurePanel()
{
    panel_->setIplStatusByte(iplStatusFor(operatorPanel_.function()));
    // The option keyed for this Load, else the machine's.
    panel_->setIplOption(std::exchange(loadOption_, std::nullopt).value_or(static_cast<uint16_t>(cfg_.iplOption)));
}

std::string MicrocodeControlProcessor::modelName() const { return "microcode"; }

void MicrocodeControlProcessor::powerOnReset(const std::function<void()>& clearScheduledEvents)
{
    msp_->reset();
    bridge_->resetMsp();
    clearScheduledEvents();
    // The panel's run function at the moment of the IPL picks the IPL type.
    configurePanel();
    // Power-on only: on the hardware nothing follows but the CSP running,
    // which is the run loop's work.  So `ipl pause` stops before the CSP's
    // first instruction, and `step` and `start` run it.
    bringUpControlProcessor();
}

// Stage A.  The ROS is found the way `show firmware` finds it, without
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
    mspDue_ = false;
    quantumRan_ = 0;
    // The cards come up in their power-on state with the CSP.
    configureAttachments();
    Bootstrap::powerOn(cs_, family_, ros);
    bridge_->resetMsp();
    core_->reset();
    powerOnPanelCard(ros.words);
}

// The 5362's panel card, when the user has its program (2462239.bin): it
// powers on with the machine and runs its self test, which resets the CSP
// and exercises the service interface.  Then the IPL is done
// as an operator does it: the switch at Service, the IPL function selected
// (1, or 3 for the diagnostic diskette), the IPL option keyed on the Input
// keys, Start Function.  The card's program loads the ROS into control
// storage and starts the CSP, and from then on answers the CSP's panel
// senses with that IPL function and option.  Last the switch goes where
// the panel's key is set (Normal unless `set panel key` said otherwise).
void MicrocodeControlProcessor::powerOnPanelCard(const std::vector<uint16_t>& rosWords)
{
    card_.reset();
    panel_->attachCard(nullptr);
    const firmware::RosImage* image = firmware::findPanelImage(family_.firmwareModel);
    if (image == nullptr) return;
    const firmware::FirmwareLocator locator(firmwareFolder());
    const auto configured = cfg_.firmwarePaths.find(image->item);
    if (configured != cfg_.firmwarePaths.end() && configured->second == "none") return;
    const firmware::RosLookup found =
        locator.locate(*image, configured == cfg_.firmwarePaths.end() ? std::string() : configured->second);
    if (!found.found()) return;   // optional: the panel's functions are modelled instead
    const firmware::RosLoad program = firmware::FirmwareLocator::load(found);
    std::vector<uint8_t> programBytes, rosBytes;
    for (uint16_t w : program.words) {
        programBytes.push_back(static_cast<uint8_t>(w >> 8));
        programBytes.push_back(static_cast<uint8_t>(w));
    }
    for (uint16_t w : rosWords) {
        rosBytes.push_back(static_cast<uint8_t>(w >> 8));
        rosBytes.push_back(static_cast<uint8_t>(w));
    }
    cardHost_ = std::make_unique<CardHost>(state_, cs_, *core_, *control_, *bridge_);
    card_ = std::make_unique<PanelCard>(*cardHost_, std::move(programBytes), std::move(rosBytes));
    card_->powerOn(true);

    // The panel's selected run function (2 Reload, 3 diagnostic diskette),
    // as an operator would leave it, `ipl-source` having set it when the
    // machine was built; else function 1.
    const int selected = operatorPanel_.function();
    const int function = selected >= 0x1 && selected <= 0x3 ? selected : 0x1;
    card_->selectFunction(function);
    card_->keyDigits(panel_->iplOption());
    card_->press(PanelCard::StartFunction);
    // At Normal the card's program clears the Input digits, and with them
    // the option the ROS reads (senses 5 and 9 then answer 00).  So the
    // switch goes to Normal only when that loses nothing; an IPL with an
    // option leaves it at Service, as an operator keying one would.
    if (operatorPanel_.key() == OperatorPanel::Key::Normal && panel_->iplOption() == 0) card_->setServiceSwitch(false);
    else operatorPanel_.setKey(OperatorPanel::Key::Service);
    operatorPanel_.setFunction(static_cast<uint8_t>(function));
    panel_->attachCard(card_.get());
}

void MicrocodeControlProcessor::panelCardAfterRun()
{
    if (!card_) return;
    int breakAt = -1;
    if (state_.stop == CspStop::Breakpoint) {
        const uint16_t mar = core_->registers().marValue();
        if (card_->addressCompare() == mar) {
            // The card's address compare stop: the CSP is held, as the panel
            // holds it, rather than at a monitor breakpoint.
            breakAt = mar;
            state_.stop = CspStop::Wait;
            state_.stopAddress = mar;
            state_.stopDetail = fmt::format("address compare stop at {:04X} (control panel)", mar);
        }
    }
    card_->cspStopped(breakAt, state_.stop == CspStop::ProcessorCheckHalt);
    if (state_.stop == CspStop::None) card_->cspRunning();
}

void MicrocodeControlProcessor::iplMainProcessor() { runLoop(kIplInstructionCap, true); }

void MicrocodeControlProcessor::controlStorageTerminate() {}
bool MicrocodeControlProcessor::powerOffRequested() const
{
    return state_.stop == CspStop::PowerOff || (card_ && card_->powerOffRequested());
}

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
MspEventOutcome MicrocodeControlProcessor::onHardwareStop(MspStopCause cause)
{
    if (!mspConditions_.empty()) checkMspConditions(cause);
    return MspEventOutcome::Level5Pending;
}

// ---- the MSP's event breakpoints ---------------------------------------------------

namespace {

const char* mspStopName(MspStopCause cause)
{
    switch (cause) {
    case MspStopCause::SupervisorCall: return "SVC";
    case MspStopCause::ExtendedControlStore: return "F5";
    case MspStopCause::InvalidInstruction: return "invalid instruction";
    case MspStopCause::StorageException: return "storage exception";
    case MspStopCause::AddressCompare: return "address compare";
    case MspStopCause::SoftStop: return "soft stop";
    case MspStopCause::StepStop: return "step stop";
    case MspStopCause::Reset: return "reset";
    case MspStopCause::RegisterParity:
    case MspStopCause::RegisterDataParity: return "register parity";
    case MspStopCause::None: break;
    }
    return "stop";
}

}  // namespace

std::string MicrocodeControlProcessor::MspCondition::text() const
{
    std::string t = !svcOnly ? std::string("stop") : r < 0 ? std::string("svc") : fmt::format("svc {:02X}", r);
    return report ? t + " report" : t;
}

void MicrocodeControlProcessor::addMspCondition(const MspCondition& c)
{
    for (MspCondition& have : mspConditions_)
        if (have.svcOnly == c.svcOnly && have.r == c.r) {
            have.report = c.report;
            return;
        }
    mspConditions_.push_back(c);
}

std::size_t MicrocodeControlProcessor::clearMspConditions()
{
    const std::size_t n = mspConditions_.size();
    mspConditions_.clear();
    return n;
}

void MicrocodeControlProcessor::checkMspConditions(MspStopCause cause)
{
    const MspHardwareControl* hw = msp_->hardware();
    if (hw == nullptr) return;
    const MspEventLatch& latch = hw->latch();
    for (const MspCondition& c : mspConditions_) {
        if (c.svcOnly && (cause != MspStopCause::SupervisorCall || (c.r >= 0 && latch.r != c.r))) continue;
        const std::string what =
            fmt::format("break cpu {}: {} at {:04X} (op {:02X} Q {:02X} R {:02X})", c.text(), mspStopName(cause),
                        latch.instructionIar, latch.op, latch.q, latch.r);
        if (c.report) {
            host::print("{}, {} MSP instructions, {}\n", what, msp_->instructionsExecuted(), statusText());
        } else if (state_.stop == CspStop::None) {
            core_->stopForBreakpoint(what);
            return;
        }
    }
}

// ---- the run loop ----------------------------------------------------------------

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

void MicrocodeControlProcessor::ControllerTracerSink::instruction(const CspTraceRecord& record)
{
    tracer.cspC0("{}", CspTraceFile::format(record));
}

std::vector<CspProcessorView> MicrocodeControlProcessor::processors()
{
    std::vector<CspProcessorView> out;
    CspProcessorView v;
    v.name = "CSP";
    v.space = "cs";
    v.state = &state_;
    v.controlStore = &cs_;
    v.core = core_.get();
    v.family = &family_;
    v.channel = channel_.get();
    out.push_back(v);
    for (BusCoupler* c : couplers_) {
        CspProcessorView w;
        w.selector = fmt::format("{:02x}", c->address());
        w.name = fmt::format("CSP/I {:02X}", c->address());
        w.space = "cs:" + w.selector;
        w.state = &c->controller().state();
        w.controlStore = &c->controller().controlStore();
        w.core = &c->controller().core();
        w.family = &c->controller().family();
        w.coupler = c;
        w.channel = &c->controller().channel();
        out.push_back(w);
    }
    return out;
}

bool MicrocodeControlProcessor::processor(const std::string& selector, CspProcessorView& out)
{
    for (const CspProcessorView& v : processors())
        if (v.selector == selector) {
            out = v;
            return true;
        }
    return false;
}

std::string MicrocodeControlProcessor::controllerStatusText(BusCoupler& coupler)
{
    ControllerProcessor& p = coupler.controller();
    const CspState& s = p.state();
    return fmt::format("CSP/I {:02X}: {} instructions, level {}, MAR {:04X}, {}", coupler.address(), s.instructions,
                       CspTraceFile::levelChar(s.level), p.core().registers().marValue(), p.runText());
}

void MicrocodeControlProcessor::wireDebug(CspCore& core, const std::string& selector)
{
    core.spaceName = selector.empty() ? "cs" : "cs:" + selector;
    core.processorName = selector.empty() ? "csp" : "csp:" + selector;
    core.onReport = [](const std::string& line) { host::print("{}\n", line); };
    core.onIoTrace = [this](const std::string& line) { trace_.io("{}", line); };
}

void MicrocodeControlProcessor::followDebug(CspCore& core, bool history, bool io)
{
    const CspDebug* d = core.debugState();
    const bool hadHistory = d != nullptr && d->historyOn();
    const bool hadIo = d != nullptr && d->ioTrace();
    if (hadHistory == history && hadIo == io) return;
    core.debug().setHistory(history);
    core.debug().setIoTrace(io);
    core.debugChanged();
}

bool MicrocodeControlProcessor::controllerDebugStop()
{
    for (BusCoupler* c : couplers_) {
        ControllerProcessor& p = c->controller();
        if (!p.core().atDebugStop()) continue;
        core_->stopForBreakpoint(fmt::format("CSP/I {:02X} {}", c->address(), p.state().stopDetail));
        return true;
    }
    return false;
}

void MicrocodeControlProcessor::askCards()
{
    channel_->askAll();
    for (BusCoupler* c : couplers_) c->askAll();
}

uint64_t MicrocodeControlProcessor::run(uint64_t cspInstructions)
{
    // `trace csp`: one line per CSP instruction (CspTrace.h has the format).
    // Checked once per slice, so turning it on or off takes effect at the
    // run loop's next slice.  Only the tracer's own sink is switched: a sink
    // a caller set on the core itself (a test's trace file) stays.
    auto follow = [](CspCore& core, CspTraceSink* tracerSink, bool on) {
        if (on) core.setTraceSink(tracerSink);
        else if (core.traceSink() == tracerSink) core.setTraceSink(nullptr);
    };
    follow(*core_, &tracerSink_, trace_.on(monitor::TraceCsp));
    for (BusCoupler* c : couplers_) follow(c->controller().core(), &controllerSink_, trace_.on(monitor::TraceCspC0));
    // `trace history` and `trace io` (section 17.6), the same way: the
    // cores' debug state follows the tracer's flags once per slice.
    const bool history = trace_.on(monitor::TraceHistory);
    const bool io = trace_.on(monitor::TraceIo);
    followDebug(*core_, history, io);
    for (BusCoupler* c : couplers_) followDebug(c->controller().core(), history, io);
    const uint64_t ran = runLoop(cspInstructions, false);
    panelCardAfterRun();
    return ran;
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
    for (BusCoupler* c : couplers_) c->controller().core().resume();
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

// `trace src`: a line for each system reference code that stays up for
// kSrcHoldInstructions, or that the CSP stops with.  Programs flip through
// codes faster than a panel could be read.  The code is followed with the
// class off too, so turning it on shows no old change.
void MicrocodeControlProcessor::traceReferenceCode(bool stopped)
{
    const uint16_t src = core_->registers().src();
    if (src != lastSrc_) {
        lastSrc_ = src;
        m_.displaySrc(src);
        srcSince_ = state_.instructions;
    }
    if (src == shownSrc_ || (!stopped && state_.instructions - srcSince_ < kSrcHoldInstructions)) return;
    shownSrc_ = src;
    trace_.src("SRC {:04X} after {} CSP instructions", src, srcSince_);
}

void MicrocodeControlProcessor::setSkipWaiting(bool on)
{
    skipWaiting_ = on;
    core_->setSkipWaiting(on);
    for (BusCoupler* c : couplers_) c->controller().core().setSkipWaiting(on);
}

// Both processors of a 5362 wait most of the time.  While both sleep and the
// MSP has nothing for the CSP, the steps up to the next event of a card or a
// timer do nothing, and pass together.  An MSP that runs has its instruction
// after each quantum.
uint64_t MicrocodeControlProcessor::quietSteps(uint64_t instructionsLeft, bool mspRuns) const
{
    if (!core_->asleep() || bridge_->synchronisationPending() || bridge_->levelFiveOffered()) return 0;
    if (!mspRuns) return bridge_->mspRunning() ? 0 : core_->quietSteps(instructionsLeft);
    if (quantumRan_ >= kCspPerMspInstruction) return 0;
    return core_->quietSteps(std::min<uint64_t>(instructionsLeft, kCspPerMspInstruction - quantumRan_));
}

uint64_t MicrocodeControlProcessor::runLoop(uint64_t limit, bool untilMspStarts)
{
    // The quantum and an MSP instruction due after it outlive the call: a
    // run ends right after its last CSP instruction, and the next run goes
    // on from there.  So `step a` then `step b` runs the same instructions,
    // CSP and MSP, in the same order, as `step a+b`, and the monitor's
    // slices do not show in the guest's timing.  `limit` and the count
    // returned are CSP instructions as the core counts them: a prefix and
    // the instruction it modifies are two, and run as one step that a run
    // never splits, so a run can end one past its limit.  The quantum
    // counts steps, as the CSP's clock does.
    const uint64_t start = state_.instructions;
    uint64_t ran = 0;
    uint64_t awake = 0;   // steps
    mspLastRun_ = 0;
    lastRunWaited_ = false;
    lastRunCspOnly_ = false;
    askCards();
    // The processors sleep only in here: whatever looks at them or changes
    // them between runs finds them awake and up to date.
    struct Skipping {
        Channel& channel;
        std::vector<CspCore*> cores;
        ~Skipping()
        {
            channel.bringUpCards();
            for (CspCore* c : cores) c->stopSkipping();
        }
    } skipping{*channel_, {}};
    skipping.cores.push_back(core_.get());
    for (BusCoupler* c : couplers_) skipping.cores.push_back(&c->controller().core());
    for (CspCore* c : skipping.cores) c->startSkipping();
    while (ran < limit) {
        if (mspStepFirst_) {
            // Resuming from an MSP breakpoint: the MSP's instruction there.
            mspStepFirst_ = false;
            mspDue_ = false;
            if (bridge_->mspRunning() && !bridge_->mspHeld() && !stepMsp()) break;
        } else if (mspDue_) {
            mspDue_ = false;
            if (!stepMsp()) break;
        }
        if (untilMspStarts && bridge_->mspRunning()) break;
        const bool mspRuns = bridge_->mspRunning() && !bridge_->mspHeld();
        if (quantumRan_ == 0) bridge_->takeSynchronisation();
        bool cspStopped = false;
        bool quantumEnds = false;
        while (ran < limit) {
            bridge_->sampleLevelFive();
            // A change of a level's request, the 8-ms timer's included, is a
            // point where the CSP and the MSP synchronise.
            const unsigned requests = state_.levelRequests();
            const uint64_t quiet = quietSteps(limit - ran, mspRuns);
            if (quiet > 1) core_->passSteps(quiet);
            const bool stepped = quiet > 1 || core_->step();
            ran = state_.instructions - start;
            if (!stepped) {
                cspStopped = true;
                break;
            }
            if (!core_->asleep()) ++awake;
            traceReferenceCode(false);
            quantumRan_ += quiet > 1 ? quiet : 1;
            bool controllerStopped = false;
            for (BusCoupler* c : couplers_) controllerStopped |= c->controller().state().stop != CspStop::None;
            if (controllerStopped && controllerDebugStop()) {
                cspStopped = true;
                break;
            }
            quantumEnds = bridge_->takeSynchronisation() || state_.levelRequests() != requests ||
                          (mspRuns ? quantumRan_ >= kCspPerMspInstruction : bridge_->mspRunning());
            if (quantumEnds) break;
        }
        if (cspStopped) {
            traceReferenceCode(true);
            break;
        }
        if (quantumEnds) {
            quantumRan_ = 0;
            mspDue_ = mspRuns;
        }
    }
    const auto& cards = channel_->attachments();
    const bool alone = ran != 0 && mspLastRun_ == 0 && !bridge_->mspRunning() && state_.stop == CspStop::None &&
                       std::none_of(cards.begin(), cards.end(), [](const auto& c) { return c->working(); });
    lastRunWaited_ = alone && awake <= ran / 4;
    lastRunCspOnly_ = alone && !lastRunWaited_;
    return ran;
}

}  // namespace sim36::processors::microcode
