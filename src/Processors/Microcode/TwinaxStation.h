// The station side of the twinax cable: what a work station adapter (the
// twinax adapter card behind the work station controller's processor) talks
// to, and what a 5250 display station implements.
//
// The line carries frames.  A frame on the cable is eight data bits and a
// three-bit station address (plus the start, fill and parity bits, which are
// the adapter's business and never reach a station).  The controller sends a
// station one message at a time: the first frame is a command, the frames
// after it are that command's operands or data, and the last frame of the
// message is marked as the end of the message.  A station that the command
// asks to answer sends frames back, each with its own address.
//
// So this interface is message-level: the adapter collects the frames of one
// transmission (one SICB's worth, on the CSP/I's adapter) and hands them over
// as one call; the station acts on them and returns the frames it sends back,
// or none.  Whether the adapter expected an answer, and what it does when
// none comes (its time-out), stays in the adapter: an absent or powered-off
// station simply returns nothing, as a real one does not answer.
//
// The same station can be fed by something other than a twinax adapter: on
// the 5364 the console is the PC's, and a PC bridge can drive a display
// station model through this interface the same way (docs/hardware-csp.md
// section 9.4).  Nothing here knows about the CSP, its channel or its
// storage.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "Host/TwinaxCable.h"

namespace sim36::processors::microcode {

// One frame as a station sends or receives it.  `address` is the three-bit
// station address field (0-6 a station, 7 the end-of-message mark on the
// controller's last frame).
using TwinaxFrame = host::TwinaxFrame;

// The address field value that marks the last frame of a controller message.
inline constexpr uint8_t kTwinaxEndOfMessage = host::TwinaxCable::kEndOfMessage;

// A station on the cable.
class TwinaxStation {
public:
    virtual ~TwinaxStation() = default;

    // The station's address on its cable, 0-6.
    virtual uint8_t address() const = 0;
    // Powered on and on the cable.  A station that is not present answers
    // nothing; the adapter sees its time-out.
    virtual bool present() const = 0;
    // One message from the controller to this station.  `frames` holds its
    // data bytes in order, the command first (the adapter has already
    // matched the address and dropped the end-of-message mark).  Returns
    // the frames the station sends back: empty when the command asks for no
    // answer or the station is not present.
    virtual std::vector<TwinaxFrame> receive(const std::vector<uint8_t>& frames) = 0;
    // Power: off drops the station from the line; on starts it in its
    // power-on state (the poll answer reports power-on exception status
    // until the controller sets its mode).
    virtual void setPower(bool on) = 0;
    // The line's time: guest time in tenths of a nanosecond, as the adapter
    // that drives the cable has it (the simulated time base, never the
    // host's clock).  The adapter tells every station on its cable before
    // each message it sends one, and on each tick of its timer, so a
    // station can keep time-outs of its own, such as the reset a display
    // does when its controller has stopped polling it.  Never earlier than
    // the last time told.
    virtual void lineTime(uint64_t now) { (void)now; }
};

// The cables of one work station adapter: up to eight ports, seven stations
// a port.  The adapter looks a station up by the port and address in its
// command block.  Stations are borrowed: the machine owns them.  A port can
// carry a whole cable instead (host::TwinaxCable): every message to that
// port then goes out on it, whatever its address.
class TwinaxCabling {
public:
    static constexpr int kPorts = 8;
    // IBM's controller code looks for stations on ports 0 to 3 only.
    static constexpr int kScannedPorts = 4;
    static constexpr int kAddresses = 7;

    // Plug a station into port `port` at the station's own address;
    // replaces whatever was there.  nullptr unplugs.
    void plug(int port, int address, TwinaxStation* station)
    {
        if (port >= 0 && port < kPorts && address >= 0 && address < kAddresses)
            stations_[static_cast<std::size_t>(port)][static_cast<std::size_t>(address)] = station;
    }
    // The station at a port and address, or nullptr.  A station that is
    // plugged in but switched off is still returned: `present()` says so.
    TwinaxStation* at(int port, int address) const
    {
        if (port < 0 || port >= kPorts || address < 0 || address >= kAddresses) return nullptr;
        return stations_[static_cast<std::size_t>(port)][static_cast<std::size_t>(address)];
    }
    // Give a port to a cable, also borrowed; nullptr takes it back.
    void plugCable(int port, host::TwinaxCable* cable)
    {
        if (port >= 0 && port < kPorts) cables_[static_cast<std::size_t>(port)] = cable;
    }
    host::TwinaxCable* cableAt(int port) const
    {
        return port >= 0 && port < kPorts ? cables_[static_cast<std::size_t>(port)] : nullptr;
    }
    // Tell every station plugged in the line's time (TwinaxStation::lineTime).
    void lineTime(uint64_t now) const
    {
        for (const auto& port : stations_)
            for (TwinaxStation* st : port)
                if (st != nullptr) st->lineTime(now);
    }

private:
    std::array<std::array<TwinaxStation*, kAddresses>, kPorts> stations_{};
    std::array<host::TwinaxCable*, kPorts> cables_{};
};

}  // namespace sim36::processors::microcode
