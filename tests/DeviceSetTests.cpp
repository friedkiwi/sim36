#include <doctest/doctest.h>

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "Devices/DeviceSet.h"
#include "Devices/VirtualDiskette.h"
#include "Devices/WorkStationIob.h"
#include "Host/StationBackend.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Storage/DiskBackend.h"

using namespace sim36;

namespace {

struct EmptyVolume
{
    std::filesystem::path path;

    EmptyVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-device-set-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    EmptyVolume(const EmptyVolume&) = delete;
    EmptyVolume& operator=(const EmptyVolume&) = delete;
    ~EmptyVolume() { std::filesystem::remove(path); }
};

}  // namespace

TEST_CASE("virtual CSP acknowledges diskette control-storage operations")
{
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    trace.flags = monitor::TraceCsp;
    std::FILE* log = std::tmpfile();
    REQUIRE(log != nullptr);
    trace.to(log);
    devices::VirtualDiskette diskette(state, trace);

    constexpr int iob = 0x1000;
    for (int command : {devices::DisketteIoBlock::kCommandControlStorageDe,
                        devices::DisketteIoBlock::kCommandControlStorageDf}) {
        state.writeByte(iob + devices::DisketteIoBlock::kOffCommand, static_cast<uint8_t>(command));
        for (int n = 0; n < 4; ++n) state.writeByte(iob + devices::DisketteIoBlock::kOffStatus0 + n, 0xFF);
        REQUIRE(diskette.execute(iob, 0));
        CHECK(state.readByte(iob + 6) == 0x40);
        for (int n = 0; n < 4; ++n) CHECK(state.readByte(iob + devices::DisketteIoBlock::kOffStatus0 + n) == 0);
    }
    CHECK(diskette.virtualCspOperations() == 2);

    std::rewind(log);
    std::string output;
    char buffer[512];
    while (std::fgets(buffer, sizeof buffer, log) != nullptr) output += buffer;
    CHECK(output.find("control-storage operation DE acknowledged successfully") != std::string::npos);
    CHECK(output.find("control-storage operation DF acknowledged successfully") != std::string::npos);
    std::fclose(log);
}

TEST_CASE("workstation: an A7 response survives until the same IOB's C1 status "
          "phase")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int tub = 0x1000;
    constexpr int data = 0x2000;
    constexpr int iob = 0x3000;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPutWithInvite);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, 4);
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);
    state.writeByte(data + 0, 0x04);
    state.writeByte(data + 1, 0x11);
    state.writeByte(data + 2, 0x00);
    state.writeByte(data + 3, 0x00);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);

    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));
    CHECK(devices.pendingPutWithInviteCount() == 1);
    CHECK(state.readByte(iob + devices::WorkStationIob::kOffClass) == 0xC1);

    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                 std::vector<uint8_t>{0x01, 0x01, 0xF1}));
    CHECK(devices.hasPendingInputForUnit(0x01));
    CHECK_FALSE(devices.hasPendingInputForUnit(0x02));
    CHECK(devices.hasPendingInputForUnitBlock(tub));
    CHECK_FALSE(devices.hasPendingInputForUnitBlock(tub + 0x100));
    REQUIRE(devices.tryDeliverInputStatus(tub));
    int completedIob = 0;
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == iob);
    CHECK(devices.pendingPutWithInviteCount() == 0);
    CHECK_FALSE(devices.hasPendingInputForUnit(0x01));

    // SSP now submits the same C1 IOB to import the response WSCF.  This
    // must complete from the already accepted Enter, without inviting and
    // waiting for a second keystroke.
    REQUIRE(devices.deviceSvc(request));
    CHECK_FALSE(devices.isPending(iob));
    CHECK(state.readByte(tub + 0x14) == 0xF1);
    CHECK(state.readByte(tub + 0x15) == 0x01);
    CHECK(state.readByte(tub + 0x16) == 0x01);
}

TEST_CASE("workstation: a response completes only the operation issued on its exact TU alias")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int configuredTub = 0x1000;
    constexpr int replacementTub = 0x1100;
    constexpr int data = 0x2000;
    constexpr int configuredIob = 0x3000;
    constexpr int replacementIob = 0x3100;
    constexpr int requestBlock = 0x3800;
    state.writeByte(data + 0, 0x04);
    state.writeByte(data + 1, 0x11);
    state.writeByte(data + 2, 0x00);
    state.writeByte(data + 3, 0x00);
    for (int tub : {configuredTub, replacementTub}) {
        state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
        state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
        state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    }
    for (const auto& operation : {std::pair{configuredIob, configuredTub},
                                  std::pair{replacementIob, replacementTub}}) {
        const int iob = operation.first;
        state.writeByte(iob + devices::WorkStationIob::kOffClass,
                        devices::WorkStationIob::kClassWorkStation);
        state.writeByte(iob + devices::WorkStationIob::kOffCommand,
                        devices::WorkStationIob::kCmdPutWithInvite);
        state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
        state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
        state.writeHalf(iob + devices::WorkStationIob::kOffLength, 4);
        state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, operation.second);
        processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
        processors::controlstorage::SvcRequest request;
        request.r = 0x43;
        request.requestBlock = requestBlock;
        REQUIRE(devices.deviceSvc(request));
    }
    REQUIRE(devices.pendingPutWithInviteCount() == 2);
    const devices::DeviceSet::PendingCheckpoint checkpoint = devices.capturePendingCheckpoint();
    std::string restoreFailure;
    const bool restored = devices.restorePendingCheckpoint(checkpoint, restoreFailure);
    CAPTURE(restoreFailure);
    REQUIRE(restored);
    REQUIRE(devices.pendingPutWithInviteCount() == 2);

    terminal.injectInput(host::WorkstationRecord(
        host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
        std::vector<uint8_t>{0x17, 0x03, 0xF1}));
    REQUIRE(devices.tryDeliverInputStatus(replacementTub));
    int completedIob = 0;
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == replacementIob);
    CHECK(devices.isPending(configuredIob));
    CHECK_FALSE(devices.isPending(replacementIob));
}

TEST_CASE("workstation: reading retained fields retires their one-shot C1 status")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int tub = 0x1000;
    constexpr int putData = 0x2000;
    constexpr int readData = 0x2100;
    constexpr int putIob = 0x3000;
    constexpr int readIob = 0x3100;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    state.writeByte(putIob + devices::WorkStationIob::kOffClass,
                    devices::WorkStationIob::kClassWorkStation);
    state.writeByte(putIob + devices::WorkStationIob::kOffCommand,
                    devices::WorkStationIob::kCmdPutWithInvite);
    state.writeByte(putIob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffDataBuffer, putData);
    state.writeHalf(putIob + devices::WorkStationIob::kOffLength, 4);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffUnitBlock, tub);
    state.writeByte(putData + 0, 0x04);
    state.writeByte(putData + 1, 0x11);
    state.writeByte(putData + 2, 0x00);
    state.writeByte(putData + 3, 0x00);

    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, putIob);
    REQUIRE(devices.deviceSvc(request));

    terminal.injectInput(host::WorkstationRecord(
        host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
        std::vector<uint8_t>{0x17, 0x02, 0xF1, 0xC2, 0xC1, 0xE2, 0xC9, 0xC3}));
    REQUIRE(devices.tryDeliverInputStatus(tub));
    int completedIob = 0;
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == putIob);

    state.writeByte(readIob + devices::WorkStationIob::kOffClass,
                    devices::WorkStationIob::kClassWorkStation);
    state.writeByte(readIob + devices::WorkStationIob::kOffCommand, 0x42);
    state.writeByte(readIob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(readIob + devices::WorkStationIob::kOffDataBuffer, readData);
    state.writeHalf(readIob + devices::WorkStationIob::kOffLength, 5);
    state.writeAddr24(readIob + devices::WorkStationIob::kOffUnitBlock, tub);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, readIob);
    REQUIRE(devices.deviceSvc(request));
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == readIob);
    CHECK(state.readByte(readData) == 0xC2);
    CHECK(state.readByte(readData + 4) == 0xC3);

    // The response has now been consumed.  Reusing the original C1 output
    // block must wait for a new terminal AID instead of replaying Enter.
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, putIob);
    REQUIRE(devices.deviceSvc(request));
    CHECK(devices.isPending(putIob));
    CHECK(devices.cancelPendingOperation(putIob));
    CHECK_FALSE(devices.isPending(putIob));
    CHECK(devices.pendingPutWithInviteCount() == 0);
    CHECK_FALSE(devices.cancelPendingOperation(putIob));
}

// A console message reply: SSP shows the message with a class-C1 Put, waits
// for the operator, then reads the typed reply with Read Input Fields.  The
// C1 pass imports the response status; the read must still find the record
// and its fields.  Retiring the status at the C1 pass left the read pending
// forever and SSP rejected the reply (SYS-5568).
TEST_CASE("workstation: a C1 response wait leaves its fields for the following Read Input Fields")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int tub = 0x1000;
    constexpr int putData = 0x2000;
    constexpr int readData = 0x2100;
    constexpr int putIob = 0x3000;
    constexpr int readIob = 0x3100;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    state.writeByte(putIob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation + 1);
    state.writeByte(putIob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
    state.writeByte(putIob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffDataBuffer, putData);
    state.writeHalf(putIob + devices::WorkStationIob::kOffLength, 4);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffUnitBlock, tub);
    state.writeByte(putData + 0, 0x04);
    state.writeByte(putData + 1, 0x11);
    state.writeByte(putData + 2, 0x00);
    state.writeByte(putData + 3, 0x00);

    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, putIob);
    REQUIRE(devices.deviceSvc(request));
    REQUIRE(devices.isPending(putIob));

    // The operator types "3" and presses Enter.
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                 std::vector<uint8_t>{0x17, 0x03, 0xF1, 0xF3}));
    REQUIRE(devices.tryDeliverInputStatus(tub));
    int completedIob = 0;
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == putIob);
    CHECK(state.readByte(tub + 0x14) == 0xF1);

    state.writeByte(readIob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(readIob + devices::WorkStationIob::kOffCommand, 0x42);
    state.writeByte(readIob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(readIob + devices::WorkStationIob::kOffDataBuffer, readData);
    state.writeHalf(readIob + devices::WorkStationIob::kOffLength, 1);
    state.writeAddr24(readIob + devices::WorkStationIob::kOffUnitBlock, tub);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, readIob);
    REQUIRE(devices.deviceSvc(request));
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == readIob);
    CHECK_FALSE(devices.isPending(readIob));
    CHECK(state.readByte(readData) == 0xF3);

    // The reply has been consumed: the same C1 wait must now wait for a new
    // keystroke rather than replay the old Enter.
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, putIob);
    REQUIRE(devices.deviceSvc(request));
    CHECK(devices.isPending(putIob));
    CHECK(devices.cancelPendingOperation(putIob));
}

// POP browsing a member answers Roll Up by displaying the next page with a
// fresh C1 wait, without a Read Input Fields in between.  That second wait
// must not re-import the Roll Up the first one already consumed, or the
// display rolls forever.
TEST_CASE("workstation: a C1 response status is imported once, not replayed into the next C1 wait")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int tub = 0x1000;
    constexpr int putData = 0x2000;
    constexpr int putIob = 0x3000;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    state.writeByte(putIob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation + 1);
    state.writeByte(putIob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
    state.writeByte(putIob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffDataBuffer, putData);
    state.writeHalf(putIob + devices::WorkStationIob::kOffLength, 4);
    state.writeAddr24(putIob + devices::WorkStationIob::kOffUnitBlock, tub);
    state.writeByte(putData + 0, 0x04);
    state.writeByte(putData + 1, 0x11);
    state.writeByte(putData + 2, 0x00);
    state.writeByte(putData + 3, 0x00);

    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, putIob);
    REQUIRE(devices.deviceSvc(request));
    REQUIRE(devices.isPending(putIob));

    // Roll Up: cursor and AID only.
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                 std::vector<uint8_t>{0x05, 0x02, 0xF5}));
    REQUIRE(devices.tryDeliverInputStatus(tub));
    int completedIob = 0;
    REQUIRE(devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == putIob);
    CHECK(state.readByte(tub + 0x14) == 0xF5);

    // The next page and its C1 wait, with no read in between: it waits.
    REQUIRE(devices.deviceSvc(request));
    CHECK(devices.isPending(putIob));
    CHECK_FALSE(devices.tryCompletePendingInput(completedIob));
    CHECK(devices.isPending(putIob));
    CHECK(devices.cancelPendingOperation(putIob));
}

TEST_CASE("workstation: command 27 unwraps an SSP saved-screen envelope as RFC 1205 restore")
{
    EmptyVolume volume;
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);

    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station(config, terminal, trace);
    devices.addStation(station);

    constexpr int tub = 0x1000;
    constexpr int data = 0x2000;
    constexpr int iob = 0x3000;
    constexpr int requestBlock = 0x3800;
    // Pair the console's own Save Screen image with the locally decoded
    // panel that produced it, then replace the live panel before requesting
    // restore.  The console answers Save Screen itself; a response a client
    // volunteers is not solicited and is dropped.
    const std::vector<uint8_t> originalPanel = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        0x11, 0x04, 0x05, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x01, 0xE7,
    };
    REQUIRE(station.outputData(originalPanel.data(), 0, static_cast<int>(originalPanel.size())));
    REQUIRE(station.beginSaveScreen());
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::SaveScreen, host::WorkstationRecordFlags::None,
                                                 {0x04, 0x12, 0x09, 0x00, 0xD5, 0xD5, 0x00, 0x00, 0x00, 0xD5}));
    CHECK(terminal.pendingSaveScreens() == 1);
    std::vector<uint8_t> terminalBody;
    REQUIRE(station.tryTakeSaveScreen(terminalBody));
    REQUIRE(terminalBody.size() > 4);
    CHECK(terminalBody[0] == 0x04);
    CHECK(terminalBody[1] == 0x12);
    CHECK(terminal.pendingSaveScreens() == 0);
    const int allocation = (static_cast<int>(terminalBody.size()) - 2 + 0x119) & 0xFF00;
    const int supplied = allocation;
    const std::vector<uint8_t> replacementPanel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    REQUIRE(station.outputData(replacementPanel.data(), 0, static_cast<int>(replacementPanel.size())));
    CHECK(station.deviceDisplay().fields().empty());

    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, static_cast<uint16_t>(supplied));
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);

    // This is the exact envelope shape found in the CNFIGSSP panic: the
    // command-27 length can exceed the saved record's allocation, and the
    // terminal-owned 0412 body begins after SSP's 22-byte prefix.
    state.writeHalf(data + 0, 0x0412);
    state.writeHalf(data + 2, static_cast<uint16_t>(allocation));
    state.writeByte(data + 18, 0x00);
    state.writeHalf(data + 20, static_cast<uint16_t>(terminalBody.size() - 2));
    for (std::size_t n = 0; n < terminalBody.size(); ++n)
        state.writeByte(data + 22 + static_cast<int>(n), terminalBody[n]);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);

    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));

    auto history = terminal.captureDiagnosticHistory();
    REQUIRE(!history.empty());
    CHECK(history.back().opcode == host::WorkstationOpcode::RestoreScreen);
    CHECK(history.back().data == terminalBody);
    REQUIRE(station.deviceDisplay().fields().size() == 1);
    CHECK(station.deviceDisplay().fields()[0].row == 4);
    CHECK(station.deviceDisplay().fields()[0].col == 6);
    REQUIRE(terminal.console()->fields().size() == 1);
    CHECK(terminal.console()->fields()[0].row == 4);
    CHECK(terminal.console()->fields()[0].col == 6);
}
