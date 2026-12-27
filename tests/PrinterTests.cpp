#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/VirtualPrinter.h"
#include "Devices/WorkStationIob.h"
#include "Host/PrinterPdf.h"
#include "Host/StationBackend.h"
#include "Host/Telnet5250Session.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Storage/DiskBackend.h"
#include "TempPath.h"

using namespace sim36;
using host::PrinterBackend;

namespace {

std::string text(const std::vector<uint8_t>& stream)
{
    return PrinterBackend::renderTextDataStream(stream.data(), 0, static_cast<int>(stream.size()));
}

std::vector<std::string> console(const std::vector<uint8_t>& stream)
{
    return PrinterBackend::renderConsoleDataStream(stream.data(), 0, static_cast<int>(stream.size()));
}

std::string slurp(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::filesystem::path scratch(const char* name, const void* key)
{
    return std::filesystem::temp_directory_path() /
           (std::string(name) + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(key)));
}

}  // namespace

// EBCDIC: A-E C1-C5, X E7, Y E8, Z E9, blank 40, underscore 6D.

TEST_CASE("SCS: CR returns to column 1 on the same line and overprints")
{
    // ABC, CR, "  X": the blanks leave A and B, X replaces C.
    CHECK(text({0xC1, 0xC2, 0xC3, 0x0D, 0x40, 0x40, 0xE7, 0x0D}) == "ABX\n");
    // Underscores never replace text; they fill blanks.
    CHECK(text({0xC1, 0x40, 0xC3, 0x0D, 0x6D, 0x6D, 0x6D}) == "A_C\n");
    // A carriage return alone prints no line.
    CHECK(text({0x0D, 0x0D}).empty());
}

TEST_CASE("SCS: NL is a new line at column 1, LF keeps the column")
{
    CHECK(text({0xC1, 0xC2, 0x15, 0xC3}) == "AB\nC\n");
    CHECK(text({0xC1, 0xC2, 0x25, 0xC3}) == "AB\n  C\n");
    CHECK(text({0xC1, 0x15, 0x15, 0xC2}) == "A\n\nB\n");
}

TEST_CASE("SCS: AHPP and RHPP move the print position")
{
    CHECK(text({0x34, 0xC0, 0x05, 0xE7}) == "    X\n");
    CHECK(text({0xC1, 0x34, 0xC8, 0x03, 0xC2}) == "A   B\n");
    // AHPP backwards overprints like a carriage return.
    CHECK(text({0xC1, 0xC2, 0xC3, 0x34, 0xC0, 0x02, 0xE9}) == "AZC\n");
}

TEST_CASE("SCS: RVPP advances lines and keeps the column")
{
    CHECK(text({0xC1, 0x34, 0x4C, 0x02, 0xC2}) == "A\n\n B\n");
}

TEST_CASE("SCS: AVPP down moves the paper; AVPP up ejects to the next page")
{
    CHECK(text({0x34, 0xC4, 0x03, 0xE7, 0x0D}) == "\n\nX\n");
    // Line 5, then line 2: line 2 is on the next form.
    CHECK(text({0x34, 0xC4, 0x05, 0xE7, 0x0D, 0x34, 0xC4, 0x02, 0xE8}) == "\n\n\n\nX\n\f\n\nY\n");
    // The current line is no movement at all.
    CHECK(text({0x34, 0xC4, 0x01, 0xC1, 0x0D, 0x34, 0xC4, 0x01, 0x40, 0xC2}) == "AB\n");
}

TEST_CASE("SCS: BS and HT")
{
    CHECK(text({0xC1, 0xC2, 0x05, 0xC3}) == "AB      C\n");
    CHECK(text({0xC1, 0x16, 0xC2}) == "B\n");
    CHECK(text({0xC1, 0xC2, 0x16, 0x6D}) == "AB\n");
    // Positioning far past any carriage neither grows the line without
    // bound nor prints there.
    std::vector<uint8_t> far;
    for (int n = 0; n < 2000; ++n) far.insert(far.end(), {0x34, 0xC8, 0xFF});
    far.push_back(0xC1);
    CHECK(text(far).empty());
}

TEST_CASE("SCS: unknown controls and format controls do not break the line")
{
    CHECK(text({0xC1, 0xC2, 0x07, 0xC3, 0xC4}) == "ABCD\n");
    CHECK(text({0xC1, 0xC2, 0x2B, 0xD2, 0x03, 0x01, 0x02, 0xC3, 0xC4}) == "ABCD\n");
    // The console lister names the control without splitting the text.
    CHECK(console({0xC1, 0xC2, 0x07, 0xC3, 0xC4, 0x0D}) == std::vector<std::string>{"[control 07]", "ABCD"});
}

TEST_CASE("printer pdf columns count UTF-8 code points and never split one")
{
    bool truncated = true;
    const std::string cent = "\xC2\xA2";
    std::string line(131, 'a');
    CHECK(host::printerColumns(line + cent, 132, truncated) == line + cent);
    CHECK_FALSE(truncated);
    CHECK(host::printerColumns(line + cent + "x", 132, truncated) == line + cent);
    CHECK(truncated);
    // A multi-byte character at the edge is dropped whole, not cut.
    CHECK(host::printerColumns(std::string(132, 'a') + cent, 132, truncated) == std::string(132, 'a'));
    CHECK(truncated);
    CHECK(host::printerColumns(cent + cent + cent, 2, truncated) == cent + cent);

    std::string searched;
    if (host::findPrinterFont(searched).empty()) return;   // the font is copied beside the test binary
    const auto pdf = scratch("sim36-pdf-truncate-", &truncated);
    std::string error;
    int lines = 0;
    REQUIRE(host::writePrinterPdf(pdf.string(), std::string(200, 'z') + "\nshort\n", "green", error, lines));
    CHECK(lines == 1);
    std::filesystem::remove(pdf);
}

TEST_CASE("printer txtout: a failed job is kept as .failed and does not jam the printer")
{
    namespace fs = std::filesystem;
    monitor::Tracer trace;
    const fs::path root = scratch("sim36-printer-failed-", &trace);
    fs::remove_all(root);
    fs::create_directories(root);
    const fs::path output = root / "jobs";
    {
        // A file where the output directory should be: the job cannot be written.
        std::ofstream blocker(output);
        blocker << "not a directory\n";
    }
    PrinterBackend printer("127.0.0.1", 0, "printer test", &trace, [] {}, "txtout", output.string());
    const uint8_t first[] = {0xC1, 0xC2};
    const uint8_t second[] = {0xC3, 0xC4};
    CHECK(printer.sendDataStream(first, 0, 2));
    CHECK_FALSE(printer.endJob());
    const fs::path kept = root / "jobs.job-failed-0001.failed";
    REQUIRE(fs::exists(kept));
    CHECK(slurp(kept) == std::string("\xC1\xC2"));

    // The directory becomes usable; the next job is only the next job.
    fs::remove(output);
    CHECK(printer.sendDataStream(second, 0, 2));
    CHECK(printer.endJob());
    CHECK(slurp(output / "job-000001.txt") == "CD\n");
    fs::remove_all(root);
}

TEST_CASE("printer: a data stream longer than one record is sent as a chain")
{
    std::vector<uint8_t> data(70000, 0xC1);
    const auto records = PrinterBackend::printRecords(data.data(), 0, static_cast<int>(data.size()));
    REQUIRE(records.size() == 2);
    std::size_t carried = 0;
    for (const auto& r : records) {
        CHECK(r.size() <= 0xFFFF);
        CHECK(((r[0] << 8) | r[1]) == static_cast<int>(r.size()));
        carried += r.size() - PrinterBackend::kPrintRecordHeaderBytes;
    }
    CHECK(carried == data.size());
    CHECK(records[0][7] == 0x10);   // first of chain only
    CHECK(records[1][7] == 0x08);   // last of chain only

    const auto one = PrinterBackend::printRecords(data.data(), 0, 3);
    REQUIRE(one.size() == 1);
    CHECK(one[0][7] == 0x18);
}

namespace {

struct PrinterVolume
{
    std::filesystem::path path;
    PrinterVolume()
    {
        path = scratch("sim36-printer-volume-", this);
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    PrinterVolume(const PrinterVolume&) = delete;
    PrinterVolume& operator=(const PrinterVolume&) = delete;
    ~PrinterVolume() { std::filesystem::remove(path); }
};

// A PB printer at address 4 with its own listener and no client, on an
// empty read-only volume.
struct PrinterAtFour {
    PrinterVolume volume;
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadOnly};
    devices::DeviceSet devices{state, disk, trace};
    std::unique_ptr<PrinterBackend> owned = std::make_unique<PrinterBackend>("127.0.0.1", 0, "0.4", &trace, [] {});
    PrinterBackend* backend = owned.get();
    configuration::StationConfig config = [] {
        configuration::StationConfig c;
        c.address = 4;
        c.role = "printer";
        c.deviceCode = "PB";
        return c;
    }();
    devices::VirtualPrinter printer{config, *owned, trace};

    PrinterAtFour() { devices.addPrinter(printer); }
};

// Lay one Output Data IOB for a unit (04 unless given) and issue SVC 42.
void issuePrinterPut(machine::MachineState& state, devices::DeviceSet& devices, int iob, int tub, uint8_t unit = 0x04)
{
    constexpr int data = 0x2000;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, unit);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, unit);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, 3);
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);
    state.writeByte(data, 0xC1);
    state.writeByte(data + 1, 0xC2);
    state.writeByte(data + 2, 0x0D);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
    processors::controlstorage::SvcRequest request;
    request.r = 0x42;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));
}

}  // namespace

TEST_CASE_FIXTURE(PrinterAtFour, "printer: with no TN5250 client, Output Data answers printer not ready")
{
    constexpr int iob = 0x3000;
    constexpr int tub = 0x1000;
    issuePrinterPut(state, devices, iob, tub);
    // Device not attached: +13 = 28, program status 02/03, completion 41.
    CHECK(state.readByte(tub + 0x13) == 0x28);
    CHECK(state.readByte(tub + 0x17) == 0x02);
    CHECK(state.readByte(tub + 0x18) == 0x03);
    CHECK(state.readByte(iob + 6) == 0x41);
    CHECK(backend->recordsSent() == 0);
    int completed = 0;
    CHECK_FALSE(devices.tryCompletePendingPrinterOutput(completed));
}

// SSP's configuration has a printer where the machine has no device (CNFIGSSP
// put it at 1.0, the machine's printer is at 0.4): nothing answers on the
// cable, and the controller says so in the request's status - program status
// 02/03, completion 41 - instead of refusing the SVC, which would stop the
// processor with a CHECK.
TEST_CASE_FIXTURE(PrinterAtFour, "printer: Output Data for a unit the machine does not have completes as not attached")
{
    constexpr int iob = 0x3000;
    constexpr int tub = 0x1000;
    issuePrinterPut(state, devices, iob, tub, 0x10);   // REQUIREs deviceSvc() to service it
    CHECK(state.readByte(tub + 0x13) == 0x28);
    CHECK(state.readByte(tub + 0x17) == 0x02);
    CHECK(state.readByte(tub + 0x18) == 0x03);
    CHECK(state.readByte(iob + 6) == 0x41);
    CHECK(backend->recordsSent() == 0);
}

TEST_CASE("printer: a directory output prints with no client attached")
{
    namespace fs = std::filesystem;
    PrinterVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    const fs::path output = scratch("sim36-printer-noclient-", &trace);
    fs::remove_all(output);

    auto owned = std::make_unique<PrinterBackend>("127.0.0.1", 0, "0.4", &trace, [] {}, "txtout", output.string());
    PrinterBackend* backend = owned.get();
    configuration::StationConfig config;
    config.address = 4;
    config.role = "printer";
    config.deviceCode = "PB";
    devices::VirtualPrinter printer(config, *owned, trace);
    devices.addPrinter(printer);

    constexpr int iob = 0x3000;
    constexpr int tub = 0x1000;
    issuePrinterPut(state, devices, iob, tub);
    CHECK(state.readByte(tub + 0x13) != 0x28);
    int completed = 0;
    REQUIRE(devices.tryCompletePendingPrinterOutput(completed));
    CHECK(completed == iob);
    CHECK(state.readByte(iob + 6) == 0x40);
    CHECK(backend->recordsSent() == 1);
    CHECK(printer.endJob());
    CHECK(slurp(output / "job-000001.txt") == "AB\n");
    fs::remove_all(output);
}

#ifndef _WIN32

TEST_CASE_FIXTURE(PrinterAtFour, "printer: a TN5250 client that arrives after the IPL station walk is in Read Current Configuration")
{
    // The IPL walks the station list with no printer client in session.
    devices.activateIplWorkStations();
    devices::WorkStationSlot* slot = devices.workStations().find(0x04);
    REQUIRE(slot != nullptr);
    CHECK_FALSE(slot->nativeActive());

    // Then the client connects, before SSP reads the configuration (an
    // `ipl pause` followed by lp5250d, or a client still negotiating when
    // the walk ran).
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    auto session = std::make_shared<host::Telnet5250Session>(
        fds[0], "test peer", "test printer", host::StationKind::Printer, &trace,
        [](const host::WorkstationRecord&) {}, [] {}, [](const std::string&, host::StationKind) {});
    session->start();
    REQUIRE(backend->adoptSession(session));
    REQUIRE(backend->attached());

    // Command 82 (SVC 43) into a buffer with room for four records.
    constexpr int iob = 0x3000, tub = 0x1000, buffer = 0x2000, requestBlock = 0x3800;
    constexpr int length = 4 * devices::WorkStationSlot::kConfigurationRecordBytes + 1;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdReadCurrentConfiguration);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, buffer);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, length);
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));

    // The printer's record, then the terminator.
    CHECK(state.readByte(buffer + 0) == 0x04);
    CHECK(state.readByte(buffer + devices::WorkStationSlot::kRecordDeviceClass) ==
          devices::WorkStationSlot::kDeviceClassPrinter);
    CHECK(state.readByte(buffer + devices::WorkStationSlot::kConfigurationRecordBytes) == 0xFF);
    CHECK(slot->nativeActive());

    session->dispose();
    session->waitForReader();
    ::close(fds[1]);
}

#endif
