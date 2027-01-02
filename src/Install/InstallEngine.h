// The screen-driven step engine: runs a ReleaseDefinition's steps against
// the guest's console W1.
//
// The engine sees the machine only through InstallTarget, so the monitor
// drives a real machine with it and the unit tests drive a scripted fake.
// While a step waits it also
//   - answers volume requests: when W1 shows "Insert diskette: NN of MM" or
//     "Volume ID - X" / "Label - X" for a volume it has not just inserted, it
//     inserts that volume and presses Enter;
//   - presses the definition's responder keys;
//   - stops on a SYS-nnnn message the definition does not expect, on a
//     machine check, on the machine stopping when it should run, and on the
//     step's timeout, reporting the step, W1's text and a hint.
// While a microcode-CSP release's setup steps run, only the machine checks,
// stops and timeouts apply.  On that CSP a failure also names the SRC.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "Host/OperatorIo.h"
#include "Install/ReleaseDefinition.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::install {

struct ScreenField {
    int row = 0, col = 0, length = 0;
    // Keyboard entry bypassed (FFW x'20'): an input field the operator
    // cannot type into, such as CNFIGSSP's '*' and '&' indicator columns.
    bool bypass = false;
};

struct ScreenSnapshot {
    // 24 rows of 80 characters.  `visible` blanks non-display fields as a
    // display does; `all` keeps their text (labels are searched there,
    // because some panels write prompts with the non-display attribute).
    std::vector<std::string> visible;
    std::vector<std::string> all;
    std::vector<ScreenField> inputFields;
    int cursorRow = 1, cursorCol = 1;
    std::string visibleText() const;
    std::string allText() const;
};

struct MachineCondition {
    bool constructed = false;
    bool running = false;
    int checks = 0;              // machine checks recorded so far
    std::string lastCheck;       // the newest one's description
    std::string stopReason;
    // Microcode CSP only.  `src` is the system reference code, always four
    // upper-case hex digits ("0000" too); empty on a native CSP or with no
    // machine.  `cspStop` is why the CSP stopped itself; None while it runs,
    // on a native CSP, and after an operator's `stop`.
    std::string src;
    processors::microcode::CspStop cspStop = processors::microcode::CspStop::None;
};

class InstallTarget {
public:
    virtual ~InstallTarget() = default;
    virtual ScreenSnapshot screen() = 0;
    // Type into the input field covering (row, col); false when none does.
    virtual bool typeInto(int row, int col, const std::string& text) = 0;
    virtual void sendKey(const std::string& key) = 0;
    // Whether the guest waits for input on W1: its last record invited
    // input and no key has answered it since.  A key pressed otherwise is
    // type-ahead, which whatever reads next takes: a command the guest is
    // still busy with when the next one is typed can swallow it.
    // On the microcode CSP: the console's keyboard is not inhibited and no
    // key is still queued.  A repaint, such as a key's echo, is no invitation.
    virtual bool inputInvited() = 0;
    // W1's message-waiting light is on.
    virtual bool messageWaiting() { return false; }
    virtual void insertDiskette(const std::string& path) = 0;
    virtual void ejectDiskette() = 0;
    // Stop and release the machine and IPL it again from the fixed disk.
    // From then on the diskette drive is writable: SSP writes to the
    // licensed-program diskettes it reads.
    // On the microcode CSP the machine is not released: the drive is emptied
    // and made writable, then panelLoad(1, "0000").
    virtual void iplFromDisk() = 0;
    // Microcode CSP only; throws on another CSP.  Stops the machine if it
    // runs, turns the panel's key to service, sets `function` (1 IPL, 2
    // Reload, 3 IPL diagnostic diskette), keys `data` (four hex digits) and
    // presses Load.  On return the machine is reset in place and running.
    // The diskette and the drive's write protection stay as they are, and so
    // does the configured `ipl-option`.  Recorded machine checks may be
    // cleared: take a new baseline from condition().
    virtual void panelLoad(int function, const std::string& data) = 0;
    // Stop the machine: the operator powers it off after STOP SYSTEM.
    virtual void powerOff() = 0;
    virtual MachineCondition condition() = 0;
    // Monotonic seconds, and a pause; the fake console advances its clock.
    virtual double now() = 0;
    virtual void pause(int milliseconds) = 0;
    virtual void progress(const std::string& line) = 0;
    // Step `number` of `count` starts.  `text` is its progress line; empty
    // when the step belongs to the one before it.
    virtual void step(int /*number*/, int /*count*/, const std::string& /*text*/) {}
};

struct InstallFailure {
    bool failed = false;
    // The cancellation token was set: `failed` is false and only `step` is
    // filled in.  The machine is as the step left it.
    bool cancelled = false;
    std::string step;      // "step 7 of 15: wait for 'IPL SIGN ON'"
    std::string reason;
    std::string screen;    // W1's visible text when it failed
    std::string hint;
};

class InstallEngine {
public:
    // `volumes` maps each volume key of the definition to the flat image to
    // insert for it.
    InstallEngine(const ReleaseDefinition& definition, InstallTarget& target,
                  std::map<std::string, std::string> volumes);

    // Runs the steps, the success check and the shutdown.  The machine must
    // already be IPLing from the definition's IPL volume or, when the
    // definition has a CSP setup, from the setup's volume and option; the
    // setup's steps and the Reload then come first (see CspSetup), and all
    // steps are numbered in one count.
    InstallFailure run();
    // `autoinstall check`: on an installed system whose console shows the
    // IPL sign-on, answer it (the definition's signOn steps), then run the
    // success check, the licensed-program checks and the shutdown.
    InstallFailure runChecks();
    // The licensed programs whose installed messages W1 showed.
    std::vector<std::string> installedPrograms() const;
    // Report every key, typed field and volume answer as a progress line.
    void setVerbose(bool on) { verbose_ = on; }
    // Also run the definition's licensed-program checks (SEU, RPG, ...)
    // before the shutdown: `autoinstall --check`, which CI uses.
    // The declared damage the installation went past, one line each.
    const std::vector<std::string>& workarounds() const { return workarounds_; }
    void setCheckPrograms(bool on) { checkPrograms_ = on; }

    // Checked at every step and, while waiting, every kPollMilliseconds.
    void setCancellation(const host::CancellationToken* token) { cancel_ = token; }

    // How long a screen must stay unchanged before a step acts on it.
    static constexpr int kSettleMilliseconds = 300;
    // The same on the microcode CSP.  Longer: SSP can lose the message that
    // STOP SYSTEM has completed when it comes as the console's 4 s timer ends.
    static constexpr int kMicrocodeSettleMilliseconds = 1500;
    // How long an unexpected message must stay unchanged before it ends the
    // installation, and a reference code must stay up to count.  Longer: the
    // microcode CSP paints a message a row at a time and flips through codes.
    static constexpr int kVerdictMilliseconds = 1500;
    static constexpr int kPollMilliseconds = 50;
    // How long a WaitStopped step's end-of-generation panel must stay
    // unchanged before the step counts as done without a machine stop.
    static constexpr int kQuietSeconds = 30;
    // How long a step that types or presses a key waits for W1 to invite
    // input (a compile under a slow, instrumented build takes minutes).
    static constexpr int kInviteSeconds = 900;

    // Exposed for the tests.
    static std::vector<std::string> sysMessages(const std::string& text);
    // What W1's volume request names, most specific first: the "Label -"
    // and "Volume ID -" values, then the sequence number of "Insert
    // diskette: NN of MM".  Empty when W1 asks for no diskette.  The engine
    // takes the first one the definition has a volume for: the base volumes
    // are known by their number (their label is the product, "5727-SS1",
    // and their volume ID is shared), a microcode volume by its label
    // ("Insert diskette: 1 of 1  Label - DIAG24").
    static std::vector<std::string> requestedVolumes(const std::string& text);
    // The SYS-nnnn message whose options W1 waits on ("SYS-3725  Options
    // (0    )"): the last such line; empty when none.
    static std::string pendingMessage(const std::string& text);
    // The licensed-program volume the last "Diskette label and volume
    // number are ..... 5727-UT6, 1" line asks for; empty when none.
    static std::string requestedProgramVolume(const std::string& text);

private:
    struct Abort {
        std::string reason, hint;
        std::string screen = {};   // the screen it was judged on; empty: the one W1 shows
    };
    // The microcode CSP powered the machine off during the shutdown: the
    // rest of the shutdown's screens will not come.
    struct PoweredOff {};
    enum class Stage { Setup, Install, Shutdown };
    InstallFailure runSteps(const std::vector<Step>& first, const char* firstLabel, bool programChecks,
                            bool verifyInstalled, bool withSetup);
    void runStep(const Step& s);
    void waitFor(const Step& s);
    void waitForSrc(const Step& s);
    void readMessages(const Step& s);
    // Throws Abort on a new machine check, and on a stopped machine unless
    // `mayStop`; PoweredOff when the shutdown has powered it off.
    void checkMachine(const MachineCondition& c, bool mayStop) const;
    bool poweredOff(const MachineCondition& c) const;
    // After a Load or IPL; `before` is W1's text from before it.
    void loaded(const std::string& before);
    // Whether W1 still shows the text from before the last Load.
    bool stale(const std::string& text);
    // Every wait of the engine: throws host::Cancelled once cancelled.
    void pause(int milliseconds);
    void checkCancelled() const;
    // One poll while waiting: false when nothing was done.  Throws as
    // checkMachine does.  A message it does not expect is judged again on
    // the settled screen (`settledSnap`): a message and its text can arrive apart.
    bool service(const ScreenSnapshot& snap, const MachineCondition& c, bool mayStop, bool settledSnap = false);
    void send(const std::string& key);
    // A settled W1 the guest invites input on.  Throws Abort.
    ScreenSnapshot invitedScreen();
    void answer(const std::string& label, const std::string& value);
    void insert(const std::string& key);
    // `invited`: a step's own typing, which waits for W1 to invite input
    // (invitedScreen); a responder answers a message already on W1.
    void typeAtCursor(const std::string& text, bool invited = false);
    void selectPrograms(const Step& s);
    void noteInstalled(const std::string& text);
    ScreenSnapshot settledScreen();
    ScreenSnapshot settledScreen(int milliseconds);
    std::string expand(const std::string& value) const;
    std::string describe(const Step& s) const;

    const ReleaseDefinition& d_;
    InstallTarget& t_;
    std::map<std::string, std::string> volumes_;
    std::string inserted_;            // key of the volume in the drive
    std::string answeredScreen_;      // the screen the last responder or volume answer was for
    // The microcode CSP is reset in place, so W1 keeps its last screen until
    // the IPL writes to it.  Empty once W1 has changed.
    std::string staleScreen_;
    Stage stage_ = Stage::Install;
    int checkBaseline_ = 0;
    std::string currentStep_;
    bool verbose_ = false;
    const host::CancellationToken* cancel_ = nullptr;
    std::string endOfVolumeAnswered_;
    // The licensed-program volume last asked for, and how often it was
    // answered in a row: SSP refusing the diskette must not loop forever.
    bool checkPrograms_ = false;
    std::vector<std::string> workarounds_;
    std::string lastRequest_;
    int requestAnswers_ = 0;
    static constexpr int kMaxVolumeAnswers = 4;
    double answeredAt_ = 0;
    static constexpr int kStalledSeconds = 300;   // the volume whose SYS-1485 was answered
    std::vector<std::string> seenInstalled_;   // installed messages W1 has shown
};

}  // namespace sim36::install
