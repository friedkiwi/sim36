// A main level loop that only waits, and the place the CSP has reached in it
// (docs/hardware-csp.md section 22).
//
// Most of what the microcode runs is such loops: the CSP looks at a few words
// of control storage until an interrupt handler changes one.  When a pass
// leaves every register, condition and storage word as it was, and reads
// nothing that changes by itself, the next pass does the same.  The core
// (CspCore) then sleeps: each step moves the time and the instruction count
// and nothing else, until something reaches what the loop depends on.  The
// core then runs the steps since the registers were last right again
// (CspCore::settle), without time or count, and goes on at the exact
// instruction.
//
// This class finds the loops and keeps the count.  It changes no guest state.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspWaitingLoop {
public:
    // The longest loop it finds, in steps.
    static constexpr uint32_t kLongest = 1024;

    CspWaitingLoop(const CspState& state, ControlStore& cs, const CspFamily& family, CspIoPort& io)
        : s_(state), cs_(cs), family_(family), io_(io)
    {
    }

    // ---- awake, on the main level ------------------------------------------
    // Before the clock tick of each main level step.  True: the state is one
    // the known loop passes through, or the steps watched so far closed a
    // loop, so the core can sleep from this step on.
    bool ready()
    {
        const bool sameAddress = known_ && s_.lsr[kMar] == home_.lsr[kMar];
        if (sameAddress && atHome()) {
            if (watching_) stopWatching(kShortestPause);
            return true;
        }
        if (watching_) {
            takesInterrupt_ = s_.interruptsEnabled && !s_.enablePending;
            return watchedLoopCloses();
        }
        // At the known loop's home but with something else there, a flag or a
        // counter: one pass may be enough to know it again.
        if (--pause_ == 0 || (sameAddress && pause_ < kShortestPause))
            startWatching(sameAddress ? static_cast<uint32_t>(loop_.steps.size()) : kFirstWindow);
        return false;
    }
    // Whether note() wants the instruction of this main level step.
    bool watching() const { return watching_; }
    // The instruction a watched step is about to run.  False, and the watch
    // ends, when a loop with it could do more than wait.
    bool note(const CspInstruction& in, uint16_t address);
    // The main level stops running: an interrupt, a machine check, or the end
    // of a run.  The watch goes on if the level comes back to the same state.
    void interrupted();

    // Someone outside changes a register: the steps watched so far are no
    // loop.
    void disturb() { disturbed_ = true; }

    // ---- asleep --------------------------------------------------------------
    // Whether the next step would take an interrupt request that is up.
    bool takesInterrupt() const { return loop_.steps[next_].takesInterrupt; }
    // One step, or `n`, pass: how many instructions they count.
    uint64_t pass()
    {
        const uint64_t count = loop_.steps[next_].instructions;
        if (++next_ == loop_.steps.size()) next_ = 0;
        if (++since_ == loop_.steps.size()) since_ = 0;
        return count;
    }
    uint64_t pass(uint64_t n);
    // How many steps fit into `instructions`.
    uint64_t stepsWithin(uint64_t instructions) const
    {
        return loop_.prefixed ? instructions / 2 : instructions;
    }
    // The steps to run again so that the registers and storage are right.
    std::size_t stepsSinceHome() const { return since_; }
    // They have run: the loop goes on from the state as it is now.
    void settled();

    // ---- control storage -----------------------------------------------------
    // A store into a marked word, before it happens.  `own`: by the noted
    // instruction itself.  True: the known loop depends on it, so a sleeping
    // core has to settle first.
    bool storing(uint16_t address, uint16_t value, bool badParity, bool own);

    // Forget everything: a reset, or control storage replaced.
    void forget();

    bool known() const { return known_; }
    std::size_t length() const { return known_ ? loop_.steps.size() : 0; }

private:
    // The main level's own registers are LSR 0-9 on the P3 families: work
    // registers 0-7, MAR, MAB.  2A and 2B are the base + displacement
    // prefix's, which every level shares.
    static constexpr std::size_t kMainRegisters = 10;
    static constexpr std::size_t kMar = 0x08;
    static constexpr std::size_t kEffectiveAddress = 0x2A;
    static constexpr std::size_t kWordAtAddress = 0x2B;
    // Steps between two watches: the shortest, and the longest after watches
    // that found nothing.
    static constexpr uint32_t kShortestPause = 32;
    static constexpr uint32_t kLongestPause = 8192;
    // After a watch that ran to kLongest without finding a loop, as in a
    // program that counts.
    static constexpr uint32_t kNoLoopPause = 64 * kLongest;
    // The first place a watch compares with is moved on after this many
    // steps, then after twice as many each time: it may lie before the loop.
    static constexpr uint32_t kFirstWindow = 32;

    // Marks in control storage.
    static constexpr uint8_t kRead = 0x01;            // the known loop depends on the word
    static constexpr uint8_t kWritten = 0x02;         // and stores into it
    static constexpr uint8_t kWatchRead = 0x04;       // the same for the steps being watched
    static constexpr uint8_t kWatchWritten = 0x08;

    // Everything a noted instruction can read or change outside control
    // storage.
    struct State {
        std::array<uint16_t, kMainRegisters> lsr{};
        uint16_t effectiveAddress = 0;
        uint16_t wordAtAddress = 0;
        CspConditions conditions;
        bool badParity = false;
        bool interruptsEnabled = false;
        bool enablePending = false;
        bool checksEnabled = false;
        bool bankAddress = false;
        bool baseDisplacementDisabled = false;
        uint8_t processorErrorByte = 0;
        uint8_t storageErrorByte = 0;
        uint8_t storageControlByte = 0;
        uint8_t runControl = 0;
    };
    // One step: an instruction, or a prefix and the one it modifies.
    struct Step {
        uint8_t instructions = 1;
        bool takesInterrupt = false;
    };
    struct Word {
        uint16_t address = 0;
        uint16_t value = 0;   // at the loop's home, or where the watch began
    };
    struct Sense {
        uint8_t device = 0;
        uint8_t m = 0;
        uint8_t value = 0;
    };
    struct Loop {
        std::vector<Step> steps;
        std::vector<Word> words;
        std::vector<std::size_t> written;   // the words the loop stores into, by index
        std::vector<Sense> senses;
        uint64_t instructions = 0;          // in one pass
        bool prefixed = false;
        void clear();
    };

    State capture() const;
    static bool same(const State& a, const State& b, bool prefixed);
    bool sensesAnswer(const Loop& loop) const;
    bool atHome();
    bool wordsAreHome();
    bool watchedLoopCloses();
    void startWatching(uint32_t window);
    void stopWatching(uint32_t pause);
    bool giveUp();
    void unmark(const Loop& loop, uint8_t marks);
    // A word the watched step reads or stores into; false when that word
    // would raise a check.
    bool reads(uint32_t address);
    bool writes(uint32_t address);

    const CspState& s_;
    ControlStore& cs_;
    const CspFamily& family_;
    CspIoPort& io_;

    // ---- the known loop ------------------------------------------------------
    bool known_ = false;
    Loop loop_;
    State home_;               // the state before step home, when last settled
    std::size_t next_ = 0;     // the step that comes next
    std::size_t since_ = 0;    // steps since the registers were right, whole passes left out
    bool stored_ = false;      // a marked word may differ from its value at home
    std::size_t suspect_ = 0;  // the word that differed last

    // ---- the steps being watched ---------------------------------------------
    bool watching_ = false;
    Loop watched_;
    State start_;
    uint32_t window_ = 0;
    bool disturbed_ = false;   // someone else changed a word of it or a register
    bool interrupted_ = false;
    State left_;               // the state when the main level was interrupted
    bool takesInterrupt_ = false;
    uint32_t pause_ = kShortestPause;
    uint32_t nextPause_ = kShortestPause;
};

}  // namespace sim36::processors::microcode
