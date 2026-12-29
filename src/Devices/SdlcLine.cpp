#include "Devices/SdlcLine.h"

#include <fmt/format.h>

namespace sim36::devices {

void SdlcLine::setDataTerminalReady(bool on)
{
    if (on == open_) return;
    open_ = on;
    encoder_.clear();
    decoder_.clear();
    more_ = false;
    if (!station_) return;
    if (on)
        station_->lineOpened();
    else
        station_->lineClosed();
}

void SdlcLine::setGuestAddress(int address)
{
    if (address == address_) return;
    address_ = address;
    if (station_) station_->guestAddress(address);
}

bool SdlcLine::exchange(bool sending, bool bit, bool nrzi, long long now)
{
    if (sending != sending_) decoder_.clear();
    sending_ = sending;
    SdlcDecoder::Frame frame;
    if (sending && decoder_.take(bit, nrzi, frame)) {
        fromGuest_++;
        more_ = false;
        if (out_.lose > 0) {
            out_.lose--;
        } else {
            if (out_.damage > 0) {
                out_.damage--;
                frame.good = false;
            }
            if (!frame.good)
                bad_++;   // a station ignores a frame with a bad check
            else if (station_ && open_)
                station_->frameFromGuest(frame.bytes, now);
        }
    }
    if (station_ && open_ && !encoder_.busy()) {
        std::vector<uint8_t> next;
        if (station_->nextFrame(next, now) && !next.empty()) {
            toGuest_++;
            const bool follows = more_;
            more_ = next.size() > 1 && (next[1] & 0x10) == 0;
            if (in_.lose > 0) {
                in_.lose--;
            } else {
                const bool damage = in_.damage > 0;
                if (damage) in_.damage--;
                if (follows) encoder_.sendFlags(kFlagsBetween);
                encoder_.send(next, follows ? 0 : kTurnaroundBits, damage);
            }
        }
    }
    return encoder_.next(nrzi);
}

void SdlcLine::injectFault(bool towardGuest, Fault fault, int count)
{
    Faults& f = towardGuest ? in_ : out_;
    (fault == Fault::Lose ? f.lose : f.damage) = count;
}

std::string SdlcLine::describe() const
{
    return fmt::format("modem at {} bit/s, {}, {} frames from the guest, {} to it, {} bad; far end: {}", bitsPerSecond_,
                       open_ ? "open" : "closed", fromGuest_, toGuest_, bad_,
                       station_ ? station_->describe() : std::string("nothing connected"));
}

}  // namespace sim36::devices
