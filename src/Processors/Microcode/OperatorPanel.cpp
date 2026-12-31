#include "Processors/Microcode/OperatorPanel.h"

#include <cctype>

#include <fmt/format.h>

namespace sim36::processors::microcode {

const char* OperatorPanel::functionName(uint8_t fn)
{
    switch (fn) {
    case 0x1: return "IPL";
    case 0x2: return "Reload";
    case 0x3: return "IPL diagnostic diskette";
    case 0x4: return "Dump";
    case 0x5: return "System Reset";
    case 0x6: return "Power Off";
    case 0x7: return "Console Alter/Display";
    case 0x8: return "Lamp Test";
    case 0x9: return "Start CSP";
    case 0xA: return "Communications line status";
    case 0xB: return "Display CSP status";
    case 0xC: return "Display/Alter LSR";
    case 0xD: return "Display/Alter control storage";
    case 0xE: return "Address Compare and Stop";
    default: return "reserved";
    }
}

bool OperatorPanel::isRunFunction(uint8_t fn) { return fn >= 0x1 && fn <= 0x4; }

bool OperatorPanel::isDisplayFunction(uint8_t fn) { return fn == 0xB || fn == 0xC || fn == 0xD || fn == 0xE; }

bool OperatorPanel::isServiceFunction(uint8_t fn) { return fn == 0x7 || isDisplayFunction(fn); }

void OperatorPanel::setFunction(uint8_t fn)
{
    function_ = fn & 0x0F;
    entry_.clear();
    display_.clear();
    address_ = 0;
    latched_ = false;
    awaitingData_ = false;
}

void OperatorPanel::setKey(Key key)
{
    // The panel drops the digits on the way to Normal.
    // Only the run functions are left there.
    if (key == Key::Normal && key_ != Key::Normal) {
        entry_.clear();
        if (function_ > 0x3) setFunction(1);
    }
    key_ = key;
}

void OperatorPanel::clearEntry() { entry_.clear(); }

std::string OperatorPanel::shown(uint16_t option) const
{
    if (!entry_.empty()) return entry_;
    if (!display_.empty() || !serviceEnabled()) return display_;
    if (function_ >= 0x1 && function_ <= 0x3) return fmt::format("{:04X}", option);
    return function_ == 0x7 || function_ == 0xD || function_ == 0xE ? "0000" : std::string();
}

void OperatorPanel::raiseDigit(int key, uint16_t option)
{
    if (!serviceEnabled()) return;
    // The display can hold a function's answer, which is no number to change.
    const bool run = function_ >= 0x1 && function_ <= 0x3;
    const unsigned long value = !entry_.empty() ? std::stoul(entry_, nullptr, 16) & 0xFFFF : run ? option : 0UL;
    const int shift = 4 * (4 - key);
    const unsigned long digit = ((value >> shift) + 1) & 0xF;
    entry_ = fmt::format("{:04X}", (value & ~(0xFUL << shift)) | (digit << shift));
}

std::string OperatorPanel::enterHex(const std::string& digits)
{
    std::string add;
    for (char c : digits) {
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return fmt::format("'{}' is not a hexadecimal digit", c);
        add.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (entry_.size() + add.size() > 8) return "the entry holds at most eight hex digits";
    entry_ += add;
    return fmt::format("entry = {}", entry_.empty() ? "(empty)" : entry_);
}

uint32_t OperatorPanel::entryValue(bool& ok) const
{
    ok = !entry_.empty();
    if (!ok) return 0;
    return static_cast<uint32_t>(std::strtoul(entry_.c_str(), nullptr, 16));
}

std::string OperatorPanel::refuseKey() const
{
    return fmt::format("function {:X} ({}) needs the security key in Service or Manual; it is in {}", function_,
                       functionName(function_),
                       key_ == Key::Normal ? "Normal" : (key_ == Key::Service ? "Service" : "Manual"));
}

std::string OperatorPanel::showLsr(PanelAccess& bus)
{
    const auto idx = static_cast<uint8_t>(address_ & 0x3F);
    display_ = fmt::format("LSR {:02X} = {:04X}", idx, bus.readLsr(idx));
    return display_;
}

std::string OperatorPanel::showControlStore(PanelAccess& bus)
{
    if (address_ >= bus.controlStoreWords()) {
        display_ = fmt::format("control storage {:04X} outside {:04X} words", address_, bus.controlStoreWords());
        return display_;
    }
    display_ = fmt::format("control storage {:04X} = {:04X}", address_,
                           bus.readControlStore(static_cast<uint16_t>(address_)));
    return display_;
}

std::string OperatorPanel::pressEnter(PanelAccess& bus)
{
    bool ok = false;
    const uint32_t value = entryValue(ok);

    switch (function_) {
    case 0xB:  // Display CSP status
        display_ = bus.cspStatusLine();
        return display_;

    case 0xC:  // Display/Alter LSR (00-3F)
        if (!awaitingData_) {
            if (!ok) return "key in an LSR number (00-3F), then Enter";
            address_ = value & 0x3F;
            latched_ = true;
            awaitingData_ = true;
            entry_.clear();
            return showLsr(bus) + "; key a value to alter, Enter to leave";
        }
        if (ok) {
            if (!bus.cspStopped()) return "the CSP is running; press Stop first";
            bus.writeLsr(static_cast<uint8_t>(address_ & 0x3F), static_cast<uint16_t>(value & 0xFFFF));
            entry_.clear();
        }
        return showLsr(bus);

    case 0xD:  // Display/Alter control storage
        if (!awaitingData_) {
            if (!ok) return "key in a control-storage address, then Enter";
            address_ = value;
            latched_ = true;
            awaitingData_ = true;
            entry_.clear();
            return showControlStore(bus) + "; key a value to alter, Enter to step on";
        }
        if (ok) {
            if (!bus.cspStopped()) return "the CSP is running; press Stop first";
            if (address_ < bus.controlStoreWords())
                bus.writeControlStore(static_cast<uint16_t>(address_), static_cast<uint16_t>(value & 0xFFFF));
            entry_.clear();
        }
        ++address_;  // step on to the next word
        return showControlStore(bus);

    case 0xE:  // Address Compare and Stop -> a control-storage breakpoint
        if (!ok) return "key in a control-storage address, then Enter";
        address_ = value;
        bus.setAddressCompare(static_cast<uint16_t>(value & 0xFFFF));
        entry_.clear();
        display_ = fmt::format("address compare set at control storage {:04X}", value & 0xFFFF);
        return display_;

    case 0x7:  // Console Alter/Display: a disk-loaded CSP utility, not ours
        return "Console Alter/Display is a microcode utility on the disk; "
               "use dump, poke and show|write disk0 sector";

    default:
        if (isRunFunction(function_))
            return fmt::format("function {:X} ({}): the machine boots with `ipl` (source {}, option {:04X})",
                               function_, functionName(function_), bus.iplSourceText(), bus.iplOption());
        return fmt::format("function {:X} ({}): nothing to enter", function_, functionName(function_));
    }
}

std::string OperatorPanel::pressStart(PanelAccess& bus)
{
    // In a display function the Start key steps the CSP one instruction
    // ("Start Function steps CSP"); function 9 resumes it.
    if (isDisplayFunction(function_)) {
        if (!bus.cspStopped()) return "the CSP is running; press Stop first";
        bus.stepCsp();
        display_ = fmt::format("stepped: MAR = {:04X}", bus.marValue());
        return display_;
    }
    if (function_ == 0x9) return "Start CSP: the CSP resumes; use `start` to run it";
    if (isRunFunction(function_))
        return fmt::format("function {:X} ({}): the machine boots with `ipl` (source {}, option {:04X})", function_,
                           functionName(function_), bus.iplSourceText(), bus.iplOption());
    return fmt::format("Start has no effect in function {:X} ({})", function_, functionName(function_));
}

std::string OperatorPanel::press(Press key, PanelAccess& bus)
{
    if (isServiceFunction(function_) && !serviceEnabled() && key != Press::Stop) return refuseKey();
    if (function_ == 0x3 && key_ != Key::Service && key == Press::Load)
        return "function 3 (IPL diagnostic diskette) needs the security key in Service";

    switch (key) {
    case Press::Enter: return pressEnter(bus);
    case Press::Start: return pressStart(bus);
    case Press::Stop:
        return bus.cspStopped() ? "the CSP is stopped" : "stop requested; the run loop stops at `stop`/`step`";
    case Press::Load:
        if (isRunFunction(function_))
            return fmt::format("function {:X} ({}): the machine boots with `ipl` (source {}, option {:04X})",
                               function_, functionName(function_), bus.iplSourceText(), bus.iplOption());
        return fmt::format("Load boots; function {:X} ({}) is not a run function", function_,
                           functionName(function_));
    }
    return {};
}

std::string OperatorPanel::describe(PanelAccess& bus) const
{
    const char* keyName = key_ == Key::Normal ? "Normal" : (key_ == Key::Service ? "Service" : "Manual");
    std::string out = fmt::format("panel: function {:X} ({}), security key {}\n", function_, functionName(function_),
                                  keyName);
    out += fmt::format("entry {}  display: {}\n", entry_.empty() ? "(empty)" : entry_,
                       display_.empty() ? "(blank)" : display_);
    out += fmt::format("lights: program-check={} system-in-use={} console-check={} power-off={}\n",
                       bus.programCheckLight() ? "on" : "off", bus.systemInUseLight() ? "on" : "off",
                       bus.consoleCheckLight() ? "on" : "off", bus.powerOffRequested() ? "on" : "off");
    if (isRunFunction(function_))
        out += fmt::format("run function: press load resets the machine and IPLs (source {}, "
                           "option {:04X})\n",
                           bus.iplSourceText(), bus.iplOption());
    out += "keys: load start stop enter   set function/key/entry with `set panel function|key|data`";
    return out;
}

}  // namespace sim36::processors::microcode
