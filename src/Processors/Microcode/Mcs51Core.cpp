#include "Processors/Microcode/Mcs51Core.h"

namespace sim36::processors::microcode {

namespace {

// Machine cycles per opcode, from the public instruction set summary.
constexpr uint8_t kCycles[256] = {
    // 0 1 2 3 4 5 6 7 8 9 A B C D E F
    1, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0x
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 1x
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 2x
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 3x
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 4x
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 5x
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 6x
    2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 7x
    2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // 8x
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 9x
    2, 2, 1, 2, 4, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // Ax
    2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // Bx
    2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // Cx
    2, 2, 1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,  // Dx
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // Ex
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // Fx
};

constexpr uint8_t idx(uint8_t sfrAddr) { return sfrAddr & 0x7F; }

// TCON / SCON / IE / PSW bits.
constexpr uint8_t kTf1 = 0x80, kTr1 = 0x40, kTf0 = 0x20, kTr0 = 0x10, kIe1 = 0x08, kIt1 = 0x04, kIe0 = 0x02,
                  kIt0 = 0x01;
constexpr uint8_t kRi = 0x01, kTi = 0x02, kRb8 = 0x04, kTb8 = 0x08, kRen = 0x10, kSm2 = 0x20;
constexpr uint8_t kEa = 0x80;
constexpr uint8_t kCy = 0x80, kAc = 0x40, kOv = 0x04;

}  // namespace

Mcs51Core::Mcs51Core(Mcs51Bus& bus) : bus_(bus) { reset(); }

void Mcs51Core::reset()
{
    // Internal RAM keeps its contents over a reset; the SFRs take their
    // documented reset values.
    sfr_.fill(0);
    sfr_[idx(SP)] = 0x07;
    sfr_[idx(P0)] = sfr_[idx(P1)] = sfr_[idx(P2)] = sfr_[idx(P3)] = 0xFF;
    pc_ = 0;
    h_ = Hidden{};
    illegal_ = -1;
    for (int p = 0; p < 4; ++p) bus_.portWritten(p, 0xFF);
}

void Mcs51Core::setCarry(bool c)
{
    auto& psw = sfr_[idx(PSW)];
    psw = static_cast<uint8_t>(c ? (psw | kCy) : (psw & ~kCy));
}

void Mcs51Core::updateParity()
{
    uint8_t a = sfr_[idx(ACC)];
    a ^= a >> 4;
    a ^= a >> 2;
    a ^= a >> 1;
    auto& psw = sfr_[idx(PSW)];
    psw = static_cast<uint8_t>((psw & ~0x01) | (a & 1));
}

static int portOf(uint8_t addr)
{
    switch (addr) {
    case Mcs51Core::P0: return 0;
    case Mcs51Core::P1: return 1;
    case Mcs51Core::P2: return 2;
    case Mcs51Core::P3: return 3;
    default: return -1;
    }
}

uint8_t Mcs51Core::readDirect(uint8_t addr)
{
    if (addr < 0x80) return iram_[addr];
    const int port = portOf(addr);
    if (port >= 0) return static_cast<uint8_t>(sfr_[idx(addr)] & pins(port));
    return sfr_[idx(addr)];
}

uint8_t Mcs51Core::readDirectLatch(uint8_t addr)
{
    if (addr < 0x80) return iram_[addr];
    return sfr_[idx(addr)];
}

void Mcs51Core::writeDirect(uint8_t addr, uint8_t value)
{
    if (addr < 0x80) {
        iram_[addr] = value;
        return;
    }
    switch (addr) {
    case SBUF:
        // Writing SBUF starts a transmission; the receive buffer is a
        // separate register, kept in the SFR slot only when a frame arrives.
        h_.txData = value;
        h_.txNinth = (sfr_[idx(SCON)] & kTb8) != 0;
        {
            const uint8_t mode = sfr_[idx(SCON)] >> 6;
            h_.txRemaining = mode == 0 ? 8 : (mode == 1 ? 10 : 11);
        }
        h_.baudAccum = 0;
        return;
    case IE:
    case IP:
        h_.blockOne = true;
        break;
    default: break;
    }
    sfr_[idx(addr)] = value;
    if (addr == ACC) updateParity();
    if (addr == PSW) updateParity();  // P is not writable: it follows ACC
    const int port = portOf(addr);
    if (port >= 0) bus_.portWritten(port, value);
}

bool Mcs51Core::readBit(uint8_t bit, bool latch)
{
    if (bit < 0x80) return (iram_[0x20 + (bit >> 3)] >> (bit & 7)) & 1;
    const uint8_t addr = bit & 0xF8;
    const uint8_t v = latch ? readDirectLatch(addr) : readDirect(addr);
    return (v >> (bit & 7)) & 1;
}

void Mcs51Core::writeBit(uint8_t bit, bool value)
{
    const uint8_t mask = static_cast<uint8_t>(1u << (bit & 7));
    if (bit < 0x80) {
        auto& b = iram_[0x20 + (bit >> 3)];
        b = static_cast<uint8_t>(value ? (b | mask) : (b & ~mask));
        return;
    }
    const uint8_t addr = bit & 0xF8;
    const uint8_t v = readDirectLatch(addr);
    writeDirect(addr, static_cast<uint8_t>(value ? (v | mask) : (v & ~mask)));
}

void Mcs51Core::push(uint8_t v)
{
    auto& sp = sfr_[idx(SP)];
    ++sp;
    writeIndirect(sp, v);
}

uint8_t Mcs51Core::pop()
{
    auto& sp = sfr_[idx(SP)];
    const uint8_t v = readIndirect(sp);
    --sp;
    return v;
}

void Mcs51Core::add(uint8_t v, bool withCarry)
{
    const uint8_t a = sfr_[idx(ACC)];
    const unsigned c = withCarry && carry() ? 1 : 0;
    const unsigned sum = a + v + c;
    const bool ac = ((a & 0x0F) + (v & 0x0F) + c) > 0x0F;
    const bool c6 = ((a & 0x7F) + (v & 0x7F) + c) > 0x7F;
    const bool c7 = sum > 0xFF;
    auto& psw = sfr_[idx(PSW)];
    psw = static_cast<uint8_t>(psw & ~(kCy | kAc | kOv));
    if (c7) psw |= kCy;
    if (ac) psw |= kAc;
    if (c6 != c7) psw |= kOv;
    setAcc(static_cast<uint8_t>(sum));
}

void Mcs51Core::subb(uint8_t v)
{
    const uint8_t a = sfr_[idx(ACC)];
    const int c = carry() ? 1 : 0;
    const int diff = a - v - c;
    const bool ac = ((a & 0x0F) - (v & 0x0F) - c) < 0;
    const bool b6 = ((a & 0x7F) - (v & 0x7F) - c) < 0;
    const bool b7 = diff < 0;
    auto& psw = sfr_[idx(PSW)];
    psw = static_cast<uint8_t>(psw & ~(kCy | kAc | kOv));
    if (b7) psw |= kCy;
    if (ac) psw |= kAc;
    if (b6 != b7) psw |= kOv;
    setAcc(static_cast<uint8_t>(diff));
}

bool Mcs51Core::receiverReady() const
{
    const uint8_t scon = sfr_[idx(SCON)];
    return (scon & kRen) && !(scon & kRi);
}

bool Mcs51Core::receive(uint8_t data, bool ninth)
{
    if (!receiverReady()) return false;
    uint8_t& scon = sfr_[idx(SCON)];
    const uint8_t mode = scon >> 6;
    if (mode >= 2 && (scon & kSm2) && !ninth) return true;  // taken off the line, but not for us
    sfr_[idx(SBUF)] = data;
    if (mode >= 2) scon = static_cast<uint8_t>(ninth ? (scon | kRb8) : (scon & ~kRb8));
    else if (mode == 1) scon = static_cast<uint8_t>(scon | kRb8);  // the stop bit
    scon |= kRi;
    return true;
}

void Mcs51Core::serialBitClock(uint32_t ticks)
{
    if (h_.txRemaining < 0) return;
    h_.txRemaining -= static_cast<int32_t>(ticks);
    if (h_.txRemaining <= 0) {
        h_.txRemaining = -1;
        sfr_[idx(SCON)] |= kTi;
        bus_.serialTransmit(h_.txData, h_.txNinth);
    }
}

void Mcs51Core::timerOverflow1()
{
    sfr_[idx(TCON)] |= kTf1;
    const uint8_t mode = sfr_[idx(SCON)] >> 6;
    if (mode == 1 || mode == 3) {
        h_.baudAccum += (sfr_[idx(PCON)] & 0x80) ? 2 : 1;
        if (h_.baudAccum >= 32) {
            h_.baudAccum -= 32;
            serialBitClock(1);
        }
    }
}

void Mcs51Core::timerTick(int n)
{
    uint8_t& tcon = sfr_[idx(TCON)];
    const uint8_t tmod = sfr_[idx(TMOD)];
    const uint8_t p3 = static_cast<uint8_t>(sfr_[idx(P3)] & pins(3));

    // External interrupt edges and levels (INT0 = P3.2, INT1 = P3.3).
    const uint8_t i0 = (p3 >> 2) & 1, i1 = (p3 >> 3) & 1;
    if (tcon & kIt0) {
        if (h_.lastInt0 && !i0) tcon |= kIe0;
    } else {
        tcon = static_cast<uint8_t>(i0 ? (tcon & ~kIe0) : (tcon | kIe0));
    }
    if (tcon & kIt1) {
        if (h_.lastInt1 && !i1) tcon |= kIe1;
    } else {
        tcon = static_cast<uint8_t>(i1 ? (tcon & ~kIe1) : (tcon | kIe1));
    }
    h_.lastInt0 = i0;
    h_.lastInt1 = i1;

    // Counter-mode inputs count falling edges on T0 = P3.4 / T1 = P3.5.
    const uint8_t t0pin = (p3 >> 4) & 1, t1pin = (p3 >> 5) & 1;
    const int t0edges = (h_.lastT0 && !t0pin) ? 1 : 0;
    const int t1edges = (h_.lastT1 && !t1pin) ? 1 : 0;
    h_.lastT0 = t0pin;
    h_.lastT1 = t1pin;

    auto counts = [&](int timer) -> int {
        const uint8_t m = static_cast<uint8_t>(tmod >> (timer * 4));
        const bool run = (tcon & (timer ? kTr1 : kTr0)) != 0;
        const bool gate = (m & 0x08) != 0;
        const bool intPin = timer ? i1 : i0;
        if (!run || (gate && !intPin)) return 0;
        if (m & 0x04) return timer ? t1edges : t0edges;
        return n;
    };

    const uint8_t mode0 = tmod & 0x03;
    const uint8_t mode1 = (tmod >> 4) & 0x03;

    // Timer 0.
    {
        const int c = counts(0);
        uint8_t& tl = sfr_[idx(TL0)];
        uint8_t& th = sfr_[idx(TH0)];
        for (int i = 0; i < c; ++i) {
            switch (mode0) {
            case 0: {  // 13 bits: TL0's low five bits under TH0
                tl = static_cast<uint8_t>((tl + 1) & 0x1F) | (tl & 0xE0);
                if ((tl & 0x1F) == 0) {
                    if (++th == 0) tcon |= kTf0;
                }
                break;
            }
            case 1:
                if (++tl == 0 && ++th == 0) tcon |= kTf0;
                break;
            case 2:
                if (++tl == 0) {
                    tl = th;
                    tcon |= kTf0;
                }
                break;
            case 3:  // TL0 alone, with timer 0's controls
                if (++tl == 0) tcon |= kTf0;
                break;
            }
        }
        if (mode0 == 3 && (tcon & kTr1)) {  // TH0 runs as an 8-bit timer on TR1, setting TF1
            for (int i = 0; i < n; ++i)
                if (++th == 0) tcon |= kTf1;
        }
    }

    // Timer 1 (stopped in mode 3; when timer 0 is in mode 3 it still runs
    // as a baud generator but sets no flag -- modelled as running normally).
    if (mode1 != 3) {
        const int c = (mode0 == 3) ? ((tmod & 0x40) ? t1edges : n) : counts(1);
        uint8_t& tl = sfr_[idx(TL1)];
        uint8_t& th = sfr_[idx(TH1)];
        for (int i = 0; i < c; ++i) {
            bool ovf = false;
            switch (mode1) {
            case 0:
                tl = static_cast<uint8_t>((tl + 1) & 0x1F) | (tl & 0xE0);
                if ((tl & 0x1F) == 0 && ++th == 0) ovf = true;
                break;
            case 1:
                if (++tl == 0 && ++th == 0) ovf = true;
                break;
            case 2:
                if (++tl == 0) {
                    tl = th;
                    ovf = true;
                }
                break;
            default: break;
            }
            if (ovf) {
                if (mode0 == 3) {
                    const uint8_t before = tcon & kTf1;
                    timerOverflow1();
                    tcon = static_cast<uint8_t>((tcon & ~kTf1) | before);
                } else {
                    timerOverflow1();
                }
            }
        }
    }

    // Serial modes 0 and 2 clock from the oscillator.
    const uint8_t smode = sfr_[idx(SCON)] >> 6;
    if (smode == 0) {
        serialBitClock(static_cast<uint32_t>(n));
    } else if (smode == 2) {
        h_.baudAccum += static_cast<uint32_t>(n) * 12u * ((sfr_[idx(PCON)] & 0x80) ? 2u : 1u);
        const uint32_t bits = h_.baudAccum / 64u;
        h_.baudAccum %= 64u;
        if (bits) serialBitClock(bits);
    }
}

void Mcs51Core::tick(int machineCycles)
{
    cycles_ += static_cast<uint64_t>(machineCycles);
    timerTick(machineCycles);
}

bool Mcs51Core::takeInterrupt()
{
    if (h_.blockOne) {
        h_.blockOne = false;
        return false;
    }
    const uint8_t ie = sfr_[idx(IE)];
    if (!(ie & kEa)) return false;
    const uint8_t ip = sfr_[idx(IP)];
    const uint8_t tcon = sfr_[idx(TCON)];
    const uint8_t scon = sfr_[idx(SCON)];
    const bool pending[5] = {
        (ie & 0x01) && (tcon & kIe0),
        (ie & 0x02) && (tcon & kTf0),
        (ie & 0x04) && (tcon & kIe1),
        (ie & 0x08) && (tcon & kTf1),
        (ie & 0x10) && (scon & (kRi | kTi)),
    };
    for (int level = 1; level >= 0; --level) {
        // A request may interrupt only a lower-priority routine.
        if (h_.inService & 0x02) return false;
        if (level == 0 && (h_.inService & 0x01)) return false;
        for (int src = 0; src < 5; ++src) {
            const bool high = (ip >> src) & 1;
            if (pending[src] && (high ? 1 : 0) == level) {
                // Taking it clears the edge and timer flags (not RI/TI, nor a
                // level-triggered external request).
                uint8_t& t = sfr_[idx(TCON)];
                if (src == 0 && (t & kIt0)) t &= static_cast<uint8_t>(~kIe0);
                if (src == 1) t &= static_cast<uint8_t>(~kTf0);
                if (src == 2 && (t & kIt1)) t &= static_cast<uint8_t>(~kIe1);
                if (src == 3) t &= static_cast<uint8_t>(~kTf1);
                h_.inService |= static_cast<uint8_t>(level ? 0x02 : 0x01);
                push(static_cast<uint8_t>(pc_ & 0xFF));
                push(static_cast<uint8_t>(pc_ >> 8));
                pc_ = static_cast<uint16_t>(0x03 + 8 * src);
                return true;
            }
        }
    }
    return false;
}

int Mcs51Core::step()
{
    if (takeInterrupt()) {
        tick(2);  // the hardware LCALL
        return 2;
    }
    const uint8_t op = fetch();
    const int n = execute(op);
    tick(n);
    return n;
}

uint64_t Mcs51Core::run(uint64_t cycles)
{
    uint64_t done = 0;
    while (done < cycles) done += static_cast<uint64_t>(step());
    return done;
}

int Mcs51Core::execute(uint8_t op)
{
    const int cyc = kCycles[op];
    const int rn = op & 0x07;
    auto ri = [&]() -> uint8_t { return reg(op & 1); };

    // The regular arithmetic/logic rows: low nibble 4..F picks the operand.
    auto operand = [&](bool latch) -> uint8_t {
        const uint8_t lo = op & 0x0F;
        if (lo == 0x04) return fetch();
        if (lo == 0x05) {
            const uint8_t a = fetch();
            return latch ? readDirectLatch(a) : readDirect(a);
        }
        if (lo == 0x06 || lo == 0x07) return readIndirect(ri());
        return reg(rn);
    };

    switch (op) {
    case 0x00: break;
    case 0x01: case 0x21: case 0x41: case 0x61: case 0x81: case 0xA1: case 0xC1: case 0xE1: {
        const uint8_t lo = fetch();
        pc_ = static_cast<uint16_t>((pc_ & 0xF800) | ((op & 0xE0) << 3) | lo);
        break;
    }
    case 0x11: case 0x31: case 0x51: case 0x71: case 0x91: case 0xB1: case 0xD1: case 0xF1: {
        const uint8_t lo = fetch();
        push(static_cast<uint8_t>(pc_ & 0xFF));
        push(static_cast<uint8_t>(pc_ >> 8));
        pc_ = static_cast<uint16_t>((pc_ & 0xF800) | ((op & 0xE0) << 3) | lo);
        break;
    }
    case 0x02: {
        const uint8_t hi = fetch();
        const uint8_t lo = fetch();
        pc_ = static_cast<uint16_t>(hi << 8 | lo);
        break;
    }
    case 0x12: {
        const uint8_t hi = fetch();
        const uint8_t lo = fetch();
        push(static_cast<uint8_t>(pc_ & 0xFF));
        push(static_cast<uint8_t>(pc_ >> 8));
        pc_ = static_cast<uint16_t>(hi << 8 | lo);
        break;
    }
    case 0x03: { const uint8_t a = acc(); setAcc(static_cast<uint8_t>(a >> 1 | a << 7)); break; }
    case 0x13: {
        const uint8_t a = acc();
        const bool c = carry();
        setCarry(a & 1);
        setAcc(static_cast<uint8_t>(a >> 1 | (c ? 0x80 : 0)));
        break;
    }
    case 0x23: { const uint8_t a = acc(); setAcc(static_cast<uint8_t>(a << 1 | a >> 7)); break; }
    case 0x33: {
        const uint8_t a = acc();
        const bool c = carry();
        setCarry(a & 0x80);
        setAcc(static_cast<uint8_t>(a << 1 | (c ? 1 : 0)));
        break;
    }
    case 0x04: setAcc(static_cast<uint8_t>(acc() + 1)); break;
    case 0x05: { const uint8_t a = fetch(); writeDirect(a, static_cast<uint8_t>(readDirectLatch(a) + 1)); break; }
    case 0x06: case 0x07: writeIndirect(ri(), static_cast<uint8_t>(readIndirect(ri()) + 1)); break;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F: ++reg(rn); break;
    case 0x14: setAcc(static_cast<uint8_t>(acc() - 1)); break;
    case 0x15: { const uint8_t a = fetch(); writeDirect(a, static_cast<uint8_t>(readDirectLatch(a) - 1)); break; }
    case 0x16: case 0x17: writeIndirect(ri(), static_cast<uint8_t>(readIndirect(ri()) - 1)); break;
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: --reg(rn); break;

    case 0x10: {  // JBC bit,rel
        const uint8_t bit = fetch();
        const uint8_t rel = fetch();
        if (readBit(bit, true)) {
            writeBit(bit, false);
            jumpRel(rel);
        }
        break;
    }
    case 0x20: { const uint8_t bit = fetch(); const uint8_t rel = fetch(); if (readBit(bit, false)) jumpRel(rel); break; }
    case 0x30: { const uint8_t bit = fetch(); const uint8_t rel = fetch(); if (!readBit(bit, false)) jumpRel(rel); break; }
    case 0x40: { const uint8_t rel = fetch(); if (carry()) jumpRel(rel); break; }
    case 0x50: { const uint8_t rel = fetch(); if (!carry()) jumpRel(rel); break; }
    case 0x60: { const uint8_t rel = fetch(); if (acc() == 0) jumpRel(rel); break; }
    case 0x70: { const uint8_t rel = fetch(); if (acc() != 0) jumpRel(rel); break; }
    case 0x80: { const uint8_t rel = fetch(); jumpRel(rel); break; }

    case 0x22: {
        const uint8_t hi = pop();
        const uint8_t lo = pop();
        pc_ = static_cast<uint16_t>(hi << 8 | lo);
        break;
    }
    case 0x32: {
        const uint8_t hi = pop();
        const uint8_t lo = pop();
        pc_ = static_cast<uint16_t>(hi << 8 | lo);
        if (h_.inService & 0x02) h_.inService &= static_cast<uint8_t>(~0x02);
        else h_.inService &= static_cast<uint8_t>(~0x01);
        h_.blockOne = true;
        break;
    }

    case 0x24: case 0x25: case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x2C: case 0x2D: case 0x2E: case 0x2F: add(operand(false), false); break;
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x38: case 0x39: case 0x3A: case 0x3B:
    case 0x3C: case 0x3D: case 0x3E: case 0x3F: add(operand(false), true); break;
    case 0x94: case 0x95: case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0x9B:
    case 0x9C: case 0x9D: case 0x9E: case 0x9F: subb(operand(false)); break;
    case 0x44: case 0x45: case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: setAcc(acc() | operand(false)); break;
    case 0x54: case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F: setAcc(acc() & operand(false)); break;
    case 0x64: case 0x65: case 0x66: case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B:
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: setAcc(acc() ^ operand(false)); break;

    case 0x42: { const uint8_t a = fetch(); writeDirect(a, readDirectLatch(a) | acc()); break; }
    case 0x43: { const uint8_t a = fetch(); const uint8_t d = fetch(); writeDirect(a, readDirectLatch(a) | d); break; }
    case 0x52: { const uint8_t a = fetch(); writeDirect(a, readDirectLatch(a) & acc()); break; }
    case 0x53: { const uint8_t a = fetch(); const uint8_t d = fetch(); writeDirect(a, readDirectLatch(a) & d); break; }
    case 0x62: { const uint8_t a = fetch(); writeDirect(a, readDirectLatch(a) ^ acc()); break; }
    case 0x63: { const uint8_t a = fetch(); const uint8_t d = fetch(); writeDirect(a, readDirectLatch(a) ^ d); break; }

    case 0x72: { const uint8_t b = fetch(); setCarry(carry() || readBit(b, false)); break; }
    case 0xA0: { const uint8_t b = fetch(); setCarry(carry() || !readBit(b, false)); break; }
    case 0x82: { const uint8_t b = fetch(); setCarry(carry() && readBit(b, false)); break; }
    case 0xB0: { const uint8_t b = fetch(); setCarry(carry() && !readBit(b, false)); break; }
    case 0xA2: { const uint8_t b = fetch(); setCarry(readBit(b, false)); break; }
    case 0x92: { const uint8_t b = fetch(); writeBit(b, carry()); break; }
    case 0xB2: { const uint8_t b = fetch(); writeBit(b, !readBit(b, true)); break; }
    case 0xC2: { const uint8_t b = fetch(); writeBit(b, false); break; }
    case 0xD2: { const uint8_t b = fetch(); writeBit(b, true); break; }
    case 0xB3: setCarry(!carry()); break;
    case 0xC3: setCarry(false); break;
    case 0xD3: setCarry(true); break;

    case 0x73: pc_ = static_cast<uint16_t>(dptr() + acc()); break;
    case 0x83: setAcc(bus_.code(static_cast<uint16_t>(pc_ + acc()))); break;
    case 0x93: setAcc(bus_.code(static_cast<uint16_t>(dptr() + acc()))); break;

    case 0x74: setAcc(fetch()); break;
    case 0x75: { const uint8_t a = fetch(); const uint8_t d = fetch(); writeDirect(a, d); break; }
    case 0x76: case 0x77: writeIndirect(ri(), fetch()); break;
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: reg(rn) = fetch(); break;

    case 0x84: {  // DIV AB
        const uint8_t a = acc();
        const uint8_t b = sfr_[idx(B)];
        auto& psw = sfr_[idx(PSW)];
        psw = static_cast<uint8_t>(psw & ~(kCy | kOv));
        if (b == 0) {
            psw |= kOv;
        } else {
            setAcc(static_cast<uint8_t>(a / b));
            sfr_[idx(B)] = static_cast<uint8_t>(a % b);
        }
        break;
    }
    case 0xA4: {  // MUL AB
        const unsigned p = static_cast<unsigned>(acc()) * sfr_[idx(B)];
        auto& psw = sfr_[idx(PSW)];
        psw = static_cast<uint8_t>(psw & ~(kCy | kOv));
        if (p > 0xFF) psw |= kOv;
        setAcc(static_cast<uint8_t>(p));
        sfr_[idx(B)] = static_cast<uint8_t>(p >> 8);
        break;
    }

    case 0x85: {  // MOV dir,dir: source first
        const uint8_t src = fetch();
        const uint8_t dst = fetch();
        writeDirect(dst, readDirect(src));
        break;
    }
    case 0x86: case 0x87: { const uint8_t a = fetch(); writeDirect(a, readIndirect(ri())); break; }
    case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F: {
        const uint8_t a = fetch();
        writeDirect(a, reg(rn));
        break;
    }
    case 0x90: {
        const uint8_t hi = fetch();
        const uint8_t lo = fetch();
        sfr_[idx(DPH)] = hi;
        sfr_[idx(DPL)] = lo;
        break;
    }
    case 0xA3: {
        const uint16_t d = static_cast<uint16_t>(dptr() + 1);
        sfr_[idx(DPH)] = static_cast<uint8_t>(d >> 8);
        sfr_[idx(DPL)] = static_cast<uint8_t>(d);
        break;
    }
    case 0xA5: illegal_ = op; break;
    case 0xA6: case 0xA7: { const uint8_t a = fetch(); writeIndirect(ri(), readDirect(a)); break; }
    case 0xA8: case 0xA9: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF: {
        const uint8_t a = fetch();
        reg(rn) = readDirect(a);
        break;
    }

    case 0xB4: case 0xB5: case 0xB6: case 0xB7: case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF: {
        uint8_t left, right;
        if (op == 0xB4) { left = acc(); right = fetch(); }
        else if (op == 0xB5) { left = acc(); right = readDirect(fetch()); }
        else if (op == 0xB6 || op == 0xB7) { left = readIndirect(ri()); right = fetch(); }
        else { left = reg(rn); right = fetch(); }
        const uint8_t rel = fetch();
        setCarry(left < right);
        if (left != right) jumpRel(rel);
        break;
    }

    case 0xC0: push(readDirect(fetch())); break;
    case 0xD0: { const uint8_t a = fetch(); writeDirect(a, pop()); break; }
    case 0xC4: { const uint8_t a = acc(); setAcc(static_cast<uint8_t>(a << 4 | a >> 4)); break; }
    case 0xC5: {
        const uint8_t a = fetch();
        const uint8_t v = readDirect(a);
        writeDirect(a, acc());
        setAcc(v);
        break;
    }
    case 0xC6: case 0xC7: { const uint8_t v = readIndirect(ri()); writeIndirect(ri(), acc()); setAcc(v); break; }
    case 0xC8: case 0xC9: case 0xCA: case 0xCB: case 0xCC: case 0xCD: case 0xCE: case 0xCF: {
        const uint8_t v = reg(rn);
        reg(rn) = acc();
        setAcc(v);
        break;
    }
    case 0xD4: {  // DA A
        unsigned a = acc();
        bool c = carry();
        if ((a & 0x0F) > 9 || (sfr_[idx(PSW)] & kAc)) {
            a += 0x06;
            if (a > 0xFF) c = true;
        }
        if (((a >> 4) & 0x1F) > 9 || c) {
            a += 0x60;
            if (a > 0xFF) c = true;
        }
        setCarry(c);
        setAcc(static_cast<uint8_t>(a));
        break;
    }
    case 0xD5: {
        const uint8_t a = fetch();
        const uint8_t rel = fetch();
        const uint8_t v = static_cast<uint8_t>(readDirectLatch(a) - 1);
        writeDirect(a, v);
        if (v) jumpRel(rel);
        break;
    }
    case 0xD6: case 0xD7: {
        const uint8_t v = readIndirect(ri());
        const uint8_t a = acc();
        writeIndirect(ri(), static_cast<uint8_t>((v & 0xF0) | (a & 0x0F)));
        setAcc(static_cast<uint8_t>((a & 0xF0) | (v & 0x0F)));
        break;
    }
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
        const uint8_t rel = fetch();
        if (--reg(rn)) jumpRel(rel);
        break;
    }

    case 0xE0: setAcc(bus_.readExternal(dptr())); break;
    case 0xE2: case 0xE3:
        setAcc(bus_.readExternal(static_cast<uint16_t>(sfr_[idx(P2)] << 8 | ri())));
        break;
    case 0xF0: bus_.writeExternal(dptr(), acc()); break;
    case 0xF2: case 0xF3: bus_.writeExternal(static_cast<uint16_t>(sfr_[idx(P2)] << 8 | ri()), acc()); break;

    case 0xE4: setAcc(0); break;
    case 0xE5: { const uint8_t a = fetch(); setAcc(readDirect(a)); break; }
    case 0xE6: case 0xE7: setAcc(readIndirect(ri())); break;
    case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: setAcc(reg(rn)); break;
    case 0xF4: setAcc(static_cast<uint8_t>(~acc())); break;
    case 0xF5: { const uint8_t a = fetch(); writeDirect(a, acc()); break; }
    case 0xF6: case 0xF7: writeIndirect(ri(), acc()); break;
    case 0xF8: case 0xF9: case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE: case 0xFF: reg(rn) = acc(); break;
    default: break;
    }
    updateParity();
    return cyc;
}

}  // namespace sim36::processors::microcode
