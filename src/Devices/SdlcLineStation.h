// An SdlcStation on a real line: the far end of an SdlcLine, with a
// CommLinkBackend behind it.  It finds the guest's role from what the guest
// does (Role below) and plays the other one.  For a primary guest it speaks only when the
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
    // How long a guest has compared its address, and sent nothing, before a
    // call makes it the secondary, ASSUMED: a primary loads the address too,
    // just before its first frame.
    static constexpr long long kListenNs = 1000LL * 1000 * 1000;

    // The guest's role, found anew each time it opens the line.  A guest
    // that sends SNRM, XID or TEST unasked is the primary.  One that only
    // listens for its own address is the secondary once a call comes in; the
    // call waits until then.
    enum class Role : uint8_t { Unknown, Primary, Secondary };

    explicit SdlcLineStation(std::unique_ptr<CommLinkBackend> backend);

    void setTrace(std::function<void(const std::string&)> trace) { trace_ = std::move(trace); }
    // Messages for the operator; the first argument names the state, so that
    // repeats can be held back.
    void setAnnounce(std::function<void(const std::string&, const std::string&)> announce) { announce_ = std::move(announce); }

    void lineOpened() override;
    void lineClosed() override;
    void lineRestored() override;
    void guestAddress(int address) override;
    void frameFromGuest(const std::vector<uint8_t>& frame, long long now) override;
    bool nextFrame(std::vector<uint8_t>& frame, long long now) override;
    void idle(long long now) override { takeEvents(now); }
    // From the opening of the line until it closes, except while the link to
    // the concentrator is down or refused.  So the first connection counts,
    // and a machine without a network runs at its own speed.
    bool live() const override { return open_ && !linkDown_; }
    std::string describe() const override;

    Role role() const { return role_; }
    CommLinkBackend& backend() { return *backend_; }
    const SdlcStation& station() const { return station_; }

private:
    void note(const std::string& text) const { if (trace_) trace_(text); }
    void announce(const std::string& state, const std::string& text) const { if (announce_) announce_(state, text); }
    void start();
    void takeEvents(long long now);
    void linkEvent(const CommLinkEvent& e);
    void decide(Role role);
    void awaitRole(long long now);
    bool take(std::vector<uint8_t>& frame);
    bool primaryFrame(std::vector<uint8_t>& frame, long long now);
    bool answerTime(long long now);
    void answerFrom(const SdlcStation::Frame& frame, long long now);
    void resetTurn();

    std::unique_ptr<CommLinkBackend> backend_;
    SdlcStation station_;
    std::function<void(const std::string&)> trace_;
    std::function<void(const std::string&, const std::string&)> announce_;
    bool open_ = false;
    bool linkDown_ = false;
    int guestAddress_ = -1;
    Role role_ = Role::Unknown;
    long long listeningSince_ = -1;         // when the guest's address was first seen, -1 when not yet
    std::vector<CommLinkEvent> held_;       // a call that came before the role was known
    long long eventsAt_ = 0;

    // The primary's turn (a secondary guest).
    bool waiting_ = false;              // a frame with P went out: the guest's turn
    long long deadline_ = 0;            // when its answer is overdue
    long long pollAt_ = 0;              // the next idle poll
    int unanswered_ = 0;
    SdlcStation::Frame command_;        // the XID, TEST, SNRM or DISC not answered yet
};

}  // namespace sim36::devices
