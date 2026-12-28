// The SDLC station at the far end of an emulated line whose traffic a
// CommLinkBackend carries.  The link knows XIDs, TEST, contact, PIUs and
// disconnects; this station turns them into frames for the guest and the
// guest's frames into them.  It always plays the role opposite the guest's:
// the secondary for a primary guest, the primary for a secondary one.
//
// Two users:
//   - the MLCA model (CommLinesMlca.cpp), which hands frames over whole and
//     in order (Medium::Adapter): nothing is lost, so nothing is sent twice,
//     and the adapter model does the polling and the timing;
//   - a real line (SdlcLineStation), where a frame can be lost or damaged
//     (Medium::Line): I-frames are kept until the guest's N(R) acknowledges
//     them, repeated commands are recognised, and a full send queue is RNR.
// Frames here are the control byte and the information field, without the
// address.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "Devices/CommLinkBackend.h"

namespace sim36::devices {

namespace sdlc {
// Control bytes, P/F off.
constexpr uint8_t kSnrm = 0x83, kDisc = 0x43, kUa = 0x63, kDm = 0x0F, kFrmr = 0x87, kXid = 0xAF, kTest = 0xE3;
constexpr uint8_t kRr = 0x01, kRnr = 0x05;
constexpr uint8_t kPollFinal = 0x10;
constexpr int kWindow = 7;

constexpr bool isIFrame(uint8_t c) { return (c & 0x01) == 0; }
constexpr bool isSFrame(uint8_t c) { return (c & 0x03) == 0x01; }
constexpr uint8_t unnumbered(uint8_t c) { return static_cast<uint8_t>(c & ~kPollFinal); }
constexpr uint8_t receiveCount(uint8_t c) { return static_cast<uint8_t>((c >> 5) & 7); }
constexpr uint8_t sendCount(uint8_t c) { return static_cast<uint8_t>((c >> 1) & 7); }
// For traces: the kind of frame, its counts and its size.
std::string frameName(const std::vector<uint8_t>& frame);
}  // namespace sdlc

class SdlcStation {
public:
    using Frame = std::vector<uint8_t>;
    enum class Medium : uint8_t { Adapter, Line };
    // The link state: SnrmSent also for a primary guest whose SNRM waits for
    // the partner.
    enum class State : uint8_t { Idle, SnrmSent, Normal, DiscSent };
    // What a primary guest waits for from the partner.
    enum class Await : uint8_t { None, Xid, Ua, Test };
    // What the owner shows of the link.
    enum class Link : uint8_t { Contacted, AwaitingContact, Lost };

    struct Hooks {
        std::function<void(const std::string&)> trace;
        std::function<void(Link)> link;
        // The call ended or was lost, for the operator.
        std::function<void(const char* state, const std::string& message)> announce;
        // An awaited answer from the partner was queued for the guest.
        std::function<void()> answered;
        // How many frames the guest can take now.
        std::function<int()> room;
    };

    explicit SdlcStation(Medium medium = Medium::Adapter) : medium_(medium) {}
    void setHooks(Hooks hooks) { hooks_ = std::move(hooks); }
    void setBackend(CommLinkBackend* backend) { backend_ = backend; }
    void setGuestPrimary(bool primary) { guestPrimary_ = primary; }
    bool guestPrimary() const { return guestPrimary_; }

    // The station forgets the link.  The two flags below are the backend's
    // and stay.
    void reset();

    // A frame from the guest; `address` counts for a primary guest only.
    void fromGuest(const Frame& frame, uint8_t address);
    // A link event.  False for one the station does not end by itself (line
    // up and down, circuits).
    bool takeEvent(const CommLinkEvent& e);

    State state() const { return state_; }
    uint8_t address() const { return address_; }
    void setAddress(uint8_t address) { address_ = address; }
    uint8_t expected() const { return vr_; }   // N(S) expected from the guest
    Await awaiting() const { return await_; }
    void stopAwaiting() { await_ = Await::None; }
    std::size_t waitingPius() const { return partnerPius_.size(); }
    // PIUs taken from the partner that the guest has not acknowledged.
    std::size_t heldPius() const { return partnerPius_.size() + earlyPius_.size() + sent_.size(); }
    // Frames for the guest, in order.
    std::deque<Frame>& toGuest() { return toGuest_; }
    const std::deque<Frame>& toGuest() const { return toGuest_; }

    // The partner signalled its link ready.
    bool partnerReady() const { return partnerReady_; }
    void setPartnerReady(bool on) { partnerReady_ = on; }
    // The link's send queue is full, until Writable.
    bool writeBlocked() const { return writeBlocked_; }
    void setWriteBlocked(bool on) { writeBlocked_ = on; }

    // ---- a real line, the guest its secondary: the primary's turn ----------
    // The next frames of the primary's turn, the last with P: I-frames as the
    // window and the guest allow, else RR or RNR when `poll`.  False when
    // there is nothing to send.
    bool primaryTurn(bool poll);
    // The guest did not answer after the retries: the call ends.
    void giveUp(const char* what);

private:
    bool line() const { return medium_ == Medium::Line; }
    void fromPrimary(const Frame& frame, uint8_t address);
    void fromSecondary(const Frame& frame);
    bool takeInformation(const Frame& frame);
    bool acknowledged(uint8_t control, bool turn);
    void answerPoll();
    bool repeated(const Frame& frame);
    void queueInformation(int count);
    void piuToGuest(const Frame& piu);
    void releaseEarlyPius();
    void queue(Frame frame, const char* what);
    void answered(Frame frame, const char* what);
    bool primaryEvent(const CommLinkEvent& e);
    bool secondaryEvent(const CommLinkEvent& e);
    void dropPius();
    void callEnded(const CommLinkEvent& e);
    void callLost(const CommLinkEvent& e);
    template <typename... Args>
    void trace(const char* format, Args&&... args) const;
    void showLink(Link link) const { if (hooks_.link) hooks_.link(link); }
    Frame supervisory() const;

    Medium medium_;
    Hooks hooks_;
    CommLinkBackend* backend_ = nullptr;
    bool guestPrimary_ = false;
    bool partnerReady_ = false;
    bool writeBlocked_ = false;

    std::deque<Frame> toGuest_;
    std::deque<Frame> partnerPius_;   // PIUs waiting to be sent to the guest
    std::deque<Frame> earlyPius_;     // PIUs that came before UA
    State state_ = State::Idle;
    Await await_ = Await::None;
    uint8_t vs_ = 0;        // N(S) of the next I-frame to the guest
    uint8_t vr_ = 0;        // N(S) expected from the guest
    uint8_t acked_ = 0;     // the last N(R) the guest was given
    uint8_t guestNr_ = 0;   // the guest's last N(R)
    uint8_t address_ = 0x01;
    bool endPending_ = false;   // the partner ended the call: RD or DISC next

    // A real line only.
    std::deque<Frame> sent_;    // PIUs sent and not acknowledged, from N(S) = guestNr_
    bool guestBusy_ = false;    // the guest's last word was RNR
    bool fresh_ = false;        // nothing came after UA
    Frame lastCommand_;         // a primary guest's last XID, TEST or DISC
    Frame lastAnswer_;          // and what it was answered
    bool replayed_ = false;
};

}  // namespace sim36::devices
