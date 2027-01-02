// The 6157 tape on the microcode CSP: the adapter's registers (device 2 of
// the data storage attachment), the QIC-02 handshakes with the drive behind
// it, its status, self tests and blocks, and the machine's configuration.
// The cartridges are SIM/36 tapes the tests make themselves, and the CSP
// side is either the test driving the attachment's commands directly or a
// few words of our own: no IBM code or data.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/MediaSet.h"
#include "Machine/Machine.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/Qic02Drive.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/Microcode/Attachments/Tape6157.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Storage/TapeBackendFactory.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

namespace fs = std::filesystem;

constexpr uint8_t kB0 = 0xB0;
constexpr uint64_t kUs = Qic02Drive::kMicrosecond;

struct FakeChannel final : CspChannelHost {
    uint64_t time = 0;
    std::array<uint16_t, 64> lsrs{};
    std::vector<uint16_t> cs = std::vector<uint16_t>(0x10000, 0);
    std::vector<uint8_t> ms = std::vector<uint8_t>(0x10000, 0);

    uint64_t clockTime() const override { return time; }
    void resetInterruptRequest(int) override {}
    uint16_t lsr(uint8_t a) const override { return lsrs[a & 0x3F]; }
    void setLsr(uint8_t a, uint16_t v) override { lsrs[a & 0x3F] = v; }
    bool cycleStealControl(uint16_t a, bool write, uint16_t& w) override
    {
        if (write)
            cs[a] = w;
        else
            w = cs[a];
        return true;
    }
    bool cycleStealMain(uint16_t a, uint8_t, bool write, uint8_t& v) override
    {
        if (write)
            ms[a] = v;
        else
            v = ms[a];
        return true;
    }
};

// A SIM/36 tape file of the test's own, made blank or with blocks.
struct TestTape {
    fs::path dir;
    fs::path path;
    TestTape()
    {
        static int serial = 0;
        dir = fs::temp_directory_path() / ("sim36-tape6157-" + std::to_string(serial++) + "-" +
                                           std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        path = dir / "t.tap";
    }
    ~TestTape()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::unique_ptr<storage::ITapeBackend> open(bool readOnly, bool create = false) const
    {
        std::string why;
        auto t = storage::openTapeBackend(path.string(), readOnly, why, create);
        REQUIRE(t != nullptr);
        return t;
    }
};

std::vector<uint8_t> block(uint8_t seed)
{
    std::vector<uint8_t> b(512);
    for (int i = 0; i < 512; ++i) b[i] = static_cast<uint8_t>(seed + i * 3);
    return b;
}

// The attachment at B0 with the 6157 as device 2; the test is the CSP.
struct Bench {
    FakeChannel channel;
    devices::TapeDrive drive;
    DataStorageAttachment dsa{kB0};
    Tape6157* tape = nullptr;

    Bench()
    {
        dsa.connect(channel);
        tape = static_cast<Tape6157*>(&dsa.addDevice(2, [this](StorageDataPath& path) {
            return std::make_unique<Tape6157>(path, &drive);
        }));
    }

    void iol(uint8_t m, uint8_t v) { dsa.ioLoad(kB0, m, v); }
    void iocl(uint8_t m, uint8_t v) { dsa.ioControlLoad(kB0, m, v); }
    uint8_t iocs(uint8_t m) { return dsa.ioControlSense(kB0, m); }
    void put(uint8_t r, uint8_t v)
    {
        iocl(0x0, static_cast<uint8_t>(0x40 | r));
        iocl(0x1, v);
    }
    uint8_t get(uint8_t r)
    {
        iocl(0x0, static_cast<uint8_t>(0x40 | r));
        return iocs(0x1);
    }
    void wait(uint64_t t)
    {
        channel.time += t;
        dsa.advance(channel.time, 0);
    }
    // Wait (up to 50 ms) until 44 & mask is non-zero.
    bool until(uint8_t mask)
    {
        for (int i = 0; i < 5000; ++i) {
            if ((get(0x4) & mask) != 0) return true;
            wait(10 * kUs);
        }
        return false;
    }
    // QIC-02 Reset: on, held, off; Exception at once, then Ready.
    void reset()
    {
        put(0x4, 0x30);
        put(0x5, 0x14);
        wait(50 * kUs);
        put(0x5, 0x04);
    }
    // A command byte: Request until the byte is taken (44 08), then Request
    // off; `done` waits for the ready end (44 02).
    void command(uint8_t c, bool done = true)
    {
        put(0x6, c);
        put(0x5, 0x0C);
        REQUIRE(until(0x08));
        put(0x4, 0x30);
        put(0x5, 0x04);
        if (done) REQUIRE(until(0x02));
    }
    // Read Status: the six bytes, each by the 49 strobe and a Request.
    std::vector<uint8_t> status()
    {
        command(0xC0, false);
        std::vector<uint8_t> s;
        for (int i = 0; i < 6; ++i) {
            REQUIRE(until(0x10));
            put(0x9, 0x00);
            s.push_back(get(0x6));
            put(0x5, 0x0C);
            CHECK((get(0x4) & 0x10) == 0);   // Ready drops when the byte is taken
            put(0x5, 0x04);
        }
        REQUIRE(until(0x10));
        return s;
    }
    // A block's storage side: control storage at `address`, 512 bytes.
    void prepare(uint16_t address, bool write)
    {
        iol(0x0, 0x03);   // four 128-byte blocks
        iol(0x1, 0x7F);
        iocl(0xC, static_cast<uint8_t>(0x02 | (write ? 0x04 : 0)));
        iocl(0xE, 0x20);
        channel.lsrs[0x36] = address;
        put(0x7, 0x00);
        iol(0x8, 0x00);
        wait(30 * kUs);
    }
};

}  // namespace

TEST_CASE("6157: 48 always reads the attachment ID 1F; what is written there does not come back")
{
    Bench b;
    CHECK(b.get(0x8) == 0x1F);
    b.put(0x8, 0xFF);
    CHECK(b.get(0x8) == 0x1F);
    b.put(0x8, 0x00);
    CHECK(b.get(0x8) == 0x1F);
    // Register reads of device 2 take no DPC parity check.
    CHECK((b.iocs(0xB) & 0x20) == 0x00);
    b.iol(0x7, 0x01);
    b.iol(0x7, 0x00);
    CHECK(b.get(0x8) == 0x1F);
}

TEST_CASE("6157: Reset raises Exception at once and Ready after the drive initialises; the status shows power-on reset")
{
    Bench b;
    b.put(0x4, 0x30);
    b.put(0x5, 0x14);
    CHECK((b.get(0x4) & 0x14) == 0x04);   // Exception, Ready off
    b.wait(50 * kUs);
    b.put(0x5, 0x04);
    CHECK((b.get(0x4) & 0x10) == 0);
    REQUIRE(b.until(0x10));
    const auto s = b.status();
    CHECK(s[0] == 0x40 + 0x80);   // no cartridge in the drive
    CHECK((s[1] & 0x01) == 0x01);
    // Reading the status drops Exception.
    CHECK((b.get(0x4) & 0x04) == 0);
}

TEST_CASE("6157: 45 reads back bits 1E of what was written; 47 is loaded; 4B keeps 8F and sets 10 without 80")
{
    Bench b;
    b.put(0x5, 0x05);
    CHECK(b.get(0x5) == 0x04);
    b.put(0x7, 0x15);
    CHECK(b.get(0x7) == 0x15);
    b.put(0x7, 0x00);
    CHECK(b.get(0x7) == 0x00);
    CHECK(b.get(0xB) == 0x00);
    b.put(0xB, 0x05);
    CHECK(b.get(0xB) == 0x15);
    b.put(0xB, 0x8A);
    CHECK(b.get(0xB) == 0x8A);
    b.iol(0x7, 0x01);
    b.iol(0x7, 0x00);
    CHECK(b.get(0xB) == 0x00);
    CHECK(b.get(0x5) == 0x00);
}

TEST_CASE("6157: a command byte is taken under Request (44 08), the command ends with the ready end (44 02)")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    b.put(0x6, 0x21);
    b.put(0x5, 0x0C);
    CHECK((b.get(0x4) & 0x10) == 0);   // Ready drops at Request
    REQUIRE(b.until(0x08));
    CHECK((b.get(0x4) & 0x12) == 0x10);
    // Request falling ends 08 in the status; the request stays until 44 10.
    b.put(0x5, 0x04);
    CHECK((b.get(0x4) & 0x08) == 0x00);
    // The interrupt: IOCS 8 bit 20 for device 2 once enabled.
    b.iocl(0x8, 0x41);
    CHECK(b.iocs(0x8) == 0x20);
    b.put(0x4, 0x30);
    CHECK(b.iocs(0x8) == 0x00);
    REQUIRE(b.until(0x02));
    CHECK(b.iocs(0x8) == 0x20);
    // 44 02 survives 44 30's reset of the request; the 4C strobe clears it.
    b.put(0x4, 0x30);
    CHECK((b.get(0x4) & 0x02) == 0x02);
    b.put(0xC, 0x00);
    CHECK((b.get(0x4) & 0x06) == 0x00);
}

TEST_CASE("6157: a command before the status is read after a reset is illegal")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.command(0x21);
    const auto s = b.status();
    CHECK((s[1] & 0x40) == 0x40);
}

TEST_CASE("6157: self tests put 11 in status byte 3; self test 2 is refused on a protected cartridge")
{
    TestTape t;
    { t.open(false, true); }
    for (uint8_t c : std::initializer_list<uint8_t>{0xC2, 0xCA, 0xCB}) {
        for (bool ro : {false, true}) {
            CAPTURE(c);
            CAPTURE(ro);
            Bench b;
            b.drive.load(t.open(ro));
            b.reset();
            REQUIRE(b.until(0x10));
            b.status();
            b.command(c);
            const auto s = b.status();
            if (c == 0xCA && ro) {
                CHECK(s[0] == 0x90);
                CHECK(s[3] == 0x00);
            } else {
                CHECK(s[3] == 0x11);
            }
        }
    }
}

TEST_CASE("6157: the attachment is due when the drive's next event is")
{
    Bench b;
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    b.wait(50 * kUs);
    b.wait(0);
    CHECK(b.dsa.nextDue() == CspAttachment::kNever);
    b.put(0x4, 0x30);
    b.put(0x6, 0xC0);
    b.put(0x5, 0x0C);   // Request: the drive takes the byte a little later
    const uint64_t due = b.dsa.nextDue();
    REQUIRE(due != CspAttachment::kNever);
    REQUIRE(due > b.channel.time);
    b.wait(due - b.channel.time - 1);
    CHECK((b.get(0x4) & 0x08) == 0);
    CHECK(b.dsa.nextDue() == due);
    b.wait(1);
    CHECK((b.get(0x4) & 0x08) != 0);
}

TEST_CASE("6157: an empty drive answers motion and data commands with no cartridge")
{
    Bench b;
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    b.command(0x21);
    CHECK(b.status()[0] == 0xC0);
}

TEST_CASE("6157: blocks written by cycle steal read back; a file mark ends a read with FIL; past the data 86 A0")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    // Two blocks from control storage 1000 and 1100, then a file mark.
    for (int k = 0; k < 2; ++k) {
        const auto d = block(static_cast<uint8_t>(k * 40));
        for (int i = 0; i < 256; ++i)
            b.channel.cs[0x1000 + k * 0x100 + i] = static_cast<uint16_t>(d[2 * i] << 8 | d[2 * i + 1]);
        b.prepare(static_cast<uint16_t>(0x1000 + k * 0x100), true);
        CHECK((b.get(0x7) & 0x02) == 0x02);
        if (k == 0) b.command(0x40, false);
        b.put(0x1, 0x00);
        REQUIRE(b.until(0x02));
        CHECK((b.get(0x7) & 0x08) == 0x08);
        b.put(0xA, 0x00);
        b.put(0x7, 0x00);
        b.put(0xC, 0x00);
    }
    b.command(0x60);
    b.command(0x21);
    // Read them back to control storage 2000.
    for (int k = 0; k < 2; ++k) {
        b.prepare(static_cast<uint16_t>(0x2000 + k * 0x100), false);
        if (k == 0) b.command(0x80, false);
        b.put(0x2, 0x00);
        REQUIRE(b.until(0x02));
        CHECK((b.get(0x4) & 0x04) == 0);
        b.put(0xA, 0x00);
        b.put(0xC, 0x00);
        const auto d = block(static_cast<uint8_t>(k * 40));
        CHECK(b.channel.cs[0x2000 + k * 0x100] == static_cast<uint16_t>(d[0] << 8 | d[1]));
        CHECK(b.channel.cs[0x20FF + k * 0x100] == static_cast<uint16_t>(d[510] << 8 | d[511]));
        CHECK(b.channel.lsrs[0x36] == 0x2100 + k * 0x100);
    }
    // The third block is the mark: Exception, FIL.
    b.prepare(0x3000, false);
    b.put(0x2, 0x00);
    REQUIRE(b.until(0x04));
    auto s = b.status();
    CHECK(s[0] == 0x81);
    CHECK(s[1] == 0x00);
    // Past the mark there is no more data: "read error, no data".
    b.prepare(0x3000, false);
    b.command(0x80, false);
    b.put(0x2, 0x00);
    REQUIRE(b.until(0x04));
    s = b.status();
    CHECK(s[0] == 0x86);
    CHECK(s[1] == 0xA0);
}

TEST_CASE("6157: a write on a protected cartridge is refused with WRP; read and write without Online are illegal")
{
    TestTape t;
    { t.open(false, true); }
    Bench b;
    b.drive.load(t.open(true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    b.command(0x40);
    CHECK(b.status()[0] == 0x90);
    // Online off: 45 without 04.
    b.put(0x6, 0x80);
    b.put(0x5, 0x08);
    REQUIRE(b.until(0x08));
    b.put(0x4, 0x30);
    b.put(0x5, 0x00);
    REQUIRE(b.until(0x02));
    CHECK((b.status()[1] & 0x40) == 0x40);
}

TEST_CASE("6157: erase leaves a blank cartridge that reads no data at load point until it is written")
{
    TestTape t;
    {
        auto m = t.open(false, true);
        const auto d = block(1);
        m->writeBlock(d.data(), 0, 512);
        m->writeTapeMark();
        m->sync();
    }
    Bench b;
    b.drive.load(t.open(false));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    b.command(0x22);
    b.prepare(0x3000, false);
    b.command(0x80, false);
    b.put(0x2, 0x00);
    REQUIRE(b.until(0x04));
    const auto s = b.status();
    CHECK(s[0] == 0x86);
    CHECK(s[1] == 0xA8);   // no data, at the beginning of the medium
}

TEST_CASE("6157: a 44 write with 08 is the wrap mode: 44 reads back, 45 reads whole, 49 wraps data out to data in")
{
    Bench b;
    b.put(0x4, 0x0C);
    CHECK(b.get(0x4) == 0x0C);
    b.put(0x4, 0x3F);
    CHECK(b.get(0x4) == 0x3F);
    b.put(0x5, 0x15);
    CHECK(b.get(0x5) == 0x15);
    b.put(0x4, 0x09);
    for (uint8_t v : std::initializer_list<uint8_t>{0x00, 0xFF, 0x55, 0xAA}) {
        b.put(0x6, v);
        b.put(0x9, 0x00);
        CHECK(b.get(0x6) == v);
    }
    CHECK((b.get(0x7) & 0x10) == 0);
    // 02 without 01: bad parity.
    b.put(0x4, 0x0A);
    b.put(0x9, 0x00);
    CHECK((b.get(0x7) & 0x10) == 0x10);
    // The read sequence: 42 -> 2, 44 01 rise -> 3, fall with 45 10 -> 1.
    b.put(0x7, 0x00);
    b.put(0x4, 0x08);
    b.put(0x5, 0x10);
    b.put(0x2, 0x00);
    CHECK(b.get(0xA) == 2);
    b.put(0x4, 0x09);
    CHECK(b.get(0xA) == 3);
    CHECK((b.get(0x5) & 0x02) == 0x02);
    b.put(0x4, 0x08);
    CHECK(b.get(0xA) == 1);
    b.put(0xA, 0x00);
    CHECK(b.get(0xA) == 0);
    // Outside wrap mode, 44 04 written latches Exception without a request,
    // 02 the ready end with one.
    b.put(0x4, 0x10);
    b.iocl(0x8, 0x41);
    b.put(0x4, 0x04);
    CHECK(b.iocs(0x8) == 0x00);
    b.put(0x4, 0x06);
    CHECK((b.get(0x4) & 0x02) == 0x02);
    CHECK(b.iocs(0x8) == 0x20);
}

TEST_CASE("6157: the recycle latch in 45 bit 01 follows the 43 strobe under 45 10")
{
    Bench b;
    b.put(0x5, 0x10);
    b.put(0x3, 0x00);
    b.put(0x5, 0x04);
    CHECK(b.get(0x5) == 0x05);
    b.put(0x3, 0x00);
    CHECK(b.get(0x5) == 0x04);
}

// ---- the configured machine ----------------------------------------------------

namespace {

struct TapeMachine {
    fs::path dir;
    configuration::EmulatorConfig cfg;
    std::unique_ptr<machine::Machine> machine;

    // LI r0.low,B0; LI r1.low,48; IOCL 0,r1.low; IOCS 1,r2.low; IOCS B,r3.low;
    // ST r2,[10]; ST r3,[11]; B 007.  The disk volume is a 60 MB one, the
    // machine a 6157 is sold with, unless `sixtyMegabytes` says no.
    explicit TapeMachine(bool withTape, bool sixtyMegabytes = true)
    {
        dir = fs::temp_directory_path() /
              ("sim36-tape-machine-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        const fs::path volume = dir / "volume.img";
        { std::ofstream out(volume, std::ios::binary); }
        fs::resize_file(volume, sixtyMegabytes ? processors::controlstorage::GuestLowStorage::kSixtyMegabyteSectors * 256 : 64 * 256);
        const std::vector<uint16_t> program = {0xA0B0, 0xA148, 0xB081, 0xB1C2, 0xBBC3, 0xEA10, 0xEB11, 0x0007};
        const fs::path ros = dir / "ros.bin";
        {
            std::ofstream out(ros, std::ios::binary);
            for (std::size_t i = 0; i < 4096; ++i) {
                const uint16_t w = i < program.size() ? program[i] : ControlStore::kFill;
                out.put(static_cast<char>(w >> 8));
                out.put(static_cast<char>(w & 0xFF));
            }
        }
        cfg.volumePath = volume.string();
        cfg.volumeOverlay = true;
        cfg.volumeReadOnly = true;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.firmwarePaths["5362"] = ros.string();
        cfg.cspAttachments = "default";
        if (withTape) cfg.tape = std::make_unique<configuration::TapeConfig>();
        machine = std::make_unique<machine::Machine>(cfg);
        machine->reset();
    }
    ~TapeMachine()
    {
        machine.reset();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    TapeMachine(const TapeMachine&) = delete;
    TapeMachine& operator=(const TapeMachine&) = delete;

    MicrocodeControlProcessor& csp() { return *dynamic_cast<MicrocodeControlProcessor*>(&machine->controlProcessor()); }
};

}  // namespace

TEST_CASE("6157 machine: device 2 at B0 answers 1F with a tape drive configured; without one it is an empty device number")
{
    {
        TapeMachine mm(true);
        mm.csp().run(8);
        CHECK(mm.csp().state().channelErrorByte == 0x00);
        CHECK((mm.csp().controlStore().word(0x0010) & 0xFF) == 0x1F);
        CHECK((mm.csp().controlStore().word(0x0011) & 0x20) == 0x00);
    }
    {
        TapeMachine mm(false);
        mm.csp().run(8);
        CHECK((mm.csp().controlStore().word(0x0010) & 0xFF) == 0x00);
        CHECK((mm.csp().controlStore().word(0x0011) & 0x20) == 0x20);
    }
}

TEST_CASE("6157 machine: a 30 MB 5362 leaves the tape adapter out even with a tape drive configured")
{
    // The 6157 needs 60 MB or more of disk; the machine prints a note and
    // device 2 at B0 is an empty device number.
    TapeMachine mm(true, false);
    mm.csp().run(8);
    CHECK(mm.csp().state().channelErrorByte == 0x00);
    CHECK((mm.csp().controlStore().word(0x0010) & 0xFF) == 0x00);
    CHECK((mm.csp().controlStore().word(0x0011) & 0x20) == 0x20);
}

TEST_CASE("6157: a checkpoint taken while a command runs carries the adapter, the drive and its timed events")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    // Rewind taken and running: its end is a pending event.
    b.put(0x6, 0x21);
    b.put(0x5, 0x0C);
    REQUIRE(b.until(0x08));
    b.put(0x4, 0x30);
    b.put(0x5, 0x04);
    CspArchive w;
    b.tape->checkpoint(w);

    Bench c;
    c.drive.load(t.open(false));
    c.channel.time = b.channel.time;
    CspArchive r(w.bytes());
    c.tape->checkpoint(r);
    CHECK(r.atEnd());
    CHECK(c.tape->describe() == b.tape->describe());
    CHECK((c.get(0x4) & 0x02) == 0);
    REQUIRE(c.until(0x02));   // the restored drive finishes the rewind
}

TEST_CASE("6157: with the wrap connector in the cable socket the host's lines and data come back")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.drive.setWrapPlugged(true);
    b.iol(0x7, 0x01);
    b.iol(0x7, 0x00);
    b.put(0x4, 0x0C);   // the adapter's own wrap mode on, then off
    b.put(0x4, 0x00);
    // The lines: Reset and Online come back as Exception and 44 bit 20,
    // Request as Ready, 45 bit 02 as 44 bits 02 and 01; no latches.
    b.put(0x5, 0x14);
    CHECK(b.get(0x4) == 0x24);
    b.put(0x5, 0x0A);
    CHECK(b.get(0x4) == 0x13);
    b.put(0x5, 0x00);
    CHECK(b.get(0x4) == 0x00);
    // The drive did not see Reset: it still holds its power-on status.
    CHECK(b.tape->drive().exception());
    // Data out comes back as data in through the 49 strobe; a byte with an
    // odd number of ones arrives with bad parity (47 bit 10).
    for (uint8_t v : std::initializer_list<uint8_t>{0xAA, 0x55, 0x00, 0xFF}) {
        b.put(0x7, 0x00);
        b.put(0xB, 0x02);
        b.put(0x6, v);
        b.put(0x9, 0x02);
        CHECK(b.get(0x6) == v);
        CHECK((b.get(0x7) & 0x10) == 0);
    }
    for (uint8_t v : std::initializer_list<uint8_t>{0x01, 0x10, 0x07}) {
        b.put(0x7, 0x00);
        b.put(0x6, v);
        b.put(0x9, 0x01);
        CHECK(b.get(0x6) == v);
        CHECK((b.get(0x7) & 0x10) == 0x10);
    }
    b.put(0x7, 0x00);
    // Plugged back, the drive answers again.
    b.drive.setWrapPlugged(false);
    b.reset();
    REQUIRE(b.until(0x10));
    CHECK((b.status()[1] & 0x01) == 0x01);
}

TEST_CASE("6157: Exception rising under Reset is seen on the line but not latched in 44")
{
    TestTape t;
    Bench b;
    b.drive.load(t.open(false, true));
    b.reset();
    REQUIRE(b.until(0x10));
    b.status();
    CHECK((b.get(0x4) & 0x04) == 0);
    // A second reset with the latches left alone, as a checkout program does.
    b.put(0x5, 0x14);
    CHECK((b.get(0x4) & 0x04) == 0x04);   // the line
    b.wait(50 * kUs);
    b.put(0x5, 0x04);
    REQUIRE(b.until(0x10));
    b.command(0xC0, false);
    // Exception fell when the status command was taken: nothing latched.
    CHECK((b.get(0x4) & 0x04) == 0);
}

TEST_CASE("6157: a checkpoint carries the wrap connector and the cartridge's position")
{
    TestTape t;
    {
        auto tape = t.open(false, true);
        tape->load();
        const auto a = block(1);
        REQUIRE(tape->writeBlock(a.data(), 0, 512) == storage::TapeResult::Ok);
        REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
        REQUIRE(tape->writeBlock(a.data(), 0, 512) == storage::TapeResult::Ok);
        REQUIRE(tape->writeBlock(a.data(), 0, 512) == storage::TapeResult::Ok);
        REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
    }
    Bench b;
    b.drive.load(t.open(false));
    int spaced = 0;
    REQUIRE(b.drive.medium()->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    REQUIRE(b.drive.medium()->spaceRecords(1, spaced) == storage::TapeResult::Ok);
    b.drive.setWrapPlugged(true);
    CspArchive w;
    b.tape->checkpoint(w);

    Bench c;
    c.drive.load(t.open(false));   // at load point, as a restored checkpoint mounts it
    CspArchive r(w.bytes());
    c.tape->checkpoint(r);
    CHECK(r.atEnd());
    CHECK(c.drive.wrapPlugged());
    CHECK(c.drive.medium()->readPosition().toString() == b.drive.medium()->readPosition().toString());

    // A checkpoint of a machine with a cartridge refuses a drive without one.
    Bench e;
    CspArchive r2(w.bytes());
    CHECK_THROWS(e.tape->checkpoint(r2));
}
