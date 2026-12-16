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
#pragma once

#include <map>
#include <string>
#include <vector>

#include "Install/ReleaseDefinition.h"

namespace sim36::install {

struct ScreenField {
    int row = 0, col = 0, length = 0;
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
};

class InstallTarget {
public:
    virtual ~InstallTarget() = default;
    virtual ScreenSnapshot screen() = 0;
    // Type into the input field covering (row, col); false when none does.
    virtual bool typeInto(int row, int col, const std::string& text) = 0;
    virtual void sendKey(const std::string& key) = 0;
    virtual void insertDiskette(const std::string& path) = 0;
    virtual void ejectDiskette() = 0;
    // Stop and release the machine and IPL it again from the fixed disk.
    virtual void iplFromDisk() = 0;
    virtual MachineCondition condition() = 0;
    // Monotonic seconds, and a pause; the fake console advances its clock.
    virtual double now() = 0;
    virtual void pause(int milliseconds) = 0;
    virtual void progress(const std::string& line) = 0;
};

struct InstallFailure {
    bool failed = false;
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

    // Runs the steps and the success check.  The machine must already be
    // IPLing from the definition's IPL volume.
    InstallFailure run();
    // Report every key, typed field and volume answer as a progress line.
    void setVerbose(bool on) { verbose_ = on; }

    // How long a screen must stay unchanged before a step acts on it.
    static constexpr int kSettleMilliseconds = 1500;
    static constexpr int kPollMilliseconds = 250;
    // How long a WaitStopped step's end-of-generation panel must stay
    // unchanged before the step counts as done without a machine stop.
    static constexpr int kQuietSeconds = 30;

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

private:
    struct Abort {
        std::string reason, hint;
    };
    void runStep(const Step& s);
    void waitFor(const Step& s);
    // One poll while waiting: false when nothing was done.  Throws Abort.
    bool service(const ScreenSnapshot& snap, bool expectRunning);
    void send(const std::string& key);
    void answer(const std::string& label, const std::string& value);
    void insert(const std::string& key);
    ScreenSnapshot settledScreen();
    std::string expand(const std::string& value) const;
    std::string describe(const Step& s) const;

    const ReleaseDefinition& d_;
    InstallTarget& t_;
    std::map<std::string, std::string> volumes_;
    std::string inserted_;            // key of the volume in the drive
    std::string answeredScreen_;      // the screen the last responder or volume answer was for
    int checkBaseline_ = 0;
    std::string currentStep_;
    bool verbose_ = false;
};

}  // namespace sim36::install
