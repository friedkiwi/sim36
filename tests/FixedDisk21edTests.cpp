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
#include "Storage/DiskBackend.h"
#include "TempPath.h"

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

// One drive behind an attachment: by default the 30 MB drive at B0 device
// 1; the 60 MB machine's drives are devices 1 and 2 at A0.
struct Bench {
    FakeChannel channel;
    uint8_t address;
    int device;
    DataStorageAttachment dsa;
    Disk21edAdapter* disk = nullptr;

    explicit Bench(uint8_t at = kB0, int dev = 1,
                   const FixedDiskCapacity& capacity = FixedDiskCapacity::kThirtyMegabytes,
                   storage::DiskBackend* source = nullptr, long long firstSector = 0,
                   FixedDiskStore* store = nullptr)
        : address(at), device(dev), dsa(at)
    {
        dsa.connect(channel);
        disk = static_cast<Disk21edAdapter*>(&dsa.addDevice(dev, [&](StorageDataPath& path) {
            return std::make_unique<Disk21edAdapter>(path, source, capacity, firstSector, store);
        }));
        iocl(0x8, static_cast<uint8_t>(dev << 5 | 0x01));   // the device's request enabled
        reset();
    }

    void iol(uint8_t m, uint8_t v) { dsa.ioLoad(address, m, v); }
    uint8_t ios(uint8_t m) { return dsa.ioSense(address, m); }
    void iocl(uint8_t m, uint8_t v) { dsa.ioControlLoad(address, m, v); }
    uint8_t iocs(uint8_t m) { return dsa.ioControlSense(address, m); }
    uint8_t select(uint8_t r) const { return static_cast<uint8_t>(device << 5 | r); }
    void put(uint8_t r, uint8_t v)
    {
        iocl(0x0, select(r));
        iocl(0x1, v);
    }
    uint8_t get(uint8_t r)
    {
        iocl(0x0, select(r));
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
    bool request() { return (iocs(0x8) & (0x80 >> device)) != 0; }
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

TEST_CASE("21ED: the diagnostic lines: 31 02 wraps 33 with no request; 31 01 sends 32 on the tag lines, its request up at the next write of 28")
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
    CHECK_FALSE(b.request());
    b.put(0x11, 0x03);   // the tag again, with the wrap: still none
    CHECK_FALSE(b.request());
    b.put(0x08, 0x00);
    CHECK(b.request());
    b.clear();
    b.put(0x08, 0x00);   // once
    CHECK_FALSE(b.request());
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

    // 256 bytes of IDs move, and the command ends rejected.
    b.clear();
    b.toStorage(0x2000, 2, 128);
    b.command(0x13, 0x00, 0x80);
    CHECK(b.get(0x00) == 0x12);
    CHECK(b.latched(0x06) == 0x08);
    CHECK(m[0x20FE] == 0x09);
    CHECK(m[0x20FF] == 0x20);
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

// ---- the 60 MB drive and the two-drive attachment (section 18.6) -------------

TEST_CASE("21ED drive, 60 MB: status register 2 has no 30 MB line; the type cylinder 886 reads \"60\"")
{
    Bench b(0xA0, 1, FixedDiskCapacity::kSixtyMegabytes);
    b.wait(2 * kMs);
    const uint8_t s2 = b.driveStatus(2);
    CHECK((s2 & 0x20) == 0x00);
    CHECK((s2 & 0xC6) == 0xC6);   // seek complete, on track, cylinder 0, 02
    b.clear();
    b.toStorage(0x3000, 2, 128);
    b.command(0x10, 0x83, 0x76, 0xFF, 0x00);   // cylinder 886
    CHECK(b.get(0x00) == 0x02);
    CHECK(b.channel.ms[0x3000] == 0xF6);
    CHECK(b.channel.ms[0x3001] == 0xF0);
    CHECK(b.channel.ms[0x3002] == 0x40);
    // 443 is a data cylinder on this drive.
    b.clear();
    b.toStorage(0x3000, 2, 128);
    b.command(0x10, 0x81, 0xBB, 0xFF, 0x00);
    CHECK(b.channel.ms[0x3000] == 0x00);
}

TEST_CASE("21ED drive, 60 MB: the arm reaches cylinder 891 and no further; its seeks take the 30 MB drive's time for the same travel")
{
    Bench b(0xA0, 1, FixedDiskCapacity::kSixtyMegabytes);
    b.wait(2 * kMs);
    b.driveCommand(0, 0x83);
    b.driveCommand(1, 0x7B);   // 891
    b.wait(3 * kMs);
    CHECK(b.disk->drive().cylinder() == 891);
    CHECK((b.driveStatus(0) & 0x04) == 0x00);
    b.driveCommand(0, 0x83);
    b.driveCommand(1, 0x7C);   // 892
    CHECK(b.disk->drive().cylinder() == 891);
    CHECK((b.driveStatus(0) & 0x04) == 0x04);
    b.command(0x10, 0x83, 0x7C, 0xFF, 0x00);   // a read there is rejected
    CHECK(b.latched(0x06) == 0x40);

    // 200 cylinders on the 60 MB drive take as long as 100 on the 30 MB one.
    auto seekTime = [](Bench& d, int cylinders) {
        d.wait(2 * kMs);
        d.driveCommand(0, static_cast<uint8_t>(0x80 | cylinders >> 8));
        d.driveCommand(1, static_cast<uint8_t>(cylinders & 0xFF));
        uint64_t t = 0;
        while ((d.driveStatus(0) & 0x10) == 0) {
            d.wait(10'000);   // 1 us
            t += 10'000;
        }
        return t;
    };
    Bench thirty;
    Bench sixty(0xA0, 2, FixedDiskCapacity::kSixtyMegabytes);
    const uint64_t a = seekTime(thirty, 100);
    const uint64_t c = seekTime(sixty, 200);
    CHECK(c + 20'000 >= a);
    CHECK(c <= a + 20'000);
}

TEST_CASE("21ED, two drives at A0: disk B is device 2, its request IOCS 8 20 beside disk A's 40, SILSB 02")
{
    FakeChannel channel;
    DataStorageAttachment dsa(0xA0);
    dsa.connect(channel);
    for (int dev = 1; dev <= 2; ++dev) {
        dsa.addDevice(dev, [](StorageDataPath& path) {
            return std::make_unique<Disk21edAdapter>(path, nullptr, FixedDiskCapacity::kSixtyMegabytes);
        });
        dsa.ioControlLoad(0xA0, 0x8, static_cast<uint8_t>(dev << 5 | 0x01));
    }
    dsa.ioLoad(0xA0, 0x6, 0x01);
    auto command = [&](int dev, uint8_t c) {
        dsa.ioControlLoad(0xA0, 0x0, static_cast<uint8_t>(dev << 5 | 0x01));
        dsa.ioControlLoad(0xA0, 0x1, c);
    };
    command(2, 0x01);   // command 01 without the flag: nothing but the request
    CHECK(dsa.ioControlSense(0xA0, 0x8) == 0x20);
    CHECK(dsa.interruptStatus(0x40) == 0x02);
    command(1, 0x01);
    CHECK(dsa.ioControlSense(0xA0, 0x8) == 0x60);
    // A write of 20 drops only that drive's request.
    dsa.ioControlLoad(0xA0, 0x0, 0x40);
    dsa.ioControlLoad(0xA0, 0x1, 0x00);
    CHECK(dsa.ioControlSense(0xA0, 0x8) == 0x40);
    CHECK((dsa.ioControlSense(0xA0, 0xB) & 0x20) == 0x00);   // no DPC parity check: device 2 is there
}

TEST_CASE("21ED: disk B reads the volume's second half; writes stay in memory")
{
    const fs::path dir = fs::temp_directory_path() / ("sim36-21ed-second-half-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path image = dir / "volume.img";
    {
        std::ofstream out(image, std::ios::binary);
        for (int i = 0; i < 2 * 256; ++i) out.put('\0');
        for (int i = 0; i < 256; ++i) out.put(static_cast<char>(0xA5));
    }
    {
        storage::DiskBackend volume(image.string(), storage::VolumeMode::ReadOnly);
        Bench b(0xA0, 2, FixedDiskCapacity::kSixtyMegabytes, &volume, 2);   // the drive starts at sector 2
        b.wait(2 * kMs);
        b.toStorage(0x2000, 2, 128);
        b.command(0x10, 0x80, 0x00, 0xFF, 0x00);   // cylinder 0 head 0 sector 0
        CHECK(b.channel.ms[0x2000] == 0xA5);
        CHECK(b.channel.ms[0x20FF] == 0xA5);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ---- a CSP program of our own on the configured machine -----------------------

namespace {

// A few words of CSP code of our own run on a configured 5362 with a sparse
// disk volume of `volumeBytes`: the low byte of CS 0010 afterwards, and the
// channel error byte.
struct MachineRun {
    uint8_t stored = 0;
    uint8_t channelError = 0;
};

MachineRun runOnMachine(const std::vector<uint16_t>& program, std::uintmax_t volumeBytes)
{
    const fs::path dir = fs::temp_directory_path() /
                         ("sim36-21ed-machine-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&program)) + "-" +
                          std::to_string(volumeBytes));
    fs::create_directories(dir);
    const fs::path volume = dir / "volume.img";
    { std::ofstream out(volume, std::ios::binary); }
    fs::resize_file(volume, volumeBytes);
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
    MachineRun r;
    {
        machine::Machine m(cfg);
        m.reset();
        auto* csp = dynamic_cast<MicrocodeControlProcessor*>(&m.controlProcessor());
        REQUIRE(csp != nullptr);
        csp->run(static_cast<uint64_t>(program.size()) - 1);
        r.channelError = csp->state().channelErrorByte;
        r.stored = static_cast<uint8_t>(csp->controlStore().word(0x0010) & 0xFF);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    return r;
}

// LI r0.low,<card>; LI r1.low,<select>; IOCL 0; IOCS 1 -> r2.low; ST r2,[10]; B 0005
std::vector<uint16_t> readRegister(uint8_t card, uint8_t select)
{
    return {static_cast<uint16_t>(0xA000 | card), static_cast<uint16_t>(0xA100 | select), 0xB081, 0xB1C2, 0xEA10,
            0x0005};
}

constexpr std::uintmax_t kMegabyte = 1024 * 1024;

}  // namespace

TEST_CASE("21ED machine: the 5362's default attachments put the fixed disk at B0 device 1")
{
    const MachineRun r = runOnMachine(readRegister(0xB0, 0x20), 64 * 256);
    CHECK(r.channelError == 0x00);
    CHECK(r.stored == 0x02);   // 20 after the reset: start latch off
}

TEST_CASE("21ED machine: a 60 MB volume puts one 60 MB drive at A0 device 1; a 120 MB one adds disk B as device 2")
{
    // 60 MB: disk A answers at A0, nothing at A0 device 2 or B0 device 1.
    CHECK(runOnMachine(readRegister(0xA0, 0x20), 60 * kMegabyte).stored == 0x02);
    CHECK(runOnMachine(readRegister(0xA0, 0x40), 60 * kMegabyte).stored == 0x00);
    CHECK(runOnMachine(readRegister(0xB0, 0x20), 60 * kMegabyte).stored == 0x00);
    // 120 MB: disk A and disk B at A0.
    const MachineRun b = runOnMachine(readRegister(0xA0, 0x40), 120 * kMegabyte);
    CHECK(b.channelError == 0x00);
    CHECK(b.stored == 0x02);
    CHECK(runOnMachine(readRegister(0xA0, 0x20), 120 * kMegabyte).stored == 0x02);
    // 30 MB (and any other size): the 30 MB drive at B0, nothing at A0.
    CHECK(runOnMachine(readRegister(0xB0, 0x20), 30 * kMegabyte).stored == 0x02);
    CHECK(runOnMachine(readRegister(0xA0, 0x20), 30 * kMegabyte).channelError != 0x00);
}

// ---- writes that last (section 18.6) ----------------------------------------------

TEST_CASE("21ED: writes go to a writable volume, an overlay keeps them, a read-only volume's file is never changed")
{
    const fs::path dir = fs::temp_directory_path() / ("sim36-21ed-volume-modes-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path image = dir / "volume.img";
    std::vector<uint8_t> sector(256);
    for (int i = 0; i < 256; ++i) sector[i] = static_cast<uint8_t>(i ^ 0x5A);
    auto blank = [&] {
        std::ofstream out(image, std::ios::binary | std::ios::trunc);
        for (int i = 0; i < 16 * 256; ++i) out.put('\0');
    };
    auto fileSector = [&](long long n) {
        std::ifstream in(image, std::ios::binary);
        in.seekg(n * 256);
        std::vector<uint8_t> v(256);
        in.read(reinterpret_cast<char*>(v.data()), 256);
        return v;
    };
    std::vector<uint8_t> back(256);
    for (const auto mode : {storage::VolumeMode::ReadWrite, storage::VolumeMode::Overlay, storage::VolumeMode::ReadOnly}) {
        blank();
        FixedDiskStore store;
        {
            storage::DiskBackend volume(image.string(), mode);
            {
                FixedDiskDrive first(&volume, FixedDiskCapacity::kThirtyMegabytes, 0, &store);
                first.writeSector(3, sector.data());
            }
            // The drive is built again, as at the next power-on.
            FixedDiskDrive again(&volume, FixedDiskCapacity::kThirtyMegabytes, 0, &store);
            again.readSector(3, back.data());
            CHECK(back == sector);
            CHECK(store.written.size() == 1);
        }
        const bool changed = fileSector(3) == sector;
        CHECK(changed == (mode == storage::VolumeMode::ReadWrite));
        CHECK(store.sectors.count(3) == (mode == storage::VolumeMode::ReadOnly ? 1U : 0U));
    }
    // The type cylinder stays out of the volume even when the volume reaches it.
    {
        std::ofstream out(image, std::ios::binary | std::ios::trunc);
        for (long long i = 0; i < 444LL * 272 * 256; i += 4096) out.write(std::string(4096, '\0').data(), 4096);
    }
    {
        storage::DiskBackend volume(image.string(), storage::VolumeMode::ReadWrite);
        FixedDiskStore store;
        FixedDiskDrive drive(&volume, FixedDiskCapacity::kThirtyMegabytes, 0, &store);
        const long long typeSector = FixedDiskDrive::linear(443, 0, 0);
        drive.writeSector(typeSector, sector.data());
        drive.readSector(typeSector, back.data());
        CHECK(back == sector);
        CHECK(store.sectors.count(typeSector) == 1);
    }
    CHECK(fileSector(FixedDiskDrive::linear(443, 0, 0)) == std::vector<uint8_t>(256, 0));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("21ED: a guest write to a read-write volume is in the file when the volume is opened again")
{
    const fs::path dir = fs::temp_directory_path() / ("sim36-21ed-persist-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path image = dir / "volume.img";
    {
        std::ofstream out(image, std::ios::binary | std::ios::trunc);
        for (int i = 0; i < 64 * 272; ++i) out.write(std::string(256, '\0').data(), 256);
    }
    {
        storage::DiskBackend volume(image.string(), storage::VolumeMode::ReadWrite);
        Bench a(kB0, 1, FixedDiskCapacity::kThirtyMegabytes, &volume);
        a.wait(2 * kMs);
        for (int i = 0; i < 256; ++i) a.channel.ms[0x1000 + i] = static_cast<uint8_t>(0x5A ^ i);
        a.fromStorage(0x1000, 2, 128);
        a.command(0x20, 0x80 | (1 << 2), 0x03, 0xFF, 0x07);   // cylinder 3 head 1 sector 7
        CHECK(a.get(0x00) == 0x02);
    }   // the machine goes away: the volume is closed
    {
        storage::DiskBackend volume(image.string(), storage::VolumeMode::ReadWrite);
        Bench b(kB0, 1, FixedDiskCapacity::kThirtyMegabytes, &volume);   // a fresh store
        b.wait(2 * kMs);
        b.toStorage(0x2000, 2, 128);
        b.command(0x10, 0x80 | (1 << 2), 0x03, 0xFF, 0x07);
        CHECK(b.get(0x00) == 0x02);
        for (int i = 0; i < 256; ++i) CHECK(b.channel.ms[0x2000 + i] == static_cast<uint8_t>(0x5A ^ i));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("21ED: a sector written with a bad check field still reads as one after the drive is built again")
{
    FixedDiskStore store;
    {
        Bench a(kB0, 1, FixedDiskCapacity::kThirtyMegabytes, nullptr, 0, &store);
        a.wait(2 * kMs);
        a.fromStorage(0x1000, 2, 128);
        a.command(0x20, 0x80, 0x07, 0xFF, 0x80 | 0x02);   // cylinder 7 sector 2, bad check field
        CHECK(a.get(0x00) == 0x02);
    }
    Bench b(kB0, 1, FixedDiskCapacity::kThirtyMegabytes, nullptr, 0, &store);
    b.wait(2 * kMs);
    b.toStorage(0x2000, 2, 128);
    b.command(0x10, 0x80, 0x07, 0xFF, 0x02);
    CHECK((b.get(0x00) & 0x10) == 0x10);
    CHECK(b.latched(0x06) == 0x80);
}

TEST_CASE("21ED machine: the fixed disk's writes survive a power-on; a read-only volume's file stays as it was")
{
    for (const bool readOnly : {false, true}) {
        const fs::path dir = fs::temp_directory_path() / ("sim36-21ed-power-on-" + std::to_string(readOnly) + "-" + sim36::test::processTag());
        fs::create_directories(dir);
        const fs::path volume = dir / "volume.img";
        { std::ofstream out(volume, std::ios::binary); }
        fs::resize_file(volume, 64 * 256);
        const fs::path ros = dir / "ros.bin";
        {
            std::ofstream out(ros, std::ios::binary);
            for (std::size_t i = 0; i < 4096; ++i) {
                out.put(static_cast<char>(ControlStore::kFill >> 8));
                out.put(static_cast<char>(ControlStore::kFill & 0xFF));
            }
        }
        configuration::EmulatorConfig cfg;
        cfg.volumePath = volume.string();
        cfg.volumeReadOnly = readOnly;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.firmwarePaths["5362"] = ros.string();
        std::vector<uint8_t> sector(256, 0xC3), back(256);
        auto drive = [](machine::Machine& m) -> FixedDiskDrive& {
            auto* csp = dynamic_cast<MicrocodeControlProcessor*>(&m.controlProcessor());
            REQUIRE(csp != nullptr);
            DataStorageAttachment* dsa = nullptr;
            for (const auto& card : csp->channel().attachments())
                if (card->answers(0xB0)) dsa = dynamic_cast<DataStorageAttachment*>(card.get());
            REQUIRE(dsa != nullptr);
            auto* adapter = dynamic_cast<Disk21edAdapter*>(dsa->device(1));
            REQUIRE(adapter != nullptr);
            return adapter->drive();
        };
        {
            machine::Machine m(cfg);
            m.reset();
            drive(m).writeSector(5, sector.data());
            m.reset();   // the attachments are built again
            drive(m).readSector(5, back.data());
            CHECK(back == sector);
        }
        std::ifstream in(volume, std::ios::binary);
        in.seekg(5 * 256);
        std::vector<uint8_t> onFile(256);
        in.read(reinterpret_cast<char*>(onFile.data()), 256);
        CHECK((onFile == sector) == !readOnly);
        in.close();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
}

TEST_CASE("21ED: a scan started with IOL 8 20 walks the buffer in step with each sector and stops at the first hit")
{
    // A directory of our own: 8-byte entries, a 2-byte key first.  Sectors
    // 10-12 of cylinder 3 head 1; the key 4D2E is entry 12 of sector 11, past
    // the first storage -> buffer move.
    Bench b;
    b.wait(2 * kMs);
    auto writeSector = [&](uint8_t sector, uint16_t firstKey) {
        for (int e = 0; e < 32; ++e) {
            const auto key = static_cast<uint16_t>(firstKey + e);
            b.channel.ms[0x1000 + e * 8] = static_cast<uint8_t>(key >> 8);
            b.channel.ms[0x1000 + e * 8 + 1] = static_cast<uint8_t>(key & 0xFF);
            for (int k = 2; k < 8; ++k) b.channel.ms[0x1000 + e * 8 + k] = static_cast<uint8_t>(sector + k);
        }
        b.fromStorage(0x1000, 2, 128);
        b.command(0x20, 0x80 | (1 << 2), 0x03, 0xFF, sector);
        b.clear();
    };
    writeSector(10, 0x4D00);
    writeSector(11, 0x4D22);
    writeSector(12, 0x4D60);
    // The argument: the key and six delimiters, once for each entry, put in
    // the buffer by four storage -> buffer moves of 64 bytes after one reset.
    for (int e = 0; e < 32; ++e) {
        b.channel.ms[0x4000 + e * 8] = 0x4D;
        b.channel.ms[0x4000 + e * 8 + 1] = 0x2E;
        for (int k = 2; k < 8; ++k) b.channel.ms[0x4000 + e * 8 + k] = 0xFF;
    }
    b.iol(0x8, 0x60);
    b.fromStorage(0x4000, 1, 64);
    for (int i = 0; i < 4; ++i) b.iol(0x8, 0x40);
    CHECK(b.channel.lsrs[0x34] == 0x4100);
    // The scan: equal, delimiter FF, one sector's length, at most four sectors.
    b.toStorage(0x5000, 2, 128);
    b.iol(0x9, 0x30);
    b.iol(0xA, 0xFF);
    b.iol(0x8, 0x20);
    b.command(0x10, 0x80 | (1 << 2), 0x03, 0xFC, 10);
    CHECK(b.get(0x00) == 0x02);
    CHECK((b.ios(0x8) & 0x07) == 0x06);   // equal, hit
    CHECK(b.ios(0xA) == 12 * 8 + 2);      // the delimiter after entry 12's key
    CHECK(b.channel.ms[0x5000 + 96] == 0x00);   // the scan stored nothing
    CHECK(b.channel.lsrs[0x34] == 0x5000);      // and left the address
    CHECK(b.get(0x05) == 11);
    CHECK(b.get(0x04) == 0xFD);   // one sector passed before the hit
    CHECK(b.disk->drive().head() == 1);
    // The data went through the buffer: a buffer -> storage move now gives
    // sector 11, not the arguments.
    b.toStorage(0x6000, 2, 128);
    b.iol(0x8, 0x40);
    CHECK(b.channel.ms[0x6000] == 0x4D);
    CHECK(b.channel.ms[0x6001] == 0x22);
    CHECK(b.channel.ms[0x6002] == 11 + 2);
    b.clear();
    // A key no sector holds: all four sectors are read, no hit.
    for (int e = 0; e < 32; ++e) b.channel.ms[0x4000 + e * 8 + 1] = 0x9F;
    b.iol(0x8, 0x60);
    b.fromStorage(0x4000, 1, 64);
    for (int i = 0; i < 4; ++i) b.iol(0x8, 0x40);
    b.toStorage(0x5000, 2, 128);
    b.iol(0x9, 0x30);
    b.iol(0xA, 0xFF);
    b.iol(0x8, 0x20);
    b.command(0x10, 0x80 | (1 << 2), 0x03, 0xFC, 10);
    CHECK((b.ios(0x8) & 0x02) == 0x00);
    CHECK(b.get(0x05) == 13);
    CHECK(b.get(0x04) == 0xFF);
}

TEST_CASE("21ED: a scan's 24 counts on by one less than the sectors read, and 00 scans 256 sectors")
{
    // Our own data: sectors 20-23 of cylinder 5 head 0 hold 11 in every
    // byte, sector 24 holds 22.  The argument is one byte, compared in step
    // with each data byte; delimiter FF.
    Bench b;
    b.wait(2 * kMs);
    std::vector<uint8_t> fill(FixedDiskDrive::kSectorBytes, 0x11);
    for (int s = 20; s <= 23; ++s) b.disk->drive().writeSector(FixedDiskDrive::linear(5, 0, s), fill.data());
    std::fill(fill.begin(), fill.end(), 0x22);
    b.disk->drive().writeSector(FixedDiskDrive::linear(5, 0, 24), fill.data());
    auto scan = [&](uint8_t argument, uint8_t count, uint8_t sector) {
        b.clear();
        b.channel.ms[0x4000] = argument;
        for (int i = 1; i < 256; ++i) b.channel.ms[0x4000 + i] = 0xFF;
        // The whole buffer: a hit leaves the sector's data in it.
        b.iol(0x8, 0x60);
        b.fromStorage(0x4000, 1, 128);
        b.iol(0x8, 0x40);
        b.iol(0x8, 0x40);
        b.toStorage(0x5000, 2, 128);
        b.iol(0x9, 0x30);
        b.iol(0xA, 0xFF);
        b.iol(0x8, 0x20);
        b.command(0x10, 0x80, 0x05, count, sector);
    };
    // Five sectors from 20, the hit in the fifth and last: 24 has counted
    // the four before it, FB -> FF, and 25 names sector 24.
    scan(0x22, 0xFB, 20);
    CHECK((b.ios(0x8) & 0x07) == 0x06);
    CHECK(b.get(0x05) == 24);
    CHECK(b.get(0x04) == 0xFF);
    // The same five with no hit: FF as well, 25 again 24; IOS 8 tells them
    // apart.
    scan(0x33, 0xFB, 20);
    CHECK((b.ios(0x8) & 0x02) == 0x00);
    CHECK(b.get(0x05) == 24);
    CHECK(b.get(0x04) == 0xFF);
    // One sector is FF, which stays.
    scan(0x22, 0xFF, 23);
    CHECK((b.ios(0x8) & 0x02) == 0x00);
    CHECK(b.get(0x05) == 23);
    CHECK(b.get(0x04) == 0xFF);
    // 00 is 256 sectors: a hit in the first leaves 00, one in the fifth 04.
    scan(0x22, 0x00, 24);
    CHECK((b.ios(0x8) & 0x02) == 0x02);
    CHECK(b.get(0x04) == 0x00);
    scan(0x22, 0x00, 20);
    CHECK((b.ios(0x8) & 0x02) == 0x02);
    CHECK(b.get(0x05) == 24);
    CHECK(b.get(0x04) == 0x04);
    // All 256 without a hit: FF, and 25 names the last.
    scan(0x33, 0x00, 20);
    CHECK((b.ios(0x8) & 0x02) == 0x00);
    CHECK(b.get(0x04) == 0xFF);
    CHECK(b.get(0x05) == (20 + 255) % 68);
}

TEST_CASE("21ED: a read without a scan moves one transfer's sectors whatever 24 holds")
{
    Bench b;
    b.wait(2 * kMs);
    for (int i = 0; i < 256; ++i) b.channel.ms[0x1000 + i] = 0x11;
    b.fromStorage(0x1000, 2, 128);
    b.command(0x20, 0x80, 0x02, 0xFF, 0x07);
    b.clear();
    b.toStorage(0x2000, 2, 128);
    b.command(0x10, 0x80, 0x02, 0xF6, 0x07);
    CHECK(b.channel.ms[0x2000] == 0x11);
    CHECK(b.get(0x05) == 0x07);
    CHECK(b.get(0x04) == 0xF6);
}

TEST_CASE("21ED: a write moves at most the sectors 24 counts, however long the attachment's transfer")
{
    Bench b;
    b.wait(2 * kMs);
    std::vector<uint8_t> mark(FixedDiskDrive::kSectorBytes, 0xEE);
    for (int s = 5; s <= 9; ++s) b.disk->drive().writeSector(FixedDiskDrive::linear(2, 0, s), mark.data());
    // Our own pattern: each 256 bytes of a 2 KB transfer different.
    for (int i = 0; i < 0x800; ++i) b.channel.ms[0x1000 + i] = static_cast<uint8_t>(0x10 + i / 256);
    // 24 = 00: one sector, the transfer's first 256 bytes.
    b.fromStorage(0x1000, 16, 128);
    b.command(0x20, 0x80, 0x02, 0x00, 0x05);
    std::vector<uint8_t> got(FixedDiskDrive::kSectorBytes);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 5), got.data());
    CHECK(got[0] == 0x10);
    CHECK(got[255] == 0x10);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 6), got.data());
    CHECK(got[0] == 0xEE);
    CHECK(b.disk->drive().cylinder() == 2);
    // 24 = FE: two sectors of the 2 KB, and the third left as it was.
    b.clear();
    b.fromStorage(0x1000, 16, 128);
    b.command(0x20, 0x80, 0x02, 0xFE, 0x07);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 7), got.data());
    CHECK(got[0] == 0x10);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 8), got.data());
    CHECK(got[0] == 0x11);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 9), got.data());
    CHECK(got[0] == 0xEE);
}

TEST_CASE("21ED: after a read or write 22, 23 and 25 name the last sector moved and 24 has counted on by one less than the sectors")
{
    Bench b;
    b.wait(2 * kMs);
    for (int i = 0; i < 0x2000; ++i) b.channel.ms[0x1000 + i] = static_cast<uint8_t>(i / 256);
    // 32 sectors from head 2 sector 58 of cylinder 2: ten on head 2, the
    // rest on head 3 up to sector 21.
    b.fromStorage(0x1000, 64, 128);
    b.command(0x20, 0x80 | (2 << 2), 0x02, 0xE0, 0x3A);
    CHECK(b.get(0x04) == 0xFF);
    CHECK(b.get(0x05) == 0x15);
    CHECK(b.get(0x02) == (3 << 2));   // bit 80 kept but read as seven bits
    CHECK(b.get(0x03) == 0x02);
    std::vector<uint8_t> got(FixedDiskDrive::kSectorBytes);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 3, 21), got.data());
    CHECK(got[0] == 31);
    // One sector with 24 = 00 leaves 00 and the same sector.
    b.clear();
    b.fromStorage(0x1000, 2, 128);
    b.command(0x20, 0x80, 0x02, 0x00, 0x07);
    CHECK(b.get(0x04) == 0x00);
    CHECK(b.get(0x05) == 0x07);
    // Two with FE: FF, and 25 one on.
    b.clear();
    b.fromStorage(0x1000, 4, 128);
    b.command(0x20, 0x80, 0x02, 0xFE, 0x07);
    CHECK(b.get(0x04) == 0xFF);
    CHECK(b.get(0x05) == 0x08);
}

TEST_CASE("21ED: a scan that misses leaves the arguments in the buffer for the next sector's scan")
{
    // Our own directory as above: the key 4D2E is in sector 11, not 10.
    Bench b;
    b.wait(2 * kMs);
    auto writeSector = [&](uint8_t sector, uint16_t firstKey) {
        for (int e = 0; e < 32; ++e) {
            const auto key = static_cast<uint16_t>(firstKey + e);
            b.channel.ms[0x1000 + e * 8] = static_cast<uint8_t>(key >> 8);
            b.channel.ms[0x1000 + e * 8 + 1] = static_cast<uint8_t>(key & 0xFF);
            for (int k = 2; k < 8; ++k) b.channel.ms[0x1000 + e * 8 + k] = static_cast<uint8_t>(sector + k);
        }
        b.fromStorage(0x1000, 2, 128);
        b.command(0x20, 0x80 | (1 << 2), 0x03, 0xFF, sector);
        b.clear();
    };
    writeSector(10, 0x4D00);
    writeSector(11, 0x4D22);
    for (int e = 0; e < 32; ++e) {
        b.channel.ms[0x4000 + e * 8] = 0x4D;
        b.channel.ms[0x4000 + e * 8 + 1] = 0x2E;
        for (int k = 2; k < 8; ++k) b.channel.ms[0x4000 + e * 8 + k] = 0xFF;
    }
    // The arguments go into the buffer once.
    b.iol(0x8, 0x60);
    b.fromStorage(0x4000, 1, 64);
    for (int i = 0; i < 4; ++i) b.iol(0x8, 0x40);
    auto scanOne = [&](uint8_t sector) {
        b.toStorage(0x5000, 2, 128);
        b.iol(0x9, 0x30);
        b.iol(0xA, 0xFF);
        b.iol(0x8, 0x20);
        b.command(0x10, 0x80 | (1 << 2), 0x03, 0xFF, sector);
    };
    b.channel.ms[0x5000] = 0x77;
    scanOne(10);
    CHECK((b.ios(0x8) & 0x02) == 0x00);   // no hit in sector 10
    CHECK(b.channel.ms[0x5000] == 0x77);  // a scan stores nothing
    b.clear();
    // Sector 11 alone, the arguments not loaded again: it hits at entry 12.
    scanOne(11);
    CHECK((b.ios(0x8) & 0x07) == 0x06);
    CHECK(b.ios(0xA) == 12 * 8 + 2);
    // After the hit the buffer holds sector 11.
    b.toStorage(0x6000, 2, 128);
    b.iol(0x8, 0x40);
    CHECK(b.channel.ms[0x6000] == 0x4D);
    CHECK(b.channel.ms[0x6001] == 0x22);
}

TEST_CASE("21ED: a write in step after one-block moves under IOL 9 0E repeats the moved bytes over its sectors")
{
    Bench b;
    b.wait(2 * kMs);
    // A 256-byte pattern of our own, and other bytes after it that must not
    // be written.
    for (int i = 0; i < 0x100; ++i) b.channel.ms[0x1000 + i] = static_cast<uint8_t>(0x30 + (i & 0x0F));
    for (int i = 0x100; i < 0x1800; ++i) b.channel.ms[0x1000 + i] = 0x99;
    // Eight moves of one block each, the address set back every second.
    b.iol(0x8, 0x60);
    b.fromStorage(0x1000, 8, 128);
    b.iol(0x9, 0x0E);
    for (int m = 0; m < 8; ++m) {
        if (m % 2 == 0) b.channel.lsrs[0x34] = 0x1000;
        b.iol(0x8, 0x40);
        CHECK(b.channel.lsrs[0x34] == 0x1000 + 0x80 * (m % 2 + 1));
    }
    // 20 sectors (40 blocks) written in step from cylinder 2 head 0 sector 5.
    b.iol(0x8, 0x60);
    b.channel.lsrs[0x34] = 0x1000;
    b.iol(0x0, 0x27);
    b.iol(0x9, 0x44);
    b.iol(0x8, 0x20);
    b.command(0x20, 0x80, 0x02, 0xEC, 0x05);
    std::vector<uint8_t> got(FixedDiskDrive::kSectorBytes);
    for (int s = 5; s < 25; ++s) {
        CAPTURE(s);
        b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, s), got.data());
        CHECK(got[0] == 0x30);
        CHECK(got[255] == 0x3F);
    }
    // No cycle steal: the address stays.
    CHECK(b.channel.lsrs[0x34] == 0x1000);
}

TEST_CASE("21ED: moved bytes serve one single-sector write in step after another, and a move under 0C a whole transfer")
{
    Bench b;
    b.wait(2 * kMs);
    for (int i = 0; i < 0x100; ++i) b.channel.ms[0x1000 + i] = 0x11;
    for (int i = 0; i < 0x400; ++i) b.channel.ms[0x3000 + i] = static_cast<uint8_t>(i / 4);
    b.iol(0x8, 0x60);
    b.fromStorage(0x1000, 2, 128);
    b.iol(0x9, 0x0E);
    b.iol(0x8, 0x40);
    b.iol(0x8, 0x40);
    // SSP's generation clears its library space so: IOL 0 FF, IOL 9 44, one
    // sector a command, and the moves not repeated.
    b.channel.lsrs[0x34] = 0x3000;
    std::vector<uint8_t> got(FixedDiskDrive::kSectorBytes);
    for (uint8_t s = 5; s < 8; ++s) {
        CAPTURE(s);
        b.iol(0x8, 0x60);
        b.iol(0x0, 0xFF);
        b.iol(0x9, 0x44);
        b.iol(0x8, 0x20);
        b.command(0x20, 0x80, 0x02, 0x00, s);
        b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, s), got.data());
        CHECK(got[0] == 0x11);
        CHECK(got[255] == 0x11);
        CHECK(b.channel.lsrs[0x34] == 0x3000);
    }
    // An ordinary write: IOL 9 04, IOL 8 00, from storage.
    b.iol(0x8, 0x60);
    b.fromStorage(0x3000, 2, 128);
    b.iol(0x9, 0x04);
    b.iol(0x8, 0x00);
    b.command(0x20, 0x80, 0x02, 0x00, 0x08);
    b.disk->drive().readSector(FixedDiskDrive::linear(2, 0, 8), got.data());
    CHECK(got[0] == 0x00);
    CHECK(got[255] == 0x3F);
    CHECK(b.channel.lsrs[0x34] == 0x3100);
    // Under IOL 9 0C a move carries the whole transfer.
    b.clear();
    b.iol(0x8, 0x60);
    b.fromStorage(0x3000, 8, 128);
    b.iol(0x9, 0x0C);
    b.iol(0x8, 0x40);
    CHECK(b.channel.lsrs[0x34] == 0x3400);
}
