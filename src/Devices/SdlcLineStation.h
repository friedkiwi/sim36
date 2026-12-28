// An SdlcStation on a real line: the far end of an SdlcLine, with a
// CommLinkBackend behind it.  For a primary guest it speaks only when the
// guest gives it the turn (P).  For a secondary guest it is the primary: it
// polls, waits for the answer, and repeats a command that got none.
//
// All its timers run in guest time.  Nothing here waits for the network: a
// command that needs the partner's answer is left unanswered until it comes.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Devices/CommLinkBackend.h"
#include "Devices/SdlcLine.h"
#include "Devices/SdlcStation.h"

namespace sim36::devices {

class SdlcLineStation final : public SdlcFarEnd {
public:
    // Guest nanoseconds; the first two and the count are the primary's, ASSUMED.
    static constexpr long long kResponseTimeNs = 3000LL * 1000 * 1000;
    static constexpr long long kPollIntervalNs = 250LL * 1000 * 1000;
    static constexpr int kRetries = 7;
    static constexpr long long kEventIntervalNs = 1000LL * 1000;   // how often the link's queue is looked at
    static constexpr std::size_t kHeldPius = 8;                    // PIUs taken from the partner ahead of the guest

    // `guestPrimary`: the guest's role on the line, as its configuration says.
    SdlcLineStation(std::unique_ptr<CommLinkBackend> backend, bool guestPrimary);

    void setTrace(std::function<void(const std::string&)> trace) { trace_ = std::move(trace); }
    void setAnnounce(std::function<void(const char*, const std::string&)> announce) { announce_ = std::move(announce); }

    void lineOpened() override;
    void lineClosed() override;
    void guestAddress(int address) override { guestAddress_ = address; }
    void frameFromGuest(const std::vector<uint8_t>& frame, long long now) override;
    bool nextFrame(std::vector<uint8_t>& frame, long long now) override;
    std::string describe() const override;

    CommLinkBackend& backend() { return *backend_; }
    const SdlcStation& station() const { return station_; }

private:
    void note(const std::string& text) const { if (trace_) trace_(text); }
    void takeEvents(long long now);
    bool take(std::vector<uint8_t>& frame);
    bool primaryFrame(std::vector<uint8_t>& frame, long long now);
    bool answerTime(long long now);
    void answerFrom(const SdlcStation::Frame& frame, long long now);
    void resetTurn();

    std::unique_ptr<CommLinkBackend> backend_;
    SdlcStation station_;
    std::function<void(const std::string&)> trace_;
    std::function<void(const char*, const std::string&)> announce_;
    int guestAddress_ = -1;
    long long eventsAt_ = 0;

    // The primary's turn (a secondary guest).
    bool waiting_ = false;              // a frame with P went out: the guest's turn
    long long deadline_ = 0;            // when its answer is overdue
    long long pollAt_ = 0;              // the next idle poll
    int unanswered_ = 0;
    SdlcStation::Frame command_;        // the XID, TEST, SNRM or DISC not answered yet
};

}  // namespace sim36::devices
