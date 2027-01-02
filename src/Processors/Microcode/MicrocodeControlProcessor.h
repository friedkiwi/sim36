// The microcode control storage processor: a CSP that runs IBM's own CSP
// microcode (the IPL ROS, then what it loads from disk or diskette) instead
// of answering the MSP's supervisor calls in native code.  It owns the MSP,
// as the native model does, but meets it at the hardware level: register
// space, run controls, level 5, main storage through the PACT CSP register.
//
// Selected with `csp_type microcode` on a model the family switch supports.
// The user supplies the model's IPL ROS (docs/firmware.md); without it the
// machine cannot power on, and says so.
#pragma once

#include <cstdint>
#include <functional>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Processors/IControlProcessor.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/MspServiceHost.h"
#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/Microcode/BusCoupler.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/MspBridge.h"
#include "Processors/Microcode/OperatorPanel.h"
#include "Processors/Microcode/PanelCard.h"
#include "Processors/Microcode/ServiceProcessor.h"
#include "Processors/Microcode/TwinaxStation.h"

namespace sim36::configuration { class EmulatorConfig; }
namespace sim36::devices { class MediaSet; }
namespace sim36::machine { class MachineState; }
namespace sim36::monitor { class Tracer; }
namespace sim36::storage { class DiskBackend; }

namespace sim36::processors::microcode {

// One processor of the machine as the monitor's CSP commands address it:
// the CSP itself (CSP/S, the `cs` and `csp` forms) or a controller
// processor (CSP/I) behind a bus coupler (`cs:c0`, `csp:c0`).
struct CspProcessorView {
    std::string selector;   // "" for the CSP/S, else the coupler's address, "c0"
    std::string name;       // "CSP", "CSP/I C0"
    std::string space;      // "cs", "cs:c0"
    CspState* state = nullptr;
    ControlStore* controlStore = nullptr;
    CspCore* core = nullptr;
    const CspFamily* family = nullptr;
    BusCoupler* coupler = nullptr;   // the CSP/I's coupler; null for the CSP/S
    Channel* channel = nullptr;      // the processor's own channel
};

class MicrocodeControlProcessor final : public IControlProcessor, public MspServiceHost {
public:
    // `media`: the machine's drives, which the channel's attachments use;
    // null for a machine with none (a test of the CSP alone).
    MicrocodeControlProcessor(machine::MachineState& m, const configuration::EmulatorConfig& cfg,
                              monitor::Tracer& trace, devices::MediaSet* media = nullptr);
    ~MicrocodeControlProcessor() override;
    MicrocodeControlProcessor(const MicrocodeControlProcessor&) = delete;
    MicrocodeControlProcessor& operator=(const MicrocodeControlProcessor&) = delete;

    // ---- IControlProcessor ------------------------------------------------
    std::string modelName() const override;
    configuration::CspKind kind() const override { return configuration::CspKind::Microcode; }
    MainStorageProcessor& mainStorage() override { return *msp_; }
    // Stage A: control storage cleared, the ROS loaded, the CSP reset.
    void bringUpControlProcessor() override;
    // Stage B has no host action on the hardware: the microcode starts the
    // MSP itself.  Power-on does not call it; the run loop runs the CSP.  For
    // a caller that wants the old two-stage shape it runs the CSP until the
    // MSP starts, the CSP stops, or kIplInstructionCap instructions have run.
    void iplMainProcessor() override;
    // One line for the monitor: instructions run, level, SRC, and the stop.
    std::string statusText();
    // The power-on order of the hardware: the MSP held stopped (a plain MSP
    // reset leaves it running), the scheduler cleared, stage A.  Nothing runs.
    void powerOnReset(const std::function<void()>& clearScheduledEvents) override;
    void controlStorageTerminate() override;
    bool powerOffRequested() const override;

    // ---- MspServiceHost ---------------------------------------------------
    // The MSP takes its hardware path for every event; these answer the
    // native-model questions with the hardware's answer.
    controlstorage::DispatchClass classify(uint8_t rByte) const override;
    bool svc(controlstorage::SvcRequest& req) override;
    std::string lastRefusal() const override;
    bool raiseStorageProtection(uint16_t logical, bool forWrite, StorageExceptionCause cause) override;
    bool consumeInvalidOpcodeCheck(uint16_t resumeIar) override;
    bool extendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar) override;
    MspEventOutcome onSupervisorCall(controlstorage::SvcRequest& req) override;
    MspEventOutcome onStorageException(uint16_t logical, bool forWrite, StorageExceptionCause cause) override;
    MspEventOutcome onInvalidInstruction(uint16_t resumeIar) override;
    MspEventOutcome onExtendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar) override;
    MspEventOutcome onHardwareStop(MspStopCause cause) override;

    // ---- the run loop -----------------------------------------------------
    // Run the CSP and, while it is started, the MSP, interleaved on one
    // guest clock, for up to `cspInstructions` CSP instructions.  Returns
    // how many ran; fewer when the CSP stopped.
    uint64_t run(uint64_t cspInstructions);
    // ---- checkpoints (docs/hardware-csp.md section 10) ---------------------
    // The machine's whole volatile state as one record: main storage and
    // the MSP, the CSP and its control storage, every card on the channel
    // with its drives' stores and the diskette's written records, the
    // controller processor, the twinax adapter and the display stations.
    // Throws std::runtime_error, saying why, when the machine is at a point
    // that cannot be written down (a twinax chain in flight, the MSP at a
    // breakpoint) or has a part that has no checkpoint yet.
    std::vector<uint8_t> saveCheckpoint();
    // Power on, then put the record's state in place.  Throws
    // std::runtime_error when the record does not fit this machine.
    void restoreCheckpoint(const std::vector<uint8_t>& record);
    // ---- the MSP's event breakpoints (`break cpu svc|stop`, section 17.6)
    // Checked when the MSP stops itself and requests level 5: `svc` an SVC
    // (with R byte `r`, or any R when r < 0), `stop` any self-stop.  The
    // CSP stops before its next instruction, or with `report` a line is
    // printed and both run on.
    struct MspCondition {
        bool svcOnly = false;
        int r = -1;
        bool report = false;
        std::string text() const;
    };
    void addMspCondition(const MspCondition& c);
    std::size_t clearMspConditions();
    const std::vector<MspCondition>& mspConditions() const { return mspConditions_; }

    // Go on from a breakpoint or a watchpoint stop at the next run(): the
    // CSP passes its own (CspCore::resume), and an MSP stopped at one of its
    // breakpoints is let go again, the instruction there next, as the CSP
    // had it running.  Nothing for any other stop.
    void resume();

    // CSP instructions per MSP instruction while both run: the ratio of
    // their cycle rates, 4 MHz to 1 MHz (spec 00 section 5).
    static constexpr int kCspPerMspInstruction = 4;
    // How far stage B runs the CSP looking for the MSP's first start.
    static constexpr uint64_t kIplInstructionCap = 32'000'000;
    // Whether the processors sleep through the loops in which they only wait
    // (CspCore::startSkipping).  The guest cannot tell; off is for comparing
    // the two.
    void setSkipWaiting(bool on);
    // Whether the last run() only waited: the MSP stood still, the CSP slept
    // but for its timer, and no card had work.  Never while every instruction
    // runs (setSkipWaiting, a trace, a breakpoint).
    bool lastRunWaited() const { return lastRunWaited_; }
    // Whether the CSP was awake for longer in it, but alone: the MSP stood
    // still and no card had work.
    bool lastRunCspOnly() const { return lastRunCspOnly_; }
    // How many MSP instructions the last run() executed.
    uint64_t mspInstructionsLastRun() const { return mspLastRun_; }

    CspState& state() { return state_; }
    const CspFamily& family() const { return family_; }
    ControlStore& controlStore() { return cs_; }
    CspCore& core() { return *core_; }
    MspBridge& bridge() { return *bridge_; }
    Channel& channel() { return *channel_; }
    // The bus couplers on the channel (the work station controller at C0).
    const std::vector<BusCoupler*>& busCouplers() const { return couplers_; }
    // The twinax cables of the work station controller at C0: the machine
    // plugs its stations in (the console at port 0, address 0), and the
    // twinax adapter looks them up here.
    TwinaxCabling& twinaxCabling() { return cabling_; }
    // What is at the far end of the line card's line (line 1), made anew at
    // each power-on; null for nothing connected.
    void setLineFarEnd(std::function<std::unique_ptr<devices::SdlcFarEnd>()> make);
    // The communications line card, or null when the machine has none.
    const LineCard* lineCard() const { return lineCard_; }
    // The CSP/S first, then each controller processor.
    std::vector<CspProcessorView> processors();
    // The processor a selector names ("" the CSP/S, "c0"), or false.
    bool processor(const std::string& selector, CspProcessorView& out);
    // A status line like statusText() for a controller processor.
    static std::string controllerStatusText(BusCoupler& coupler);
    PanelServiceProcessor& panel() { return *panel_; }
    // The operator/CE control panel as the built-in debugger (section 18.9):
    // its mode selector, security key, hex entry and the keys.  The monitor's
    // `panel` commands drive it; its state lives with the machine.
    // The IPL status byte (processor sense 7) for an IPL from diskette or
    // the panel's run function (section 18.8).
    static uint8_t iplStatusFor(uint8_t panelFunction);
    OperatorPanel& operatorPanel() { return operatorPanel_; }
    // The IPL option of the next reset only, in place of the machine's.
    void setLoadOption(uint16_t option) { loadOption_ = option; }
    // The control-panel interface card running its own program (section
    // 18.10), when the panel program file was found at power-on; null
    // otherwise, and the panel's functions are then modelled (OperatorPanel).
    PanelCard* panelCard() { return card_.get(); }

private:
    uint64_t runLoop(uint64_t limit, bool untilMspStarts);
    // How many of the next steps the run loop can pass in one.
    uint64_t quietSteps(uint64_t instructionsLeft, bool mspRuns) const;
    void traceReferenceCode(bool stopped);
    void checkpoint(CspArchive& a);
    // The configured machine's cards on the channel and the panel's IPL
    // selection (docs/hardware-csp.md section 18.1).
    void configureAttachments();
    void configurePanel();
    // Power the panel card on, when its program is there: self test, then
    // the configured IPL done the way an operator does it on the panel.
    void powerOnPanelCard(const std::vector<uint16_t>& rosWords);
    // After the run loop stopped: what the card must see.
    void panelCardAfterRun();

public:
    // How many 60 MB drives the 5362's fixed disk is for a disk volume: 1
    // for a 60 MB volume, 2 for a 120 MB one, else 0, the 30 MB drive
    // (docs/hardware-csp.md section 18.6).
    static int fixedDiskDrives(const storage::DiskBackend* volume);

    // The 21ED drives' writes since power-on, by card and device, read-only
    // (`show disk0 map`, `show snapshot <file> disk`).
    const std::map<std::pair<uint8_t, int>, FixedDiskStore>& fixedDiskStores() const { return fixedDiskStores_; }

private:
    bool stepMsp();

    machine::MachineState& m_;
    const configuration::EmulatorConfig& cfg_;
    monitor::Tracer& trace_;
    devices::MediaSet* media_;
    CspFamily family_;
    CspState state_;
    ControlStore cs_;
    std::unique_ptr<MainStorageProcessor> msp_;
    std::unique_ptr<MspBridge> bridge_;
    std::unique_ptr<PanelServiceProcessor> panel_;
    OperatorPanel operatorPanel_;
    std::optional<uint16_t> loadOption_;
    std::unique_ptr<PanelCardHost> cardHost_;
    std::unique_ptr<PanelCard> card_;
    std::unique_ptr<Channel> channel_;
    std::unique_ptr<CspProcessorControl> control_;
    std::unique_ptr<CspCore> core_;
    // Writes CSP instruction records to the machine's tracer (`trace csp`).
    struct TracerSink final : CspTraceSink {
        explicit TracerSink(monitor::Tracer& t) : tracer(t) {}
        void instruction(const CspTraceRecord& record) override;
        monitor::Tracer& tracer;
    };
    TracerSink tracerSink_{trace_};
    // For `trace src`, not guest state: the reference code now, the
    // instruction count when it was set, and the code shown last.
    static constexpr uint64_t kSrcHoldInstructions = 100'000;
    uint16_t lastSrc_ = 0;
    uint64_t srcSince_ = 0;
    uint16_t shownSrc_ = 0;
    // The CSP/I's records, under `trace csp:c0`.
    struct ControllerTracerSink final : CspTraceSink {
        explicit ControllerTracerSink(monitor::Tracer& t) : tracer(t) {}
        void instruction(const CspTraceRecord& record) override;
        monitor::Tracer& tracer;
    };
    ControllerTracerSink controllerSink_{trace_};
    TwinaxCabling cabling_;
    std::function<std::unique_ptr<devices::SdlcFarEnd>()> lineFarEnd_;
    LineCard* lineCard_ = nullptr;        // owned by the channel
    std::vector<BusCoupler*> couplers_;   // owned by the channel
    // Each fixed disk's store, by card address and device: it outlives the
    // attachments, which each power-on builds again (section 18.6).
    std::map<std::pair<uint8_t, int>, FixedDiskStore> fixedDiskStores_;
    // The 30 MB machine's note that it leaves the tape adapter out, shown once.
    bool tapeNoteShown_ = false;
    // The report and `trace io` lines of a core, and its names in them.
    void wireDebug(CspCore& core, const std::string& selector);
    // `trace history` and `trace io` on a core, from the tracer's flags.
    static void followDebug(CspCore& core, bool history, bool io);
    // A controller processor stopped at a breakpoint: stop the run loop too.
    bool controllerDebugStop();
    // Ask every card at the next step: between runs the host may have
    // changed what they see (media, a line's far end, a monitor command).
    void askCards();
    bool skipWaiting_ = true;
    uint64_t mspLastRun_ = 0;
    bool lastRunWaited_ = false;
    bool lastRunCspOnly_ = false;
    std::vector<MspCondition> mspConditions_;
    void checkMspConditions(MspStopCause cause);
    // Resuming from an MSP breakpoint: the MSP's instruction comes before
    // the next CSP quantum, where the breakpoint had held it.
    bool mspStepFirst_ = false;
    // The MSP instruction that follows a finished quantum, when the run
    // ended right after the quantum's last CSP instruction: the next run
    // starts with it.
    bool mspDue_ = false;
    // CSP instructions run so far in the current quantum.
    uint64_t quantumRan_ = 0;
};

}  // namespace sim36::processors::microcode
