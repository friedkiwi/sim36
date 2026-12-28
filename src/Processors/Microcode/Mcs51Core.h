// A small MCS-51 (8031/8051) core, written from the public instruction set:
// the 255 defined opcodes, 128 bytes of internal RAM, the SFRs of the base
// part (ports 0-3, timers 0 and 1, the serial port, interrupt enable and
// priority, PSW, ACC, B, DPTR, SP, PCON), the five interrupt sources at two
// priority levels, and machine-cycle timing (one machine cycle = 12 clocks).
//
// Code and external data live outside the core, behind Mcs51Bus.  The port
// pins are what the bus says they are, ANDed with the port latch (the
// quasi-bidirectional ports): instructions that read, modify and write a
// port use the latch, the others read the pins.  The serial port shifts out
// a frame in the time the selected baud clock takes and hands it to the bus;
// a received frame is offered with receive().
//
// It is the processor of the 5362's control-panel interface card
// (docs/hardware-csp.md section 18.10), but nothing here knows that.
#pragma once

#include <array>
#include <cstdint>

namespace sim36::processors::microcode {

class Mcs51Bus {
public:
    virtual ~Mcs51Bus() = default;
    virtual uint8_t code(uint16_t addr) = 0;
    virtual uint8_t readExternal(uint16_t addr) = 0;
    virtual void writeExternal(uint16_t addr, uint8_t value) = 0;
    // The level the outside world drives on a port's pins (1 = released).
    // The core ANDs it with its own latch.  Ports 0 and 2 carry the
    // external bus on a ROM-less part, so only 1 and 3 usually matter.
    virtual uint8_t portPins(int port) { (void)port; return 0xFF; }
    // A port latch was written (any instruction that changes it).
    virtual void portWritten(int port, uint8_t latch) { (void)port; (void)latch; }
    // A serial frame finished transmitting.  `ninth` is TB8 in modes 2/3.
    virtual void serialTransmit(uint8_t data, bool ninth) { (void)data; (void)ninth; }
};

class Mcs51Core {
public:
    // SFR addresses of the base part.
    enum Sfr : uint8_t {
        P0 = 0x80, SP = 0x81, DPL = 0x82, DPH = 0x83, PCON = 0x87, TCON = 0x88, TMOD = 0x89,
        TL0 = 0x8A, TL1 = 0x8B, TH0 = 0x8C, TH1 = 0x8D, P1 = 0x90, SCON = 0x98, SBUF = 0x99,
        P2 = 0xA0, IE = 0xA8, P3 = 0xB0, IP = 0xB8, PSW = 0xD0, ACC = 0xE0, B = 0xF0,
    };

    explicit Mcs51Core(Mcs51Bus& bus);

    void reset();
    // Run one instruction (or take one interrupt); returns machine cycles.
    int step();
    // Run until at least `cycles` machine cycles have passed; returns them.
    uint64_t run(uint64_t cycles);

    // A frame arrives on RXD.  Returns false if the receiver would not take
    // it (REN off, or the previous one is still unread: RI set).  In modes
    // 2 and 3 with SM2 set, a frame with the ninth bit clear is dropped.
    bool receive(uint8_t data, bool ninth = false);
    bool receiverReady() const;

    // State, for the debugger, the tests and the checkpoint.
    uint16_t pc() const { return pc_; }
    void setPc(uint16_t pc) { pc_ = pc; }
    uint8_t iram(uint8_t addr) const { return iram_[addr & 0x7F]; }
    void setIram(uint8_t addr, uint8_t value) { iram_[addr & 0x7F] = value; }
    uint8_t sfr(uint8_t addr) const { return sfr_[addr & 0x7F]; }
    void setSfr(uint8_t addr, uint8_t value) { writeDirect(addr | 0x80, value); }
    uint8_t acc() const { return sfr(ACC); }
    uint16_t dptr() const { return static_cast<uint16_t>(sfr(DPH) << 8 | sfr(DPL)); }
    uint64_t cycles() const { return cycles_; }
    void setCycles(uint64_t c) { cycles_ = c; }   // a checkpoint restore
    // The last opcode that was not defined (A5), or -1.
    int illegalOpcode() const { return illegal_; }

    std::array<uint8_t, 128>& internalRam() { return iram_; }
    std::array<uint8_t, 128>& sfrSpace() { return sfr_; }
    struct Hidden {
        uint8_t inService = 0;  // bit 0 low-priority, bit 1 high-priority interrupt running
        bool blockOne = false;  // RETI / IE / IP write: one more instruction first
        uint8_t txData = 0;
        bool txNinth = false;
        int32_t txRemaining = -1;  // baud ticks until the frame is out; -1 idle
        uint32_t baudAccum = 0;    // timer-1 overflows or machine cycles toward a bit
        uint8_t lastInt0 = 1, lastInt1 = 1, lastT0 = 1, lastT1 = 1;
    };
    Hidden& hidden() { return h_; }

private:
    uint8_t fetch() { return bus_.code(pc_++); }
    uint8_t readDirect(uint8_t addr);         // a plain read: ports read pins
    uint8_t readDirectLatch(uint8_t addr);    // read-modify-write: ports read the latch
    void writeDirect(uint8_t addr, uint8_t value);
    uint8_t readIndirect(uint8_t addr) const { return iram_[addr & 0x7F]; }
    void writeIndirect(uint8_t addr, uint8_t value) { iram_[addr & 0x7F] = value; }
    bool readBit(uint8_t bit, bool latch);
    void writeBit(uint8_t bit, bool value);
    uint8_t& reg(int n) { return iram_[(sfr_[PSW & 0x7F] & 0x18) + n]; }
    bool carry() const { return (sfr_[PSW & 0x7F] & 0x80) != 0; }
    void setCarry(bool c);
    void setAcc(uint8_t v) { sfr_[ACC & 0x7F] = v; }
    void push(uint8_t v);
    uint8_t pop();
    void add(uint8_t v, bool withCarry);
    void subb(uint8_t v);
    void jumpRel(uint8_t rel) { pc_ = static_cast<uint16_t>(pc_ + static_cast<int8_t>(rel)); }
    void updateParity();
    int execute(uint8_t op);
    void tick(int machineCycles);
    void timerTick(int machineCycles);
    void timerOverflow1();
    void serialBitClock(uint32_t ticks);
    bool takeInterrupt();
    uint8_t pins(int port) { return bus_.portPins(port); }

    Mcs51Bus& bus_;
    std::array<uint8_t, 128> iram_{};
    std::array<uint8_t, 128> sfr_{};
    uint16_t pc_ = 0;
    uint64_t cycles_ = 0;
    int illegal_ = -1;
    Hidden h_;
};

}  // namespace sim36::processors::microcode
