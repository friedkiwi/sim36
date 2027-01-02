#include "Processors/Microcode/BusCoupler.h"

#include <algorithm>
#include <bitset>

#include <fmt/format.h>

#include "Processors/Microcode/CspRegisterFile.h"

namespace sim36::processors::microcode {

namespace {

constexpr uint8_t kCebInvalidDeviceAddress = 0x40;
constexpr uint8_t kCebBadParityIn = 0x20;

// The I/O ATR group the coupler's main storage cycle steals go through.
constexpr uint8_t kIoAtrGroup = 0xE0;

// IOL 6 enable bits on the CSP/S side.
constexpr uint8_t kEnableMaster = 0x01;
constexpr uint8_t kEnableOpEnd = 0x02;
constexpr uint8_t kEnableA = 0x08;
constexpr uint8_t kEnableB = 0x10;

uint16_t halfUp(uint16_t count) { return static_cast<uint16_t>((count + 1) / 2); }

// A block's count: eleven bits, zero meaning all 2048 bytes.
constexpr uint16_t kFullCount = 0x800;

// The CSP/S's IOL 4: bits 0E the pause between blocks in microseconds,
// -1 for "inhibit"; bit 80 block mode with bits 70 the block length.
int pacerPause(int pacer)
{
    switch (pacer & 0x0E) {
    case 0x0E: return 0;
    case 0x08: return 6;
    case 0x06: return 14;
    case 0x0A: return 22;
    case 0x02: return 30;
    case 0x00: return 38;
    case 0x04: return 46;
    default: return -1;   // 0C
    }
}

int pacerBlock(int pacer)
{
    static constexpr int kLengths[8] = {1, 4, 16, 32, 64, 128, 256, 2};
    return (pacer & 0x80) ? kLengths[(pacer >> 4) & 7] : 2;
}

}  // namespace

// ---- the coupler as the CSP/I sees it (its device F0) -------------------------

// A card on the CSP/I's channel whose lines are a mask.  As on the CSP/S's
// channel, a line that is up sets its level's request at the next sample; one
// that falls resets it (followLines(), after every command and advance).
class LinedCard : public CspAttachment {
public:
    void connect(CspChannelHost& host) override { host_ = &host; }
    uint8_t interruptLines() const override { return lines(); }

protected:
    virtual uint8_t lines() const = 0;
    void followLines()
    {
        const uint8_t now = lines();
        const auto fell = static_cast<uint8_t>(last_ & ~now);
        for (int k = 1; k <= 4; ++k)
            if ((fell & (1u << k)) && host_ != nullptr) host_->resetInterruptRequest(k);
        last_ = now;
    }

    // The lines as last followed (CspCheckpoint.cpp has the card's part).
    void checkpointLines(CspArchive& a) { a.io(last_); }

private:
    CspChannelHost* host_ = nullptr;
    uint8_t last_ = 0;
};

class BusCoupler::ControllerSide final : public LinedCard {
public:
    explicit ControllerSide(BusCoupler& bc) : bc_(bc) {}

    void checkpoint(CspArchive& a) override
    {
        a.section("bus coupler controller side");
        checkpointLines(a);
        a.io(tag_);
        a.io(countHigh_);
        a.io(conditions_);
        a.io(enables_);
        a.io(request_);
        a.io(level1Request_);
        a.io(level1Enabled_);
    }

    bool answers(uint8_t device) const override { return device == kBroadcast; }

    void ioLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        switch (m & 0xF) {
        case 0x0: tag_ = v; break;
        case 0x1: bc_.db1_ = v; break;
        case 0x2: bc_.db2_ = v; break;
        case 0x3: request_ = false; break;
        case 0x4:
            // Any non-zero byte enables level 1; zero disables and drops it.
            level1Enabled_ = v != 0;
            if (v == 0) level1Request_ = false;
            break;
        case 0x5: countHigh_ = v; break;
        case 0x6: enables_ |= v; break;
        case 0x7: enables_ &= static_cast<uint8_t>(~v); break;
        default: break;
        }
        levelFive();
        followLines();
        bc_.changed_ = true;
    }

    uint8_t ioSense(uint8_t, uint8_t m) override
    {
        switch (m & 0xF) {
        case 0x0: return bc_.db2_;
        case 0x1: return bc_.db1_;
        case 0x2: return conditionsByte();
        case 0x3: return level1Request_ ? 0x01 : 0x00;
        default: return 0x00;
        }
    }

    // IOS 2: the conditions change by the CSP/I's own commands and the
    // CSP/S's, before each of which the coupler settles the CSP/I.
    bool steadySense(uint8_t m, uint8_t& value) const override
    {
        if (m != 0x2) return false;
        value = conditionsByte();
        return true;
    }

    uint8_t lines() const override { return level1Request_ && level1Enabled_ ? 0x02 : 0x00; }

    void ioControlLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        CspState& c = bc_.cspi_->state();
        switch (m & 0xF) {
        case 0x2: {
            // A block started by the CSP/I: its address register is LSR 14
            // + (count high bits 30); a low-byte start on the CSP/S's side
            // is tag bit 04.
            auto count = static_cast<uint16_t>(((countHigh_ & 0x07) << 8) | v);
            if (count == 0) count = kFullCount;
            const auto ar = static_cast<uint8_t>(ControllerProcessor::kLoadAddressLsr + ((countHigh_ >> 4) & 3));
            bc_.transfer((countHigh_ & 0x40) != 0, count, tag_, countHigh_, (tag_ & 0x04) != 0, c.lsr[ar], true);
            c.lsr[ar] = static_cast<uint16_t>(c.lsr[ar] + halfUp(count));
            conditions_ |= 0x80;
            break;
        }
        case 0x5:
            // The CSP/I raises conditions for the CSP/S: 04 A, 08 B.
            if (v & 0x04) bc_.conditions_ |= kConditionA;
            if (v & 0x08) bc_.conditions_ |= kConditionB;
            bc_.updateRequest();
            break;
        case 0x6:
            // Reset its own conditions.  The op end latch is one for both
            // sides: 80 clears the CSP/S's as well.
            if (v & 0x01) conditions_ &= static_cast<uint8_t>(~0x10);
            if (v & 0x02) conditions_ &= static_cast<uint8_t>(~0x08);
            if (v & 0x04) conditions_ &= static_cast<uint8_t>(~0x04);
            if (v & 0x20) conditions_ &= static_cast<uint8_t>(~0x02);
            if (v & 0x80) {
                conditions_ &= static_cast<uint8_t>(~0x80);
                bc_.conditions_ &= static_cast<uint8_t>(~kOpEnd);
            }
            break;
        case 0x7:
            // A request of its own: 20 always, 02 only with the master
            // enable on; 01 raises its level 1.
            if ((v & 0x20) || ((v & 0x02) && (enables_ & 0x01))) request_ = true;
            if (v & 0x01) level1Request_ = true;
            break;
        default: break;
        }
        levelFive();
        followLines();
        bc_.changed_ = true;
    }

    uint8_t ioControlSense(uint8_t, uint8_t) override { return 0x00; }
    bool ioCondition(uint8_t, uint8_t) override { return false; }

    // RDCS / WTCS at F0: one byte between storage and a data buffer, the
    // modifier's bits 07 naming it (1 DB1, 2 DB2).
    void ioStorage(uint8_t, uint8_t m, bool toStorage, uint8_t& value) override
    {
        const int r = m & 7;
        if (toStorage) {
            if (r == 1) value = bc_.db1_;
            else if (r == 2) value = bc_.db2_;
        } else {
            if (r == 1) bc_.db1_ = value;
            else if (r == 2) bc_.db2_ = value;
        }
    }

    uint8_t interruptStatus(uint8_t) const override { return 0x00; }
    void advance(uint64_t, uint64_t) override
    {
        levelFive();
        followLines();
    }
    // A request that is up goes on trying level 5 while that is enabled; the
    // channel asks again when the CSP/I enables it.
    uint64_t nextDue() const override { return requestUp() && levelFiveOpen() ? 0 : kNever; }

    // The CSP/S's IOCL 6 80: the shared op end latch goes.
    void resetOpEnd()
    {
        conditions_ &= static_cast<uint8_t>(~0x80);
        followLines();
    }

    // The CSP/S's IOCL 7 v raises the CSP/I's conditions: bits 01, 02, 04,
    // 08 set 10, 08, 04, 02, the low four bits in reverse order.  So 01, 02
    // and 04 each name the condition the same bit of the CSP/I's IOCL 6
    // resets, and 02 (a new command for the controller) is its 08.
    void attention(uint8_t v)
    {
        if (v & 0x01) conditions_ |= 0x10;
        if (v & 0x02) conditions_ |= 0x08;
        if (v & 0x04) conditions_ |= 0x04;
        if (v & 0x08) conditions_ |= 0x02;
        levelFive();
    }

    std::vector<std::string> describe() const override
    {
        return {fmt::format("F0 bus coupler, controller side: {}", text())};
    }

    std::string text() const
    {
        return fmt::format("side IOS 2 {:02X} enables {:02X}", conditions_ | (requestUp() ? 1 : 0), enables_);
    }

private:
    bool requestUp() const
    {
        if (!(enables_ & 0x01)) return false;
        if (request_) return true;
        return ((enables_ & 0x10) && (conditions_ & 0x10)) || ((enables_ & 0x20) && (conditions_ & 0x08)) ||
               ((enables_ & 0x40) && (conditions_ & 0x04)) || ((enables_ & 0x02) && (conditions_ & 0x80));
    }

    uint8_t conditionsByte() const { return static_cast<uint8_t>(conditions_ | (requestUp() ? 0x01 : 0x00)); }
    bool levelFiveOpen() const
    {
        const CspState& c = bc_.cspi_->state();
        return c.externalIl5Enabled && c.il5InterruptEnabled;
    }

    // The request reaches the CSP/I's level 5 as an external request.
    void levelFive()
    {
        if (requestUp() && levelFiveOpen()) bc_.cspi_->state().request[5] = true;
    }

    BusCoupler& bc_;
    uint8_t tag_ = 0;
    uint8_t countHigh_ = 0;
    uint8_t conditions_ = 0;   // 10 / 08 / 04 / 02 from the CSP/S, 80 its own op end
    uint8_t enables_ = 0;
    bool request_ = false;
    bool level1Request_ = false;
    bool level1Enabled_ = false;
};

// ---- the adapter as the CSP/I's device C0 ------------------------------------

class BusCoupler::AdapterPort final : public LinedCard {
public:
    explicit AdapterPort(BusCoupler& bc) : bc_(bc) {}

    // The adapter's own state is the coupler's to save.
    void checkpoint(CspArchive& a) override
    {
        a.section("bus coupler adapter port");
        checkpointLines(a);
    }

    bool answers(uint8_t device) const override { return device == 0xC0; }
    void ioLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        sync();
        bc_.adapter_->ioLoad(bc_.cspiAsTwinax(), m, v);
        followLines();
        bc_.changed_ = true;
    }
    uint8_t ioSense(uint8_t, uint8_t m) override
    {
        sync();
        const uint8_t v = bc_.adapter_->ioSense(m);
        followLines();
        bc_.changed_ = true;
        return v;
    }
    void ioControlLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        sync();
        bc_.adapter_->ioControlLoad(bc_.cspiAsTwinax(), m, v);
        followLines();
        bc_.changed_ = true;
    }
    uint8_t ioControlSense(uint8_t, uint8_t) override { return 0x00; }
    bool ioCondition(uint8_t, uint8_t) override { return false; }
    void ioStorage(uint8_t, uint8_t, bool, uint8_t&) override {}
    // SILSB at the CSP/I's levels 3 and 4 answers 20.
    uint8_t interruptStatus(uint8_t a) const override
    {
        const TwinaxAdapter& t = *bc_.adapter_;
        return (a == 0x30 && t.level3Request()) || (a == 0x40 && t.level4Request()) ? 0x20 : 0x00;
    }
    std::vector<std::string> describe() const override
    {
        const TwinaxAdapter& t = *bc_.adapter_;
        return {fmt::format("C0 twinax adapter: latches {:02X} status {:02X} {:02X}{}{}", t.controlLatches(),
                            t.status1(), t.status2(), t.level3Request() ? ", level 3 request" : "",
                            t.level4Request() ? ", level 4 request" : "")};
    }
    uint8_t lines() const override
    {
        const TwinaxAdapter& t = *bc_.adapter_;
        return static_cast<uint8_t>((t.level3Request() ? 0x08 : 0) | (t.level4Request() ? 0x10 : 0));
    }
    void advance(uint64_t, uint64_t) override
    {
        sync();
        followLines();
        bc_.changed_ = true;
    }
    uint64_t nextDue() const override { return bc_.adapter_->nextDue(); }

private:
    void sync() { bc_.adapter_->advanceTo(bc_.cspi_->state().clockTime); }
    BusCoupler& bc_;
};

// ---- the coupler ---------------------------------------------------------------

BusCoupler::BusCoupler(uint8_t address, const BusCouplerHost& host, TwinaxCabling* stations)
    : address_(address), host_(host), cspi_(std::make_unique<ControllerProcessor>()),
      adapter_(std::make_unique<TwinaxAdapter>(TwinaxAdapter::Variant::DirectSerdes, stations))
{
    // The configuration the system loads at IPL: level 4, and the SILSB /
    // IOS 4 bits per address (C0 3A: SILSB 20; 90 30: SILSB 80).
    level_ = 4;
    config_ = address == 0x90 ? 0x30 : 0x3A;
    auto side = std::make_unique<ControllerSide>(*this);
    side_ = side.get();
    cspi_->channel().attach(std::move(side));
    cspi_->channel().attach(std::make_unique<AdapterPort>(*this));
}

BusCoupler::~BusCoupler() = default;

TwinaxHost BusCoupler::hostAsTwinax() const
{
    return TwinaxHost{host_.state, host_.controlStore, host_.family};
}

TwinaxHost BusCoupler::cspiAsTwinax()
{
    return TwinaxHost{&cspi_->state(), &cspi_->controlStore(), &cspi_->family()};
}

void BusCoupler::updateRequest()
{
    if (!(enables_ & kEnableMaster)) return;
    if (((conditions_ & kOpEnd) && (enables_ & kEnableOpEnd)) || ((conditions_ & kConditionA) && (enables_ & kEnableA)) ||
        ((conditions_ & kConditionB) && (enables_ & kEnableB)))
        request_ = true;
}

uint8_t BusCoupler::interruptLines() const
{
    bool up = false;
    if (transparent_)
        up = adapter_->level3Request() || adapter_->level4Request();
    else
        up = request_ && (enables_ & kEnableMaster);
    return up ? static_cast<uint8_t>(1u << level_) : 0;
}

uint8_t BusCoupler::interruptStatus(uint8_t interruptAddress) const
{
    if (interruptLines() == 0 || interruptAddress != (level_ << 4)) return 0;
    return static_cast<uint8_t>(0x80 >> (config_ & 7));
}

uint8_t BusCoupler::interruptStatusByte() const
{
    return static_cast<uint8_t>(conditions_ | (request_ ? 0x02 : 0x00));
}

// The levels the coupler holds a request on.  The master enable gates the
// line that sets the CSP/S's level request, but turning it off is not the
// coupler's reset of its request: the level stays until the request latch
// itself goes (IOL 3, IOCL 0, IOCL 6 02), so a handler that masks first
// still runs on to its IOL 3 (section 18.2).
uint8_t BusCoupler::heldLines() const
{
    bool held = false;
    if (transparent_)
        held = adapter_->level3Request() || adapter_->level4Request();
    else
        held = request_;
    return held ? static_cast<uint8_t>(1u << level_) : 0;
}

void BusCoupler::followLines()
{
    const uint8_t now = heldLines();
    const auto fell = static_cast<uint8_t>(lines_ & ~now);
    for (int k = 1; k <= 4; ++k)
        if ((fell & (1u << k)) && channel_ != nullptr) channel_->resetInterruptRequest(k);
    lines_ = now;
}

void BusCoupler::advance(uint64_t, uint64_t instructions)
{
    const uint64_t caughtUp = std::min(ahead_, instructions);
    ahead_ -= caughtUp;
    uint64_t steps = instructions - caughtUp;
    if (steps > 1 && cspi_->core().asleep()) {
        passSteps(steps - 1);
        steps = 1;
    }
    for (; steps > 0; --steps)
        if (!cspi_->step()) break;
    const uint64_t now = adapterTime();
    if (now >= adapter_->nextDue()) {
        adapter_->advanceTo(now);
        askAll();
    } else {
        adapter_->noteTime(now);
    }
    if (opEndDue_ != 0 && hostClock() >= opEndDue_) {
        opEndDue_ = 0;
        conditions_ |= kOpEnd;
        changed_ = true;
    }
    if (!changed_) return;
    changed_ = false;
    updateRequest();
    followLines();
}

uint64_t BusCoupler::nextDue() const
{
    if (ahead_ != 0 || cspi_->core().atDebugStop()) return 0;
    uint64_t due = adapter_->nextDue();
    if (opEndDue_ != 0) due = std::min(opEndDue_, due);
    if (!cspi_->running()) return due;
    // While the CSP/I sleeps in a waiting loop, its first step that does
    // more.  Each step of the CSP/S takes one instruction's time or longer.
    const uint64_t quiet = changed_ ? 0 : cspi_->core().quietSteps();
    if (quiet == 0) return 0;
    constexpr uint64_t kFar = uint64_t{1} << 48;
    return quiet >= kFar ? due : std::min(due, hostClock() + (quiet + 1) * kCspTenthNanosPerInstruction);
}

// The CSP/I slept through them.
void BusCoupler::passSteps(uint64_t steps)
{
    if (!cspi_->running()) return;
    cspi_->core().passSteps(steps);
    adapter_->noteTime(adapterTime());
}

void BusCoupler::noteTime(uint64_t clockTime)
{
    adapter_->noteTime(std::max(clockTime, cspi_->channel().told()));
}

// ---- cycle steal ---------------------------------------------------------------

bool BusCoupler::transfer(bool toHost, uint16_t count, uint8_t tag, uint8_t countHigh, bool lowByteStart,
                          uint16_t cspiAddress, bool cspiStarted)
{
    if (host_.settle) host_.settle();
    cspi_->core().settle();
    CspState& s = *host_.state;
    // Nothing moves while the CSP/S is on its machine-check level.
    if (s.level == CspLevel::MachineCheck) return false;
    const CspRegisterFile regs(s, *host_.family);
    // Tag bits 30 pick work register 4 + k, bit 40 the alternate level.
    const CspLevel level = (tag & 0x40) ? (address_ == 0xA0 ? CspLevel::L1 : CspLevel::L3) : CspLevel::L4;
    const uint8_t lsr = regs.workRegister(level, 4 + ((tag >> 4) & 3));
    const uint16_t a = s.lsr[lsr];
    CspState& c = cspi_->state();
    ControlStore& ccs = cspi_->controlStore();
    // A block the CSP/I starts raises the CSP/S's op end only with tag bit
    // 02; any other ends on the CSP/I's side alone, and the CSP/I raises
    // condition B itself when the CSP/S is to look (section 18.2).
    auto opEnd = [&]() {
        if (!cspiStarted)
            opEndAfterPacer(count);
        else if (tag & 0x02)
            conditions_ |= kOpEnd;
        updateRequest();
    };
    if (!cspiStarted && (countHigh & 0x48) == 0x48) {
        // Register mode: the CSP/I's words alternate between an address for
        // the CSP/S's register and a value for the MSP register it names.
        for (uint16_t i = 0; i + 1 < count; i = static_cast<uint16_t>(i + 2)) {
            const uint16_t w = ccs.word(static_cast<uint16_t>(c.lsr[ControllerProcessor::kLoadAddressLsr] + i / 2));
            if (((i / 2) & 1) == 0)
                s.lsr[lsr] = w;
            else if (host_.mainStorage != nullptr)
                host_.mainStorage->writeMspRegisterPair(static_cast<uint16_t>(s.lsr[lsr] & 0x1FF), w);
        }
        c.lsr[ControllerProcessor::kLoadAddressLsr] =
            static_cast<uint16_t>(c.lsr[ControllerProcessor::kLoadAddressLsr] + halfUp(count));
        conditions_ |= kOpEnd;
        updateRequest();
        return true;
    }
    if (countHigh & 0x08) {
        // No transfer; the register stays.
        conditions_ |= kOpEnd;
        updateRequest();
        return true;
    }
    if (!cspiStarted && pacer_ >= 0 && pacerPause(pacer_) < 0) return true;   // the pacer inhibits it
    const uint32_t ci = 2u * cspiAddress;
    if (!(tag & 0x08)) {
        // Main storage, byte addressed.
        for (uint16_t i = 0; i < count; ++i) {
            const auto m = static_cast<uint16_t>(a + i);
            const uint32_t cb = (ci + i) & 0x1FFFF;
            if (toHost) {
                uint8_t b = ccs.byte(cb);
                if (host_.cycleSteal != nullptr)
                    host_.cycleSteal->cycleStealMain(m, kIoAtrGroup, true, b);
                else if (host_.mainStorage != nullptr)
                    host_.mainStorage->writeMain(m, b);
            } else {
                uint8_t b = 0;
                if (host_.cycleSteal != nullptr)
                    host_.cycleSteal->cycleStealMain(m, kIoAtrGroup, false, b);
                else if (host_.mainStorage != nullptr)
                    host_.mainStorage->readMain(m, b);
                ccs.setByte(cb, b);
            }
        }
        s.lsr[lsr] = static_cast<uint16_t>(a + count);
    } else {
        // Control storage, word addressed: the register moves one a word.
        const uint32_t hb = 2u * a + (lowByteStart ? 1u : 0u);
        for (uint16_t i = 0; i < count; ++i) {
            const uint32_t hi = (hb + i) & 0x1FFFF;
            const uint32_t cb = (ci + i) & 0x1FFFF;
            if (toHost)
                host_.controlStore->setByte(hi, ccs.byte(cb));
            else
                ccs.setByte(cb, host_.controlStore->byte(hi));
        }
        s.lsr[lsr] = static_cast<uint16_t>(a + halfUp(count));
    }
    if (!cspiStarted && (!toHost || !(tag & 0x08)))
        c.lsr[ControllerProcessor::kLoadAddressLsr] =
            static_cast<uint16_t>(c.lsr[ControllerProcessor::kLoadAddressLsr] + halfUp(count));
    opEnd();
    return true;
}

void BusCoupler::opEndAfterPacer(uint16_t count)
{
    if (pacer_ < 0) {
        conditions_ |= kOpEnd;
        return;
    }
    const int pause = pacerPause(pacer_);
    const int block = pacerBlock(pacer_);
    const int blocks = std::max(1, (count + block - 1) / block);
    const uint64_t us = static_cast<uint64_t>(blocks - 1) * static_cast<uint64_t>(pause);
    if (us == 0)
        conditions_ |= kOpEnd;
    else
        opEndDue_ = hostClock() + us * 10000;
}

void BusCoupler::hostBlock(uint8_t countLow)
{
    auto count = static_cast<uint16_t>(((countHigh_ & 0x07) << 8) | countLow);
    if (count == 0) count = kFullCount;
    transfer((countHigh_ & 0x40) != 0, count, tag_, countHigh_, false,
             cspi_->state().lsr[ControllerProcessor::kLoadAddressLsr], false);
}

// ---- processor control ---------------------------------------------------------

void BusCoupler::startCspi()
{
    cspi_->release();
    CspState& c = cspi_->state();
    c.clockTime = std::max(c.clockTime, hostClock());
    uint64_t ran = 0;
    while (ran < kStartBudget && cspi_->running()) {
        if (!cspi_->step()) break;
        ++ran;
    }
    ahead_ = ran;
    // A CSP/I that has stopped: the CSP/S has waited for it.
    if (!cspi_->running() && host_.clock != nullptr && ran != 0) host_.clock->advance(ran);
}

// ---- the CSP/S's commands ------------------------------------------------------

// Every command ends with followLines(), whichever way it returns, and may
// have changed what the CSP/I's cards show.  A CSP/I that sleeps in a waiting
// loop settles before it: the command can change what the loop senses.
struct BusCoupler::LinesAfter {
    explicit LinesAfter(BusCoupler& bc) : bc_(bc) { bc_.cspi_->core().settle(); }
    ~LinesAfter()
    {
        bc_.followLines();
        bc_.askAll();
    }
    LinesAfter(const LinesAfter&) = delete;
    LinesAfter& operator=(const LinesAfter&) = delete;
    BusCoupler& bc_;
};

void BusCoupler::transparentCommand(int function, uint8_t m, uint8_t& value)
{
    CspState& s = *host_.state;
    auto check = [&](uint8_t ceb) {
        s.channelErrorByte |= ceb;
        if (host_.machineCheck) host_.machineCheck(host_.family->absentDevicePeb);
    };
    if (function == 0xC) {
        // An IOCS to the adapter comes back with bad parity.
        check(kCebBadParityIn);
        value = 0;
        return;
    }
    if (transparentTarget_ != kAdapterSelect && !(function == 0x8 && (m & 0xF) == 0xF)) {
        check(kCebInvalidDeviceAddress);
        value = 0;
        return;
    }
    adapter_->advanceTo(adapterTime());
    if (function == 0x0)
        adapter_->ioLoad(hostAsTwinax(), m, value);
    else if (function == 0x4)
        value = adapter_->ioSense(m);
    else
        adapter_->ioControlLoad(hostAsTwinax(), m, value);
}

void BusCoupler::ioLoad(uint8_t device, uint8_t m, uint8_t v)
{
    const LinesAfter after(*this);
    if (device == kBroadcast) return;   // the initialisation selects: nothing to remember
    m &= 0xF;
    if (transparent_) {
        if (m == 0xE)
            transparent_ = false;
        else
            transparentCommand(0x0, m, v);
        return;
    }
    switch (m) {
    case 0x0: tag_ = v; break;
    case 0x1:
        db1_ = v;
        counter_ = static_cast<uint16_t>((counter_ & 0x700) | v);
        break;
    case 0x2: db2_ = v; break;
    case 0x3: request_ = false; break;
    case 0x4: pacer_ = v; break;
    case 0x5:
        countHigh_ = v;
        db2_ = v;
        counter_ = static_cast<uint16_t>(((v & 0x07) << 8) | (counter_ & 0xFF));
        break;
    case 0x6: enables_ |= v; break;
    case 0x7: enables_ &= static_cast<uint8_t>(~v); break;
    default: break;
    }
    updateRequest();
}

uint8_t BusCoupler::ioSense(uint8_t device, uint8_t m)
{
    const LinesAfter after(*this);
    if (device == kBroadcast) return 0x00;
    m &= 0xF;
    if (transparent_) {
        uint8_t v = 0;
        transparentCommand(0x4, m, v);
        return v;
    }
    switch (m) {
    case 0x0: return counterMode_ ? static_cast<uint8_t>((counter_ >> 8) & 7) : db2_;
    case 0x1: return counterMode_ ? static_cast<uint8_t>(counter_ & 0xFF) : db1_;
    case 0x2: return interruptStatusByte();
    case 0x4: return static_cast<uint8_t>(0x80 >> ((config_ >> 3) & 7));
    case 0xE: return diagnosticLoaded_ ? diagnostic_ : db1_;
    default: return 0x00;   // IOS 3 (the selected controller register) reads 00
    }
}

void BusCoupler::ioControlLoad(uint8_t device, uint8_t m, uint8_t v)
{
    const LinesAfter after(*this);
    if (device == kBroadcast) return;
    m &= 0xF;
    if (transparent_) {
        transparentCommand(0x8, m, v);
        return;
    }
    switch (m) {
    case 0x0:
        request_ = false;
        // The buffers reset only while the CSP/I is held.
        if (cspi_->held()) {
            db1_ = db2_ = 0;
            counterMode_ = false;
            conditions_ = 0;
        }
        break;
    case 0x1: {
        processorControl_ = v;
        // Two or more of 80/40/20 together select a register for IOS 3.
        if (std::bitset<8>(v & 0xE0).count() >= 2) break;
        if (v & 0x80) {
            cspi_->resetAndHold();
            // The adapter is reset with its processor: an answer still on the
            // line, or a request it left, must not interrupt the next program
            // before that has set its levels up (section 18.2).
            adapter_->processorReset();
            opEndDue_ = 0;
            ahead_ = 0;
        }
        if ((v & 0x20) && !(v & 0x40)) startCspi();
        break;
    }
    case 0x2: hostBlock(v); break;
    case 0x3: config_ = v; break;
    case 0x5:
        if (v & 0x10) {
            transparent_ = true;
            transparentTarget_ = db1_;
        }
        if ((v & 0x80) && (v & 0x0C)) {
            counterMode_ = true;
            counter_ = static_cast<uint16_t>((counter_ - 1) & 0x7FF);
        } else if (v & 0x0C) {
            level_ = (v & 0x0C) == 0x04 ? 2 : 4;
        }
        break;
    case 0x6:
        if (v & 0x80) {
            // One op end latch for both sides: the CSP/S's reset clears the
            // CSP/I's view of it too, as the CSP/I's IOCL 6 80 clears the
            // CSP/S's.
            conditions_ &= static_cast<uint8_t>(~kOpEnd);
            side_->resetOpEnd();
        }
        if (v & 0x04) conditions_ &= static_cast<uint8_t>(~kConditionA);
        if (v & 0x08) conditions_ &= static_cast<uint8_t>(~kConditionB);
        if (v & 0x02) request_ = !request_;
        break;
    case 0x7: side_->attention(v); break;
    case 0xE:
        diagnostic_ = v;
        diagnosticLoaded_ = true;
        break;
    default: break;
    }
    updateRequest();
}

uint8_t BusCoupler::ioControlSense(uint8_t device, uint8_t m)
{
    const LinesAfter after(*this);
    if (device != kBroadcast && transparent_) {
        uint8_t v = 0;
        transparentCommand(0xC, m, v);
        return v;
    }
    return 0x00;
}

bool BusCoupler::ioCondition(uint8_t, uint8_t) { return false; }
void BusCoupler::ioStorage(uint8_t, uint8_t, bool, uint8_t&) {}

std::string BusCoupler::statusText() const
{
    const CspState& c = cspi_->state();
    const CspRegisterFile regs(const_cast<CspState&>(c), cspi_->family());
    return fmt::format("{:02X} bus coupler: DB1 {:02X} DB2 {:02X} IOS 2 {:02X} enables {:02X} level {}{}; {}; "
                       "CSP/I {}, {} instructions, level {}, MAR {:04X}",
                       address_, db1_, db2_, interruptStatusByte(), enables_, level_,
                       transparent_ ? fmt::format(", transparent to {:02X}", transparentTarget_) : std::string(),
                       side_->text(), cspi_->runText(), c.instructions, static_cast<int>(c.level),
                       regs.marValue());
}

}  // namespace sim36::processors::microcode
