// SIM/36's own work station controller, the end of a twinax cable that a
// real one's microcode would drive.
//
// One controller has one bus of seven addresses.  It polls them on the
// host's clock, on its own thread, and finds out what is there from the
// answers: an address that answers with power-on status is sent Set Mode,
// asked what it is, and brought on line as a display or a printer.  A
// station on line is polled every 25 ms; what it should show is compared
// with what was sent to it, and the difference goes out as twinax commands.
// A station that misses three polls is gone.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "Devices/TwinaxWorkstation.h"
#include "Host/TwinaxCable.h"
#include "Monitor/Tracer.h"

namespace sim36::devices {

class TwinaxController {
public:
    static constexpr int kAddresses = 7;
    // How often a station on line, and an address with nothing at it, are
    // polled.
    static constexpr int kPollMilliseconds = 25;
    static constexpr int kSearchMilliseconds = 500;
    // Polls missed before a station is gone, and how long one may stay busy.
    static constexpr int kMissedPolls = 3;
    static constexpr int kBusyMilliseconds = 5000;
    static constexpr int kSettledPolls = 2;
    // Refusals in a row after which the whole screen is sent again.
    static constexpr int kRefusals = 4;
    static constexpr int16_t kUnknown = -1;
    // The frames a display station's command queue takes.
    static constexpr std::size_t kQueue = 16;

    struct Address {
        TwinaxWorkstation* display = nullptr;
        TwinaxPrinter* printer = nullptr;
    };

    TwinaxController(host::TwinaxCable& cable, int bus, const std::array<Address, kAddresses>& addresses,
                     monitor::Tracer& trace);
    ~TwinaxController();
    TwinaxController(const TwinaxController&) = delete;
    TwinaxController& operator=(const TwinaxController&) = delete;

    void start();
    void stop();
    // Serve every address that is due, at the given time, and return the
    // milliseconds until the next is.  The thread's work; a test can do it.
    int round(int64_t now);

private:
    enum class State { Absent, Mode, Identify, Online };

    struct Station {
        Address models;
        State state = State::Absent;
        int64_t due = 0;
        int missed = 0;
        int64_t busySince = -1;
        bool acknowledge = false;    // the last answer was taken
        bool parity = false;         // it had a line parity error
        int level = -1;              // the response level last taken
        int step = 0;                // of Mode and Identify
        bool printer = false;
        uint8_t deviceId = 0;
        uint8_t printerStatus = 0;
        // The data that follows the write command just queued.
        std::vector<uint8_t> activate;
        // Polls that have to find the station free before it gets another
        // command: after data it can look free and still be storing.
        int settling = 0;
        // A block the printer was sent and has not yet refused.
        bool printed = false;
        // What the display station was told, and what it is to show.
        TwinaxWorkstation::Picture wanted;
        uint64_t generation = 0;
        bool alarm = false;
        bool controlKnown = false, cleared = false;
        bool wide = false;
        std::vector<int16_t> cells;   // kUnknown: not known
        // The cells sent since the display last proved it had taken them.
        int doubtFrom = 0, doubtTo = 0;
        int refusals = 0;             // since then
        int cursor = -1;
        uint8_t control = 0, indicators = 0;
    };

    void run();
    // One poll, and what follows from its answer.  True when the station is
    // to be served again at once.
    bool serve(int address, int64_t now);
    bool bringUp(int address);
    bool paint(int address);
    bool write(int address, int from);
    bool print(int address);
    void lose(int address, const char* why);
    void forgetScreen(Station& s);
    void doubtScreen(Station& s);
    void sendData(int address);
    std::vector<uint8_t> send(int address, const std::vector<uint8_t>& bytes);

    host::TwinaxCable& cable_;
    const int bus_;
    monitor::Tracer& trace_;
    std::array<Station, kAddresses> stations_;

    std::thread thread_;
    std::mutex gate_;
    std::condition_variable bell_;
    bool woken_ = false, stopping_ = false;
};

}  // namespace sim36::devices
