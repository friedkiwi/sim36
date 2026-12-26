// The microcode CSP's fixed disk: the 21ED adapter as device 1 of the data
// storage attachment and the drive behind it.  Each test drives the
// adapter's registers as a program would (select 20 + register, then
// IOCL 1 / IOCS 1) on a blank drive or one with a sector image the test
// makes itself; the last test runs a few words of CSP code of our own.  No
// IBM code or data.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Machine/Machine.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

namespace fs = std::filesystem;

constexpr uint8_t kB0 = 0xB0;
constexpr uint64_t kMs = 10'000'000ULL;   // a millisecond in tenths of a nanosecond

struct FakeChannel final : CspChannelHost {
    uint64_t time = 0;
    std::array<uint16_t, 64> lsrs{};
    std::vector<uint8_t> ms = std::vector<uint8_t>(0x10000, 0);

    uint64_t clockTime() const override { return time; }
    void resetInterruptRequest(int) override {}
    uint16_t lsr(uint8_t a) const override { return lsrs[a & 0x3F]; }
    void setLsr(uint8_t a, uint16_t v) override { lsrs[a & 0x3F] = v; }
    bool cycleStealControl(uint16_t, bool, uint16_t&) override { return false; }
    bool cycleStealMain(uint16_t a, uint8_t, bool write, uint8_t& v) override
    {
        if (write)
            ms[a] = v;
        else
            v = ms[a];
        return true;
    }
};

struct Bench {
    FakeChannel channel;
    DataStorageAttachment dsa{kB0};
    Disk21edAdapter* disk = nullptr;

    Bench()
    {
        dsa.connect(channel);
        disk = static_cast<Disk21edAdapter*>(
            &dsa.addDevice(1, [](StorageDataPath& path) { return std::make_unique<Disk21edAdapter>(path); }));
        iocl(0x8, 0x21);   // device 1's request enabled
        reset();
    }

    void iol(uint8_t m, uint8_t v) { dsa.ioLoad(kB0, m, v); }
    uint8_t ios(uint8_t m) { return dsa.ioSense(kB0, m); }
    void iocl(uint8_t m, uint8_t v) { dsa.ioControlLoad(kB0, m, v); }
    uint8_t iocs(uint8_t m) { return dsa.ioControlSense(kB0, m); }
    void put(uint8_t r, uint8_t v)
    {
        iocl(0x0, static_cast<uint8_t>(0x20 | r));
        iocl(0x1, v);
    }
    uint8_t get(uint8_t r)
    {
        iocl(0x0, static_cast<uint8_t>(0x20 | r));
        return iocs(0x1);
    }
    // A register on the far side of the bus latch: read it, then 28.
    uint8_t latched(uint8_t r)
    {
        get(r);
        return get(0x08);
    }
    void wait(uint64_t t)
    {
        channel.time += t;
        dsa.advance(channel.time, 0);
    }
    void reset()
    {
        iol(0x7, 0x0F);
        iol(0x7, 0x00);
    }
    bool request() { return (iocs(0x8) & 0x40) != 0; }
    void clear() { put(0x00, 0x00); }
    // A command with 22-25 as given, written last as programs do.
    void command(uint8_t c, uint8_t r22 = 0, uint8_t r23 = 0, uint8_t r24 = 0, uint8_t r25 = 0)
    {
        put(0x05, r25);
        put(0x04, r24);
        put(0x03, r23);
        put(0x02, r22);
        put(0x01, c);
    }
    uint8_t driveStatus(int rs)
    {
        command(0x02, static_cast<uint8_t>(rs));
        clear();
        return get(0x08);
    }
    void driveCommand(int rs, uint8_t v)
    {
        command(0x02, static_cast<uint8_t>(0x04 | rs), v);
        clear();
    }
    // Cycle steal into main storage at `at`: blocks x bytes.
    void toStorage(uint16_t at, uint8_t blocks, uint8_t bytes)
    {
        iocl(0xC, 0x00);
        iocl(0xE, 0x00);
        channel.lsrs[0x34] = at;
        iol(0x0, static_cast<uint8_t>(blocks - 1));
        iol(0x1, static_cast<uint8_t>(bytes - 1));
        iol(0x2, static_cast<uint8_t>(bytes - 1));
    }
    void fromStorage(uint16_t at, uint8_t blocks, uint8_t bytes)
    {
        toStorage(at, blocks, bytes);
        iocl(0xC, 0x04);
    }
};

}  // namespace

TEST_CASE("21ED: a reset leaves 20 02, 21 02, 22 06 and 23 80, and the adapter answers at B0 device 1")
{
    Bench b;
    CHECK(b.get(0x00) == 0x02);
    CHECK(b.latched(0x01) == 0x02);
    CHECK(b.latched(0x02) == 0x06);
    CHECK(b.latched(0x03) == 0x80);
    CHECK_FALSE(b.request());
}

TEST_CASE("21ED: commands end with the request but 03; rejects give 27 80, or 26 02 for read and write at once")
{
    Bench b;
    b.command(0x03);
    CHECK_FALSE(b.request());
    b.command(0x01, 0x00);
    CHECK(b.request());
    CHECK((b.get(0x00) & 0x10) == 0x00);
    b.clear();
    CHECK_FALSE(b.request());

    b.command(0xFF);
    CHECK(b.request());
    CHECK((b.get(0x00) & 0x10) == 0x10);
    CHECK(b.latched(0x07) == 0x80);
    CHECK(b.latched(0x06) == 0x00);
    b.clear();
    CHECK((b.get(0x00) & 0x10) == 0x00);

    b.command(0x32);
    CHECK((b.get(0x00) & 0x10) == 0x10);
    CHECK(b.latched(0x06) == 0x02);
    CHECK(b.latched(0x07) == 0x00);
}

TEST_CASE("21ED: 22 and 25 keep their bit 80 but show seven bits")
{
    Bench b;
    b.put(0x02, 0x81);
    b.put(0x05, 0xC3);
    CHECK(b.latched(0x02) == 0x01);
    CHECK(b.latched(0x05) == 0x43);
}

TEST_CASE("21ED drive: status register 2 shows the 30 MB drive, 02, track 0 and the Gray-coded sector count")
{
    Bench b;
    b.wait(2 * kMs);
    const uint8_t s2 = b.driveStatus(2);
    CHECK((s2 & 0x22) == 0x22);
    CHECK((s2 & 0xC4) == 0xC4);   // seek complete, on track, cylinder 0
    // The low bits of status register 3 step 0, 2, 3, 1 slot by slot.
    std::vector<uint8_t> seen;
    for (int i = 0; i < 8; ++i) {
        const uint8_t g = b.driveStatus(3) & 0x03;
        if (seen.empty() || seen.back() != g) seen.push_back(g);
        b.wait(FixedDiskDrive::kTurn / FixedDiskDrive::kSectorSlots / 2);
    }
    REQUIRE(seen.size() >= 3);
    const std::array<uint8_t, 4> next{2, 0, 3, 1};   // successor of 0, 1, 2, 3
    for (std::size_t i = 1; i < seen.size(); ++i) CHECK(seen[i] == next[seen[i - 1]]);
}

TEST_CASE("21ED drive: status register 0 shows ready, on cylinder and the sector mark about 9 % of the time")
{
    Bench b;
    b.wait(2 * kMs);
    int marks = 0;
    const int samples = 700;
    for (int i = 0; i < samples; ++i) {
        const uint8_t s0 = b.driveStatus(0);
        CHECK((s0 & 0x30) == 0x30);
        if ((s0 & 0x08) == 0) ++marks;
        b.wait(FixedDiskDrive::kTurn / samples + 3);
    }
    CHECK(marks > samples * 7 / 100);
    CHECK(marks < samples * 11 / 100);
}

TEST_CASE("21ED drive: a start drops ready while the motor comes up to speed; control 10 and 80 set the start latch off")
{
    Bench b;
    b.wait(2 * kMs);
    CHECK((b.get(0x00) & 0x02) == 0x02);
    b.driveCommand(2, 0x20);
    CHECK((b.get(0x00) & 0x02) == 0x00);
    CHECK((b.driveStatus(0) & 0x10) == 0x00);
    b.wait(FixedDiskDrive::kSpinUp);
    CHECK((b.driveStatus(0) & 0x10) == 0x10);
    b.driveCommand(2, 0x10);
    CHECK((b.get(0x00) & 0x02) == 0x02);
    b.driveCommand(2, 0x40);
    CHECK((b.driveStatus(0) & 0x80) == 0x80);
    b.driveCommand(2, 0x80);
    CHECK((b.driveStatus(0) & 0x80) == 0x00);
}

TEST_CASE("21ED drive: a seek takes time that grows with its distance, then settles on track")
{
    Bench b;
    b.wait(2 * kMs);
    auto seekTime = [&](int to) {
        b.driveCommand(0, static_cast<uint8_t>(0x80 | (to >> 8)));
        b.driveCommand(1, static_cast<uint8_t>(to & 0xFF));
        uint64_t t = 0;
        bool onTrackFirst = false;
        while ((b.driveStatus(2) & 0x40) == 0) {
            if ((b.driveStatus(2) & 0x80) != 0) onTrackFirst = true;
            CHECK((b.driveStatus(0) & 0x10) == 0x00);   // not ready while seeking
            b.wait(100'000);
            t += 100'000;
        }
        CHECK(onTrackFirst);   // the settle shows on track before seek complete
        return t;
    };
    const uint64_t shortSeek = seekTime(20);
    const uint64_t longSeek = seekTime(20 + 400);
    CHECK(shortSeek > FixedDiskDrive::kSeekStart);
    CHECK(longSeek > 2 * shortSeek);
    CHECK((b.driveStatus(2) & 0x04) == 0x00);   // not on cylinder 0
}

TEST_CASE("21ED drive: a seek beyond the last cylinder sets the seek error and leaves the arm; a recalibration clears it")
{
    Bench b;
    b.wait(2 * kMs);
    b.driveCommand(0, 0x81);
    b.driveCommand(1, 0xBD);   // 445: the last cylinder
    b.wait(2 * kMs);
    CHECK(b.disk->drive().cylinder() == 445);
    CHECK((b.driveStatus(0) & 0x04) == 0x00);
    b.driveCommand(0, 0x81);
    b.driveCommand(1, 0xC2);   // 450
    CHECK(b.disk->drive().cylinder() == 445);
    CHECK((b.driveStatus(0) & 0x04) == 0x04);
    b.driveCommand(0, 0x40);
    b.wait(3 * kMs);
    CHECK((b.driveStatus(0) & 0x04) == 0x00);
    CHECK(b.disk->drive().cylinder() == 0);
    CHECK((b.driveStatus(2) & 0x04) == 0x04);
}

TEST_CASE("21ED drive: the wrap byte shows once in status register 2")
{
    Bench b;
    b.wait(2 * kMs);
    b.driveCommand(3, 0x55);
    CHECK(b.driveStatus(2) == 0x55);
    CHECK(b.driveStatus(2) != 0x55);
}

TEST_CASE("21ED: the forced parity bit makes a byte with an odd number of ones arrive bad: 20 08 and 27 40, the drive ignores it")
{
    Bench b;
    b.wait(2 * kMs);
    b.command(0x02, 0x0E, 0x60);   // control 60 (the fault latch, a start): two ones, goes through
    b.clear();
    CHECK((b.driveStatus(0) & 0x80) == 0x80);
    b.command(0x02, 0x0E, 0x80);   // control 80: one 1 bit, bad parity
    CHECK((b.get(0x00) & 0x08) == 0x08);
    CHECK(b.latched(0x07) == 0x40);
    b.clear();
    CHECK((b.get(0x00) & 0x08) == 0x00);
    CHECK((b.driveStatus(0) & 0x80) == 0x80);   // the drive ignored it
}

TEST_CASE("21ED: the diagnostic lines: 31 02 wraps 33 with no request, 31 01 sends 32 on the tag lines with one")
{
    Bench b;
    b.put(0x13, 0x5A);
    b.put(0x12, 0x00);
    b.put(0x11, 0x02);
    CHECK(b.get(0x1B) == 0xA5);
    CHECK(b.get(0x1A) == 0x75);   // 74 | odd parity of 5A (four ones)
    CHECK_FALSE(b.request());
    b.put(0x12, 0x04);
    b.put(0x11, 0x01);
    CHECK(b.get(0x1B) == 0xFB);
    CHECK((b.get(0x1A) & 0xFE) == 0x14);
    CHECK(b.request());
}

TEST_CASE("21ED: a write and a read move sectors by cycle steal; the type cylinder reads \"30\"; the counters run out")
{
    Bench b;
    b.wait(2 * kMs);
    for (int i = 0; i < 256; ++i) b.channel.ms[0x1000 + i] = static_cast<uint8_t>(i * 3 + 1);
    b.fromStorage(0x1000, 2, 128);
    b.command(0x20, 0x80 | (2 << 2), 0x10, 0xFF, 0x05);   // cylinder 16 head 2 sector 5
    CHECK(b.get(0x00) == 0x02);
    CHECK(b.disk->drive().cylinder() == 16);
    b.clear();
    b.toStorage(0x2000, 2, 128);
    b.command(0x10, 0x80 | (2 << 2), 0x10, 0xFF, 0x05);
    CHECK(b.get(0x00) == 0x02);
    for (int i = 0; i < 256; ++i) CHECK(b.channel.ms[0x2000 + i] == static_cast<uint8_t>(i * 3 + 1));
    CHECK(b.ios(0x0) == 0xFF);
    CHECK(b.ios(0x1) == 0x7F);
    CHECK(b.ios(0x2) == 0x7F);
    b.clear();
    b.toStorage(0x3000, 2, 128);
    b.command(0x10, 0x81, 0xBB, 0xFF, 0x00);   // cylinder 443
    CHECK(b.channel.ms[0x3000] == 0xF3);
    CHECK(b.channel.ms[0x3001] == 0xF0);
    CHECK(b.channel.ms[0x3002] == 0x40);
}

TEST_CASE("21ED: without the address flag a data command needs the arm on its cylinder; else 26 40")
{
    Bench b;
    b.wait(2 * kMs);
    b.toStorage(0x1000, 2, 128);
    b.command(0x10, 0x00, 0x05);   // cylinder 5, arm on 0
    CHECK((b.get(0x00) & 0x10) == 0x10);
    CHECK(b.latched(0x06) == 0x40);
    b.clear();
    b.command(0x01, 0x80, 0x05);   // seek to 5
    b.clear();
    CHECK(b.disk->drive().cylinder() == 5);
    b.command(0x10, 0x00, 0x05);
    CHECK(b.get(0x00) == 0x02);
    b.clear();
    b.command(0x10, 0x81, 0xC2);   // 450: beyond the arm's reach
    CHECK(b.latched(0x06) == 0x40);
}

TEST_CASE("21ED: command 01 without the flag does nothing; 13 reads one ID after another under the drive's head")
{
    Bench b;
    b.wait(2 * kMs);
    b.command(0x01, 0x06, 0x80);   // the reset's 22 and 23: no flag
    b.clear();
    CHECK(b.disk->drive().cylinder() == 0);
    b.command(0x01, 0x80 | 0x01, 0x20);   // cylinder 288
    b.clear();
    b.driveCommand(0, 0x08 | 0x01);       // head 2
    b.toStorage(0x1000, 1, 8);
    b.command(0x13);
    CHECK(b.get(0x00) == 0x02);
    const auto& m = b.channel.ms;
    for (int id = 0; id < 2; ++id) {
        CHECK(m[0x1000 + id * 4] == 0x00);
        CHECK(m[0x1002 + id * 4] == 0x09);   // head 2, cylinder high 1
        CHECK(m[0x1003 + id * 4] == 0x20);
    }
    CHECK(m[0x1005] == (m[0x1001] + 1) % FixedDiskDrive::kSectorsPerTrack);
}

TEST_CASE("21ED: 11 verifies without moving data and leaves the arm on the last sector; 12 reads where the arm is")
{
    Bench b;
    b.wait(2 * kMs);
    b.command(0x11, 0x80 | (3 << 2), 0x30, 0xFE, 67);   // the last sector of cylinder 48, then the next
    CHECK(b.get(0x00) == 0x02);
    CHECK(b.disk->drive().cylinder() == 49);
    CHECK(b.disk->drive().head() == 0);
    b.clear();
    std::vector<uint8_t> s(256, 0x6C);
    b.disk->drive().writeSector(FixedDiskDrive::linear(49, 0, 3), s.data());
    b.toStorage(0x1000, 2, 128);
    b.command(0x12, 0x01, 0x00, 0x00, 3);
    CHECK(b.get(0x00) == 0x02);
    CHECK(b.channel.ms[0x1000] == 0x6C);
    CHECK(b.channel.ms[0x10FF] == 0x6C);
}

TEST_CASE("21ED: a write with 25 bit 80 leaves a bad check field: read with the bit, data check without, and 14 repeats it")
{
    Bench b;
    b.wait(2 * kMs);
    b.fromStorage(0x1000, 2, 128);
    b.command(0x20, 0x81, 0xBC, 0xFF, 0x81);   // cylinder 444 sector 1, raw
    CHECK(b.get(0x00) == 0x02);
    b.clear();
    b.command(0x14);
    CHECK(b.get(0x00) == 0x02);   // nothing to repeat
    b.clear();
    b.toStorage(0x2000, 2, 128);
    b.command(0x10, 0x01, 0xBC, 0xFF, 0x81);
    CHECK(b.get(0x00) == 0x02);
    b.clear();
    b.command(0x11, 0x01, 0xBC, 0xFF, 0x01);
    CHECK((b.get(0x00) & 0x10) == 0x10);
    CHECK(b.latched(0x06) == 0x80);
    b.clear();
    b.command(0x14);
    CHECK(b.latched(0x06) == 0x80);
    b.clear();
    b.fromStorage(0x1000, 2, 128);
    b.command(0x20, 0x01, 0xBC, 0xFF, 0x01);   // written again, cleanly
    b.clear();
    b.command(0x11, 0x01, 0xBC, 0xFF, 0x01);
    CHECK(b.get(0x00) == 0x02);
}

// ---- a CSP program of our own on the configured machine -----------------------

TEST_CASE("21ED machine: the 5362's default attachments put the fixed disk at B0 device 1")
{
    // LI r0.low,B0; LI r1.low,20; IOCL 0; IOCS 1 -> r2.low; ST r2,[10]; B 0005
    const std::vector<uint16_t> program = {0xA0B0, 0xA120, 0xB081, 0xB1C2, 0xEA10, 0x0005};
    const fs::path dir = fs::temp_directory_path() / ("sim36-21ed-machine-" + std::to_string(reinterpret_cast<std::uintptr_t>(&program)));
    fs::create_directories(dir);
    const fs::path volume = dir / "volume.img";
    {
        std::ofstream out(volume, std::ios::binary);
        for (int i = 0; i < 64 * 256; i++) out.put('\0');
    }
    const fs::path ros = dir / "ros.bin";
    {
        std::ofstream out(ros, std::ios::binary);
        for (std::size_t i = 0; i < 4096; ++i) {
            const uint16_t w = i < program.size() ? program[i] : ControlStore::kFill;
            out.put(static_cast<char>(w >> 8));
            out.put(static_cast<char>(w & 0xFF));
        }
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = volume.string();
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.firmwarePaths["5362"] = ros.string();
    cfg.cspAttachments = "default";
    {
        machine::Machine m(cfg);
        m.reset();
        auto* csp = dynamic_cast<MicrocodeControlProcessor*>(&m.controlProcessor());
        REQUIRE(csp != nullptr);
        csp->run(5);
        CHECK(csp->state().channelErrorByte == 0x00);
        CHECK((csp->controlStore().word(0x0010) & 0xFF) == 0x02);   // 20 after the reset: start latch off
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}
