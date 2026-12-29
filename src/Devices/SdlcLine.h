// The cable side of an emulated SDLC line: a modem on a nonswitched line, and
// the station at the far end when there is one.  A line card drives it one
// bit time at a time (exchange); the far end works in whole frames.
//
// The modem: data set ready follows data terminal ready while the line is
// there, clear to send follows request to send, and it gives the clock.
// Without a far end the line is idle and nothing answers.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Devices/SdlcFraming.h"

namespace sim36::devices {

// The station at the far end of the line.  Frames are address, control and
// information bytes.  Times are guest nanoseconds.
class SdlcFarEnd {
public:
    virtual ~SdlcFarEnd() = default;
    // The guest's card opened (data terminal ready up) or closed the line.
    virtual void lineOpened() {}
    virtual void lineClosed() {}
    // The guest came back from a checkpoint with its line open.  A call is
    // not carried over: the line dropped it.
    virtual void lineRestored() { lineOpened(); }
    // The address the guest's card compares received frames with; -1 when it
    // takes every address.
    virtual void guestAddress(int address) { (void)address; }
    // A frame the guest sent, its frame check good.
    virtual void frameFromGuest(const std::vector<uint8_t>& frame, long long now) = 0;
    // The line is free: the next frame for the guest, or false.
    virtual bool nextFrame(std::vector<uint8_t>& frame, long long now) = 0;
    // The guest's card gives no clock: a look at the link, no frame.
    virtual void idle(long long now) { (void)now; }
    // Something outside the machine is at the far end of an open line, so
    // the guest should run in real time.
    virtual bool live() const { return false; }
    // One line for `show csp`.
    virtual std::string describe() const { return "a station"; }
};

class SdlcLine {
public:
    static constexpr int kDefaultBitsPerSecond = 9600;

    explicit SdlcLine(int bitsPerSecond = kDefaultBitsPerSecond) : bitsPerSecond_(bitsPerSecond) {}

    void setFarEnd(std::unique_ptr<SdlcFarEnd> station) { station_ = std::move(station); }
    SdlcFarEnd* farEnd() { return station_.get(); }
    const SdlcFarEnd* farEnd() const { return station_.get(); }
    bool live() const { return station_ && open_ && station_->live(); }
    int bitsPerSecond() const { return bitsPerSecond_; }

    // ---- the card's side ---------------------------------------------------
    void setDataTerminalReady(bool on);
    void setGuestAddress(int address);
    // The far end is sending.
    bool carrier() const { return encoder_.busy(); }
    // One bit time: the guest's bit (`sending` false: its transmitter is
    // off), and the bit that arrives.
    bool exchange(bool sending, bool bit, bool nrzi, long long now);

    // No bit time passes, but guest time does.
    void idle(long long now) { if (station_ && open_) station_->idle(now); }

    // ---- faults for tests --------------------------------------------------
    // The next `count` frames in a direction are lost, or arrive with a bad
    // frame check.
    enum class Fault : uint8_t { Lose, Damage };
    void injectFault(bool towardGuest, Fault fault, int count);

    std::string describe() const;
    uint64_t framesFromGuest() const { return fromGuest_; }
    uint64_t framesToGuest() const { return toGuest_; }
    uint64_t badFrames() const { return bad_; }

    // The bits in flight and the counts.  The far end is host configuration,
    // as a CommLinkBackend is, and is not carried.
    template <typename Archive>
    void checkpoint(Archive& a)
    {
        encoder_.checkpoint(a);
        decoder_.checkpoint(a);
        a.io(open_);
        a.io(address_);
        a.io(fromGuest_);
        a.io(toGuest_);
        a.io(bad_);
        a.io(sending_);
        if (a.loading() && station_ && open_) {
            // The far end's half of a frame went with the call.
            encoder_.clear();
            more_ = false;
            station_->lineRestored();
            station_->guestAddress(address_);
        }
    }

private:
    // Idle bits before a frame to the guest: the turnaround of a station.
    static constexpr int kTurnaroundBits = 16;
    // Flags between the frames of one transmission (ASSUMED count): idle
    // there would tell the guest that the transmission is over.
    static constexpr int kFlagsBetween = 4;
    struct Faults {
        int lose = 0;
        int damage = 0;
    };

    int bitsPerSecond_;
    std::unique_ptr<SdlcFarEnd> station_;
    SdlcEncoder encoder_;
    SdlcDecoder decoder_;
    bool open_ = false;
    bool sending_ = false;
    bool more_ = false;   // the last frame to the guest had no poll or final bit; a loaded line starts afresh
    int address_ = -1;
    Faults out_, in_;   // from the guest, to the guest
    uint64_t fromGuest_ = 0, toGuest_ = 0, bad_ = 0;
};

}  // namespace sim36::devices
