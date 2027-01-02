// The streaming tape drive behind the 6157 adapter: a QIC-24 cartridge drive
// seen through its QIC-02 host interface (section 18.7).
//
// The interface is a byte bus and five lines:
//   - drive to host: Ready and Exception;
//   - host to drive: Online, Request and Reset.
// A command is a byte on the bus with Request raised.  The drive drops
// Ready, takes the byte and raises Ready again while Request is still on;
// the host drops Request and the drive drops Ready while the command runs,
// raising it when the command is done or the first block can move.
// Status comes back as six bytes, one per Request handshake: two status
// bytes, the data error counter and the underrun counter.  Exception says
// "read the status"; reading it clears the status and the counters.
//
// The cartridge is SIM/36's tape medium (storage::ITapeBackend, through the
// machine's tape drive, `attach tape0`): QIC-24 blocks are 512 bytes, so a
// shorter recorded block reads padded with zeros and a longer one cut.
//
// Times are the machine's clock, tenths of a nanosecond.  The drive keeps a
// queue of timed events; the adapter runs it up to "now" before it looks at
// the lines.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Processors/Microcode/CspArchive.h"

namespace sim36::devices {
class TapeDrive;
}

namespace sim36::processors::microcode {

class Qic02Drive {
public:
    static constexpr std::size_t kBlockBytes = 512;
    static constexpr uint64_t kMicrosecond = 10'000;   // tenths of a nanosecond
    // ASSUMED timings (the standard gives windows, the drive's own are not
    // known): the byte handshake, a positioning command, one block, the
    // initialisation after Reset.
    static constexpr uint64_t kHandshake = 20 * kMicrosecond;
    static constexpr uint64_t kMotion = 2'000 * kMicrosecond;
    static constexpr uint64_t kBlock = 500 * kMicrosecond;
    static constexpr uint64_t kResetInit = 500 * kMicrosecond;

    // Status byte 0 and byte 1 bits.
    static constexpr uint8_t kS0Any = 0x80, kS0NoCartridge = 0x40, kS0Unselected = 0x20, kS0WriteProtected = 0x10,
                             kS0EndOfMedia = 0x08, kS0Unrecoverable = 0x04, kS0BlockNotLocated = 0x02,
                             kS0FileMark = 0x01;
    static constexpr uint8_t kS1Any = 0x80, kS1Illegal = 0x40, kS1NoData = 0x20, kS1Marginal = 0x10,
                             kS1BeginningOfMedia = 0x08, kS1PowerOnReset = 0x01;
    // The self-test result in status byte 3: good.
    static constexpr uint8_t kSelfTestGood = 0x11;

    // `drive` holds the cartridge (may be empty, or null for no drive at all).
    explicit Qic02Drive(devices::TapeDrive* drive);

    // Run the events due by `now`.
    void step(uint64_t now);
    // When the first of them is due, or never.
    uint64_t nextDue() const;

    // Drive to host.
    bool ready() const { return ready_; }
    bool exception() const { return exception_; }
    uint8_t bus() const { return bus_; }

    // Host to drive.  `byte` is the bus as the host drives it.
    void setReset(bool on, uint64_t now);
    void setOnline(bool on, uint64_t now);
    void setRequest(bool on, uint8_t byte, uint64_t now);
    bool request() const { return request_; }

    // The adapter's block transfer.  dataPhase() says a read or write
    // command has reached the point where blocks move; the hook is called
    // when it does.  readBlock() gives the next block or, at a file mark or
    // the end of the data, nothing (and posts the exception status);
    // writeBlock() records one.
    bool inDataPhase() const { return inData_; }
    void setDataHook(std::function<void()> hook) { dataHook_ = std::move(hook); }
    bool readBlock(std::vector<uint8_t>& block);
    bool writeBlock(const std::vector<uint8_t>& block);
    // The adapter takes Ready down while it moves a block and gives it back.
    void setReady(bool on) { ready_ = on; }
    // The drive's timed events.  Adapter events carry the adapter's own
    // code and come back through the adapter hook.
    enum class Event : uint8_t {
        Take, NextStatus, Idle, DataPhase, RewoundReady, SelfTest, Rewind, Erase, SpaceBlock, SpaceReverse, SpaceFile,
        Adapter
    };
    void at(uint64_t when, Event kind, uint8_t arg = 0);
    void setAdapterHook(std::function<void(uint8_t)> hook) { adapterHook_ = std::move(hook); }
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp); the
    // cartridge's position is the machine's to save.
    void checkpoint(CspArchive& a);

    // The last command byte the drive ran, for `show csp` and traces.
    int lastCommand() const { return command_; }
    // How many times the cartridge was run (rewind, retension, erase, space,
    // the self test that writes it) and how many blocks were read or
    // written: what a checkout did to the tape, for `show csp`.
    uint32_t motions() const { return motions_; }
    uint32_t blocksMoved() const { return blocks_; }
    std::string describe() const;
    // A line for the trace, when someone wants one.
    void setLog(std::function<void(const std::string&)> log) { log_ = std::move(log); }

private:
    enum class Mode { Idle, Status, Read, Write };
    enum class Next { Data, Mark, NoData, Error };

    bool present() const;
    bool writeProtected() const;
    bool atBeginning() const;
    std::vector<uint8_t> status() const;
    void post(uint8_t s0, uint8_t s1);
    void take();
    void command(uint8_t c, uint64_t now);
    void illegal(uint64_t now);
    void idle();
    void nextStatus();
    void dataPhase();
    void rewindMedium();
    void eraseMedium();
    Next next(std::vector<uint8_t>& data);
    void spaceFile(int count);
    void spaceBlock();
    void spaceReverse();
    void note(const std::string& text);

    devices::TapeDrive* drive_;
    bool ready_ = true;
    bool exception_ = true;   // power-on: Exception until the status is read
    bool online_ = false;
    bool request_ = false;
    bool resetting_ = false;
    uint8_t s0_ = 0;
    uint8_t s1_ = kS1PowerOnReset;
    uint16_t errors_ = 0;
    uint16_t underruns_ = 0;
    Mode mode_ = Mode::Idle;
    std::vector<uint8_t> statusBytes_;
    std::vector<uint8_t> snapshot_;
    int pending_ = -1;   // the command byte taken, run when Request falls
    uint8_t requestByte_ = 0;
    uint8_t bus_ = 0;
    int command_ = -1;
    bool inData_ = false;
    bool erased_ = false;   // erased since the last write: blank from load point
    uint32_t motions_ = 0;
    uint32_t blocks_ = 0;
    std::function<void()> dataHook_;
    void run(Event kind, uint8_t arg);
    struct Pending {
        uint64_t when;
        uint64_t order;
        Event kind;
        uint8_t arg;
    };
    std::vector<Pending> events_;
    std::function<void(uint8_t)> adapterHook_;
    uint64_t order_ = 0;
    std::function<void(const std::string&)> log_;
};

}  // namespace sim36::processors::microcode
