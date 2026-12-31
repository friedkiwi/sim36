// The operator/customer-engineer control panel of the 5362, as the microcode
// CSP's built-in debugger.  The panel is a card with its own microcontroller
// (the control-panel interface card, slot F); its firmware drives the stopped
// CSP through the service interface and runs the panel functions.  The CSP IPL
// ROS on the same card holds none of them.  So SIM/36 models the panel's own
// processor and its functions (docs/hardware-csp.md section 18.9), verified
// against the monitor's own `show csp`/`set csp`/`dump cs`/`poke cs`/`break
// cs`/`step` on the same machine state.
//
// The 5362 panel functions (SY31-9016, restated in our own words):
//   1 IPL            2 Reload        3 IPL diagnostic diskette   4 Dump
//   5 System Reset   6 Power Off     7 Console Alter/Display     8 Lamp Test
//   9 Start CSP      A Comm line status
//   B Display CSP status   C Display/Alter LSR   D Display/Alter control storage
//   E Address Compare and Stop
// Functions B, C, D and E stop the CSP, show or change a register, control
// storage word or breakpoint, and restore it on Start CSP (9); the Start key
// steps the CSP one instruction.  Function 7 is different: it is a CSP
// microcode utility loaded from disk that displays and alters main storage,
// control storage, disk and the MSP registers from the system console.  The
// panel only starts it, so SIM/36 does not emulate it here; the monitor's own
// dump/poke/sector are that capability (section 20), and function 7 itself
// runs unmodified once an SSP system runs on the microcode CSP.
#pragma once

#include <cstdint>
#include <string>

namespace sim36::processors::microcode {

// What the panel's processor reaches in the stopped CSP: the local storage
// registers, control storage, the running MAR, the address-compare
// breakpoint and one instruction step -- the same state `show csp`/`set csp`/
// `dump cs`/`poke cs`/`break cs`/`step` address, so the two agree.
class PanelAccess {
public:
    virtual ~PanelAccess() = default;

    // The CSP is stopped (the panel functions act only then), one instruction,
    // and the running level's MAR.
    virtual bool cspStopped() const = 0;
    virtual void stepCsp() = 0;
    virtual uint16_t marValue() = 0;

    // Local storage registers 00-3F, as `show csp` shows and `set csp lsr` sets.
    virtual uint16_t readLsr(uint8_t index) = 0;
    virtual void writeLsr(uint8_t index, uint16_t value) = 0;

    // Control storage words, as `dump cs`/`poke cs` see them.
    virtual uint32_t controlStoreWords() const = 0;
    virtual uint16_t readControlStore(uint16_t addr) = 0;
    virtual void writeControlStore(uint16_t addr, uint16_t value) = 0;

    // Address Compare and Stop sets a control-storage breakpoint, as `break cs`.
    virtual void setAddressCompare(uint16_t addr) = 0;

    // One short status line for Display CSP Status, from the same state
    // `show csp`'s first line reports.
    virtual std::string cspStatusLine() = 0;

    // The panel lights, for `show panel`.
    virtual bool programCheckLight() const = 0;
    virtual bool systemInUseLight() const = 0;
    virtual bool consoleCheckLight() const = 0;
    virtual bool powerOffRequested() const = 0;

    // What the run functions would boot (set by `set machine ipl-source`/
    // `ipl-option`; the panel does not duplicate those).
    virtual std::string iplSourceText() const = 0;
    virtual uint16_t iplOption() const = 0;
};

class OperatorPanel {
public:
    enum class Key { Normal, Service, Manual };
    enum class Press { Load, Start, Stop, Enter };

    static const char* functionName(uint8_t fn);
    static bool isRunFunction(uint8_t fn);      // 1,2,3,4
    static bool isServiceFunction(uint8_t fn);  // 7,B,C,D,E
    static bool isDisplayFunction(uint8_t fn);  // B,C,D,E (stop the CSP)

    // Select a function (1-E); clears the entry and any latched state.
    void setFunction(uint8_t fn);
    void setKey(Key key);
    std::string enterHex(const std::string& digits);
    void clearEntry();
    // The panel's own keys: Select Function goes to the next function, an
    // Input key (1, the leftmost, to 4) raises its digit of a 4-digit entry.
    // At Normal only function 1 can be selected, and no digit keyed.
    void selectNext() { setFunction(static_cast<uint8_t>(!serviceEnabled() || function_ >= 0xE ? 1 : function_ + 1)); }
    // From the digits shown.
    void raiseDigit(int key, uint16_t option = 0);

    std::string press(Press key, PanelAccess& bus);
    std::string describe(PanelAccess& bus) const;

    uint8_t function() const { return function_; }
    Key key() const { return key_; }
    const std::string& entry() const { return entry_; }
    const std::string& display() const { return display_; }
    // The digits, the function's answer, or what a function that takes digits
    // starts with at Service: the machine's IPL `option` in 1 to 3, else 0000.
    std::string shown(uint16_t option = 0) const;

private:
    bool serviceEnabled() const { return key_ == Key::Service || key_ == Key::Manual; }
    std::string refuseKey() const;
    std::string pressEnter(PanelAccess& bus);
    std::string pressStart(PanelAccess& bus);
    std::string showLsr(PanelAccess& bus);
    std::string showControlStore(PanelAccess& bus);
    uint32_t entryValue(bool& ok) const;

    uint8_t function_ = 0x1;  // IPL
    Key key_ = Key::Normal;
    std::string entry_;
    std::string display_;
    uint32_t address_ = 0;    // latched control-storage address / LSR selector
    bool latched_ = false;
    bool awaitingData_ = false;
};

}  // namespace sim36::processors::microcode
