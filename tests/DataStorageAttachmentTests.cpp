// The microcode CSP's data storage attachment and its diskette: the card's
// latches, interrupts, timer and buffers, the DLC 6 register window, the
// controller's commands and the data they move by cycle steal, and the
// machine's configuration of the channel.  The diskettes are images the
// tests make themselves (SIM/36's blank media, then data of the test's own),
// and the CSP program is a few words of our own: no IBM code or data.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/FakeCommLink.h"
#include "Devices/MediaSet.h"
#include "Devices/SdlcLineStation.h"
#include "Machine/Machine.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/Dlc6Diskette.h"
#include "Processors/Microcode/Attachments/FloppyController.h"
#include "Processors/Microcode/Attachments/LineCard.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Storage/BlankMedia.h"
#include "Storage/DisketteBackend.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

namespace fs = std::filesystem;

// The channel side as a test sees it: time, the request latches, 64 LSRs,
// 64K words of control storage and 64 KB of main storage, all real.
struct FakeChannel final : CspChannelHost {
    uint64_t time = 0;
    std::array<bool, 6> request{};
    std::array<uint16_t, 64> lsrs{};
    std::vector<uint16_t> cs = std::vector<uint16_t>(0x10000, 0);
    std::vector<uint8_t> ms = std::vector<uint8_t>(0x10000, 0);
    uint8_t lastGroup = 0;

    uint64_t clockTime() const override { return time; }
    void resetInterruptRequest(int level) override { request[level] = false; }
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
    bool cycleStealMain(uint16_t a, uint8_t group, bool write, uint8_t& v) override
    {
        lastGroup = group;
        if (write)
            ms[a] = v;
        else
            v = ms[a];
        return true;
    }
};

// The byte the test writes at offset i of record r on a data track.
uint8_t pattern(int cylinder, int head, int record, int i)
{
    return static_cast<uint8_t>(cylinder * 31 + head * 17 + record * 7 + i);
}

// An 8-inch two-sided diskette of 15 x 512-byte data sectors, made blank by
// SIM/36 and filled on cylinders 1-2 with the test's pattern.
struct TestDiskette {
    fs::path dir;
    fs::path path;

    TestDiskette()
    {
        static int serial = 0;
        dir = fs::temp_directory_path() / ("sim36-dsa-" + std::to_string(serial++) + "-" +
                                           sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        path = dir / "test.img";
        storage::BlankMedia::DisketteFormat f;
        f.dataSectorBytes = 512;
        storage::BlankMedia::writeDiskette(path.string(), f, false);
        std::string why;
        auto d = storage::DisketteBackend::open(path.string(), false, why);
        REQUIRE(d != nullptr);
        for (int c = 1; c <= 2; ++c)
            for (int h = 0; h < 2; ++h)
                for (int r = 1; r <= 15; ++r) {
                    std::vector<uint8_t> data(512);
                    for (int i = 0; i < 512; ++i) data[i] = pattern(c, h, r, i);
                    REQUIRE(d->writeRecord(c, h, r, data.data(), 512, why));
                }
        d->sync();
    }
    ~TestDiskette()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::unique_ptr<storage::DisketteBackend> open(bool readOnly) const
    {
        std::string why;
        auto d = storage::DisketteBackend::open(path.string(), readOnly, why);
        REQUIRE(d != nullptr);
        return d;
    }
    std::vector<uint8_t> bytes() const
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
};

// An ImageDisk capture of a flat diskette, written by the test: every
// sector stored in full (record type 1), or with a deleted-data mark (3)
// when `deleted` names it as (cylinder, head, record).
std::vector<uint8_t> imageDiskOf(storage::DisketteBackend& flat, const std::set<std::tuple<int, int, int>>& deleted)
{
    const std::string comment = "IMD 1.18: synthetic capture of a SIM/36 test diskette\r\n";
    std::vector<uint8_t> b(comment.begin(), comment.end());
    b.push_back(0x1A);
    const storage::DisketteGeometry& g = flat.geometry();
    for (int c = 0; c < g.cylinders(); ++c)
        for (int h = 0; h < g.heads(); ++h) {
            const int n = g.trackSectors(c, h);
            const int size = g.trackSectorBytes(c, h);
            b.push_back(c == 0 && h == 0 ? 0 : 3);   // mode: FM label track, else MFM
            b.push_back(static_cast<uint8_t>(c));
            b.push_back(static_cast<uint8_t>(h));
            b.push_back(static_cast<uint8_t>(n));
            b.push_back(DisketteMedium::sizeCode(size));
            for (int r = 1; r <= n; ++r) b.push_back(static_cast<uint8_t>(r));
            for (int r = 1; r <= n; ++r) {
                std::vector<uint8_t> data;
                REQUIRE(flat.readRecord(c, h, r, data));
                b.push_back(deleted.count({c, h, r}) != 0 ? 3 : 1);
                b.insert(b.end(), data.begin(), data.end());
            }
        }
    return b;
}

constexpr uint8_t kB0 = 0xB0;

// The attachment at B0 with the diskette as device 6, on a fake channel.
struct Bench {
    FakeChannel channel;
    devices::DisketteDrive drive;
    DataStorageAttachment dsa{kB0};
    Dlc6Diskette* card = nullptr;

    Bench()
    {
        dsa.connect(channel);
        card = static_cast<Dlc6Diskette*>(&dsa.addDevice(6, [this](StorageDataPath& path) {
            return std::make_unique<Dlc6Diskette>(path, &drive);
        }));
    }

    void iol(uint8_t m, uint8_t v) { dsa.ioLoad(kB0, m, v); }
    uint8_t ios(uint8_t m) { return dsa.ioSense(kB0, m); }
    void iocl(uint8_t m, uint8_t v) { dsa.ioControlLoad(kB0, m, v); }
    uint8_t iocs(uint8_t m) { return dsa.ioControlSense(kB0, m); }
    // The diskette's register r (select C0 + r).
    void put(uint8_t r, uint8_t v)
    {
        iocl(0x0, static_cast<uint8_t>(0xC0 | r));
        iocl(0x1, v);
    }
    uint8_t get(uint8_t r)
    {
        iocl(0x0, static_cast<uint8_t>(0xC0 | r));
        return iocs(0x1);
    }
    void wait(uint64_t tenthNanos)
    {
        channel.time += tenthNanos;
        dsa.advance(channel.time, 0);
    }
    // Bytes to the controller, each after a C1 read that shows the request.
    void command(const std::vector<uint8_t>& bytes)
    {
        for (uint8_t b : bytes) {
            REQUIRE((get(0x1) & 0xC0) == 0x80);
            put(0x2, b);
        }
    }
    // Result bytes, by the C5 02 strobe after a C1 read.
    std::vector<uint8_t> result()
    {
        std::vector<uint8_t> r;
        while ((get(0x1) & 0xC0) == 0xC0) {
            const uint8_t c5 = get(0x5);
            put(0x5, static_cast<uint8_t>(c5 | 0x02));
            r.push_back(get(0x2));
            put(0x5, c5);
        }
        return r;
    }
    // The card and chip out of reset with the interrupt enabled, the reset's
    // interrupt status taken.
    void ready()
    {
        put(0x5, 0x04);
        put(0x5, 0x80);
        command({0x08});
        CHECK(result() == std::vector<uint8_t>{0xC0, 0x00});
        command({0x03, 0xBF, 0x50});
    }
    void seek(uint8_t cylinder, uint8_t head = 0)
    {
        command({0x0F, static_cast<uint8_t>(head << 2), cylinder});
        command({0x08});
        CHECK(result() == std::vector<uint8_t>{static_cast<uint8_t>(0x20 | (head << 2)), cylinder});
    }
    // The counters for `blocks` blocks of `bytes`, into control storage at
    // word address `at` (IOCL C 02, the default address LSR 34).
    void toControlStorage(uint16_t at, int blocks, int bytes)
    {
        iol(0x8, 0x60);
        iol(0x0, static_cast<uint8_t>(blocks - 1));
        iol(0x1, static_cast<uint8_t>(bytes - 1));
        iocl(0xC, 0x02);
        iocl(0xE, 0x00);
        channel.lsrs[0x34] = at;
        put(0x6, 0x00);
    }
};

}  // namespace

// ---- the attachment ------------------------------------------------------------

TEST_CASE("dsa: the select byte, counters and latches read back; IOS 3 is IOL 0's low three bits")
{
    Bench b;
    b.iocl(0x0, 0xC5);
    CHECK(b.iocs(0x0) == 0xC5);
    for (uint8_t v : std::initializer_list<uint8_t>{0x00, 0xFF, 0x55, 0xAA}) {
        for (uint8_t m : std::initializer_list<uint8_t>{0x0, 0x1, 0x2, 0x9, 0xA}) {
            b.iol(m, v);
            CHECK(b.ios(m) == v);
        }
        CHECK(b.ios(0x3) == (v & 0x07));
    }
    b.iol(0x8, 0x60);
    CHECK(b.ios(0x8) == 0x1C);
    b.iocl(0x4, 0xC0);
    CHECK(b.iocs(0x4) == 0xC0);
    // No data storage controller behind this card.
    CHECK(b.ios(0xE) == 0x00);
    CHECK(b.iocs(0xE) == 0x00);
}

TEST_CASE("dsa: a device number with nothing behind it keeps its registers, with a DPC parity check on a read")
{
    Bench b;
    b.iocl(0x0, 0x23);
    b.iocl(0x1, 0x5A);
    CHECK((b.iocs(0xB) & 0x20) == 0);
    CHECK(b.iocs(0x1) == 0x5A);
    CHECK((b.iocs(0xB) & 0x20) == 0x20);
    b.iocl(0x6, 0x08);
    CHECK((b.iocs(0xB) & 0x20) == 0);
}

TEST_CASE("dsa: a diagnostic request reaches level 4 only when enabled and the line is open; IOL 3 resets the latch")
{
    Bench b;
    b.iocl(0xD, 0x02);   // device 6
    CHECK(b.iocs(0x8) == 0x00);   // not enabled
    b.iocl(0x8, 0xC1);
    CHECK(b.iocs(0x8) == 0x02);
    CHECK_FALSE(b.dsa.interruptLine(4));   // IOL 6 closed
    b.iol(0x6, 0x01);
    CHECK(b.dsa.interruptLine(4));
    CHECK_FALSE(b.dsa.interruptLine(1));
    CHECK(b.dsa.interruptStatus(0x40) == 0x01);   // B0 answers SILSB with 01
    CHECK(b.dsa.interruptStatus(0x10) == 0x00);
    // Routed to level 1 instead.
    b.iocl(0x9, 0xC1);
    CHECK(b.dsa.interruptLine(1));
    CHECK_FALSE(b.dsa.interruptLine(4));
    b.iocl(0x9, 0xC0);
    // The device's own reset of the level's latch.
    b.channel.request[4] = true;
    b.iol(0x3, 0x00);
    CHECK_FALSE(b.channel.request[4]);
    // A load replaces the diagnostic requests; IOL 7 01 drops them.
    b.iocl(0xD, 0x40);
    b.iocl(0x8, 0x21);
    CHECK(b.iocs(0x8) == 0x40);
    b.iol(0x7, 0x01);
    CHECK(b.iocs(0x8) == 0x00);
}

TEST_CASE("dsa: the time-out timer raises device 0 and IOCS B 80 after a second, and IOCL 6 80 clears both")
{
    Bench b;
    b.iocl(0x8, 0x01);
    b.iocl(0xA, 0x01);
    b.wait(DataStorageAttachment::kTimeoutTenthNanos - 1);
    CHECK(b.iocs(0x8) == 0x00);
    b.wait(1);
    CHECK(b.iocs(0x8) == 0x80);
    CHECK((b.iocs(0xB) & 0x80) == 0x80);
    b.iocl(0x6, 0x80);
    CHECK(b.iocs(0x8) == 0x00);
    CHECK((b.iocs(0xB) & 0x80) == 0);
}

TEST_CASE("dsa: IOCL A 01 while the timer runs starts it again; IOCL A 00 stops it")
{
    Bench b;
    b.iocl(0x8, 0x01);
    b.iocl(0xA, 0x01);
    b.wait(DataStorageAttachment::kTimeoutTenthNanos / 2);
    b.iocl(0xA, 0x01);   // again, with no IOCL A 00 between
    b.wait(DataStorageAttachment::kTimeoutTenthNanos - 1);
    CHECK(b.iocs(0x8) == 0x00);
    CHECK((b.iocs(0xB) & 0x80) == 0);
    b.wait(1);
    CHECK(b.iocs(0x8) == 0x80);
    b.iocl(0x6, 0x80);
    b.iocl(0xA, 0x01);
    b.iocl(0xA, 0x00);
    b.wait(2 * DataStorageAttachment::kTimeoutTenthNanos);
    CHECK(b.iocs(0x8) == 0x00);
}

TEST_CASE("dsa: IOL 8 40 moves a buffer from and to control storage at the address LSR the IOCL E value names")
{
    Bench b;
    for (int i = 0; i < 8; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(0x1111 * (i + 1));
    b.iol(0x0, 0x00);
    b.iol(0x1, 0x0F);   // one block of 16 bytes
    b.iocl(0xB, 0x01);
    b.iocl(0xC, 0x06);  // storage -> buffer, control storage
    b.iocl(0xE, 0x30);  // address LSR 37
    b.channel.lsrs[0x37] = 0x7100;
    b.iol(0x8, 0x40);
    CHECK(b.channel.lsrs[0x37] == 0x7108);
    CHECK((b.ios(0x8) & 0x18) == 0x18);
    CHECK((b.iocs(0xB) & 0x07) == 0x05);
    b.iocl(0xC, 0x02);  // buffer -> control storage
    b.iocl(0xE, 0x60);  // address LSR 16
    b.channel.lsrs[0x16] = 0x7500;
    b.iol(0x8, 0x40);
    for (int i = 0; i < 8; ++i) CHECK(b.channel.cs[0x7500 + i] == 0x1111 * (i + 1));
    CHECK(b.channel.lsrs[0x16] == 0x7508);
}

// ---- the wrap of the device bus (section 18.11) -----------------------------------

namespace {

// Buffer `b` set up for a transfer of `blocks` whole blocks after a first
// block of `first` bytes (both sides), in mode `mode`, for device `device`.
void setUpBuffer(Bench& b, uint8_t buffer, int blocks, int first, uint8_t mode, int device)
{
    b.iocl(0xB, buffer);
    b.iol(0x8, 0x60);
    b.iol(0x9, mode);
    b.iol(0x0, static_cast<uint8_t>(blocks));
    b.iol(0x1, static_cast<uint8_t>(first - 1));
    b.iol(0x2, static_cast<uint8_t>(first - 1));
    b.iocl(0x4, static_cast<uint8_t>(device << 5));
}

// The buffer selected now to or from control storage at `at`, address LSR 37.
void moveBuffer(Bench& b, bool fromStorage, uint16_t at)
{
    b.iocl(0xC, fromStorage ? 0x06 : 0x02);
    b.iocl(0xE, 0x30);
    b.channel.lsrs[0x37] = at;
    b.iol(0x8, 0x40);
}

}  // namespace

TEST_CASE("dsa: a transfer is IOL 0 whole blocks after a first block of IOL 1 + 1 bytes")
{
    Bench b;
    for (int i = 0; i < 0x100; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(i);
    b.iocl(0xB, 0x01);
    b.iol(0x0, 0x02);
    b.iol(0x1, 0x0F);   // 16 + 2 x 128 = 272 bytes, not 3 x 16
    moveBuffer(b, true, 0x7100);
    CHECK(b.channel.lsrs[0x37] == 0x7100 + 136);
    moveBuffer(b, false, 0x7400);
    CHECK(b.channel.lsrs[0x37] == 0x7400 + 136);
    for (int i = 0; i < 136; ++i) CHECK(b.channel.cs[0x7400 + i] == i);
    CHECK(b.channel.cs[0x7400 + 136] == 0);
}

TEST_CASE("dsa: IOL 9 and IOCL 4 are kept per buffer")
{
    Bench b;
    b.iocl(0xB, 0x01);
    b.iol(0x9, 0x06);
    b.iocl(0x4, 0x20);
    b.iocl(0xB, 0x02);
    b.iol(0x9, 0x00);
    b.iocl(0x4, 0x40);
    CHECK(b.ios(0x9) == 0x00);
    CHECK(b.iocs(0x4) == 0x40);
    b.iocl(0xB, 0x81);
    CHECK(b.ios(0x9) == 0x06);
    CHECK(b.iocs(0x4) == 0x20);
}

TEST_CASE("dsa: IOCL F strobes a byte from a buffer giving to its device to one taking from its device")
{
    // Buffer 1 loaded with 868 bytes of our own, given to device 1; buffer 2
    // takes device 2; 868 strobes of devices 1 and 2 (IOCL F 60); buffer 2
    // then holds what buffer 1 was loaded with.
    Bench b;
    for (int i = 0; i < 434; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(0x0101 * (i & 0x7F) + 0x8000);
    setUpBuffer(b, 0x01, 6, 100, 0x06, 1);
    moveBuffer(b, true, 0x7100);
    b.iol(0x8, 0x20);
    setUpBuffer(b, 0x02, 6, 100, 0x00, 2);
    b.iol(0x8, 0x20);
    for (int i = 0; i < 867; ++i) b.iocl(0xF, 0x60);
    CHECK(b.dsa.bufferContents(2).at(866) == 0x80 + (433 & 0x7F));
    b.iocl(0xF, 0x60);
    CHECK((b.ios(0x8) & 0x98) == 0x18);
    moveBuffer(b, false, 0x7300);
    for (int i = 0; i < 434; ++i) CHECK(b.channel.cs[0x7300 + i] == b.channel.cs[0x7100 + i]);
    // Strobing another device moves nothing.
    setUpBuffer(b, 0x01, 0, 4, 0x06, 1);
    b.iol(0x8, 0x20);
    setUpBuffer(b, 0x02, 0, 4, 0x00, 2);
    b.iol(0x8, 0x20);
    b.iocl(0xF, 0x10);   // device 3
    for (int i = 0; i < 4; ++i) b.iocl(0xF, 0x60);
    const std::vector<uint8_t> given = b.dsa.bufferContents(1);
    const std::vector<uint8_t> taken = b.dsa.bufferContents(2);
    REQUIRE(given.size() >= 4);
    REQUIRE(taken.size() >= 4);
    for (int i = 0; i < 4; ++i) CHECK(taken[i] == given[i]);
}

TEST_CASE("dsa: the first block ends at the buffer's 128-byte boundary, so the device side starts IOL 1 - IOL 2 in")
{
    // 12 bytes loaded (IOL 1 0B), 9 strobed out (IOL 2 08): bytes 3-11.
    Bench b;
    for (int i = 0; i < 6; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(((2 * i) << 8) | (2 * i + 1));
    setUpBuffer(b, 0x01, 0, 12, 0x06, 1);
    b.iol(0x2, 0x08);
    moveBuffer(b, true, 0x7100);
    b.iol(0x8, 0x20);
    setUpBuffer(b, 0x02, 0, 9, 0x00, 2);
    b.iol(0x8, 0x20);
    for (int i = 0; i < 9; ++i) b.iocl(0xF, 0x60);
    const std::vector<uint8_t> got = b.dsa.bufferContents(2);
    REQUIRE(got.size() >= 9);
    for (int i = 0; i < 9; ++i) CHECK(got[i] == i + 3);
}

TEST_CASE("dsa: IOL 8 00 with the strobe moves storage to storage; a shorter taker takes the last bytes")
{
    // Buffer 1 gives 3 blocks from CS 7100 (LSR 37); buffer 2 takes 2 blocks
    // into CS 7500 (LSR 36): the last 256 of the 384 bytes.
    Bench b;
    for (int i = 0; i < 192; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(0x1000 + i);
    setUpBuffer(b, 0x81, 2, 128, 0x06, 1);
    b.iocl(0xC, 0x06);
    b.iocl(0xE, 0x30);
    b.channel.lsrs[0x37] = 0x7100;
    b.iol(0x8, 0x00);
    setUpBuffer(b, 0x82, 1, 128, 0x02, 2);
    b.iocl(0xC, 0x02);
    b.iocl(0xE, 0x20);
    b.channel.lsrs[0x36] = 0x7500;
    b.iol(0x8, 0x00);
    for (int i = 0; i < 383; ++i) b.iocl(0xF, 0x60);
    CHECK(b.channel.cs[0x7500] == 0);   // stored only at its end
    b.iocl(0xF, 0x60);
    CHECK((b.ios(0x8) & 0x98) == 0x18);
    for (int i = 0; i < 128; ++i) CHECK(b.channel.cs[0x7500 + i] == 0x1000 + 64 + i);
    CHECK(b.channel.lsrs[0x36] == 0x7500 + 128);
    CHECK(b.channel.lsrs[0x37] == 0x7100 + 192);
}

TEST_CASE("dsa: a scan through the wrap stops at the first argument that meets its condition")
{
    // Buffer 1 holds three arguments among delimiters FD: 4 x 66 at 10, 4 x
    // 55 at 20 and 4 x 66 at 30.  Buffer 2 gives 128 bytes of `fill`.
    struct Case { uint8_t fill, mode, ios8, pointer; };
    for (const Case& k : {Case{0x55, 0x32, 0x1E, 0x24}, Case{0x44, 0x12, 0x1B, 0x14}, Case{0x77, 0x22, 0x1A, 0x14},
                          Case{0x77, 0x12, 0x18, 0x34}}) {
        CAPTURE(k.mode);
        CAPTURE(k.fill);
        Bench b;
        for (int i = 0; i < 64; ++i) b.channel.cs[0x7000 + i] = 0xFDFD;
        for (int i = 0; i < 2; ++i) {
            b.channel.cs[0x7008 + i] = 0x6666;
            b.channel.cs[0x7010 + i] = 0x5555;
            b.channel.cs[0x7018 + i] = 0x6666;
        }
        for (int i = 0; i < 64; ++i) b.channel.cs[0x7100 + i] = static_cast<uint16_t>(k.fill * 0x101);
        setUpBuffer(b, 0x01, 0, 128, 0x0C, 0);
        b.iol(0xA, 0xFD);
        moveBuffer(b, true, 0x7000);
        // Buffer 1 scans device 1's data into CS 7500 (LSR 36).
        setUpBuffer(b, 0x81, 0, 128, k.mode, 1);
        b.iocl(0xC, 0x02);
        b.iocl(0xE, 0x20);
        b.channel.lsrs[0x36] = 0x7500;
        b.iol(0x8, 0x00);
        setUpBuffer(b, 0x82, 0, 128, 0x06, 2);
        b.iocl(0xC, 0x06);
        b.iocl(0xE, 0x30);
        b.channel.lsrs[0x37] = 0x7100;
        b.iol(0x8, 0x00);
        for (int i = 0; i < 128; ++i) b.iocl(0xF, 0x60);
        b.iocl(0xB, 0x01);
        CHECK(b.ios(0x8) == k.ios8);
        CHECK(b.ios(0xA) == k.pointer);
        CHECK(b.channel.cs[0x7500] == k.fill * 0x101);   // the data reach storage
        CHECK(b.dsa.bufferContents(1).at(0x20) == 0x55);  // and leave the arguments alone
    }
}

// ---- the diskette card ------------------------------------------------------------

TEST_CASE("dlc 6: the card's registers hold patterns, and C2 without a status read is a plain latch")
{
    // The self-test's register patterns (TD231's kind), in our own words.
    Bench b;
    for (uint8_t v : std::initializer_list<uint8_t>{0x00, 0xFF, 0x55, 0xAA}) {
        for (uint8_t r : std::initializer_list<uint8_t>{0x2, 0x3, 0x7, 0x8, 0xB}) {
            b.put(r, v);
            CHECK(b.get(r) == v);
        }
    }
    // Nothing reached the controller: it is still in its command phase.
    CHECK(b.get(0x1) == 0x80);
}

TEST_CASE("dlc 6: the stepper phases follow the cylinder over seeks 1-2-3-2-1-0")
{
    // The self-test's stepper phases (TD236's kind).
    Bench b;
    b.drive.insert(TestDiskette().open(true));
    b.ready();
    CHECK(b.get(0x9) == 0x08);
    const uint8_t expected[] = {0x88, 0xC0, 0x48, 0xC0, 0x88, 0x08};
    const uint8_t cylinders[] = {1, 2, 3, 2, 1, 0};
    for (int i = 0; i < 6; ++i) {
        b.seek(cylinders[i]);
        CHECK(b.get(0x9) == expected[i]);
    }
    b.command({0x07, 0x00});   // recalibrate
    b.command({0x08});
    CHECK(b.result() == std::vector<uint8_t>{0x20, 0x00});
}

TEST_CASE("dlc 6: a controller reset clears the present cylinder; the phases then count from cylinder 0")
{
    // The customer setup's stepper-phase segment runs after a reset, with
    // the head where the last read left it and no recalibrate: it wants C9
    // 08 at once and then the phases of cylinders 1, 2, 3 by seeks.
    Bench b;
    b.drive.insert(TestDiskette().open(true));
    b.ready();
    b.seek(65);
    CHECK(b.get(0x9) == 0x88);
    b.put(0x5, 0x04);   // reset
    b.put(0x5, 0x80);
    b.command({0x08});
    CHECK(b.result() == std::vector<uint8_t>{0xC0, 0x00});
    // The head has not moved: the drive is not at track 0.
    CHECK(b.dsa.device(6) != nullptr);
    b.command({0x04, 0x00});
    CHECK((b.result().at(0) & 0x10) == 0x00);
    b.put(0x9, 0x01);
    CHECK(b.get(0x9) == 0x08);
    const uint8_t expected[] = {0x88, 0xC0, 0x48};
    for (uint8_t c = 1; c <= 3; ++c) {
        b.seek(c);
        CHECK(b.get(0x9) == expected[c - 1]);
    }
    // A recalibrate brings the head to track 0.
    b.command({0x07, 0x00});
    b.command({0x08});
    CHECK(b.result() == std::vector<uint8_t>{0x20, 0x00});
    b.command({0x04, 0x00});
    CHECK((b.result().at(0) & 0x10) == 0x10);
}

TEST_CASE("dlc 6: the reset's interrupt reaches IOCS 8 only with C5 80, and a forced request with C4 10")
{
    Bench b;
    b.iocl(0x8, 0xC1);
    b.put(0x5, 0x04);   // reset, interrupt not enabled
    CHECK((b.get(0x4) & 0x01) == 0x01);
    CHECK(b.iocs(0x8) == 0x00);
    b.put(0x5, 0x80);
    CHECK(b.iocs(0x8) == 0x02);
    b.command({0x08});
    CHECK(b.result() == std::vector<uint8_t>{0xC0, 0x00});
    CHECK(b.iocs(0x8) == 0x00);
    b.put(0x4, 0x10);
    CHECK(b.iocs(0x8) == 0x02);
    b.put(0x4, 0x00);
    CHECK(b.iocs(0x8) == 0x00);
}

TEST_CASE("dsa: the scan compares the device's data with the buffer's argument; IOS 8 and IOS A show the result")
{
    // In the wrap: format cylinder 0 with one 128-byte sector of fill 55,
    // then scan it against an argument of 16 bytes at buffer offset 40.
    Bench b;
    b.ready();
    b.put(0xA, 0x80);
    b.toControlStorage(0x4000, 1, 4);
    b.channel.cs[0x4000] = 0x0000;
    b.channel.cs[0x4001] = 0x0100;
    b.put(0x6, 0x20);
    b.command({0x0D, 0x00, 0x00, 0x01, 0x1B, 0x55});
    b.wait(FloppyController::kRevolutionTenthNanos);
    b.result();
    struct Case { uint8_t argument, mode, ios8; };
    for (const Case& k : {Case{0x55, 0x32, 0x1E}, Case{0x66, 0x12, 0x1B}, Case{0x44, 0x22, 0x1A},
                          Case{0x66, 0x32, 0x19}, Case{0x44, 0x12, 0x18}}) {
        CAPTURE(k.mode);
        CAPTURE(k.argument);
        // The buffer: 128 delimiters (FD) with the argument at 40-4F.
        for (int i = 0; i < 64; ++i) b.channel.cs[0x5000 + i] = 0xFDFD;
        for (int i = 0x20; i < 0x28; ++i) b.channel.cs[0x5000 + i] = static_cast<uint16_t>(k.argument * 0x101);
        b.iol(0x8, 0x60);
        b.iol(0x0, 0x00);
        b.iol(0x1, 0x7F);
        b.iol(0x2, 0x7F);
        b.iocl(0xC, 0x06);
        b.channel.lsrs[0x34] = 0x5000;
        b.iol(0x8, 0x40);   // storage -> buffer
        // The scan read into control storage at 6000.
        b.iol(0x9, k.mode);
        b.iol(0xA, 0xFD);
        b.iocl(0xC, 0x02);
        b.channel.lsrs[0x34] = 0x6000;
        b.iol(0x8, 0x00);
        b.put(0x6, 0x40);
        b.command({0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x07, 0x80});
        b.wait(FloppyController::kRevolutionTenthNanos);
        CHECK(b.result()[0] == 0x00);
        CHECK(b.ios(0x8) == k.ios8);
        CHECK(b.ios(0xA) == 0x50);
        CHECK(b.channel.cs[0x6000] == 0x5555);   // the data reach storage
        b.iol(0x8, 0x60);
        CHECK(b.ios(0x8) == 0x1C);
        CHECK(b.ios(0xA) == 0xFD);
        b.iol(0x9, 0x02);
    }
}

TEST_CASE("diskette: C6 60 is a write: the data go from storage to the diskette")
{
    // The diagnostic diskette writes its scratch cylinder with C6 60.
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(false));
    b.ready();
    b.seek(1);
    for (int i = 0; i < 256; ++i) b.channel.cs[0x3000 + i] = static_cast<uint16_t>(0xE200 + i);
    b.toControlStorage(0x3000, 4, 128);
    b.put(0x6, 0x60);
    b.command({0x45, 0x00, 0x01, 0x00, 0x02, 0x02, 0x02, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    std::vector<uint8_t> sector;
    REQUIRE(b.drive.medium()->readRecord(1, 0, 2, sector));
    CHECK(sector[0] == 0xE2);
    CHECK(sector[1] == 0x00);
    CHECK(sector[3] == 0x01);
    CHECK(b.channel.cs[0x3000] == 0xE200);   // storage untouched
}

TEST_CASE("dlc 6: IOCL D 01 clears the card's forced request")
{
    // The customer setup leaves C4 10 on in one segment; the next, after
    // the walker's IOCL D 00 / 01, wants C4 & D0 clear.
    Bench b;
    b.iocl(0x8, 0xC1);
    b.put(0x5, 0x80);
    b.put(0x4, 0x10);
    CHECK((b.get(0x4) & 0x10) == 0x10);
    CHECK(b.iocs(0x8) == 0x02);
    b.iocl(0xD, 0x00);
    CHECK((b.get(0x4) & 0x10) == 0x10);   // IOCL D 00 leaves it
    b.iocl(0xD, 0x01);
    CHECK((b.get(0x4) & 0xD1) == 0x00);
    CHECK(b.iocs(0x8) == 0x00);
}

TEST_CASE("diskette: read data moves a track's sectors into control storage once the first has passed the head")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    b.toControlStorage(0x1000, 3, 128);   // 384 bytes: the first 512-byte sector, cut short
    b.iol(0x0, 0x07);                     // 8 x 128 = 1024 bytes: two sectors
    // At time 0 the index hole is under the head; R2, the second of 15
    // sectors, starts a fifteenth of a turn later and has passed the head
    // 0.8 of a fifteenth after that.
    REQUIRE(b.channel.time == 0);
    b.command({0x46, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    CHECK(b.get(0x1) == 0x10);   // busy in the execution phase
    const uint64_t slot = FloppyController::kRevolutionTenthNanos / 15;
    b.wait(slot + FloppyController::sectorPassing(slot) - 1);
    CHECK(b.channel.cs[0x1000] == 0x0000);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK((b.get(0x4) & 0x01) == 0x01);
    CHECK(b.iocs(0x8) == 0x00);   // the device is not enabled
    const std::vector<uint8_t> r = b.result();
    CHECK(r == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x02});
    CHECK((b.get(0x4) & 0x01) == 0);   // the last result byte drops the interrupt
    for (int rec = 2; rec <= 3; ++rec)
        for (int i = 0; i < 512; i += 2) {
            const uint16_t w = b.channel.cs[0x1000 + (rec - 2) * 256 + i / 2];
            CHECK(w == static_cast<uint16_t>(pattern(1, 0, rec, i) << 8 | pattern(1, 0, rec, i + 1)));
        }
    CHECK(b.channel.lsrs[0x34] == 0x1200);
    CHECK((b.ios(0x8) & 0x18) == 0x18);
    // The drive counts the command and its two records for `trace disk`.
    CHECK(b.drive.controllerTraffic().readsIssued == 1);
    CHECK(b.drive.controllerTraffic().recordsRead == 2);
    CHECK(b.drive.controllerTraffic().writesIssued == 0);
    CHECK(b.drive.requests() == 2);   // the seek and the read
}

TEST_CASE("diskette: read data into main storage goes through the I/O ATR group IOCL E names")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(2);
    b.toControlStorage(0, 4, 128);
    b.iocl(0xC, 0x00);   // main storage
    b.iocl(0xE, 0x40);   // group A0, address LSR 14
    b.channel.lsrs[0x14] = 0x3000;
    b.command({0x46, 0x04, 0x02, 0x01, 0x05, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x04, 0x00, 0x00, 0x02, 0x01, 0x06, 0x02});
    CHECK(b.channel.lastGroup == 0xA0);
    for (int i = 0; i < 512; ++i) CHECK(b.channel.ms[0x3000 + i] == pattern(2, 1, 5, i));
    CHECK(b.channel.lsrs[0x14] == 0x3200);
}

TEST_CASE("diskette: read deleted data of a normal-data label sector transfers it and sets the control mark")
{
    // The self-test's deleted-data read of the volume label (TD270's kind):
    // a flat image's sectors are all normal data.
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.toControlStorage(0x2000, 1, 128);
    b.command({0x0C, 0x00, 0x00, 0x00, 0x07, 0x00, 0x1A, 0x07, 0x80});
    b.wait(FloppyController::kRevolutionTenthNanos);
    // ST0 a normal end, ST2 the control mark, R still 7.
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x00, 0x00, 0x07, 0x00});
    // EBCDIC "VOL1", which SIM/36's blank diskette writes.
    CHECK(b.channel.cs[0x2000] == 0xE5D6);
    CHECK(b.channel.cs[0x2001] == 0xD3F1);
}

TEST_CASE("diskette: an ImageDisk capture mounts from memory, keeps its deleted-data marks and is never written back")
{
    TestDiskette d;
    const std::set<std::tuple<int, int, int>> marks = {{0, 0, 9}, {0, 0, 10}, {0, 1, 26}, {1, 0, 3}, {2, 1, 15}};
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, marks);
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::string why;
    auto capture = storage::DisketteBackend::open(imd.string(), true, why);   // read-only asked
    REQUIRE_MESSAGE(capture != nullptr, why);
    CHECK(capture->isCapture());
    CHECK(capture->readOnly());
    auto flat = d.open(true);
    CHECK_FALSE(flat->isCapture());
    CHECK(capture->geometry().toString() == flat->geometry().toString());
    int marked = 0;
    const storage::DisketteGeometry& g = flat->geometry();
    for (int c = 0; c < 3; ++c)
        for (int h = 0; h < 2; ++h)
            for (int r = 1; r <= g.trackSectors(c, h); ++r) {
                std::vector<uint8_t> a, b;
                REQUIRE(capture->readRecord(c, h, r, a));
                REQUIRE(flat->readRecord(c, h, r, b));
                CHECK(a == b);
                CHECK(capture->deletedMark(c, h, r) == (marks.count({c, h, r}) != 0));
                // The flat image's deleted labels, by their EBCDIC 'D'.
                CHECK(flat->deletedMark(c, h, r) == (c == 0 && b.front() == 0xC4));
                marked += capture->deletedMark(c, h, r) ? 1 : 0;
            }
    CHECK(marked == 5);
    // Read-only, a write is refused: the guest sees a write-protected diskette.
    const std::vector<uint8_t> data(512, 0xAA);
    CHECK_FALSE(capture->writeRecord(1, 0, 1, data.data(), 512, why));

    // Read-write, a write changes the copy in memory, with the mark it is
    // given, and never the capture's file.
    const auto fileBefore = fs::file_size(imd);
    std::vector<uint8_t> fileBytes(static_cast<std::size_t>(fileBefore));
    {
        std::ifstream in(imd, std::ios::binary);
        in.read(reinterpret_cast<char*>(fileBytes.data()), static_cast<std::streamsize>(fileBytes.size()));
    }
    auto writable = storage::DisketteBackend::open(imd.string(), false, why);
    REQUIRE_MESSAGE(writable != nullptr, why);
    CHECK(writable->isCapture());
    CHECK_FALSE(writable->readOnly());
    REQUIRE_MESSAGE(writable->writeRecord(1, 0, 1, data.data(), 512, why), why);
    REQUIRE_MESSAGE(writable->writeRecord(1, 0, 3, data.data(), 512, why), why);   // was deleted
    REQUIRE_MESSAGE(writable->writeRecord(1, 0, 2, data.data(), 512, why, true), why);
    std::vector<uint8_t> back;
    REQUIRE(writable->readRecord(1, 0, 1, back));
    CHECK(back == data);
    CHECK_FALSE(writable->deletedMark(1, 0, 3));
    CHECK(writable->deletedMark(1, 0, 2));
    writable.reset();
    std::vector<uint8_t> fileAfter(static_cast<std::size_t>(fs::file_size(imd)));
    {
        std::ifstream in(imd, std::ios::binary);
        in.read(reinterpret_cast<char*>(fileAfter.data()), static_cast<std::streamsize>(fileAfter.size()));
    }
    CHECK(fileAfter == fileBytes);

    // A capture that is not a whole diskette is refused with the reason.
    const fs::path bad = d.dir / "bad.imd";
    {
        std::ofstream out(bad, std::ios::binary);
        out << "IMD 1.18: truncated\r\n" << '\x1A' << '\x03';
    }
    CHECK(storage::DisketteBackend::open(bad.string(), true, why) == nullptr);
    CHECK(why.find("ImageDisk") != std::string::npos);
}

TEST_CASE("diskette: sense drive status shows write protect only for a diskette inserted read-only")
{
    // The 5362's customer setup reads ST3 of the diagnostic diskette away
    // from cylinder 0 and wants ready and two-sided only: an ImageDisk
    // capture inserted read-write is a write-enabled diskette.
    TestDiskette d;
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, {});
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    for (const bool readOnly : {false, true}) {
        CAPTURE(readOnly);
        std::string why;
        Bench b;
        b.drive.insert(storage::DisketteBackend::open(imd.string(), readOnly, why));
        REQUIRE_MESSAGE(b.drive.hasMedium(), why);
        b.ready();
        b.seek(5);
        b.command({0x04, 0x00});
        CHECK(b.result() == std::vector<uint8_t>{static_cast<uint8_t>(readOnly ? 0x68 : 0x28)});
        b.seek(0);
        b.command({0x04, 0x04});
        CHECK(b.result() == std::vector<uint8_t>{static_cast<uint8_t>(readOnly ? 0x7C : 0x3C)});
        // A write to the capture: refused read-only, kept in memory read-write.
        for (int i = 0; i < 64; ++i) b.channel.cs[0x3000 + i] = static_cast<uint16_t>(0xD100 + i);
        b.seek(1);
        b.toControlStorage(0x3000, 4, 128);
        b.put(0x6, 0x80);
        b.command({0x45, 0x00, 0x01, 0x00, 0x03, 0x02, 0x03, 0x1B, 0xFF});
        b.wait(FloppyController::kRevolutionTenthNanos);
        const std::vector<uint8_t> r = b.result();
        REQUIRE(r.size() == 7);
        CHECK(r[0] == (readOnly ? 0x40 : 0x00));
        CHECK(r[1] == (readOnly ? 0x02 : 0x00));
        std::vector<uint8_t> sector;
        REQUIRE(b.drive.medium()->readRecord(1, 0, 3, sector));
        CHECK((sector[0] == 0xD1) == !readOnly);
    }
}

TEST_CASE("diskette: read data meets a deleted mark: the sector moves, ST2 control mark, ST0 normal, R not advanced")
{
    TestDiskette d;
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, {{1, 0, 4}, {1, 0, 5}});
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::string why;
    Bench b;
    b.drive.insert(storage::DisketteBackend::open(imd.string(), true, why));
    REQUIRE(b.drive.hasMedium());
    b.ready();
    b.seek(1);
    // READ DATA from R2 to the end of the track, room for four sectors: R2
    // and R3 are normal, R4 deleted.
    b.toControlStorage(0x1000, 16, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x01, 0x00, 0x04, 0x02});
    for (int rec = 2; rec <= 4; ++rec)
        CHECK(b.channel.cs[0x1000 + (rec - 2) * 256] ==
              static_cast<uint16_t>(pattern(1, 0, rec, 0) << 8 | pattern(1, 0, rec, 1)));
    CHECK(b.channel.lsrs[0x34] == 0x1300);   // three sectors moved
    CHECK(b.channel.cs[0x1300] == 0x0000);

    // READ DELETED DATA of R4: R4 and R5 are deleted, R6 is normal.
    b.toControlStorage(0x2000, 16, 128);
    b.command({0x4C, 0x00, 0x01, 0x00, 0x04, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x01, 0x00, 0x06, 0x02});
    CHECK(b.channel.lsrs[0x34] == 0x2300);
    CHECK(b.channel.cs[0x2200] == static_cast<uint16_t>(pattern(1, 0, 6, 0) << 8 | pattern(1, 0, 6, 1)));

    // READ DELETED DATA of R4 and R5 alone, EOT 5: terminal count on the
    // last sector, a normal end naming the next cylinder's R1.
    b.toControlStorage(0x3000, 8, 128);
    b.command({0x4C, 0x00, 0x01, 0x00, 0x04, 0x02, 0x05, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x02});
}

TEST_CASE("diskette: the skip flag passes over sectors with the other mark, and ST2 says so")
{
    TestDiskette d;
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, {{1, 0, 3}, {1, 0, 4}, {1, 0, 15}});
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::string why;
    Bench b;
    b.drive.insert(storage::DisketteBackend::open(imd.string(), true, why));
    REQUIRE(b.drive.hasMedium());
    b.ready();
    b.seek(1);
    // Room for two sectors from R2: R2 and R5 move.
    b.toControlStorage(0x1000, 8, 128);
    b.command({0x66, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x01, 0x00, 0x06, 0x02});
    CHECK(b.channel.cs[0x1000] == static_cast<uint16_t>(pattern(1, 0, 2, 0) << 8 | pattern(1, 0, 2, 1)));
    CHECK(b.channel.cs[0x1100] == static_cast<uint16_t>(pattern(1, 0, 5, 0) << 8 | pattern(1, 0, 5, 1)));

    // The track's last sector is skipped: the end of the cylinder, nothing moved.
    b.toControlStorage(0x2000, 4, 128);
    b.command({0x66, 0x00, 0x01, 0x00, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x40, 0x80, 0x40, 0x01, 0x00, 0x0F, 0x02});
    CHECK(b.channel.lsrs[0x34] == 0x2000);
}

TEST_CASE("diskette: a transfer started again without IOL 0 continues from the block counter")
{
    TestDiskette d;
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, {{1, 0, 4}, {1, 0, 5}});
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::string why;
    Bench b;
    b.drive.insert(storage::DisketteBackend::open(imd.string(), true, why));
    REQUIRE(b.drive.hasMedium());
    b.ready();
    b.seek(1);
    // Room for four 512-byte sectors (16 blocks).  READ DATA from R2 stops
    // at the deleted R4 with three sectors moved and four blocks left.
    b.toControlStorage(0x1000, 16, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x01, 0x00, 0x04, 0x02});
    // READ DELETED DATA from R5 with everything set up again but IOL 0: the
    // four blocks left move R5 alone, ended by the terminal count, not by
    // the normal R6.
    b.iol(0x8, 0x60);
    b.iol(0x1, 0x7F);
    b.iocl(0xC, 0x02);
    b.iocl(0xE, 0x00);
    b.channel.lsrs[0x34] = 0x2000;
    b.put(0x6, 0x00);
    b.command({0x4C, 0x00, 0x01, 0x00, 0x05, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x02});
    CHECK(b.channel.cs[0x2000] == static_cast<uint16_t>(pattern(1, 0, 5, 0) << 8 | pattern(1, 0, 5, 1)));
    CHECK(b.channel.cs[0x2100] == 0x0000);
    // With IOL 0 loaded again the full count applies: R5 and R6.
    b.toControlStorage(0x3000, 8, 128);
    b.command({0x4C, 0x00, 0x01, 0x00, 0x05, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x40, 0x01, 0x00, 0x06, 0x02});
}

TEST_CASE("diskette: with the event log on, a command's end shows its result bytes and what the transfer left")
{
    TestDiskette d;
    const fs::path imd = d.dir / "test.imd";
    {
        auto flat = d.open(true);
        const std::vector<uint8_t> bytes = imageDiskOf(*flat, {{1, 0, 4}});
        std::ofstream out(imd, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::string why;
    Bench b;
    std::vector<std::string> log;
    b.dsa.setEventLog([] { return true; }, [&](const std::string& line) { log.push_back(line); });
    b.drive.insert(storage::DisketteBackend::open(imd.string(), true, why));
    REQUIRE(b.drive.hasMedium());
    b.ready();
    b.seek(1);
    b.toControlStorage(0x1000, 16, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    const auto ends = std::find_if(log.begin(), log.end(),
                                   [](const std::string& l) { return l.find("diskette: command ends") != std::string::npos; });
    REQUIRE(ends != log.end());
    CHECK(ends->find("ST0 00 ST1 00 ST2 40, C/H/R/N 01/00/04/02, 512 bytes left") != std::string::npos);
    CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) {
        return l.find("diskette: read 3 records; reads 1 (3 records), writes 0 (0 records)") != std::string::npos;
    }));
}

TEST_CASE("diskette: a track formatted in the wrap keeps the mark of each write")
{
    DisketteMedium m(nullptr);
    m.setWrap(true);
    const DisketteMedium::SectorId one{0, 0, 1, 1}, two{0, 0, 2, 1};
    m.format(0, 0, {one, two}, 0xE5);
    std::vector<uint8_t> out;
    bool deleted = true;
    REQUIRE(m.read(0, 0, one, out, deleted));
    CHECK_FALSE(deleted);
    CHECK(out == std::vector<uint8_t>(256, 0xE5));
    const std::vector<uint8_t> data(256, 0x42);
    CHECK(m.write(0, 0, two, data.data(), data.size(), true) == DisketteMedium::WriteResult::Written);
    REQUIRE(m.read(0, 0, two, out, deleted));
    CHECK(deleted);
    CHECK(out == data);
    CHECK(m.write(0, 0, two, data.data(), data.size()) == DisketteMedium::WriteResult::Written);
    REQUIRE(m.read(0, 0, two, out, deleted));
    CHECK_FALSE(deleted);
}

TEST_CASE("diskette: a data command waits for its sector to come round; the wrap and read ID take a whole turn")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    const uint64_t turn = FloppyController::kRevolutionTenthNanos;
    const uint64_t sector = turn / 15;
    // Half a sector into R1: R1 has gone by, so reading it takes the rest
    // of the turn and then R1's own time.
    b.wait(sector / 2);
    b.toControlStorage(0x1000, 4, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x01, 0x02, 0x01, 0x1B, 0xFF});
    const uint64_t passing = FloppyController::sectorPassing(sector);
    b.wait(turn - sector / 2 + passing - 1);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK((b.get(0x4) & 0x01) == 0x01);
    // Terminal count on R1 = EOT: the result names cylinder 2's R1.
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x02});
    // A write of R15 from the start of a turn: fourteen sectors to wait.
    b.wait(turn - (b.channel.time % turn));
    TestDiskette w;
    b.drive.insert(w.open(false));
    b.seek(1);
    b.toControlStorage(0x1000, 4, 128);
    b.put(0x6, 0x80);   // storage -> controller
    b.command({0x45, 0x00, 0x01, 0x00, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(14 * sector + passing - 1);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK((b.get(0x4) & 0x01) == 0x01);
    CHECK(b.result()[0] == 0x00);
    b.put(0x6, 0x00);
    // READ ID keeps the fixed turn.
    b.command({0x4A, 0x00});
    b.wait(turn - 1);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x02});
    // So does a read in the diagnostic wrap, where no diskette turns.
    b.put(0xA, 0x80);
    b.toControlStorage(0x4000, 1, 8);   // two IDs: C1 H0 R1 N2, C1 H0 R2 N2
    b.channel.cs[0x4000] = 0x0100;
    b.channel.cs[0x4001] = 0x0102;
    b.channel.cs[0x4002] = 0x0100;
    b.channel.cs[0x4003] = 0x0202;
    b.put(0x6, 0x80);
    b.command({0x4D, 0x00, 0x02, 0x02, 0x1B, 0xE5});
    b.wait(turn);
    CHECK(b.result()[0] == 0x00);
    b.put(0x6, 0x00);
    b.wait(turn - (b.channel.time % turn));   // at the index: R1 would take half a turn
    b.toControlStorage(0x5000, 4, 128);
    b.command({0x06, 0x00, 0x01, 0x00, 0x01, 0x02, 0x01, 0x1B, 0xFF});
    b.wait(turn - 1);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x02});
    CHECK(b.channel.cs[0x5000] == 0xE5E5);
}

TEST_CASE("diskette: read ID, a missing sector, an empty drive and a write to a read-only diskette")
{
    TestDiskette d;
    Bench b;
    b.ready();
    // Empty drive: not ready.
    b.toControlStorage(0x2000, 1, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x01, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x48);

    b.drive.insert(d.open(true));
    b.seek(1);
    b.command({0x4A, 0x04});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x04, 0x00, 0x00, 0x01, 0x01, 0x01, 0x02});
    // Sector 16 is not on a 15-sector track.
    b.command({0x46, 0x00, 0x01, 0x00, 0x10, 0x02, 0x10, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    std::vector<uint8_t> r = b.result();
    CHECK(r[0] == 0x40);
    CHECK(r[1] == 0x04);
    // A write (C6 80) to a read-only diskette.
    b.toControlStorage(0x2000, 4, 128);
    b.put(0x6, 0x80);
    b.command({0x45, 0x00, 0x01, 0x00, 0x01, 0x02, 0x01, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    r = b.result();
    CHECK(r[0] == 0x40);
    CHECK(r[1] == 0x02);
    // So is a format of it, which changes nothing.
    const std::vector<uint8_t> before = d.bytes();
    b.toControlStorage(0x2000, 1, 60);
    b.put(0x6, 0x80);
    b.command({0x4D, 0x00, 0x02, 0x0F, 0x1B, 0xE5});
    b.wait(FloppyController::kRevolutionTenthNanos);
    r = b.result();
    CHECK(r[0] == 0x40);
    CHECK(r[1] == 0x02);
    CHECK(d.bytes() == before);
}

TEST_CASE("diskette: a read in the other density finds no address mark after two turns")
{
    TestDiskette d;
    Bench b;
    b.ready();
    b.drive.insert(d.open(true));
    // The 8-inch label track is single density: read ID in FM finds it,
    // read ID in MFM does not.
    b.command({0x0A, 0x00});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    b.command({0x4A, 0x00});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    std::vector<uint8_t> r = b.result();
    CHECK(r[0] == 0x40);
    CHECK(r[1] == 0x01);
    // A 512-byte data track is double density: a single-density read of it
    // takes two turns and ends with missing address mark.
    b.seek(1);
    b.toControlStorage(0x2000, 4, 128);
    b.command({0x06, 0x00, 0x01, 0x00, 0x01, 0x02, 0x01, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result().empty());
    b.wait(FloppyController::kRevolutionTenthNanos);
    r = b.result();
    CHECK(r.size() == 7);
    CHECK(r[0] == 0x40);
    CHECK(r[1] == 0x01);
    // The same read in MFM succeeds.
    b.command({0x46, 0x00, 0x01, 0x00, 0x01, 0x02, 0x01, 0x1B, 0xFF});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
}

TEST_CASE("diskette: a read started in step (IOL 8 20) reports its status and stores nothing")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    for (int i = 0; i < 1024; ++i) b.channel.cs[0x2000 + i] = 0x1234;
    b.toControlStorage(0x2000, 8, 128);   // two 512-byte sectors
    const uint16_t address = b.channel.lsrs[0x34];
    b.iol(0x8, 0x20);
    b.command({0x46, 0x00, 0x01, 0x00, 0x01, 0x02, 0x02, 0x1B, 0xFF});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x02});
    for (int i = 0; i < 1024; ++i) REQUIRE(b.channel.cs[0x2000 + i] == 0x1234);
    CHECK(b.channel.lsrs[0x34] == address);
    CHECK(b.ios(0x0) == 0xFF);   // every block counted
    // The same read started with IOL 8 00 stores the sectors.
    b.toControlStorage(0x2000, 8, 128);
    b.iol(0x8, 0x00);
    b.command({0x46, 0x00, 0x01, 0x00, 0x01, 0x02, 0x02, 0x1B, 0xFF});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    CHECK(b.channel.cs[0x2000] == static_cast<uint16_t>(pattern(1, 0, 1, 0) << 8 | pattern(1, 0, 1, 1)));
}

TEST_CASE("diskette: a write in step after one-block moves repeats the moved bytes over every sector")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(false));
    b.ready();
    b.seek(1);
    // Two one-block moves of different patterns under IOL 9 0E, then one
    // write of three 512-byte sectors from the buffer.
    for (int i = 0; i < 64; ++i) {
        b.channel.cs[0x3000 + i] = 0x1111;
        b.channel.cs[0x3040 + i] = 0x2222;
    }
    b.toControlStorage(0x3000, 2, 128);
    b.iocl(0xC, 0x06);
    b.iol(0x9, 0x0E);
    b.iol(0x8, 0x40);
    b.iol(0x8, 0x40);
    const uint16_t address = b.channel.lsrs[0x34];
    b.iol(0x0, 11);   // twelve blocks
    b.iol(0x1, 0x7F);
    b.iol(0x9, 0x46);
    b.iol(0x8, 0x20);
    b.put(0x6, 0x80);
    b.command({0x45, 0x00, 0x01, 0x00, 0x04, 0x02, 0x06, 0x1B, 0xFF});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    CHECK(b.channel.lsrs[0x34] == address);
    for (int r = 4; r <= 6; ++r) {
        CAPTURE(r);
        std::vector<uint8_t> rec;
        REQUIRE(b.drive.medium()->readRecord(1, 0, r, rec));
        for (int i = 0; i < 512; ++i) REQUIRE(rec[static_cast<std::size_t>(i)] == ((i / 128) % 2 == 0 ? 0x11 : 0x22));
    }
    // An ordinary write (IOL 9 06, IOL 8 00) takes its data from storage.
    b.toControlStorage(0x3000, 4, 128);
    b.iocl(0xC, 0x06);
    b.iol(0x9, 0x06);
    b.iol(0x8, 0x00);
    b.put(0x6, 0x80);
    b.command({0x45, 0x00, 0x01, 0x00, 0x07, 0x02, 0x07, 0x1B, 0xFF});
    b.wait(2 * FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    CHECK(b.channel.lsrs[0x34] == 0x3100);
}

TEST_CASE("diskette: a write reaches the image; in the diagnostic wrap format, write and read never touch it")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(false));
    b.ready();
    b.seek(1);
    // A write of record 3, head 0, from control storage.
    for (int i = 0; i < 256; ++i) b.channel.cs[0x3000 + i] = static_cast<uint16_t>(0xC100 + i);
    b.toControlStorage(0x3000, 4, 128);
    b.put(0x6, 0x80);
    b.command({0x45, 0x00, 0x01, 0x00, 0x03, 0x02, 0x03, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    b.drive.medium()->sync();
    {
        std::vector<uint8_t> rec;
        REQUIRE(b.drive.medium()->readRecord(1, 0, 3, rec));
        CHECK(rec[0] == 0xC1);
        CHECK(rec[1] == 0x00);
        CHECK(rec[511] == 0xFF);
    }
    const std::vector<uint8_t> before = d.bytes();
    const uint32_t requests = b.drive.requests();

    // The wrap (CA 80): a format of the cylinder the head is on with IDs of
    // the test's own, a write of one 128-byte sector, a read back.
    b.put(0xA, 0x90);
    b.channel.cs[0x4000] = 0x3C00;   // C 3C, H 00
    b.channel.cs[0x4001] = 0x0100;   // R 01, N 00: the first ID, R counting up
    b.toControlStorage(0x4000, 1, 4);
    b.put(0x6, 0x80);
    b.command({0x0D, 0x00, 0x00, 0x1A, 0x1B, 0xE5});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x3C, 0x00, 0x1A, 0x00});
    for (int i = 0; i < 64; ++i) b.channel.cs[0x5000 + i] = static_cast<uint16_t>(0x0101 * i);
    b.toControlStorage(0x5000, 1, 128);
    b.put(0x6, 0x80);
    b.command({0x06, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x1A, 0x07, 0x80});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    b.toControlStorage(0x6000, 1, 128);
    b.command({0x06, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x1A, 0x07, 0x80});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    for (int i = 0; i < 64; ++i) CHECK(b.channel.cs[0x6000 + i] == b.channel.cs[0x5000 + i]);
    b.drive.medium()->sync();
    CHECK(d.bytes() == before);
    CHECK(b.drive.requests() == requests);
    // Out of the wrap the diskette's own cylinder 1 is there again.
    b.put(0xA, 0x10);
    b.toControlStorage(0x7000, 4, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x03, 0x02, 0x03, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[0] == 0x00);
    CHECK(b.channel.cs[0x7000] == 0xC100);
}

TEST_CASE("dlc 6: a C4 write clears the head-wear counter; C7 and C8 otherwise keep what is written")
{
    Bench b;
    b.drive.insert(TestDiskette().open(true));
    // Written with the wrap off, and across a CA 80 edge, C7 / C8 keep it.
    b.put(0x7, 0x33);
    b.put(0x8, 0x22);
    b.put(0xA, 0x90);
    b.put(0xA, 0x20);
    CHECK(b.get(0x7) == 0x33);
    CHECK(b.get(0x8) == 0x22);
    // Pulses in the wrap count it up from there.
    b.put(0xA, 0x80);
    for (int i = 0; i < 6; ++i) {
        b.put(0xA, 0xA0);
        b.put(0xA, 0x80);
    }
    CHECK(b.get(0x7) == 0x39);
    // A C4 write clears the count (C8's high bits stay); pulses out of the
    // wrap leave it at zero, in the wrap they count from one.
    b.put(0x4, 0x00);
    CHECK(b.get(0x7) == 0x00);
    CHECK(b.get(0x8) == 0x20);
    b.put(0xA, 0x10);
    for (int i = 0; i < 5; ++i) {
        b.put(0xA, 0x30);
        b.put(0xA, 0x10);
    }
    CHECK(b.get(0x7) == 0x00);
    b.put(0x4, 0x10);
    b.put(0xA, 0x80);
    b.put(0xA, 0xA0);
    b.put(0xA, 0x80);
    CHECK(b.get(0x7) == 0x01);
}

TEST_CASE("dlc 6: diagnostic index pulses step the wear counter and time the speed check")
{
    Bench b;
    b.drive.insert(TestDiskette().open(true));
    auto pulse = [&] {
        b.put(0xA, 0xA0);
        b.put(0xA, 0x80);
    };
    // Without the wrap a pulse does nothing.
    b.put(0xA, 0x20);
    b.put(0xA, 0x00);
    CHECK(b.get(0x7) == 0x00);
    pulse();
    for (int i = 0; i < 3; ++i) {
        b.wait(Dlc6Diskette::kIndexPeriodTenthNanos);
        pulse();
    }
    CHECK(b.get(0x7) == 0x04);
    CHECK(b.get(0x4) == 0x08);   // at speed, neither fast nor slow
    b.put(0x4, 0x00);
    pulse();
    b.wait(Dlc6Diskette::kIndexPeriodTenthNanos * 96 / 100);
    pulse();
    CHECK(b.get(0x4) == 0x02);   // fast
    b.put(0x4, 0x00);
    pulse();
    b.wait(Dlc6Diskette::kIndexPeriodTenthNanos * 104 / 100);
    pulse();
    CHECK(b.get(0x4) == 0x04);   // slow
    // Out of the wrap, at speed is the drive turning with a diskette in.
    b.put(0x4, 0x00);
    b.put(0xA, 0x10);
    CHECK(b.get(0x4) == 0x08);
    b.put(0xA, 0x00);
    CHECK(b.get(0x4) == 0x00);
}

TEST_CASE("dlc 6: a diskette change shows as slow until C4 is written")
{
    Bench b;
    // A diskette put in while the drive is off is no change to report.
    b.drive.insert(TestDiskette().open(true));
    b.put(0xA, 0x10);
    CHECK(b.get(0x4) == 0x08);
    SUBCASE("out and in with nothing between")
    {
        b.drive.eject();
        b.drive.insert(TestDiskette().open(true));
    }
    SUBCASE("one diskette for another")
    {
        b.drive.insert(TestDiskette().open(true));
    }
    SUBCASE("an empty drive reads slow even after a write")
    {
        b.drive.eject();
        CHECK(b.get(0x4) == 0x04);
        b.put(0x4, 0x00);
        CHECK(b.get(0x4) == 0x04);
        b.drive.insert(TestDiskette().open(true));
    }
    CHECK(b.get(0x4) == 0x04);
    CHECK(b.get(0x4) == 0x04);   // a read keeps it
    b.put(0x4, 0x00);
    CHECK(b.get(0x4) == 0x08);
}

TEST_CASE("dlc 6: a checkpoint keeps a diskette change the CSP has not seen")
{
    Bench a;
    a.drive.insert(TestDiskette().open(true));
    a.put(0xA, 0x10);
    a.drive.eject();
    a.drive.insert(TestDiskette().open(true));
    CspArchive out;
    a.card->checkpoint(out);

    Bench b;
    b.drive.insert(TestDiskette().open(true));
    CspArchive in(out.bytes());
    b.card->checkpoint(in);
    CHECK(in.atEnd());
    CHECK(b.get(0x4) == 0x04);
    b.put(0x4, 0x00);
    CHECK(b.get(0x4) == 0x08);
}

TEST_CASE("dlc 6: restoring a checkpoint is no diskette change")
{
    Bench a;
    a.drive.insert(TestDiskette().open(true));
    a.put(0xA, 0x10);
    CHECK(a.get(0x4) == 0x08);
    CspArchive out;
    a.card->checkpoint(out);

    // The restore puts the diskette in a drive that may turn already, and
    // the change is not a new one afterwards.
    Bench b;
    b.drive.insert(TestDiskette().open(true));
    b.put(0xA, 0x10);
    b.drive.eject();
    b.drive.insert(TestDiskette().open(true));
    CspArchive in(out.bytes());
    b.card->checkpoint(in);
    CHECK(b.get(0x4) == 0x08);
    b.drive.eject();
    b.drive.insert(TestDiskette().open(true));
    CHECK(b.get(0x4) == 0x04);
}

// ---- the configured machine ----------------------------------------------------

namespace {

// A 5362 with csp_type microcode, its ROS a few words of our own.
struct MicrocodeMachine {
    fs::path dir;
    configuration::EmulatorConfig cfg;
    std::unique_ptr<machine::Machine> machine;

    MicrocodeMachine(const std::vector<uint16_t>& program, const std::string& diskette, bool fromDiskette,
                     const std::string& attachments = "default")
    {
        dir = fs::temp_directory_path() /
              ("sim36-dsa-machine-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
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
        cfg.volumePath = volume.string();
        cfg.volumeOverlay = true;
        cfg.volumeReadOnly = true;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.firmwarePaths["5362"] = ros.string();
        cfg.diskettePath = diskette;
        cfg.disketteReadOnly = true;
        if (fromDiskette) cfg.iplSourceName = "diskette";
        cfg.cspAttachments = attachments;
        machine = std::make_unique<machine::Machine>(cfg);
        machine->reset();
    }
    ~MicrocodeMachine()
    {
        machine.reset();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    MicrocodeMachine(const MicrocodeMachine&) = delete;
    MicrocodeMachine& operator=(const MicrocodeMachine&) = delete;

    MicrocodeControlProcessor& csp() { return *dynamic_cast<MicrocodeControlProcessor*>(&machine->controlProcessor()); }
};

// LI r0.low,B0; LI r1.low,C9; IOCL 0,r1.low; IOCS 1,r2.low; ST r2,[10]; B 005.
const std::vector<uint16_t> kReadPhases = {0xA0B0, 0xA1C9, 0xB081, 0xB1C2, 0xEA10, 0x0005};

}  // namespace

TEST_CASE("dsa machine: csp-attachments none empties the channel; by default the CSP reaches the card at B0")
{
    {
        MicrocodeMachine mm(kReadPhases, "", false, "none");
        CHECK(mm.csp().channel().attachments().empty());
        CHECK(mm.csp().panel().iplStatusByte() == 0x00);
        mm.csp().run(5);
        // No card answers B0: channel error byte 40.
        CHECK((mm.csp().state().channelErrorByte & 0x40) == 0x40);
    }
    {
        // The standard set without a diskette: B0 (its drive empty) and C0.
        MicrocodeMachine mm(kReadPhases, "", false);
        REQUIRE(mm.csp().channel().attachments().size() == 2);
        CHECK(mm.csp().channel().attachments()[0]->answers(0xB0));
        CHECK(mm.csp().channel().attachments()[1]->answers(0xC0));
        mm.csp().run(5);
        CHECK(mm.csp().state().channelErrorByte == 0x00);
    }
    {
        // The line card is there only when asked for.
        MicrocodeMachine mm(kReadPhases, "", false, "slca-e");
        REQUIRE(mm.csp().channel().attachments().size() == 3);
        CHECK(mm.csp().channel().attachments()[2]->answers(0x40));
        CHECK(mm.csp().channel().attachments()[2]->ioSense(0x40, 1) == 0x30);
        // Real time only with a link behind the open line.
        auto* card = dynamic_cast<LineCard*>(mm.csp().channel().attachments()[2].get());
        REQUIRE(card != nullptr);
        CHECK_FALSE(mm.machine->runsInRealTime());
        card->ioControlLoad(0x40, 0xB, 0x80);   // data terminal ready
        CHECK_FALSE(mm.machine->runsInRealTime());
        card->ioControlLoad(0x40, 0xB, 0x00);
        card->line()->setFarEnd(
            std::make_unique<devices::SdlcLineStation>(std::make_unique<devices::FakeCommLink>("test link")));
        CHECK_FALSE(mm.machine->runsInRealTime());
        card->ioControlLoad(0x40, 0xB, 0x80);
        CHECK(mm.machine->runsInRealTime());
        card->ioControlLoad(0x40, 0xB, 0x00);
        CHECK_FALSE(mm.machine->runsInRealTime());
    }
    TestDiskette d;
    MicrocodeMachine mm(kReadPhases, d.path.string(), true);
    REQUIRE(mm.csp().channel().attachments().size() == 2);
    CHECK(mm.csp().channel().attachments()[0]->answers(0xB0));
    CHECK(mm.csp().panel().iplStatusByte() == 0x20);
    mm.csp().run(5);
    CHECK(mm.csp().state().channelErrorByte == 0x00);
    // The stepper phase at cylinder 0 in word 0010's low byte.
    CHECK((mm.csp().controlStore().word(0x0010) & 0xFF) == 0x08);
    // A power-on brings the card up again, still there.
    mm.machine->reset();
    CHECK(mm.csp().channel().attachments().size() == 2);
}

TEST_CASE("dsa machine: a diskette changed between two runs is noticed at the next run's first instruction")
{
    // B 000: no I/O, so the card is not asked within a run.
    MicrocodeMachine mm({0x0000}, "", false);
    Channel& channel = mm.csp().channel();
    const auto get = [&](uint8_t reg) {
        channel.ioControlLoad(0xB0, 0x0, static_cast<uint8_t>(0xC0 | reg));
        return channel.ioControlSense(0xB0, 0x1);
    };
    mm.machine->media().diskette.insert(TestDiskette().open(true));
    channel.ioControlLoad(0xB0, 0x0, 0xCA);
    channel.ioControlLoad(0xB0, 0x1, 0x10);   // the drive turns
    channel.ioControlLoad(0xB0, 0x0, 0xC4);
    mm.csp().run(50);
    CHECK(get(0x4) == 0x08);
    mm.csp().run(50);
    REQUIRE(channel.nextDue() != CspAttachment::kNever);   // the coupler's
    mm.machine->media().diskette.eject();
    mm.machine->media().diskette.insert(TestDiskette().open(true));
    mm.csp().run(1);
    CHECK(get(0x4) == 0x04);
}

TEST_CASE("dsa: the attachment is due at its time-out and at the end of the diskette's command")
{
    Bench b;
    b.ready();
    CHECK(b.dsa.nextDue() == CspAttachment::kNever);
    b.iocl(0xA, 0x01);   // the time-out timer
    const uint64_t timeout = b.channel.time + DataStorageAttachment::kTimeoutTenthNanos;
    CHECK(b.dsa.nextDue() == timeout);
    b.command({0x4A, 0x00});   // read ID: the whole turn
    const uint64_t end = b.dsa.nextDue();
    REQUIRE(end > b.channel.time);
    REQUIRE(end < timeout);
    b.wait(end - b.channel.time - 1);
    CHECK(b.dsa.nextDue() == end);
    b.wait(1);
    CHECK(b.dsa.nextDue() == timeout);
    b.wait(timeout - b.channel.time);
    CHECK((b.iocs(0xB) & 0x80) != 0);
    CHECK(b.dsa.nextDue() == CspAttachment::kNever);
}

TEST_CASE("dlc 6: a C2 read after a status read that shows a result byte takes it without a strobe")
{
    Bench b;
    b.put(0x5, 0x04);
    b.put(0x5, 0x80);
    b.command({0x08});
    std::vector<uint8_t> r;
    while ((b.get(0x1) & 0xC0) == 0xC0) r.push_back(b.get(0x2));
    CHECK(r == std::vector<uint8_t>{0xC0, 0x00});
    // Without a status read first, C2 reads the latch again.
    CHECK(b.get(0x2) == 0x00);
    CHECK(b.get(0x1) == 0x80);
}

// The DPC parity check (IOCS B 20) as two short CSP programs see it.  Both
// start with IOCL 6 08, the check's reset, then select a device register and
// read it.  Device 0 has nothing behind it on the 5362's card, so its read
// has bad parity; device 6 is the diskette card, whose read is good.  The
// ROS's own test is the first kind, the diagnostic diskette's supervisor
// runs the second and must not see the check (section 18.1).
//   LI r0.low,B0; LI r1.low,08; IOCL 6,r1.low; LI r1.low,<select>;
//   IOCL 0,r1.low; IOCS 1,r2.low; IOCS B,r2.low; ST r2,[10]; B 008.
std::vector<uint16_t> parityProgram(uint8_t select)
{
    return {0xA0B0, 0xA108, 0xB681, static_cast<uint16_t>(0xA100 | select), 0xB081, 0xB1C2, 0xBBC2, 0xEA10, 0x0008};
}

TEST_CASE("dsa machine: a register read of an empty device number sets the DPC parity check, the diskette card's does not")
{
    {
        MicrocodeMachine mm(parityProgram(0x00), "", false);
        mm.csp().run(8);
        CHECK(mm.csp().state().channelErrorByte == 0x00);
        CHECK((mm.csp().controlStore().word(0x0010) & 0x20) == 0x20);
    }
    {
        MicrocodeMachine mm(parityProgram(0xC4), "", false);
        mm.csp().run(8);
        CHECK(mm.csp().state().channelErrorByte == 0x00);
        CHECK((mm.csp().controlStore().word(0x0010) & 0x20) == 0x00);
    }
    {
        // A check left from an earlier read: IOCL 6 08 resets it before the
        // diskette card's read, which sets none of its own.
        std::vector<uint16_t> p = {0xA0B0, 0xA100, 0xB081, 0xB1C2};   // select 00, IOCS 1
        for (uint16_t w : parityProgram(0xC4)) p.push_back(w);
        p.back() = 0x000C;   // B 00C: the copy starts at word 4
        MicrocodeMachine mm(p, "", false);
        mm.csp().run(12);
        CHECK((mm.csp().controlStore().word(0x0010) & 0x20) == 0x00);
    }
}

// ---- the end of a multi-sector command and the block counter -------------------

TEST_CASE("diskette: a multi-sector read ends on terminal count or at EOT as the uPD765 does")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    const uint64_t turn = FloppyController::kRevolutionTenthNanos;
    // Terminal count before EOT: the result names the next sector.
    b.toControlStorage(0x1000, 8, 128);   // two sectors: R13 and R14
    b.command({0x46, 0x00, 0x01, 0x00, 0x0D, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x00, 0x0F, 0x02});
    // Terminal count on R = EOT: the next cylinder's R1, side kept.
    b.toControlStorage(0x1000, 8, 128);
    b.command({0x46, 0x04, 0x01, 0x01, 0x0E, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x04, 0x00, 0x00, 0x02, 0x01, 0x01, 0x02});
    // EOT with transfer left: ST0 abnormal, ST1 end of cylinder, R = EOT,
    // and only the track's sectors moved.
    b.toControlStorage(0x2000, 16, 128);   // room for four sectors
    b.command({0x46, 0x00, 0x01, 0x00, 0x0E, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x40, 0x80, 0x00, 0x01, 0x00, 0x0F, 0x02});
    CHECK(b.channel.lsrs[0x34] == 0x2200);
    CHECK(b.channel.cs[0x2100] == static_cast<uint16_t>(pattern(1, 0, 15, 0) << 8 | pattern(1, 0, 15, 1)));
    // Multitrack from side 0's R15 with room for two: side 1's R1 follows,
    // and terminal count there names side 1's R2.
    b.toControlStorage(0x3000, 8, 128);
    b.command({0xC6, 0x00, 0x01, 0x00, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x04, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02});
    CHECK(b.channel.cs[0x3100] == static_cast<uint16_t>(pattern(1, 1, 1, 0) << 8 | pattern(1, 1, 1, 1)));
    // Multitrack with terminal count on side 0's last sector: side 1's R1.
    b.toControlStorage(0x3000, 4, 128);
    b.command({0xC6, 0x00, 0x01, 0x00, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x02});
    // Multitrack ending on side 1's last sector: the next cylinder, side 0.
    b.toControlStorage(0x3000, 4, 128);
    b.command({0xC6, 0x04, 0x01, 0x01, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(turn);
    CHECK(b.result() == std::vector<uint8_t>{0x04, 0x00, 0x00, 0x02, 0x00, 0x01, 0x02});
}

TEST_CASE("diskette: a read issued just after the last one ends catches the next sector")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    const uint64_t slot = FloppyController::kRevolutionTenthNanos / 15;
    // R3 from the index: it has passed at 2 slots + 0.8 of one.
    b.toControlStorage(0x1000, 4, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x03, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(2 * slot + FloppyController::sectorPassing(slot));
    REQUIRE(b.result()[5] == 0x04);
    // Half a millisecond later R4 has not started yet: 0.2 of a slot (about
    // 2.2 ms) of gap remains, and R4 ends 0.8 of a slot after it starts.
    b.wait(5'000'000);
    const uint64_t issued = b.channel.time;
    b.toControlStorage(0x1000, 4, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x04, 0x02, 0x0F, 0x1B, 0xFF});
    const uint64_t due = 3 * slot + FloppyController::sectorPassing(slot);
    b.wait(due - issued - 1);
    CHECK((b.get(0x4) & 0x01) == 0);
    b.wait(1);
    CHECK((b.get(0x4) & 0x01) == 0x01);
    CHECK(b.result() == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x00, 0x05, 0x02});
}

TEST_CASE("dsa: IOS 0 is the block counter: IOL 0 loads it, a device's 128-byte blocks count it down to FF")
{
    TestDiskette d;
    Bench b;
    b.drive.insert(d.open(true));
    b.ready();
    b.seek(1);
    // Eight blocks for two sectors: both move, the counter is used up.
    b.toControlStorage(0x1000, 8, 128);
    CHECK(b.ios(0x0) == 0x07);
    b.command({0x46, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    b.result();
    CHECK(b.ios(0x0) == 0xFF);
    CHECK(b.ios(0x3) == 0x07);   // IOS 3 stays IOL 0's low bits
    // Twelve blocks, but the read of R15 stops at EOT after one sector:
    // four blocks counted down from 0B leave 07.
    b.toControlStorage(0x1000, 12, 128);
    b.command({0x46, 0x00, 0x01, 0x00, 0x0F, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    CHECK(b.result()[1] == 0x80);
    CHECK(b.ios(0x0) == 0x07);   // 80 x (07 + 1) = 1024 bytes not moved
    // IOL 0 reloads it; the buffer move does not count.
    b.iol(0x0, 0x01);
    CHECK(b.ios(0x0) == 0x01);
    b.iol(0x1, 0x7F);
    b.iocl(0xB, 0x01);
    b.iol(0x8, 0x40);
    CHECK(b.ios(0x0) == 0x01);
    // A part block counts as a block: 300 bytes of a 512-byte sector.
    b.toControlStorage(0x1000, 3, 100);
    b.command({0x46, 0x00, 0x01, 0x00, 0x05, 0x02, 0x0F, 0x1B, 0xFF});
    b.wait(FloppyController::kRevolutionTenthNanos);
    b.result();
    CHECK(b.ios(0x0) == static_cast<uint8_t>(0x02 - 3));
}

TEST_CASE("dsa: IOCS B bits 03 read the buffer in use: 01 before any IOCL B, 02 once buffer 2 is selected (W-8)")
{
    Bench b;
    CHECK((b.iocs(0xB) & 0x03) == 0x01);   // nothing selected since power-on: buffer 1
    b.iocl(0xC, 0x04);
    CHECK((b.iocs(0xB) & 0x07) == 0x05);
    b.iocl(0xC, 0x00);
    b.iocl(0xB, 0x02);
    CHECK((b.iocs(0xB) & 0x03) == 0x02);
    b.iocl(0xB, 0x01);
    CHECK((b.iocs(0xB) & 0x03) == 0x01);
    b.iocl(0xB, 0x00);
    CHECK((b.iocs(0xB) & 0x03) == 0x01);
}
