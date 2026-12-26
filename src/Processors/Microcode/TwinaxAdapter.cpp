#include "Processors/Microcode/TwinaxAdapter.h"

#include <algorithm>

namespace sim36::processors::microcode {

namespace {

// Adapter status 1 (IOS 2).
constexpr uint8_t kSt1SerdesTimeout = 0x80;
constexpr uint8_t kSt1LengthCheck = 0x40;
constexpr uint8_t kSt1Overrun = 0x20;
constexpr uint8_t kSt1ParityCheck = 0x10;
constexpr uint8_t kSt1Checks = 0xF8;
constexpr uint8_t kSt1OpActive = 0x04;
constexpr uint8_t kSt1ReceiveEnable = 0x01;
// Adapter status 2 (IOS 3).
constexpr uint8_t kSt2ProgramRequest = 0x80;
constexpr uint8_t kSt2OpEnd = 0x40;
constexpr uint8_t kSt2AnyCheck = 0x20;
constexpr uint8_t kSt2Timer = 0x10;
constexpr uint8_t kSt2CarryDetect = 0x04;
// Control latches (IOS 1).
constexpr uint8_t kCtlSpare = 0x80;
constexpr uint8_t kCtlDiagnostic = 0x40;
constexpr uint8_t kCtlSampledReceive = 0x01;
// SICB flags (the low byte of word 0).
constexpr uint8_t kSicbReceive = 0x80;
constexpr uint8_t kSicbChain = 0x40;
constexpr uint8_t kSicbTransmit = 0x20;
// The longest chain the adapter follows before it gives up on a loop.
constexpr int kMaxBlocks = 64;

}  // namespace

TwinaxAdapter::TwinaxAdapter(Variant variant, TwinaxCabling* stations) : variant_(variant), stations_(stations)
{
    reset();
}

void TwinaxAdapter::reset()
{
    ctl_ = 0;
    st1_ = 0;
    st2_ = 0;
    tx_ = 0;
    serdes_ = 0;
    rx_ = 0;
    count_ = 0;
    mask_ = 0xF0;
    enable3_ = enable4_ = false;
    req3_ = req4_ = false;
    timer_ = false;
    pending_.clear();
    receiving_ = false;
    receiveErrors_ = 0;
}

uint8_t TwinaxAdapter::controlLatches() const
{
    return static_cast<uint8_t>((ctl_ & 0xE3) | ((rx_ >> 6) & 0x1C));
}

uint8_t TwinaxAdapter::status2() const
{
    uint8_t v = st2_;
    if (timer_) v |= kSt2Timer;
    if (st1_ & kSt1Checks) v |= kSt2AnyCheck;
    if (count_ == 0x1FF) v |= kSt2CarryDetect;
    return v;
}

void TwinaxAdapter::schedule(uint64_t at, std::function<void()> action)
{
    pending_.push_back(Event{at, sequence_++, std::move(action)});
    std::stable_sort(pending_.begin(), pending_.end(), [](const Event& a, const Event& b) {
        return a.at != b.at ? a.at < b.at : a.sequence < b.sequence;
    });
}

void TwinaxAdapter::advanceTo(uint64_t now)
{
    now_ = std::max(now_, now);
    // The 1-ms timer sets its latch once a period; only the adapter reset
    // clears it.
    if (timerDue_ == 0) timerDue_ = now_ + kTimerPeriod;
    if (now_ >= timerDue_) {
        timer_ = true;
        timerDue_ = now_ + kTimerPeriod - ((now_ - timerDue_) % kTimerPeriod);
    }
    while (!pending_.empty() && pending_.front().at <= now_) {
        Event e = std::move(pending_.front());
        pending_.erase(pending_.begin());
        e.action();
    }
    updateRequests();
}

void TwinaxAdapter::updateRequests()
{
    if (enable3_ && (((st2_ & kSt2ProgramRequest) && !(mask_ & 0x80)) || ((st2_ & kSt2OpEnd) && !(mask_ & 0x40))))
        req3_ = true;
    if (enable4_ && (((st2_ & kSt2OpEnd) && !(mask_ & 0x20)) || (timer_ && !(mask_ & 0x10)))) req4_ = true;
}

uint8_t TwinaxAdapter::chainRegister(const TwinaxHost& host, int k)
{
    const CspRegisterFile regs(*host.state, *host.family);
    return regs.workRegister(CspLevel::L4, 4 + (k & 3));
}

TwinaxStation* TwinaxAdapter::station(uint8_t port, uint8_t address) const
{
    if (stations_ == nullptr || (ctl_ & kCtlDiagnostic)) return nullptr;
    TwinaxStation* st = stations_->at(port, address);
    return st != nullptr && st->present() ? st : nullptr;
}

// IOL 8 v: run the SICB chain the driving processor's level 4 work register
// 4 + (v & 3) points at.  Word 0 of a block: port (bits 12-15), station
// address (bits 8-10), flags; word 1: the count less one (high byte) and the
// command (low byte).  The frames go out at once; the station's answer
// reaches storage byte by byte, one frame time apart, and op end comes when
// the chain is done.
// A chain in diagnostic mode: the line is wrapped inside the adapter.  Every
// byte the adapter fetches for the chain, from its first word on (the
// blocks' own two words as well as their data), goes out and comes straight
// back.  A receive block stores the next `count` bytes of that wrapped
// stream after itself; the count is nine bits, word 0 bit 01 the ninth.  A
// block without the receive flag sends `count - 1` data bytes after its two
// words.  Nothing reaches a station, no time-out runs, and the whole chain
// completes inside the IOL 8 that starts it, with op end at once.
void TwinaxAdapter::wrapChain(const TwinaxHost& host, uint8_t chainLsr)
{
    CspState& s = *host.state;
    ControlStore& cs = *host.controlStore;
    const uint16_t start = s.lsr[chainLsr];
    uint32_t wrapped = 2u * start;   // the next wrapped byte, as a byte address
    uint16_t a = start;
    for (int block = 0; block < kMaxBlocks; ++block) {
        const uint16_t w0 = cs.word(a);
        const uint16_t w1 = cs.word(static_cast<uint16_t>(a + 1));
        a = static_cast<uint16_t>(a + 2);
        const auto flags = static_cast<uint8_t>(w0 & 0xFF);
        const int count = (((w0 & 0x01) << 8) | (w1 >> 8)) + 1;
        if (flags & kSicbReceive) {
            const uint32_t base = 2u * a;
            for (int i = 0; i < count; ++i)
                cs.setByte((base + static_cast<uint32_t>(i)) & 0x1FFFF, cs.byte((wrapped++) & 0x1FFFF));
            a = static_cast<uint16_t>(a + (count + 1) / 2);
        } else {
            a = static_cast<uint16_t>(a + count / 2);
        }
        if (!(flags & kSicbChain)) break;
    }
    s.lsr[chainLsr] = a;
    st1_ &= static_cast<uint8_t>(~0x07);
    st2_ |= kSt2OpEnd;
    updateRequests();
}

void TwinaxAdapter::startChain(const TwinaxHost& host, uint8_t select)
{
    st2_ &= static_cast<uint8_t>(~(kSt2OpEnd | kSt2AnyCheck));
    st1_ &= static_cast<uint8_t>(~0xFB);
    st1_ |= kSt1OpActive;
    const uint8_t chainLsr = chainRegister(host, select);
    if (ctl_ & kCtlDiagnostic) {
        wrapChain(host, chainLsr);
        return;
    }
    CspState& s = *host.state;
    ControlStore& cs = *host.controlStore;
    uint16_t a = s.lsr[chainLsr];
    uint64_t t = now_;
    bool timeout = false;
    for (int block = 0; block < kMaxBlocks; ++block) {
        const uint16_t w0 = cs.word(a);
        const uint16_t w1 = cs.word(static_cast<uint16_t>(a + 1));
        a = static_cast<uint16_t>(a + 2);
        const auto port = static_cast<uint8_t>(w0 >> 12);
        const auto address = static_cast<uint8_t>((w0 >> 8) & 7);
        const auto flags = static_cast<uint8_t>(w0 & 0xFF);
        const auto command = static_cast<uint8_t>(w1 & 0xFF);
        const int extra = w1 >> 8;
        TwinaxStation* st = station(port, address);
        if (!(flags & (kSicbReceive | kSicbChain | kSicbTransmit)) && (select & 0x31) == 0x01) {
            // Data from main storage: the count comes from word 1's high
            // byte and the partner register (work register 4 + (select & 2))
            // advances by it; the chain register stops on word 1.  Only
            // with select bits 30 off: with them on (31, 33) a block with
            // no flags ends the chain as it does for an even select.
            const uint8_t dataLsr = chainRegister(host, select & 2);
            s.lsr[dataLsr] = static_cast<uint16_t>(s.lsr[dataLsr] + extra + 1);
            a = static_cast<uint16_t>(a - 1);
            t += kFrameTime * static_cast<uint64_t>(extra + 1);
            break;
        }
        if (flags & kSicbReceive) {
            // The command goes out, then up to count bytes come back, two to
            // a word from the word after the block.  Each answer frame is
            // two bytes: its data, then its address field.
            t += kFrameTime;
            const int n = extra + 1;
            st1_ |= kSt1ReceiveEnable;
            ctl_ |= kCtlSampledReceive;
            const std::vector<TwinaxFrame> frames =
                st != nullptr ? st->receive({command}) : std::vector<TwinaxFrame>{};
            if (frames.empty()) {
                timeout = true;
                t += kTimeout;
                break;
            }
            std::vector<uint8_t> answer;
            // Each frame goes to storage as its data, then its address
            // field; the last frame, the one with the end-of-message
            // address, as its data alone.
            for (std::size_t k = 0; k < frames.size(); ++k) {
                answer.push_back(frames[k].data);
                if (k + 1 < frames.size() || frames[k].address != kTwinaxEndOfMessage) answer.push_back(frames[k].address);
            }
            receiving_ = true;
            const uint16_t base = a;
            const TwinaxHost h = host;
            const int stored = std::min(static_cast<int>(answer.size()), n);
            for (int i = 0; i < stored; ++i) {
                t += kFrameTime;
                const uint8_t b = answer[static_cast<std::size_t>(i)];
                schedule(t, [this, h, chainLsr, base, i, b]() {
                    if (!receiving_) return;
                    // No cycle steal while the processor is on its
                    // machine-check level: the byte is lost.
                    if (h.state->level == CspLevel::MachineCheck) {
                        st1_ |= kSt1Overrun;
                        return;
                    }
                    const auto w = static_cast<uint16_t>(base + i / 2);
                    const uint16_t old = h.controlStore->word(w);
                    if (i % 2 == 0) {
                        h.controlStore->setWord(w, static_cast<uint16_t>((b << 8) | (old & 0xFF)));
                    } else {
                        h.controlStore->setWord(w, static_cast<uint16_t>((old & 0xFF00) | b));
                        h.state->lsr[chainLsr] = static_cast<uint16_t>(w + 1);
                    }
                });
            }
            if (static_cast<int>(answer.size()) != n) {
                // Short: a length check; long: overrun too.  Either way the
                // adapter waits out the time-out.
                receiveErrors_ = static_cast<uint8_t>(kSt1LengthCheck |
                                                      (static_cast<int>(answer.size()) > n ? kSt1Overrun : 0));
                timeout = true;
                t += kFrameTime * static_cast<uint64_t>(std::max(0, static_cast<int>(answer.size()) - n)) + kTimeout;
            } else {
                receiveErrors_ = 0;
            }
            a = static_cast<uint16_t>(base + (stored + 1) / 2);
            if (!(flags & kSicbChain)) break;
            a = static_cast<uint16_t>(base + (n + 1) / 2);
            continue;
        }
        if (flags & kSicbTransmit) {
            // The command, then `extra` data bytes from the words after the
            // block, two to a word.
            if (st != nullptr) {
                std::vector<uint8_t> out{command};
                for (int j = 0; j < extra; ++j) {
                    const uint16_t w = cs.word(static_cast<uint16_t>(a + j / 2));
                    out.push_back(static_cast<uint8_t>(j % 2 == 0 ? w >> 8 : w & 0xFF));
                }
                st->receive(out);
            }
            a = static_cast<uint16_t>(a + (extra + 1) / 2);
            t += kFrameTime * static_cast<uint64_t>(extra + 1);
        }
        if (!(flags & kSicbChain)) break;
    }
    const uint16_t end = a;
    CspState* state = host.state;
    schedule(t, [this, state, chainLsr, end, timeout]() {
        state->lsr[chainLsr] = end;
        st1_ &= static_cast<uint8_t>(~0x07);
        ctl_ &= static_cast<uint8_t>(~kCtlSampledReceive);
        if (receiving_) st1_ |= receiveErrors_;
        receiving_ = false;
        if (timeout) st1_ |= kSt1SerdesTimeout;
        st2_ |= kSt2OpEnd;
    });
}

void TwinaxAdapter::ioLoad(const TwinaxHost& host, uint8_t m, uint8_t v)
{
    m &= 0xF;
    // Driving the line while a station answers garbles it.
    if (m == 0x2 && receiving_) st1_ |= kSt1ParityCheck;
    if (variant_ == Variant::DirectSerdes && (m == 0x2 || m == 0xF || m == 0x7)) {
        // Bits 07 of IOL 2 are SERDES bits 8-10 and bits 30 two latches
        // that read back as IOS 1 bits 03; IOL F loads the SERDES; IOL 7
        // shifts it right, filling ones from bit 14.  IOS 0 / 1 read it.
        if (m == 0x2) {
            tx_ = static_cast<uint16_t>(((v & 0x07) << 8) | (tx_ & 0xFF));
            ctl_ = static_cast<uint8_t>((ctl_ & ~0x03) | ((v >> 4) & 0x03));
        } else if (m == 0xF) {
            serdes_ = static_cast<uint16_t>((tx_ & 0x700) | v);
        } else {
            serdes_ = static_cast<uint16_t>((serdes_ >> 1) | 0x4000);
        }
        rx_ = serdes_ & 0x7FF;
        updateRequests();
        return;
    }
    switch (m) {
    case 0x0:   // diagnostic mode on, with op active
        ctl_ |= kCtlDiagnostic;
        st1_ |= kSt1OpActive;
        break;
    case 0x1:   // diagnostic mode off; the byte counter clears
        ctl_ &= static_cast<uint8_t>(~kCtlDiagnostic);
        st1_ &= static_cast<uint8_t>(~kSt1OpActive);
        count_ = 0;
        break;
    case 0x2: tx_ = static_cast<uint16_t>(((v & 0x07) << 8) | (tx_ & 0xFF)); break;
    case 0x3: req3_ = false; break;
    case 0x4: rx_ = serdes_; break;
    case 0x5:
        tx_ = static_cast<uint16_t>((tx_ & 0x700) | v);
        if (ctl_ & kCtlDiagnostic) count_ = static_cast<uint16_t>((count_ + 1) & 0x1FF);
        break;
    case 0x6: mask_ = v; break;
    case 0x7: serdes_ = static_cast<uint16_t>(serdes_ >> 1); break;
    case 0x8: startChain(host, v); break;
    case 0xC: enable3_ = true; break;
    case 0xD: enable3_ = false; break;
    case 0xF: serdes_ = tx_; break;
    default: break;
    }
    updateRequests();
}

uint8_t TwinaxAdapter::ioSense(uint8_t m)
{
    switch (m & 0xF) {
    case 0x0: return static_cast<uint8_t>(rx_ & 0xFF);
    case 0x1: return controlLatches();
    case 0x2: return st1_;
    case 0x3: return status2();
    default: return 0x00;
    }
}

void TwinaxAdapter::ioControlLoad(const TwinaxHost&, uint8_t m, uint8_t)
{
    switch (m & 0xF) {
    case 0x0: enable4_ = true; break;
    case 0x1:
        // Op end and the status 1 checks reset together.
        st2_ &= static_cast<uint8_t>(~kSt2OpEnd);
        st1_ &= static_cast<uint8_t>(~kSt1Checks);
        break;
    case 0x2: req4_ = false; break;
    case 0x3: enable4_ = false; break;
    case 0x4: break;   // the timer handlers issue it; it does not reset the timer latch
    case 0x5: ctl_ |= kCtlSpare; break;
    case 0x6: ctl_ &= static_cast<uint8_t>(~kCtlSpare); break;
    case 0xC: st2_ |= kSt2ProgramRequest; break;
    case 0xD: st2_ &= static_cast<uint8_t>(~kSt2ProgramRequest); break;
    case 0xF:
        reset();
        timerDue_ = now_ + kTimerPeriod;
        break;
    default: break;
    }
    updateRequests();
}

}  // namespace sim36::processors::microcode
