// The 5362's operator panel as the Operator Panel tab works it: which key does
// what, and what the panel shows (SY31-9016, SC21-9026 and SA21-9436; the
// details as the panel's own program does them, docs/hardware-csp.md 18.10).
//
// Power at Service only switches the machine on: function 1 and 0000 show, and
// the operator selects a function, keys an option and presses Start Function.
// Power at Normal IPLs from the disk; only function 1 can be selected there.
//
// The four digits follow the reference codes of a running machine and show
// ---- once SSP has ended its IPL.  The program of the 5362's own panel does
// not; the core's panel answers `show panel` as that program does.
//
// A machine on the microcode CSP has a panel in the core.  For any other, and
// while the power is off, the panel is kept here.
#pragma once

#include <array>
#include <optional>
#include <string>

#include "Monitor/SimulatorSession.h"

namespace sim36::gui {

class FrontPanel {
public:
    // What a key asks of the machine; the page does it.
    enum class Action {
        None,
        PowerOn,     // no IPL; the microcode CSP's panel comes on
        PowerOff,
        Ipl,         // power on at Normal
        Load,        // function 1, 2 or 3
        Reset,       // the system reset of function 5: the power stays on
        Start,       // function 9
        Core,        // the core's panel takes the key
    };

    // A new session: the power is off, the switch at Service.
    void sessionStarted();
    void follow(const monitor::SessionStatus& status, const std::optional<monitor::PanelState>& core);

    // ---- the keys
    Action power();
    Action turnKey();
    // Where the last turn put the switch.
    bool turnedToService() const { return service_; }
    Action select();
    Action input(int key);   // 1 the leftmost, to 4
    Action start();
    // The reset of Action::Reset is done or was refused.
    void resetEnded() { keepPower_ = false; }
    // Action::Reset is about to be done.
    void resetting() { keepPower_ = true; }

    // ---- what it shows
    bool powered() const { return powered_; }
    bool service() const;
    int function() const;                // 0: blank
    std::string display() const;         // four characters, or a modelled panel's words
    // Console, Program, Processor, Output Display.
    std::array<bool, 4> lights() const;
    bool lampTest() const { return lampTest_; }
    // Diskette In Use: on from the guest's first request to the drive until
    // kDisketteHold after its last.  On a 5362 the light is on while the
    // system has the drive reserved (SA21-9436 2-11), also between requests;
    // the machine here sees only the requests, so when it ends is our choice.
    static constexpr uint64_t kDisketteHold = 2000;   // milliseconds
    // `requests` is SessionStatus::disketteRequests, `now` any clock in ms.
    void noteDiskette(uint32_t requests, uint64_t now);
    bool disketteInUse() const { return powered_ && (lampTest_ || disketteUsed_); }
    // The IPL option on the panel's own display, which its Start Function
    // uses; empty when it shows none.
    std::string option() const;
    // The core's panel has the keys.
    bool core() const { return powered_ && status_.microcodeCsp && status_.constructed; }

private:
    bool digitsApply() const;
    // ----, or the reference code; empty when there is none.
    std::string reference() const;
    void comeOn();

    monitor::SessionStatus status_;
    std::optional<monitor::PanelState> core_;
    bool service_ = true;
    bool powered_ = false;
    bool on_ = false;          // switched on, with no machine built yet
    bool keepPower_ = false;
    bool lampTest_ = false;
    bool keyed_ = false;       // the digits show, not the reference code
    bool disketteUsed_ = false;
    uint32_t disketteRequests_ = 0;
    uint64_t disketteUntil_ = 0;
    int function_ = 0;
    unsigned digits_ = 0;
};

}  // namespace sim36::gui
