// The 5362's control-panel interface card, run from its own program.
//
// The card's microcontroller is an 8031 (Mcs51Core) with the user's copy of
// the panel program (2462239.bin, docs/firmware.md) in its 8 KiB program
// EPROM at 0000-1FFF and the CSP IPL ROS chip (8264791.bin) at 2000-3FFF, so
// the program can check the ROS and copy it into control storage.  Around
// it SIM/36 models the card's hardware (docs/hardware-csp.md section 18.10):
//
//   - the operator panel: the function digit and the 4-character display,
//     multiplexed from one segment latch and a digit select; the seven keys
//     (Select Function, the four Input keys, Display, Start Function) on a
//     scanned key line; the security switch; the Console, Program and
//     Processor lights and the Output Display light;
//   - the service interface into the CSP: data, parity, command and strobe
//     registers, through which the program stops, starts, steps and resets
//     the CSP, reads and writes its local storage registers and control
//     storage, senses its error and status bytes and sets the address
//     compare stop;
//   - the CSP's requests for panel service: a processor sense of the panel
//     bytes, a panel light, a halt, wait, IPL or power-off request stop the
//     CSP with the instruction latched; the program reads it, answers
//     (writing the sensed byte into the instruction's register), and
//     restarts the CSP or leaves it stopped.
//
// Nothing here holds IBM code: the program and the ROS are the user's files.
// The card reaches the CSP only through PanelCardHost, which the machine
// implements with the same public accessors the monitor's `show csp`/
// `set csp`/`dump cs`/`poke cs`/`break cs`/`step` use.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/Mcs51Core.h"

namespace sim36::processors::microcode {

// What the card's service interface reaches in the CSP.
class PanelCardHost {
public:
    virtual ~PanelCardHost() = default;
    virtual uint16_t lsr(uint8_t n) = 0;
    virtual void setLsr(uint8_t n, uint16_t v) = 0;
    virtual uint16_t controlStore(uint16_t addr) = 0;
    virtual void setControlStore(uint16_t addr, uint16_t v) = 0;
    // The running level as the interface reports it: 0 main, 1 machine
    // check, 2-4 levels 1-3, 6 level 4, 7 level 5.
    virtual uint8_t levelCode() = 0;
    virtual uint8_t processorErrorByte() = 0;
    virtual uint8_t channelErrorByte() = 0;
    // The running level's condition register, as processor sense B reads it.
    virtual uint8_t conditionRegister() = 0;
    virtual uint8_t storageErrorByte() = 0;
    virtual uint8_t interruptLevelBackup() = 0;
    virtual uint8_t mspRegister(uint16_t addr) = 0;
    // A hardware check has stopped the CSP (a machine check on the
    // machine-check level).
    virtual bool hardwareCheck() = 0;
    // The CSP held or let go.  `hold` stops it before its next instruction
    // (the run loop sees a stop); `release` lets it run again if the card
    // held it, or if it stopped for panel service.
    virtual void hold() = 0;
    virtual void release() = 0;
    virtual void resetCsp() = 0;
    virtual void stepCsp() = 0;
    virtual void setMachineCheck() = 0;
    // The address compare stop: on at `addr`, or off.
    virtual void setAddressCompare(bool on, uint16_t addr) = 0;
};

class PanelCard final : public Mcs51Bus {
public:
    // Key lines as the program scans them.
    enum Key : int { Input0 = 0, Input1 = 1, Input2 = 2, Input3 = 3, Display = 4, SelectFunction = 5, StartFunction = 6 };

    // `program`: the 8 KiB panel program; `ros`: the 8 KiB CSP IPL ROS.
    PanelCard(PanelCardHost& host, std::vector<uint8_t> program, std::vector<uint8_t> ros);

    // Power on: the processor reset, the switch in the given position, and
    // the program run through its power-on self test until it is idle.
    void powerOn(bool serviceSwitch);

    // ---- the operator --------------------------------------------------------
    void setServiceSwitch(bool service);
    bool serviceSwitch() const { return service_; }
    // Press a key, hold it long enough to be read, release it, and let the
    // program finish what the key started.
    void press(Key key);
    // Let the program run for about `ms` milliseconds, then until it has been
    // quiet on the service interface for a while (bounded).
    void settle(int ms = 20);
    // An operator's sequences: Select Function until the function digit
    // shows fn; each Input key until the four display digits show value
    // (only the digits that differ are pressed).  False when the panel did
    // not get there (keys disabled with the switch at Normal, or a display
    // that shows no digits).
    bool selectFunction(int fn);
    bool keyDigits(uint16_t value);

    // The function digit and the 4-character display as shown: a hex digit,
    // ' ' for blank, '_' / '-' / '=' / '~' for the bar patterns, '?' for any
    // other pattern.
    char functionDigit() const { return decode(segments_[4]); }
    std::string display() const;
    // Hex value of the function digit, or -1.
    int function() const;
    bool consoleLight() const { return (lights_ & 1) != 0; }
    bool programLight() const { return (lights_ & 2) != 0; }
    bool processorLight() const { return (lights_ & 4) != 0; }
    bool outputDisplayLight() const { return (p1_ & 0x80) != 0; }
    bool powerOffRequested() const { return powerOff_; }
    bool cspHeld() const { return stopped_; }

    // ---- the CSP's requests for service ---------------------------------------
    struct Answer {
        bool resumed = false;           // the program restarted the CSP
        std::optional<uint8_t> value;   // the byte it wrote into the register
    };
    // The CSP stopped at `instruction` (a processor sense of a panel byte, a
    // panel light, a halt/wait/IPL/power-off request).  Runs the program
    // until it restarts the CSP or leaves it stopped.  Inside the card's own
    // step of the CSP the request is latched and answered later, as the
    // hardware does; the answer then says not resumed and carries no value.
    Answer serviceRequest(uint16_t instruction);
    // After the CSP stopped in the run loop: an address compare stop or a
    // processor check halt the card must see.  `breakAt` is the MAR when the
    // CSP stopped at a breakpoint, else -1; `checkHalt` a processor check halt.
    // Returns true if the address compare stop was the card's.
    bool cspStopped(int breakAt, bool checkHalt);
    void cspRunning() { haltNoticed_ = false; }

    // The address the card's address compare stop is set to, when on.
    std::optional<uint16_t> addressCompare() const;
    // One line for `show panel`: the switch, digits, lights.
    std::string describe() const;

    Mcs51Core& cpu() { return cpu_; }
    void checkpoint(CspArchive& a);

    // ---- Mcs51Bus -------------------------------------------------------------
    uint8_t code(uint16_t addr) override;
    uint8_t readExternal(uint16_t addr) override;
    void writeExternal(uint16_t addr, uint8_t value) override;
    uint8_t portPins(int port) override;
    void portWritten(int port, uint8_t latch) override;

private:
    static char decode(uint8_t segments);
    void command(uint8_t cmd);
    void executeMor(bool withResult);
    uint16_t dataOut() const { return static_cast<uint16_t>(out_[1] << 8 | out_[0]); }
    void setDataIn(uint16_t v);
    bool parityGood() const;
    uint16_t readLsr(uint8_t n);
    void start();
    void stop();
    void runFor(uint64_t cycles);
    void runUntilQuiet(uint64_t minCycles, uint64_t quietCycles, uint64_t cap);

    PanelCardHost& host_;
    std::vector<uint8_t> program_;
    std::vector<uint8_t> ros_;
    Mcs51Core cpu_;

    // The panel.
    bool service_ = false;
    int heldKey_ = -1;
    uint8_t p1_ = 0xFF;
    uint8_t segmentLatch_ = 0xFF;
    std::array<uint8_t, 5> segments_{0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t lights_ = 0;
    uint8_t powerControl_ = 0;
    bool powerOff_ = false;

    // The service interface.
    std::array<uint8_t, 3> out_{};   // data low, data high, parity bits, as written
    std::array<uint8_t, 3> in_{};    // the same from the CSP
    uint8_t cmd_ = 0x10;
    uint8_t strobe_ = 0;
    uint16_t mor_ = 0, sar_ = 0, sdr_ = 0;
    uint8_t rcbControl_ = 0;         // address compare enable 40, 20, dump 80
    bool compareOccurred_ = false;   // run control 10
    bool serviceStop_ = false;       // run control 02: stopped for panel service
    uint16_t compare_ = 0;
    bool stopped_ = false;           // the CSP held by the card
    bool parityError_ = false;
    bool interfaceCheck_ = false;
    std::optional<uint16_t> latch2A_;   // what the interface shows as LSR 2A
    bool busy_ = false;              // inside serviceRequest / the card's own step
    bool started_ = false;
    std::optional<uint8_t> captured_;
    bool haltNoticed_ = false;
    uint64_t lastActivity_ = 0;
};

}  // namespace sim36::processors::microcode
