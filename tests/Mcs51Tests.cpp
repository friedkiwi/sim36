// The MCS-51 core (Mcs51Core): test vectors of our own, hand-assembled from
// the public instruction set.  Each program is a few bytes; the expected
// results are the documented ones (flags, cycle counts, interrupt order).
#include <doctest/doctest.h>

#include <cstdint>
#include <map>
#include <vector>

#include "Processors/Microcode/Mcs51Core.h"

using sim36::processors::microcode::Mcs51Bus;
using sim36::processors::microcode::Mcs51Core;

namespace {

struct TestBus final : Mcs51Bus {
    std::vector<uint8_t> rom = std::vector<uint8_t>(0x10000, 0x00);
    std::map<uint16_t, uint8_t> xram;
    uint8_t p1Pins = 0xFF;
    uint8_t p3Pins = 0xFF;
    std::vector<std::pair<uint8_t, bool>> sent;
    std::vector<uint8_t> p1Writes;

    uint8_t code(uint16_t a) override { return rom[a]; }
    uint8_t readExternal(uint16_t a) override { return xram.count(a) ? xram[a] : 0xFF; }
    void writeExternal(uint16_t a, uint8_t v) override { xram[a] = v; }
    uint8_t portPins(int port) override { return port == 1 ? p1Pins : port == 3 ? p3Pins : 0xFF; }
    void portWritten(int port, uint8_t latch) override
    {
        if (port == 1) p1Writes.push_back(latch);
    }
    void serialTransmit(uint8_t d, bool ninth) override { sent.emplace_back(d, ninth); }

    void load(uint16_t at, std::initializer_list<uint8_t> bytes)
    {
        for (uint8_t b : bytes) rom[at++] = b;
    }
};

// Run until the PC reaches `stop` (a SJMP $ at the end of each program).
void runTo(Mcs51Core& c, uint16_t stop, int limit = 10000)
{
    for (int i = 0; i < limit && c.pc() != stop; ++i) c.step();
    REQUIRE(c.pc() == stop);
}

constexpr uint8_t kCy = 0x80, kAc = 0x40, kOv = 0x04, kP = 0x01;

}  // namespace

TEST_CASE("8051: reset state")
{
    TestBus bus;
    Mcs51Core c(bus);
    CHECK(c.pc() == 0);
    CHECK(c.sfr(Mcs51Core::SP) == 0x07);
    CHECK(c.sfr(Mcs51Core::P1) == 0xFF);
    CHECK(c.sfr(Mcs51Core::P3) == 0xFF);
    CHECK(c.sfr(Mcs51Core::PSW) == 0x00);
}

TEST_CASE("8051: ADD, ADDC, SUBB and DA set CY, AC, OV and P")
{
    TestBus bus;
    // MOV A,#7F ; ADD A,#01 ; MOV R0,A ; MOV R1,PSW ;
    // MOV A,#80 ; ADD A,#80 ; MOV R2,PSW ;
    // CLR C ; MOV A,#00 ; SUBB A,#01 ; MOV R3,A ; MOV R4,PSW ;
    // CLR C ; MOV A,#38 ; ADD A,#45 ; DA A ; MOV R5,A ; MOV R6,PSW ; SJMP $
    bus.load(0x0000, {0x74, 0x7F, 0x24, 0x01, 0xF8, 0xA9, 0xD0,
                      0x74, 0x80, 0x24, 0x80, 0xAA, 0xD0,
                      0xC3, 0x74, 0x00, 0x94, 0x01, 0xFB, 0xAC, 0xD0,
                      0xC3, 0x74, 0x38, 0x24, 0x45, 0xD4, 0xFD, 0xAE, 0xD0, 0x80, 0xFE});
    Mcs51Core c(bus);
    runTo(c, 0x001E);
    CHECK(c.iram(0) == 0x80);
    CHECK((c.iram(1) & (kCy | kAc | kOv | kP)) == (kAc | kOv | kP));   // 7F+1: half carry, overflow, odd
    CHECK((c.iram(2) & (kCy | kOv)) == (kCy | kOv));                    // 80+80 = 100: carry and overflow
    CHECK(c.iram(3) == 0xFF);
    CHECK((c.iram(4) & (kCy | kAc)) == (kCy | kAc));                    // 0-1 borrows
    CHECK(c.iram(5) == 0x83);                                           // BCD 38+45 = 83
    CHECK((c.iram(6) & kCy) == 0);
}

TEST_CASE("8051: MUL and DIV")
{
    TestBus bus;
    // MOV A,#50 ; MOV B,#A0 ; MUL AB ; MOV R0,A ; MOV R1,B ; MOV R2,PSW ;
    // MOV A,#FB ; MOV B,#12 ; DIV AB ; MOV R3,A ; MOV R4,B ;
    // MOV B,#00 ; DIV AB ; MOV R5,PSW ; SJMP $
    bus.load(0x0000, {0x74, 0x50, 0x75, 0xF0, 0xA0, 0xA4, 0xF8, 0xA9, 0xF0, 0xAA, 0xD0,
                      0x74, 0xFB, 0x75, 0xF0, 0x12, 0x84, 0xFB, 0xAC, 0xF0,
                      0x75, 0xF0, 0x00, 0x84, 0xAD, 0xD0, 0x80, 0xFE});
    Mcs51Core c(bus);
    const uint64_t before = c.cycles();
    runTo(c, 0x001A);
    CHECK(c.iram(0) == 0x00);   // 50h * A0h = 3200h
    CHECK(c.iram(1) == 0x32);
    CHECK((c.iram(2) & kOv) == kOv);
    CHECK(c.iram(3) == 0x0D);   // FBh / 12h = 0Dh remainder 11h
    CHECK(c.iram(4) == 0x11);
    CHECK((c.iram(5) & kOv) == kOv);   // divide by zero
    CHECK(c.cycles() - before > 8);    // MUL and DIV take four machine cycles each
}

TEST_CASE("8051: register banks, indirect addressing, XCH, XCHD, SWAP, PUSH and POP")
{
    TestBus bus;
    // MOV PSW,#08 ; MOV R0,#30 ; MOV @R0,#A5 ; MOV A,#3C ; XCHD A,@R0 ;
    // MOV 31h,A ; SWAP A ; XCH A,30h ; PUSH 30h ; POP 32h ; MOV PSW,#00 ; SJMP $
    bus.load(0x0000, {0x75, 0xD0, 0x08, 0x78, 0x30, 0x76, 0xA5, 0x74, 0x3C, 0xD6, 0xF5, 0x31, 0xC4,
                      0xC5, 0x30, 0xC0, 0x30, 0xD0, 0x32, 0x75, 0xD0, 0x00, 0x80, 0xFE});
    Mcs51Core c(bus);
    runTo(c, 0x0016);
    CHECK(c.iram(0x08) == 0x53);   // bank 1's R0 (0x30), overwritten by the PUSH (SP was 07)
    CHECK(c.iram(0x00) == 0x00);
    CHECK(c.iram(0x31) == 0x35);   // XCHD: A low nibble 5 from @R0, @R0 keeps A5's high nibble with C
    CHECK(c.acc() == 0xAC);        // XCH took @30h (AC)
    CHECK(c.iram(0x30) == 0x53);   // SWAP 35 -> 53, then exchanged
    CHECK(c.iram(0x32) == 0x53);
    CHECK(c.sfr(Mcs51Core::SP) == 0x07);
}

TEST_CASE("8051: CJNE, DJNZ, JBC, ACALL/RET and the bit space")
{
    TestBus bus;
    // 0000 MOV R7,#05 ; MOV A,#00
    // 0004 INC A ; DJNZ R7,0004
    // 0007 CJNE A,#05,0007 (never taken) ; SETB 20h.3 ; JBC 20h.3,0010 ; SJMP $ ; ACALL 0020 ; SJMP $
    // 0020 MOV R6,#77 ; RET
    bus.load(0x0000, {0x7F, 0x05, 0x74, 0x00, 0x04, 0xDF, 0xFD, 0xB4, 0x05, 0xFD, 0xD2, 0x03, 0x10, 0x03, 0x02,
                      0x80, 0xFE, 0x11, 0x20, 0x80, 0xFE});
    bus.load(0x0020, {0x7E, 0x77, 0x22});
    Mcs51Core c(bus);
    runTo(c, 0x0013);
    CHECK(c.acc() == 5);
    CHECK(c.iram(0x07) == 0);
    CHECK(c.iram(0x06) == 0x77);
    CHECK((c.iram(0x20) & 0x08) == 0);   // JBC cleared the bit
}

TEST_CASE("8051: MOVX, MOVC and JMP @A+DPTR")
{
    TestBus bus;
    // MOV DPTR,#6003 ; MOV A,#5A ; MOVX @DPTR,A ; INC DPTR ; MOVX A,@DPTR ; MOV R0,A ;
    // MOV DPTR,#0040 ; MOV A,#01 ; MOVC A,@A+DPTR ; MOV R1,A ;
    // MOV A,#02 ; JMP @A+DPTR (to 0042: SJMP $)
    bus.load(0x0000, {0x90, 0x60, 0x03, 0x74, 0x5A, 0xF0, 0xA3, 0xE0, 0xF8, 0x90, 0x00, 0x40, 0x74, 0x01, 0x93,
                      0xF9, 0x74, 0x02, 0x73});
    bus.load(0x0040, {0x11, 0x99, 0x80, 0xFE});
    bus.xram[0x6004] = 0x3C;
    Mcs51Core c(bus);
    runTo(c, 0x0042);
    CHECK(bus.xram[0x6003] == 0x5A);
    CHECK(c.iram(0) == 0x3C);
    CHECK(c.iram(1) == 0x99);
}

TEST_CASE("8051: a port reads its pins, read-modify-write reads the latch")
{
    TestBus bus;
    // MOV P1,#F0 ; MOV A,P1 ; MOV R0,A ; ANL P1,#7F ; SJMP $
    bus.load(0x0000, {0x75, 0x90, 0xF0, 0xE5, 0x90, 0xF8, 0x53, 0x90, 0x7F, 0x80, 0xFE});
    bus.p1Pins = 0x3F;   // something outside pulls P1.6 and P1.7 low
    Mcs51Core c(bus);
    runTo(c, 0x0009);
    CHECK(c.iram(0) == 0x30);                  // pins: F0 & 3F
    CHECK(c.sfr(Mcs51Core::P1) == 0x70);       // the latch F0 & 7F, not the pins
    REQUIRE(!bus.p1Writes.empty());
    CHECK(bus.p1Writes.back() == 0x70);
}

TEST_CASE("8051: timer 0 in mode 1 interrupts, and RETI returns")
{
    TestBus bus;
    // 0000 LJMP 0030
    // 000B INC R7 ; MOV TH0,#FF ; MOV TL0,#F0 ; RETI
    // 0030 MOV TMOD,#01 ; MOV TH0,#FF ; MOV TL0,#F0 ; MOV IE,#82 ; SETB TR0 ; SJMP $
    bus.load(0x0000, {0x02, 0x00, 0x30});
    bus.load(0x000B, {0x0F, 0x75, 0x8C, 0xFF, 0x75, 0x8A, 0xF0, 0x32});
    bus.load(0x0030, {0x75, 0x89, 0x01, 0x75, 0x8C, 0xFF, 0x75, 0x8A, 0xF0, 0x75, 0xA8, 0x82, 0xD2, 0x8C, 0x80,
                      0xFE});
    Mcs51Core c(bus);
    c.run(200);
    // One overflow per 16 counts plus the handler's own time: a few in 200 cycles.
    CHECK(c.iram(7) >= 5);
    CHECK(c.iram(7) <= 12);
    // Inside the handler or back in the loop: the return address is the only thing stacked.
    CHECK((c.sfr(Mcs51Core::SP) == 0x07 || c.sfr(Mcs51Core::SP) == 0x09));
}

TEST_CASE("8051: the serial port sends a 9-bit frame in the time timer 1 sets, and receives one")
{
    TestBus bus;
    // MOV TMOD,#20 ; MOV TH1,#FE ; MOV TL1,#FE ; SETB TR1 ; MOV SCON,#D0 ;
    // MOV A,#41 ; MOV C,P ; MOV TB8,C ; MOV SBUF,A ; JNB TI,$ ; SJMP $
    bus.load(0x0000, {0x75, 0x89, 0x20, 0x75, 0x8D, 0xFE, 0x75, 0x8B, 0xFE, 0xD2, 0x8E, 0x75, 0x98, 0xD0,
                      0x74, 0x41, 0xA2, 0xD0, 0x92, 0x9B, 0xF5, 0x99, 0x30, 0x99, 0xFD, 0x80, 0xFE});
    Mcs51Core c(bus);
    runTo(c, 0x0019, 100000);
    REQUIRE(bus.sent.size() == 1);
    CHECK(bus.sent[0].first == 0x41);
    CHECK(bus.sent[0].second == false);   // 41h has two ones: P = 0
    // Eleven bits of 32 timer-1 overflows, one overflow per two cycles.
    CHECK(c.cycles() >= 11 * 32 * 2);
    CHECK(c.receive(0x80, true));
    CHECK(c.sfr(Mcs51Core::SBUF) == 0x80);
    CHECK((c.sfr(Mcs51Core::SCON) & 0x05) == 0x05);   // RI and RB8
    CHECK_FALSE(c.receive(0x81, false));              // RI still set: refused
}
