#include "Devices/SdlcLineStation.h"

#include <utility>

#include <fmt/format.h>

namespace sim36::devices {

using namespace sdlc;

SdlcLineStation::SdlcLineStation(std::unique_ptr<CommLinkBackend> backend, bool guestPrimary)
    : backend_(std::move(backend)), station_(SdlcStation::Medium::Line)
{
    SdlcStation::Hooks hooks;
    hooks.trace = [this](const std::string& text) { note(text); };
    hooks.announce = [this](const char* state, const std::string& message) {
        if (announce_) announce_(state, message);
    };
    station_.setHooks(std::move(hooks));
    station_.setBackend(backend_.get());
    station_.setGuestPrimary(guestPrimary);
}

void SdlcLineStation::resetTurn()
{
    waiting_ = false;
    unanswered_ = 0;
    command_.clear();
}

void SdlcLineStation::lineOpened()
{
    station_.reset();
    station_.setPartnerReady(false);
    station_.setWriteBlocked(false);
    resetTurn();
    backend_->enable();
}

void SdlcLineStation::lineClosed()
{
    backend_->terminate();
    station_.reset();
    station_.setPartnerReady(false);
    station_.setWriteBlocked(false);
    resetTurn();
}

void SdlcLineStation::takeEvents(long long now)
{
    if (now < eventsAt_) return;
    eventsAt_ = now + kEventIntervalNs;
    CommLinkEvent e;
    while (backend_->pollEvent(e, station_.heldPius() < kHeldPius))
        if (!station_.takeEvent(e)) note(fmt::format("link: {}", commLinkEventName(e.kind)));
}

void SdlcLineStation::frameFromGuest(const std::vector<uint8_t>& frame, long long now)
{
    if (frame.size() < 2) return;
    const uint8_t address = frame[0];
    const SdlcStation::Frame rest(frame.begin() + 1, frame.end());
    if (address == 0x00) return;   // the no-stations address
    if (!station_.guestPrimary() && address != guestAddress_) {
        note(fmt::format("frame from station {:02X}, not {:02X}; dropped", address, guestAddress_ & 0xFF));
        return;
    }
    if (rest.size() > 1 || !isSFrame(rest[0]))
        note(fmt::format("guest -> station {:02X}: {}", address, frameName(rest)));
    station_.fromGuest(rest, address);
    if (!station_.guestPrimary()) answerFrom(rest, now);
}

bool SdlcLineStation::take(std::vector<uint8_t>& frame)
{
    if (station_.toGuest().empty()) return false;
    const SdlcStation::Frame& next = station_.toGuest().front();
    frame.assign(1, station_.guestPrimary() ? station_.address() : static_cast<uint8_t>(guestAddress_));
    frame.insert(frame.end(), next.begin(), next.end());
    station_.toGuest().pop_front();
    return true;
}

bool SdlcLineStation::nextFrame(std::vector<uint8_t>& frame, long long now)
{
    takeEvents(now);
    // The secondary's frames are all answers: they go as they come.
    return station_.guestPrimary() ? take(frame) : primaryFrame(frame, now);
}

// ---- the primary of a secondary guest ------------------------------------------

// A frame from the guest: does it answer the command, and end its turn?
void SdlcLineStation::answerFrom(const SdlcStation::Frame& frame, long long now)
{
    const uint8_t c = frame[0];
    if (!command_.empty()) {
        const uint8_t asked = unnumbered(command_[0]);
        const uint8_t answer = unnumbered(c);
        const bool taken = answer == kDm || answer == kFrmr || (answer == asked && (asked == kXid || asked == kTest)) ||
                           (answer == kUa && (asked == kSnrm || asked == kDisc));
        if (taken) command_.clear();
    }
    if ((c & kPollFinal) == 0) {
        deadline_ = now + kResponseTimeNs;   // more to come
        return;
    }
    waiting_ = false;
    unanswered_ = 0;
    pollAt_ = now + kPollIntervalNs;
}

// The answer is overdue: true when the turn is this side's again.
bool SdlcLineStation::answerTime(long long now)
{
    if (!waiting_) return true;
    if (now < deadline_) return false;
    waiting_ = false;
    if (++unanswered_ <= kRetries) {
        note(fmt::format("the guest did not answer in {} ms, {} of {}", kResponseTimeNs / 1000000, unanswered_, kRetries));
        return true;
    }
    station_.giveUp(command_.empty() ? "polls" : frameName(command_).c_str());
    resetTurn();
    return true;
}

bool SdlcLineStation::primaryFrame(std::vector<uint8_t>& frame, long long now)
{
    if (guestAddress_ < 0) return false;   // the guest's receiver is not set up yet
    // A frame takes about a millisecond a byte at the line's rate; the answer
    // is due after that.
    const auto due = [&] { return now + kResponseTimeNs + static_cast<long long>(frame.size()) * 1000000; };
    // The rest of a turn: frames up to the one with P.
    if (!waiting_ && take(frame)) {
        if ((frame[1] & kPollFinal) == 0) return true;
        if (!isIFrame(frame[1]) && !isSFrame(frame[1])) command_.assign(frame.begin() + 1, frame.end());
        waiting_ = true;
        deadline_ = due();
        return true;
    }
    if (!answerTime(now)) return false;
    if (!command_.empty()) {
        // The same command again.
        frame.assign(1, static_cast<uint8_t>(guestAddress_));
        frame.insert(frame.end(), command_.begin(), command_.end());
        waiting_ = true;
        deadline_ = due();
        return true;
    }
    if (!station_.toGuest().empty()) return primaryFrame(frame, now);
    // I-frames at once, else a poll when it is time or none was answered.
    if (!station_.primaryTurn(unanswered_ != 0 || now >= pollAt_)) return false;
    return primaryFrame(frame, now);
}

std::string SdlcLineStation::describe() const
{
    const char* state = station_.state() == SdlcStation::State::Normal     ? "normal response mode"
                        : station_.state() == SdlcStation::State::SnrmSent ? "awaiting contact"
                        : station_.state() == SdlcStation::State::DiscSent ? "disconnecting"
                                                                           : "disconnected";
    return fmt::format("{} station, {}, {} PIU(s) held, {}", station_.guestPrimary() ? "secondary" : "primary", state,
                       station_.heldPius(), backend_->name());
}

}  // namespace sim36::devices
