// An in-process communications link with no network behind it, for testing a
// line model.  It does three things:
//   - records every call the line model makes (sent());
//   - lets a test inject events, from any thread, through the same queue and
//     doorbell a real backend uses (inject());
//   - optionally, joins two links back to back (FakeCommLink::connect), so
//     what one line sends arrives at the other as the matching event.
// A responder hook can script a partner: it sees each call and may inject
// the partner's answer.
#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "Devices/CommLinkBackend.h"

namespace sim36::devices {

class FakeCommLink : public CommLinkBackend {
public:
    enum class Op : uint8_t { Enable, Terminate, Xid, Test, Contact, Piu, Disconnect };
    struct Call {
        Op op = Op::Enable;
        std::vector<uint8_t> data;
        bool response = false;
        bool pollFinal = false;
    };

    explicit FakeCommLink(std::string name = "fake line") : name_(std::move(name)) {}
    ~FakeCommLink() override;

    // Join two links: each one's calls become the other's events.  Either may
    // be destroyed first.
    static void connect(FakeCommLink& a, FakeCommLink& b);

    // A test's partner script: called after every recorded call, outside the
    // link's lock, so it may inject().
    void setResponder(std::function<void(const Call&, FakeCommLink&)> responder);
    // Bound the send queue: sendPiu() answers Busy while `limit` PIUs are
    // unacknowledged (see acknowledgeSent).  0, the default, means unbounded.
    void setSendLimit(std::size_t limit);
    // The partner consumed `count` PIUs: room in the send queue again, and a
    // Writable event if a send was refused meanwhile.
    void acknowledgeSent(std::size_t count);

    // Queue an event as if it had arrived from the network.  Any thread.
    void inject(CommLinkEvent event);
    // The local CP status() reports.
    void setLocalCp(std::string name, bool autodetected);
    std::vector<Call> sent() const;
    void clearSent();
    std::size_t pendingEvents() const;
    // Bytes of PIUs the line model has taken: what a real link would return
    // to its partner as credit.
    std::size_t piuBytesTaken() const;

    std::string name() const override { return name_; }
    void setDoorbell(std::function<void()> doorbell) override;
    void enable() override;
    void terminate() override;
    bool sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal) override;
    bool sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal) override;
    bool contact() override;
    CommLinkSend sendPiu(const std::vector<uint8_t>& piu) override;
    void disconnect() override;
    bool pollEvent(CommLinkEvent& out, bool canTakePiu = true) override;
    CommLinkStatus status() const override;

    // The largest information field sendPiu() accepts, as the concentrator's.
    static constexpr std::size_t kMaxInformation = 16384;

private:
    void record(Call call);
    void deliverToPeer(const Call& call);
    void ring();

    std::string name_;
    mutable std::mutex gate_;
    std::function<void()> doorbell_;
    std::function<void(const Call&, FakeCommLink&)> responder_;
    std::deque<CommLinkEvent> events_;
    std::vector<Call> calls_;
    FakeCommLink* peer_ = nullptr;
    std::string localCp_;
    bool localCpAutodetected_ = false;
    bool enabled_ = false;
    bool circuit_ = false;
    bool contacted_ = false;
    bool refusedSend_ = false;
    std::size_t sendLimit_ = 0;
    std::size_t unacknowledged_ = 0;
    std::size_t piuBytesTaken_ = 0;
    uint64_t piusSent_ = 0, piusReceived_ = 0, bytesSent_ = 0, bytesReceived_ = 0;
};

}  // namespace sim36::devices
