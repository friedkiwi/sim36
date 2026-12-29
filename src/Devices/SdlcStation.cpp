#include "Devices/SdlcStation.h"

#include <algorithm>
#include <utility>

#include <fmt/format.h>

namespace sim36::devices {

using namespace sdlc;

std::string sdlc::frameName(const std::vector<uint8_t>& f)
{
    if (f.empty()) return "empty frame";
    const uint8_t c = f[0];
    const char* pf = (c & kPollFinal) != 0 ? " P/F" : "";
    if (isIFrame(c)) return fmt::format("I N(S)={} N(R)={}{}, {} bytes", sendCount(c), receiveCount(c), pf, f.size() - 1);
    if (isSFrame(c)) {
        const char* kind = (c & 0x0C) == 0x00 ? "RR" : (c & 0x0C) == 0x04 ? "RNR" : (c & 0x0C) == 0x08 ? "REJ" : "S?";
        return fmt::format("{} N(R)={}{}", kind, receiveCount(c), pf);
    }
    switch (unnumbered(c)) {
    case kSnrm: return fmt::format("SNRM{}", pf);
    case kDisc: return fmt::format("DISC/RD{}", pf);
    case kUa: return fmt::format("UA{}", pf);
    case kDm: return fmt::format("DM{}", pf);
    case kFrmr: return fmt::format("FRMR{}", pf);
    case kXid: return fmt::format("XID{}, {} bytes", pf, f.size() - 1);
    case kTest: return fmt::format("TEST{}, {} bytes", pf, f.size() - 1);
    default: return fmt::format("U {:02X}", c);
    }
}

template <typename... Args>
void SdlcStation::trace(const char* format, Args&&... args) const
{
    if (hooks_.trace) hooks_.trace(fmt::format(fmt::runtime(format), std::forward<Args>(args)...));
}

namespace {

SdlcStation::Frame withInformation(uint8_t control, const std::vector<uint8_t>& information)
{
    SdlcStation::Frame f{control};
    f.insert(f.end(), information.begin(), information.end());
    return f;
}

constexpr uint8_t withPoll(uint8_t control) { return static_cast<uint8_t>(control | kPollFinal); }

}  // namespace

void SdlcStation::reset()
{
    toGuest_.clear();
    dropPius();
    state_ = State::Idle;
    await_ = Await::None;
    vs_ = vr_ = acked_ = guestNr_ = 0;
    address_ = 0x01;
    endPending_ = false;
    guestBusy_ = fresh_ = replayed_ = false;
    lastCommand_.clear();
    lastAnswer_.clear();
}

void SdlcStation::dropPius()
{
    partnerPius_.clear();
    earlyPius_.clear();
    sent_.clear();
}

void SdlcStation::queue(Frame frame, const char* what)
{
    trace("-> guest {} ({})", frameName(frame), what);
    toGuest_.push_back(std::move(frame));
}

void SdlcStation::answered(Frame frame, const char* what)
{
    await_ = Await::None;
    if (hooks_.answered) hooks_.answered();
    if (line()) lastAnswer_ = frame;
    queue(std::move(frame), what);
}

void SdlcStation::fromGuest(const Frame& frame, uint8_t address)
{
    if (frame.empty() || backend_ == nullptr) return;
    if (guestPrimary_)
        fromPrimary(frame, address);
    else
        fromSecondary(frame);
}

bool SdlcStation::takeEvent(const CommLinkEvent& e)
{
    return guestPrimary_ ? primaryEvent(e) : secondaryEvent(e);
}

// ---- counts, both roles -------------------------------------------------------

// The N(R) of a guest frame.  On a real line it frees the I-frames it
// acknowledges, and when the guest has ended its turn the rest go again.
// False for a count outside the window: the frame is ignored.
bool SdlcStation::acknowledged(uint8_t control, bool turn)
{
    const uint8_t nr = receiveCount(control);
    if (!line()) {
        guestNr_ = nr;
        return true;
    }
    const auto count = static_cast<std::size_t>((nr - guestNr_) & 7);
    if (count > sent_.size()) {
        trace("N(R)={} acknowledges frames never sent; frame dropped", nr);
        return false;
    }
    sent_.erase(sent_.begin(), sent_.begin() + static_cast<std::ptrdiff_t>(count));
    guestNr_ = nr;
    if (isSFrame(control)) guestBusy_ = (control & 0x0C) == 0x04;
    else guestBusy_ = false;
    if (turn && !sent_.empty()) {
        trace("the guest missed {} I-frames; sent again from N(S)={}", sent_.size(), nr);
        partnerPius_.insert(partnerPius_.begin(), sent_.begin(), sent_.end());
        sent_.clear();
        vs_ = nr;
    }
    return true;
}

// An I-frame from the guest: its PIU goes to the link when it is the one
// expected.  When the link is full N(R) stays, and the guest sends it again.
// True when the PIU went.
bool SdlcStation::takeInformation(const Frame& frame)
{
    const uint8_t ns = sendCount(frame[0]);
    if (ns != vr_) {
        trace("I-frame N(S)={} out of sequence (expected {}); dropped", ns, vr_);
        return false;
    }
    if (line() && writeBlocked_) return false;
    const Frame information(frame.begin() + 1, frame.end());
    const CommLinkSend sent = backend_->sendPiu(information);
    if (sent == CommLinkSend::Busy) {
        writeBlocked_ = true;
        if (line()) trace("the link's send queue is full; I-frame N(S)={} not taken", ns);
        return false;
    }
    vr_ = static_cast<uint8_t>((vr_ + 1) & 7);
    trace("PIU of {} bytes to the link: {}", information.size(), commLinkSendName(sent));
    return true;
}

SdlcStation::Frame SdlcStation::supervisory() const
{
    const uint8_t kind = line() && writeBlocked_ ? kRnr : kRr;
    return {static_cast<uint8_t>(withPoll(kind) | (vr_ << 5))};
}

// The next `count` waiting PIUs as I-frames, the last with P/F.
void SdlcStation::queueInformation(int count)
{
    for (int i = 0; i < count; i++) {
        const bool last = i == count - 1 && !(line() && writeBlocked_);
        const auto control = static_cast<uint8_t>((vr_ << 5) | (last ? kPollFinal : 0) | (vs_ << 1));
        vs_ = static_cast<uint8_t>((vs_ + 1) & 7);
        Frame piu = std::move(partnerPius_.front());
        partnerPius_.pop_front();
        queue(withInformation(control, piu), "a PIU from the partner");
        if (line()) sent_.push_back(std::move(piu));
    }
    acked_ = vr_;
}

void SdlcStation::releaseEarlyPius()
{
    while (!earlyPius_.empty()) {
        Frame piu = std::move(earlyPius_.front());
        earlyPius_.pop_front();
        if (guestPrimary_ || line())
            partnerPius_.push_back(std::move(piu));
        else
            piuToGuest(piu);
    }
}

// ---- a secondary guest: this station is the primary ------------------------------

void SdlcStation::fromSecondary(const Frame& frame)
{
    const uint8_t c = frame[0];
    const bool f = (c & kPollFinal) != 0;
    const Frame information(frame.begin() + 1, frame.end());
    if (isIFrame(c) || isSFrame(c)) {
        if (state_ != State::Normal || !acknowledged(c, f)) return;
        if (isIFrame(c) && !takeInformation(frame) && !line()) return;   // the adapter holds or drops it
        // The guest ended its turn (F): acknowledge what it sent, as a
        // primary's next poll would.
        if (!line() && f && acked_ != vr_) {
            acked_ = vr_;
            queue(supervisory(), "RR poll (acknowledgement)");
        }
        return;
    }
    switch (unnumbered(c)) {
    case kXid: backend_->sendXid(information, true, f); break;
    case kTest: backend_->sendTest(information, true, f); break;
    case kUa:
        if (state_ == State::SnrmSent) {
            state_ = State::Normal;
            showLink(Link::Contacted);
            backend_->contact();
            trace("the guest accepted SNRM: normal response mode, link ready sent to the partner");
            releaseEarlyPius();
        } else if (state_ == State::DiscSent) {
            state_ = State::Idle;
            showLink(Link::AwaitingContact);
        }
        break;
    case kDm:
        // Refused SNRM, or disconnected mode.
        if (state_ != State::Idle && !(line() && state_ == State::DiscSent)) backend_->disconnect();
        state_ = State::Idle;
        if (line()) dropPius();
        showLink(Link::AwaitingContact);
        break;
    case kDisc:   // RD from a secondary: it asks to be disconnected
        if (line() && state_ == State::DiscSent) break;
        state_ = State::DiscSent;
        backend_->disconnect();
        if (line()) dropPius();
        queue({withPoll(kDisc)}, "DISC (the guest asked, RD)");
        break;
    case kFrmr:
        trace("the guest rejected a frame (FRMR); the call is ended");
        backend_->disconnect();
        state_ = State::Idle;
        if (line()) dropPius();
        showLink(Link::AwaitingContact);
        break;
    default: trace("frame {:02X} from the guest is not carried", c); break;
    }
}

// A PIU as the primary's next I-frame: N(R) acknowledges what the guest
// sent, P asks it to answer.
void SdlcStation::piuToGuest(const Frame& piu)
{
    const auto control = static_cast<uint8_t>((vr_ << 5) | kPollFinal | (vs_ << 1));
    acked_ = vr_;
    vs_ = static_cast<uint8_t>((vs_ + 1) & 7);
    queue(withInformation(control, piu), "a PIU from the partner");
}

bool SdlcStation::primaryTurn(bool poll)
{
    if (state_ != State::Normal) return false;
    if (endPending_ && partnerPius_.empty() && sent_.empty()) {
        endPending_ = false;
        state_ = State::DiscSent;
        queue({withPoll(kDisc)}, "the call ended");
        return true;
    }
    const int count =
        guestBusy_ ? 0 : std::min(static_cast<int>(partnerPius_.size()), kWindow - static_cast<int>(sent_.size()));
    if (count == 0 && !poll && acked_ == vr_) return false;
    queueInformation(count);
    if (count == 0 || writeBlocked_) toGuest_.push_back(supervisory());   // too many to trace
    acked_ = vr_;
    return true;
}

void SdlcStation::giveUp(const char* what)
{
    trace("the guest does not answer {}; the call is ended", what);
    if (state_ != State::DiscSent) backend_->disconnect();
    state_ = State::Idle;
    endPending_ = false;
    toGuest_.clear();
    dropPius();
    showLink(Link::AwaitingContact);
}

bool SdlcStation::secondaryEvent(const CommLinkEvent& e)
{
    switch (e.kind) {
    case CommLinkEventKind::XidReceived:
        if (e.response)
            trace("XID response from the partner to a secondary; not delivered");
        else
            queue(withInformation(withPoll(kXid), e.data), "the partner's XID");
        return true;
    case CommLinkEventKind::TestReceived:
        if (!e.response) queue(withInformation(withPoll(kTest), e.data), "the partner's TEST");
        return true;
    case CommLinkEventKind::ContactReceived:
        partnerReady_ = true;
        if (state_ == State::Idle || state_ == State::DiscSent) {
            state_ = State::SnrmSent;
            vs_ = vr_ = acked_ = guestNr_ = 0;
            guestBusy_ = endPending_ = false;
            queue({withPoll(kSnrm)}, "the partner's link is ready");
        }
        return true;
    case CommLinkEventKind::PiuReceived:
        if (state_ == State::SnrmSent) {
            // The partner's link ready and its first PIU travel together; a
            // primary sends no I-frame before UA, so the PIU waits for it.
            trace("PIU from the partner before the guest's UA; held");
            earlyPius_.push_back(e.data);
        } else if (state_ != State::Normal) {
            trace("PIU from the partner before contact; discarded");
        } else if (line()) {
            partnerPius_.push_back(e.data);
        } else {
            piuToGuest(e.data);
        }
        return true;
    case CommLinkEventKind::Disconnected:
        if (line() && state_ == State::Normal) {
            endPending_ = true;   // after the PIUs that came before the end
        } else if (state_ == State::Normal || state_ == State::SnrmSent) {
            state_ = State::DiscSent;
            queue({withPoll(kDisc)}, "the call ended");
        }
        partnerReady_ = false;
        showLink(Link::AwaitingContact);
        callEnded(e);
        return true;
    case CommLinkEventKind::CarrierLost:
        // The line dropped under the call: the primary stops polling, and no
        // DISC is sent.  A contacted guest hears nothing more; its own
        // inactivity timer ends the session, and the partner's next call
        // contacts it again.
        trace("the primary is gone with the line ({}); no more polls", e.detail);
        state_ = State::Idle;
        showLink(Link::AwaitingContact);
        partnerReady_ = false;
        earlyPius_.clear();
        if (line()) {
            toGuest_.clear();
            dropPius();
        }
        callLost(e);
        return true;
    case CommLinkEventKind::LineUnusable:
    case CommLinkEventKind::PermanentError:
        // The concentrator is gone: so is the primary.  A contacted guest
        // hears nothing more; its own timers end the session.
        state_ = State::Idle;
        if (line()) {
            toGuest_.clear();
            dropPius();
        }
        showLink(Link::AwaitingContact);
        return false;
    case CommLinkEventKind::Writable: writeBlocked_ = false; return true;
    default: return false;
    }
}

// ---- a primary guest: this station is the secondary -------------------------------
//
// It answers polls itself, takes XID and TEST to the partner and back,
// answers SNRM with UA when the partner's circuit is open, and turns
// I-frames into PIUs.

// The guest's P bit gives this side the turn: the partner's PIUs as
// I-frames, the last with F, or RR with F.
void SdlcStation::answerPoll()
{
    if (endPending_ && (!line() || (partnerPius_.empty() && sent_.empty()))) {
        // On a real line RD can be lost, so it is repeated until DISC comes.
        if (!line()) {
            endPending_ = false;
            state_ = State::DiscSent;
        }
        queue({withPoll(kDisc)}, "RD: the partner ended the call");
        return;
    }
    const int outstanding = (vs_ - guestNr_) & 7;
    const int room = hooks_.room ? hooks_.room() : kWindow;
    const int count = guestBusy_ ? 0 : std::min({static_cast<int>(partnerPius_.size()), kWindow - outstanding, room});
    if (count > 0) queueInformation(count);
    if (count <= 0 || (line() && writeBlocked_))
        queue(supervisory(), line() && writeBlocked_ ? "RNR: the link's send queue is full" : "RR: nothing to send");
}

// A command the guest sent again because no answer reached it (a real line).
// While the partner's answer is awaited the repeat is not passed on; when the
// answer was lost on the line it is sent once more.
bool SdlcStation::repeated(const Frame& frame)
{
    if (frame != lastCommand_) {
        lastCommand_ = frame;
        lastAnswer_.clear();
        replayed_ = false;
        return false;
    }
    if (await_ != Await::None) {
        trace("{} repeated while the partner's answer is awaited; not passed on", frameName(frame));
        return true;
    }
    if (lastAnswer_.empty() || replayed_) {
        lastAnswer_.clear();
        replayed_ = false;
        return false;
    }
    replayed_ = true;
    queue(lastAnswer_, "the last answer again");
    return true;
}

void SdlcStation::fromPrimary(const Frame& frame, uint8_t address)
{
    if (address != 0xFF && address != 0x00) address_ = address;
    const uint8_t c = frame[0];
    const bool p = (c & kPollFinal) != 0;
    const Frame information(frame.begin() + 1, frame.end());
    if (isIFrame(c) || isSFrame(c)) {
        if (state_ != State::Normal) {
            trace("{} before the station is in normal response mode; not answered", frameName(frame));
            return;
        }
        lastCommand_.clear();
        fresh_ = false;
        if (!acknowledged(c, p)) return;
        if (isIFrame(c)) {
            const bool expected = sendCount(c) == vr_;
            if (!takeInformation(frame) && expected && !line()) return;   // the adapter holds the frame
        }
        if (p) answerPoll();
        return;
    }
    switch (unnumbered(c)) {
    case kXid:
        if (line() && repeated(frame)) break;
        if (p) await_ = Await::Xid;
        backend_->sendXid(information, false, p);
        break;
    case kTest:
        if (line() && repeated(frame)) break;
        if (p) await_ = Await::Test;
        backend_->sendTest(information, false, p);
        break;
    case kSnrm:
        if (line() && await_ == Await::Ua) {
            trace("SNRM repeated while the partner's link is awaited; not passed on");
            break;
        }
        if (line() && state_ == State::Normal && fresh_) {
            queue({withPoll(kUa)}, "UA again");
            break;
        }
        lastCommand_.clear();
        backend_->contact();
        vs_ = vr_ = acked_ = guestNr_ = 0;
        endPending_ = guestBusy_ = false;
        if (line()) {
            // The guest starts the link again: what was in flight is gone.
            partnerPius_.clear();
            sent_.clear();
        }
        if (backend_->status().circuitOpen || partnerReady_) {
            state_ = State::Normal;
            fresh_ = true;
            showLink(Link::Contacted);
            queue({withPoll(kUa)}, "UA: the circuit is open, link ready sent to the partner");
            releaseEarlyPius();
        } else {
            state_ = State::SnrmSent;
            await_ = Await::Ua;
        }
        break;
    case kDisc:
        if (state_ == State::Normal || state_ == State::SnrmSent) backend_->disconnect();
        state_ = State::Idle;
        if (line()) await_ = Await::None;
        showLink(Link::AwaitingContact);
        partnerPius_.clear();
        sent_.clear();
        endPending_ = false;
        lastCommand_.clear();
        queue({withPoll(kUa)}, "UA to DISC");
        break;
    default: trace("frame {:02X} from the guest is not carried", c); break;
    }
}

bool SdlcStation::primaryEvent(const CommLinkEvent& e)
{
    switch (e.kind) {
    case CommLinkEventKind::XidReceived:
        if (e.response && await_ == Await::Xid)
            answered(withInformation(withPoll(kXid), e.data), "the partner's XID response");
        else
            trace("XID {} from the partner not awaited by a primary; dropped", e.response ? "response" : "command");
        return true;
    case CommLinkEventKind::TestReceived:
        if (!e.response)
            backend_->sendTest(e.data, true, e.pollFinal);
        else if (await_ == Await::Test)
            answered(withInformation(withPoll(kTest), e.data), "the partner's TEST response");
        return true;
    case CommLinkEventKind::ContactReceived:
        partnerReady_ = true;
        if (await_ == Await::Ua && state_ == State::SnrmSent) {
            state_ = State::Normal;
            fresh_ = true;
            showLink(Link::Contacted);
            answered({withPoll(kUa)}, "UA: the partner's link is ready");
            releaseEarlyPius();
        }
        return true;
    case CommLinkEventKind::PiuReceived:
        if (state_ == State::Normal) {
            partnerPius_.push_back(e.data);
        } else if (state_ == State::SnrmSent || partnerReady_) {
            trace("PIU from the partner before UA; held");
            earlyPius_.push_back(e.data);
        } else {
            trace("PIU from the partner before contact; discarded");
        }
        return true;
    case CommLinkEventKind::Disconnected:
        if (state_ == State::Normal) endPending_ = true;
        if (state_ == State::SnrmSent) state_ = State::Idle;
        if (line()) await_ = Await::None;
        partnerReady_ = false;
        earlyPius_.clear();
        callEnded(e);
        return true;
    case CommLinkEventKind::Timeout:
        // The guest's own timer reports it; its next retry is a new call.
        if (line()) await_ = Await::None;
        return true;
    case CommLinkEventKind::CarrierLost:
        // The line dropped under the call: the far station stops answering,
        // with no RD.  The guest's polls meet idle detect, its ERP retries
        // run out, and SSP's recovery sends XID and SNRM again, which places
        // a new call.
        trace("the far station is gone with the line ({}); polls go unanswered", e.detail);
        state_ = State::Idle;
        await_ = Await::None;
        endPending_ = false;
        partnerReady_ = false;
        dropPius();
        if (line()) toGuest_.clear();
        showLink(Link::Lost);
        callLost(e);
        return true;
    case CommLinkEventKind::LineUnusable:
    case CommLinkEventKind::PermanentError:
        // The far station is gone with the concentrator: nothing answers.
        if (state_ != State::Idle) state_ = State::DiscSent;
        await_ = Await::None;
        dropPius();
        if (line()) toGuest_.clear();
        return false;
    case CommLinkEventKind::Writable: writeBlocked_ = false; return true;
    default: return false;
    }
}

void SdlcStation::callEnded(const CommLinkEvent& e)
{
    if (hooks_.announce) hooks_.announce("ended", "call ended" + (e.detail.empty() ? std::string() : ": " + e.detail));
}

void SdlcStation::callLost(const CommLinkEvent& e)
{
    if (hooks_.announce)
        hooks_.announce("lost", "call lost" + (e.detail.empty() ? std::string() : ": " + e.detail) +
                                    "; the station hears nothing more");
}

}  // namespace sim36::devices
