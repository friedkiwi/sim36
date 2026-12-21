// Communications lines: the machine configuration, the power-on UDT record
// that describes a line to SSP, the IPL's walk of it, and the decoded SVC 44
// trace.  Every expected byte below is the field model's own (see
// GuestLowStorage::commLineRecord), not a copy of any volume.
#include <doctest/doctest.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Machine/MachineState.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestHeap.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"

using namespace sim36;
using processors::controlstorage::As36ControlStorageProcessor;
using processors::controlstorage::GuestLowStorage;

namespace {

// A zeroed volume in the test's working directory (the build tree), not in
// a shared temporary directory.
struct BlankVolume {
    std::filesystem::path path;

    explicit BlankVolume(int sectors)
        : path(std::filesystem::current_path() /
               fmt::format("sim36-comm-{}.img", reinterpret_cast<std::uintptr_t>(this)))
    {
        std::vector<uint8_t> bytes(static_cast<std::size_t>(sectors) * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    BlankVolume(const BlankVolume&) = delete;
    BlankVolume& operator=(const BlankVolume&) = delete;
    ~BlankVolume() { std::filesystem::remove(path); }
};

// The offset of the first record with this device id, or -1.
int findRecord(const std::vector<uint8_t>& udt, uint8_t id, int unit = -1)
{
    std::size_t off = 0;
    while (off + 11 <= udt.size() && udt[off] != 0) {
        if (udt[off] == id && (unit < 0 || udt[off + 4] == unit)) return static_cast<int>(off);
        off += 11u + udt[off + 8] + udt[off + 9] + udt[off + 10];
    }
    return -1;
}

std::vector<uint8_t> udtFromDisk(storage::DiskBackend& disk, int base)
{
    std::vector<uint8_t> udt;
    for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++) {
        std::vector<uint8_t> sector;
        REQUIRE(disk.readSector(base + i, sector));
        udt.insert(udt.end(), sector.begin(), sector.end());
    }
    return udt;
}

// A record for the walk with the given device id, unit and configure area.
std::vector<uint8_t> walkRecord(uint8_t id, uint8_t unit, std::vector<uint8_t> configure)
{
    std::vector<uint8_t> r = {id, 0xFF, 0xFF, 0x01, unit, 0, 0, 0, 0, static_cast<uint8_t>(configure.size()), 0};
    r.insert(r.end(), configure.begin(), configure.end());
    return r;
}

}  // namespace

TEST_CASE("comm line: the UDT record is built field by field from the UDT entry build's model")
{
    std::vector<uint8_t> r = GuestLowStorage::commLineRecord(1);
    REQUIRE(r.size() == 37);
    CHECK(r[0] == 0x82);            // device id, in the IPL's comm range 80..82
    CHECK(r[1] == 0xFF);            // class
    CHECK(r[2] == 0x40);            // (line + 3) * 16
    CHECK(r[3] == 0x01);            // interface EC keeps the template's 01
    CHECK(r[4] == 0x01);            // unit address = S/36 line
    CHECK(r[5] == 0x00);
    CHECK(r[6] == 0x00);
    CHECK(r[7] == 0x00);
    CHECK(r[8] == 1);               // customize length
    CHECK(r[9] == 5);               // configure length
    CHECK(r[10] == 20);             // name length; 11 + 1 + 5 + 20 = 37
    CHECK(r[11] == 0x68);           // customize[0]
    CHECK(r[12] == 0x01);           // configure[0]
    CHECK(r[13] == 0x4A);           // configure[1]
    CHECK(r[14] == GuestLowStorage::kCommInterfaceEia232);
    CHECK(r[15] == 0x00);           // domestic, device code 0
    CHECK(r[16] == 0x15);           // configure[4]
    std::string name = storage::Ebcdic::toAscii(r, 17, 20);
    CHECK(name == "2609 COMM CMN01     ");

    std::vector<uint8_t> line8 = GuestLowStorage::commLineRecord(8);
    CHECK(line8[2] == 0xB0);
    CHECK(line8[4] == 0x08);
    CHECK(storage::Ebcdic::toAscii(line8, 27, 5) == "CMN08");
}

TEST_CASE("comm line: the default power-on UDT has no line, a configured one adds exactly its record")
{
    const std::vector<uint8_t> none = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D);
    CHECK(GuestLowStorage::synthesizeUnitDefinitionTable(0x8D, {}) == none);
    CHECK(GuestLowStorage::commLinesDeclared(none).empty());

    const std::vector<uint8_t> one = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D, {1});
    REQUIRE(one.size() == none.size());
    CHECK(GuestLowStorage::commLinesDeclared(one) == std::vector<int>{1});
    const int at = findRecord(one, 0x82, 1);
    CHECK(at == 65);                // straight after the 65-byte system entry
    const std::vector<uint8_t> record = GuestLowStorage::commLineRecord(1);
    CHECK(std::equal(record.begin(), record.end(), one.begin() + at));
    // Remove it again and the line-free table is what is left.
    CHECK(GuestLowStorage::withoutCommLines(one) == none);

    // Eight lines still fit the four persisted sectors, terminator included.
    const std::vector<uint8_t> eight = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D, {1, 2, 3, 4, 5, 6, 7, 8});
    CHECK(GuestLowStorage::commLinesDeclared(eight) == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});
    std::size_t end = 0;
    while (eight[end] != 0) end += 11u + eight[end + 8] + eight[end + 9] + eight[end + 10];
    CHECK(end < static_cast<std::size_t>(GuestLowStorage::kUdtPersistedBytes));
}

TEST_CASE("comm line: the IPL's walk files the configured line in low storage")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D, {1, 2});
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()));
    // configure[0..4] into the per-unit slot 086B + 5n.
    for (int line : {1, 2})
        for (int i = 0; i < 5; i++)
            CHECK(m.readByte(0x086B + 5 * line + i) == GuestLowStorage::commLineRecord(line)[12 + i]);
    // The unit bits, 80 for line 1 and 40 for line 2, in 0820..0822 ...
    CHECK(m.readByte(0x0820) == 0xC0);
    CHECK(m.readByte(0x0821) == 0xC0);
    CHECK(m.readByte(0x0822) == 0xC0);
    // ... and, for interface code EC, in 086F.
    CHECK(m.readByte(0x086F) == 0xC0);
    CHECK(m.readByte(0x086E) == 0x00);
    CHECK(m.readByte(0x08AF) == 0x00);

    // The line-free table touches none of them.
    machine::MachineState bare(1024 * 1024);
    const std::vector<uint8_t> none = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D);
    GuestLowStorage::walkUnitDefinitionTable(bare, trace, none.data(), static_cast<int>(none.size()));
    for (int a = 0x0820; a <= 0x0822; a++) CHECK(bare.readByte(a) == 0x00);
    for (int a = 0x086B; a <= 0x087F; a++) CHECK(bare.readByte(a) == 0x00);
}

TEST_CASE("comm line: the walk's interface-code arms and its unit-bit table")
{
    monitor::Tracer trace;
    auto walk = [&trace](std::vector<uint8_t> udt) {
        machine::MachineState m(1024 * 1024);
        udt.resize(4096, 0);
        GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()));
        return m;
    };

    // Unit 5 is the high nibble of 086E: 08 shifted left four.
    machine::MachineState u5 = walk(walkRecord(0x80, 5, {0x00, 0x00, 0xEC, 0x00, 0x00}));
    CHECK(u5.readByte(0x0820) == 0x08);
    CHECK(u5.readByte(0x086E) == 0x80);
    CHECK(u5.readByte(0x086F) == 0x00);

    // Interface 21 files the bit and the bit shifted right four, and with
    // configure[0] bit 02 sets 08AF bit 02.
    machine::MachineState x21 = walk(walkRecord(0x81, 2, {0x02, 0x00, 0x21, 0x00, 0x00}));
    CHECK(x21.readByte(0x086F) == 0x44);
    CHECK(x21.readByte(0x08AF) == 0x02);

    // Interface AC files only the shifted bit; an unknown code files none.
    machine::MachineState ac = walk(walkRecord(0x82, 1, {0x00, 0x00, 0xAC, 0x00, 0x00}));
    CHECK(ac.readByte(0x086F) == 0x08);
    machine::MachineState other = walk(walkRecord(0x82, 1, {0x00, 0x00, 0x99, 0x00, 0x00}));
    CHECK(other.readByte(0x086F) == 0x00);
    CHECK(other.readByte(0x0820) == 0x80);

    // A unit with no entry in the table (0, or above 8) has no bit.
    machine::MachineState u9 = walk(walkRecord(0x82, 9, {0x00, 0x00, 0xEC, 0x00, 0x00}));
    CHECK(u9.readByte(0x0820) == 0x00);

    // The LAN arm uses the same table for its units 1 and 2.
    machine::MachineState lan = walk(walkRecord(0x75, 1, {0x01, 0x00, 0x75, 0x00, 0x00}));
    CHECK(lan.readByte(0x086B) == 0x80);
    CHECK(lan.readByte(0x08B0) == (0x04 | 0x08));
}

TEST_CASE("comm line: replacing a volume table's lines keeps every other record")
{
    // A volume table of its own shape: a system entry, two lines, a disk.
    std::vector<uint8_t> system = {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 1, 0, 0, 0x55};
    std::vector<uint8_t> disk = walkRecord(0xA7, 1, {0x00, 0x00, 0x00});
    std::vector<uint8_t> udt = system;
    for (int line : {2, 1}) {
        std::vector<uint8_t> r = walkRecord(0x82, static_cast<uint8_t>(line), {0x01, 0x02, 0xEC, 0x00, 0x00});
        udt.insert(udt.end(), r.begin(), r.end());
    }
    udt.insert(udt.end(), disk.begin(), disk.end());
    udt.resize(4096, 0);
    CHECK(GuestLowStorage::commLinesDeclared(udt) == std::vector<int>{2, 1});

    std::vector<uint8_t> replaced = GuestLowStorage::replaceCommLines(udt, {3});
    REQUIRE(replaced.size() == udt.size());
    CHECK(GuestLowStorage::commLinesDeclared(replaced) == std::vector<int>{3});
    CHECK(std::equal(system.begin(), system.end(), replaced.begin()));
    const std::vector<uint8_t> line3 = GuestLowStorage::commLineRecord(3);
    CHECK(std::equal(line3.begin(), line3.end(), replaced.begin() + static_cast<std::ptrdiff_t>(system.size())));
    CHECK(std::equal(disk.begin(), disk.end(),
                     replaced.begin() + static_cast<std::ptrdiff_t>(system.size() + line3.size())));
    CHECK(replaced[system.size() + line3.size() + disk.size()] == 0x00);
    CHECK(GuestLowStorage::withoutCommLines(replaced) == GuestLowStorage::withoutCommLines(udt));
}

TEST_CASE("comm line: power-on persists the configured lines and refreshes its own table when they change")
{
    BlankVolume volume(9000);
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);

    configuration::EmulatorConfig config;
    configuration::CommLineConfig line;
    line.line = 1;
    config.setCommLine(line);
    {
        devices::DeviceSet devices(state, disk, trace);
        As36ControlStorageProcessor csp(state, config, devices, disk, trace);
        csp.bringUpControlProcessor();
        csp.iplMainProcessor();
    }
    const std::vector<uint8_t> primary = udtFromDisk(disk, As36ControlStorageProcessor::kUdtSector);
    CHECK(GuestLowStorage::commLinesDeclared(primary) == std::vector<int>{1});
    CHECK(udtFromDisk(disk, As36ControlStorageProcessor::kUdtMirrorSector) == primary);
    CHECK(state.readByte(0x0820) == 0x80);
    CHECK(state.readByte(0x086F) == 0x80);

    // Next power-on with the line removed: the table is still recognised as
    // the emulator's and rebuilt without it.
    configuration::EmulatorConfig plain;
    plain.removeCommLine(1);
    machine::MachineState again(1024 * 1024);
    {
        devices::DeviceSet devices(again, disk, trace);
        As36ControlStorageProcessor csp(again, plain, devices, disk, trace);
        csp.bringUpControlProcessor();
        csp.iplMainProcessor();
    }
    const std::vector<uint8_t> after = udtFromDisk(disk, As36ControlStorageProcessor::kUdtSector);
    CHECK(GuestLowStorage::commLinesDeclared(after).empty());
    const std::vector<uint8_t> expected = GuestLowStorage::synthesizeUnitDefinitionTable(plain.systemCustomize1());
    CHECK(std::equal(after.begin(), after.end(), expected.begin()));
    CHECK(again.readByte(0x0820) == 0x00);
}

TEST_CASE("comm line: the configuration keeps lines in order and copies them")
{
    configuration::EmulatorConfig c;
    // Line 1 is there by default.
    REQUIRE(c.commLines.size() == 1);
    CHECK(c.commLines[0].line == 1);
    CHECK_FALSE(c.commLines[0].snusnu);
    CHECK(c.removeCommLine(1));
    CHECK(c.commLines.empty());
    configuration::CommLineConfig l;
    l.line = 3;
    c.setCommLine(l);
    l.line = 1;
    c.setCommLine(l);
    l.line = 3;
    l.snusnu = true;
    c.setCommLine(l);   // replaces line 3
    REQUIRE(c.commLines.size() == 2);
    CHECK(c.commLines[0].line == 1);
    CHECK(c.commLines[1].line == 3);
    CHECK(c.findCommLine(3)->snusnu);
    CHECK(c.findCommLine(2) == nullptr);

    configuration::EmulatorConfig copy = c;
    CHECK(copy.commLines.size() == 2);
    CHECK(copy.removeCommLine(1));
    CHECK_FALSE(copy.removeCommLine(1));
    CHECK(c.commLines.size() == 2);

    CHECK(configuration::CommLineConfig::isProtocol("SDLC"));
    CHECK_FALSE(configuration::CommLineConfig::isProtocol("bsc"));
    CHECK(monitor::CommandRegistry::commLineNumber("line1") == 1);
    CHECK(monitor::CommandRegistry::commLineNumber("LINE8") == 8);
    CHECK(monitor::CommandRegistry::commLineNumber("line9") == 0);
    CHECK(monitor::CommandRegistry::commLineNumber("line0") == 0);
    CHECK(monitor::CommandRegistry::commLineNumber("line10") == 0);
}

TEST_CASE("comm line: show devices and save config carry the lines")
{
    configuration::EmulatorConfig c;
    // The default line is shown; being the default, it is not replayed.
    CHECK(monitor::ConfigurationRenderer::renderDevices(c).find(
              "line1                  sdlc  2609 CMN01 EIA-232/V.24  nothing connected") != std::string::npos);
    CHECK(monitor::ConfigurationRenderer::renderReplay(c).find("set line1") == std::string::npos);
    CHECK(monitor::ConfigurationRenderer::renderReplay(c).find("set line1 none") == std::string::npos);
    c.removeCommLine(1);
    CHECK(monitor::ConfigurationRenderer::renderDevices(c).find("  (no lines)") != std::string::npos);
    CHECK(monitor::ConfigurationRenderer::renderReplay(c).find("set line1 none\n") != std::string::npos);

    configuration::CommLineConfig l;
    l.line = 2;
    c.setCommLine(l);
    const std::string devices = monitor::ConfigurationRenderer::renderDevices(c);
    CHECK(devices.find("line2                  sdlc  2609 CMN02 EIA-232/V.24  nothing connected") != std::string::npos);
    CHECK(monitor::ConfigurationRenderer::renderHuman(c, false).find(devices) != std::string::npos);
    CHECK(monitor::ConfigurationRenderer::renderReplay(c).find("set line1 none\nset line2 sdlc\n") !=
          std::string::npos);
}


TEST_CASE("comm line: system storage the line model frees goes back whole")
{
    // The line model frees a #CARW block or a read block with the length it
    // asked for; the heap carved more than that (19 -> 32, 620 -> 768), and
    // all of it must come back, or the free lists and the ownership journal
    // disagree and later assigns overlap a live block.
    BlankVolume volume(9000);
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    configuration::EmulatorConfig config;
    configuration::CommLineConfig line;
    line.line = 1;
    config.setCommLine(line);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);
    csp.bringUpControlProcessor();
    csp.iplMainProcessor();
    REQUIRE(csp.heap().valid());
    const devices::CommLineHost& host = devices.comm.host();
    REQUIRE(host.assignSystemStorage);
    REQUIRE(host.freeSystemStorage);

    for (int bytes : {devices::CommLines::kCarwBlockBytes, devices::CommLines::kReadBlockHeader + 512}) {
        CAPTURE(bytes);
        const int before = csp.heap().used();
        const int at = host.assignSystemStorage(bytes);
        REQUIRE(at != 0);
        CHECK(csp.heap().used() == before + processors::controlstorage::GuestHeap::roundedSize(bytes));
        host.freeSystemStorage(at, bytes);
        CHECK(csp.heap().used() == before);
        std::vector<std::string> failures;
        CHECK(csp.heap().checkInvariants(failures));
        CHECK(failures.empty());
    }
    CHECK(csp.heap().invariantFailures().empty());
}

TEST_CASE("svc44: the device set hands a read block back without a completion")
{
    BlankVolume volume(64);
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    devices.comm.configure({1});
    constexpr int requestBlock = 0x3800;
    auto issue = [&](int iob) {
        processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
        processors::controlstorage::SvcRequest request;
        request.r = 0x44;
        request.q = 0x01;
        request.requestBlock = requestBlock;
        return devices.deviceSvc(request);
    };
    const int is = 0x4100;
    state.writeHalf(is, devices::CommLines::kEyeRequest);
    state.writeByte(is + 7, 0x02);
    state.writeByte(is + 38, 0x01);
    state.writeByte(is + 42, 0x01);
    REQUIRE(issue(is));
    CHECK(devices.takeReleaseWithoutCompletion(is));
    CHECK_FALSE(devices.takeReleaseWithoutCompletion(is));
    CHECK(state.readByte(is + 6) == 0x00);

    // An enable of a line that is not open completes at once with 42.
    state.writeByte(is + 38, 0x10);
    REQUIRE(issue(is));
    CHECK_FALSE(devices.takeReleaseWithoutCompletion(is));
    CHECK(state.readByte(is + 39) == 0x42);
    CHECK(state.readByte(is + 6) == 0x40);
    CHECK_FALSE(devices.isPending(is));
}
