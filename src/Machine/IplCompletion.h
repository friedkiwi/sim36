// Whether SSP has ended the IPL of the machine.
//
// SSP says so itself, in main storage, so both control processors and every
// kind of IPL are alike, and a restored checkpoint knows it as well.  Its IPL
// program, which runs as the command task, marks 0856..085B at its start and
// sets bit 40 of 08AB right before that task goes on as the command
// processor; until then the other displays show that an IPL is in progress.
// The task list itself does not tell: the command task is there from the
// start of the main storage IPL, and waits for the console's IPL sign-on as
// it later waits for work.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "Machine/MachineState.h"

namespace sim36::machine {

class IplCompletion {
public:
    static constexpr int kStatus = 0x08AB;
    static constexpr uint8_t kCommandProcessorStarted = 0x40;
    static constexpr int kMark = 0x0856;
    // The mark keeps the patterns of a storage test, or a program other than
    // SSP, from looking like the end of an IPL.
    static constexpr std::array<uint8_t, 6> kIplMark = {0xC9, 0xD7, 0xD3, 0xC9, 0xD7, 0xD3};

    static bool started(MachineState& m)
    {
        return m.inRange(kStatus, 1) && (m.readByte(kStatus) & kCommandProcessorStarted) != 0;
    }
    static bool marked(MachineState& m)
    {
        for (std::size_t i = 0; i < kIplMark.size(); ++i)
            if (m.readByte(kMark + static_cast<int>(i)) != kIplMark[i]) return false;
        return true;
    }

    // Only the owner of the machine calls these two.  A reset leaves the main
    // storage of a hardware CSP's machine as it was, so what the previous IPL
    // left there does not count.
    void reset(MachineState& m)
    {
        previous_ = started(m);
        complete_.store(false, std::memory_order_relaxed);
    }
    void sample(MachineState& m)
    {
        const bool now = started(m);
        if (!now) previous_ = false;
        // The mark is for the first time only: later it is SSP's to change.
        complete_.store(now && !previous_ && (complete() || marked(m)), std::memory_order_relaxed);
    }

    // Any thread.
    bool complete() const { return complete_.load(std::memory_order_relaxed); }

private:
    bool previous_ = false;
    std::atomic<bool> complete_{false};
};

}  // namespace sim36::machine
