#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "Devices/DeviceSet.h"
#include "Devices/UnitBlock.h"
#include "Devices/VirtualDiskette.h"
#include "Devices/WorkStationIob.h"
#include "Host/StationBackend.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "TraceFile.h"
#include "TempPath.h"

using namespace sim36;

namespace {

struct EmptyVolume
{
    std::filesystem::path path;

    EmptyVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-device-set-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    EmptyVolume(const EmptyVolume&) = delete;
    EmptyVolume& operator=(const EmptyVolume&) = delete;
    ~EmptyVolume() { std::filesystem::remove(path); }
};

// One display at address 1 attached to the operator console, on an empty
// read-only volume: where every work-station IOB test below starts.
struct ConsoleStation {
    EmptyVolume volume;
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadOnly};
    devices::DeviceSet devices{state, disk, trace};
    host::WorkstationBackend terminal{"127.0.0.1", 0, "test station", &trace, [] {}};
    configuration::StationConfig config = [] {
        configuration::StationConfig c;
        c.address = 1;
        return c;
    }();
    devices::VirtualWorkstation station{config, terminal, trace};

    ConsoleStation()
    {
        terminal.attachConsole();
        devices.addStation(station);
    }
};

}  // namespace

TEST_CASE("virtual CSP acknowledges diskette control-storage operations")
{
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    trace.flags = monitor::TraceCsp;
    tests::TraceFile log;
    trace.to(log.file());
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

    const std::string output = log.text();
    CHECK(output.find("control-storage operation DE acknowledged successfully") != std::string::npos);
    CHECK(output.find("control-storage operation DF acknowledged successfully") != std::string::npos);
}

TEST_CASE("diskette: the CHRNX completion address follows the diskette driver's arithmetic")
{
    using devices::DisketteIoBlock;
    auto next = [](int c, int h, int r, int n, int records, int sides) {
        auto done = DisketteIoBlock::chrnxCompletion(c, h, r, n, records, sides);
        REQUIRE(done.chr);
        return std::vector<int>{done.cylinder, done.head, done.record};
    };
    constexpr int two = DisketteIoBlock::kSidesTwo;
    constexpr int one = DisketteIoBlock::kSidesOne;

    // The label cylinder: 26 records a side, whatever N says.
    CHECK(next(0, 0, 8, 0, 1, two) == std::vector<int>{0, 0, 9});
    CHECK(next(0, 0, 7, 0, 3, two) == std::vector<int>{0, 0, 10});
    CHECK(next(0, 0, 26, 0, 1, two) == std::vector<int>{0, 1, 1});
    CHECK(next(0, 1, 25, 1, 1, two) == std::vector<int>{0, 1, 26});
    CHECK(next(0, 1, 26, 1, 1, two) == std::vector<int>{1, 0, 1});
    // Past the label cylinder is always 1/0/1, however far past.
    CHECK(next(0, 1, 20, 1, 10, two) == std::vector<int>{1, 0, 1});
    CHECK(next(0, 0, 26, 0, 1, one) == std::vector<int>{1, 0, 1});
    CHECK(next(0, 0, 25, 0, 1, one) == std::vector<int>{0, 0, 26});

    // Data cylinders: 26 a side for N=0/1, 8 for N=2/3.
    CHECK(next(1, 0, 8, 3, 1, two) == std::vector<int>{1, 1, 1});
    CHECK(next(1, 1, 8, 3, 1, two) == std::vector<int>{2, 0, 1});
    CHECK(next(28, 0, 3, 3, 6, two) == std::vector<int>{28, 1, 1});
    CHECK(next(5, 1, 26, 1, 1, two) == std::vector<int>{6, 0, 1});
    CHECK(next(5, 0, 1, 0, 1, two) == std::vector<int>{5, 0, 2});
    // One-sided data cylinders post the cylinder one lower: the driver's
    // own arithmetic, kept.
    CHECK(next(1, 0, 1, 0, 1, one) == std::vector<int>{0, 0, 2});
    CHECK(next(2, 0, 8, 3, 1, one) == std::vector<int>{2, 0, 1});

    // Any other sides byte takes the sequential completion instead.
    auto other = DisketteIoBlock::chrnxCompletion(0, 0, 8, 0, 1, 0x40);
    CHECK_FALSE(other.chr);
    CHECK(other.nextSequential == 9);
}

TEST_CASE("diskette: a CHRNX read and seek write back the completion fields and leave CHRNX alone")
{
    // A one-sided 3740 "Diskette 1": 26 x 128 label track with VOL1 in
    // record 7, and one 26 x 128 data cylinder.
    const auto path = std::filesystem::temp_directory_path() /
                      ("sim36-chrnx-" + std::to_string(std::random_device{}()) + ".img");
    {
        std::vector<uint8_t> img(2 * 26 * 128, 0x40);
        const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1};
        std::copy(std::begin(vol1), std::end(vol1), img.begin() + 6 * 128);
        img[7 * 128] = 0xC8;   // first byte of record 8
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }

    {
        machine::MachineState state(64 * 1024);
        monitor::Tracer trace;
        devices::VirtualDiskette diskette(state, trace);
        std::string why;
        auto medium = storage::DisketteBackend::open(path.string(), true, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        diskette.insert(std::move(medium));

        using devices::DisketteIoBlock;
        constexpr int iob = 0x1000;
        constexpr int buffer = 0x2000;
        auto request = [&](int command, int modifier, int c, int h, int r, int n, int x, int sides) {
            for (int i = 0; i < 0x29; ++i) state.writeByte(iob + i, 0);
            state.writeByte(iob + DisketteIoBlock::kOffCommand, static_cast<uint8_t>(command));
            state.writeByte(iob + DisketteIoBlock::kOffCommandModifier, static_cast<uint8_t>(modifier));
            state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 1, static_cast<uint8_t>(buffer >> 8));
            state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 2, static_cast<uint8_t>(buffer & 0xFF));
            state.writeByte(iob + DisketteIoBlock::kOffSides, static_cast<uint8_t>(sides));
            state.writeHalf(iob + DisketteIoBlock::kOffSequentialSector, 0x1234);
            state.writeHalf(iob + DisketteIoBlock::kOffNextSequentialSector, 0x5678);
            state.writeByte(iob + DisketteIoBlock::kOffCylinder, static_cast<uint8_t>(c));
            state.writeByte(iob + DisketteIoBlock::kOffHead, static_cast<uint8_t>(h));
            state.writeByte(iob + DisketteIoBlock::kOffRecord, static_cast<uint8_t>(r));
            state.writeByte(iob + DisketteIoBlock::kOffRecordLength, static_cast<uint8_t>(n));
            state.writeByte(iob + DisketteIoBlock::kOffRecordCount, static_cast<uint8_t>(x));
            REQUIRE(diskette.execute(iob, 0));
        };
        auto chrnx = [&] {
            std::vector<int> v;
            for (int off = DisketteIoBlock::kOffCylinder; off <= DisketteIoBlock::kOffRecordCount; ++off)
                v.push_back(state.readByte(iob + off));
            return v;
        };

        // The HDR1 read TOLIBR's label reader issues: record 8, one record.
        request(DisketteIoBlock::kCommandReadData, 0x2C, 0, 0, 8, 0, 0, DisketteIoBlock::kSidesOne);
        CHECK(state.readByte(iob + 6) == 0x40);
        CHECK(state.readByte(buffer) == 0xC8);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextCylinder) == 0);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextHead) == 0);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextRecord) == 9);
        CHECK(state.readHalf(iob + DisketteIoBlock::kOffSequentialSector) == 0x0000);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffResidualSectorCount) == 0xFF);
        // Not touched: the CHRNX request itself and the sequential completion.
        CHECK(chrnx() == std::vector<int>{0, 0, 8, 0, 0});
        CHECK(state.readHalf(iob + DisketteIoBlock::kOffNextSequentialSector) == 0x5678);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffSides) == DisketteIoBlock::kSidesOne);

        // The last label record of a one-sided medium: next is 1/0/1, and
        // its cylinder and head land in iob+1E..1F.
        request(DisketteIoBlock::kCommandReadData, 0x20, 0, 0, 26, 0, 0, DisketteIoBlock::kSidesOne);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextCylinder) == 1);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextHead) == 0);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextRecord) == 1);
        CHECK(state.readHalf(iob + DisketteIoBlock::kOffSequentialSector) == 0x0100);

        // A CHRNX seek posts the same completion (the driver computes it for
        // every command D0..D7).
        request(DisketteIoBlock::kCommandSeek, 0x20, 0, 0, 7, 0, 2, DisketteIoBlock::kSidesOne);
        CHECK(state.readByte(iob + 6) == 0x40);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextRecord) == 10);
        CHECK(chrnx() == std::vector<int>{0, 0, 7, 0, 2});

        // A failed request is left alone.
        request(DisketteIoBlock::kCommandReadData, 0x20, 0, 0, 27, 0, 0, DisketteIoBlock::kSidesOne);
        CHECK(state.readByte(iob + 6) == 0x41);
        CHECK(state.readByte(iob + DisketteIoBlock::kOffNextRecord) == 0);
        CHECK(state.readHalf(iob + DisketteIoBlock::kOffSequentialSector) == 0x1234);
    }
    std::filesystem::remove(path);
}

TEST_CASE_FIXTURE(ConsoleStation, "workstation: an A7 response survives until the same IOB's C1 status "
          "phase")
{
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

TEST_CASE_FIXTURE(ConsoleStation, "workstation: a response completes only the operation issued on its exact TU alias")
{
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

TEST_CASE_FIXTURE(ConsoleStation, "workstation: reading retained fields retires their one-shot C1 status")
{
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
TEST_CASE_FIXTURE(ConsoleStation, "workstation: a C1 response wait leaves its fields for the following Read Input Fields")
{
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
TEST_CASE_FIXTURE(ConsoleStation, "workstation: a C1 response status is imported once, not replayed into the next C1 wait")
{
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

TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 27 unwraps an SSP saved-screen envelope as RFC 1205 restore")
{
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

// The controller's output end: a C0 output first gives the
// unit block's work-space area (+0x43..0x45, length +0x46) back through
// freeing system queue space, on the storage block named at guest 0x0915, then zeroes the
// length and clears +6 bit 04.  With no area it frees nothing and leaves
// bit 04 alone.
TEST_CASE_FIXTURE(ConsoleStation, "workstation: a C0 output frees the unit block's work-space area once")
{
    constexpr int tub = 0x1000;
    constexpr int data = 0x2000;
    constexpr int requestBlock = 0x3800;
    constexpr int storageBlock = 0x4000;
    struct Freed {
        int block, area, length;
        std::string call;
    };
    std::vector<Freed> freed;
    devices.setWorkSpaceFree([&](int block, int area, int length, const char* call) {
        freed.push_back({block, area, length, call});
    });
    state.writeAddr24(processors::controlstorage::GuestLowStorage::kWorkStationWorkSpacePointer, storageBlock);

    auto output = [&](uint8_t command, uint16_t areaLength) {
        state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
        state.writeByte(tub + 6, 0x84);
        state.writeByte(tub + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
        state.writeByte(tub + devices::WorkStationIob::kOffCommand, command);
        state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
        state.writeAddr24(tub + devices::WorkStationIob::kOffDataBuffer, data);
        state.writeHalf(tub + devices::WorkStationIob::kOffLength, 4);
        state.writeAddr24(tub + devices::UnitBlock::kOffInputWorkspacePointer, 0x800240);
        state.writeHalf(tub + devices::UnitBlock::kOffWorkSpaceAreaLength, areaLength);
        state.writeByte(data + 0, 0x04);
        state.writeByte(data + 1, 0x11);
        state.writeByte(data + 2, 0x00);
        state.writeByte(data + 3, 0x00);
        processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, tub);
        processors::controlstorage::SvcRequest request;
        request.r = 0x43;
        request.requestBlock = requestBlock;
        return devices.deviceSvc(request);
    };

    SUBCASE("command 27 with an area")
    {
        REQUIRE(output(devices::WorkStationIob::kCmdPut, 300));
        REQUIRE(freed.size() == 1);
        CHECK(freed[0].block == storageBlock);
        CHECK(freed[0].area == 0x800240);
        CHECK(freed[0].length == 300);
        CHECK(freed[0].call == "work-station output end");
        CHECK(state.readHalf(tub + devices::UnitBlock::kOffWorkSpaceAreaLength) == 0);
    }
    SUBCASE("command A7 with an area")
    {
        REQUIRE(output(devices::WorkStationIob::kCmdPutWithInvite, 64));
        REQUIRE(freed.size() == 1);
        CHECK(freed[0].length == 64);
        CHECK(state.readHalf(tub + devices::UnitBlock::kOffWorkSpaceAreaLength) == 0);
        CHECK(state.readByte(tub + 6) == 0x00);
    }
    SUBCASE("no area")
    {
        // A7 stays pending, so +6 still shows what the output end left there: bit
        // 80 cleared, bit 04 kept.  (A completed 27 has its +6 rewritten.)
        REQUIRE(output(devices::WorkStationIob::kCmdPutWithInvite, 0));
        CHECK(freed.empty());
        CHECK(state.readByte(tub + 6) == 0x04);
    }
}

namespace {

// Command 62 on unit 01, buffer at `data` of `capacity` bytes, the buffer
// preset to EE so what the read writes is visible.
void issueReadScreen(machine::MachineState& state, devices::DeviceSet& devices, int capacity)
{
    constexpr int tub = 0x1000;
    constexpr int data = 0x4000;
    constexpr int iob = 0x3000;
    constexpr int requestBlock = 0x3800;
    state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdReadScreen);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, static_cast<uint16_t>(capacity));
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);
    for (int n = 0; n < 2100; n++) state.writeByte(data + n, 0xEE);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));
}

}  // namespace

// The 5250 display's read-screen action: the terminal's screen image, copied
// up to the action's length, then an ordinary successful completion.
TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 62 Read Screen copies the display's regen buffer to the IOB buffer")
{
    constexpr int iob = 0x3000;
    constexpr int data = 0x4000;
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0xD4, 0xC1, 0xC9, 0xD5,
                                        0x11, 0x18, 0x50, 0xC5};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    const std::vector<uint8_t> regen = terminal.console()->copyScreenBytes();
    REQUIRE(regen.size() == 1920u);

    // The console answers from its own buffer, so the action completes at
    // once, as the read-screen action's synchronous screen-image read does.
    issueReadScreen(state, devices, 2048);
    CHECK_FALSE(devices.isPending(iob));
    int completedIob = 0;
    CHECK_FALSE(devices.tryCompletePendingInput(completedIob));
    CHECK(state.readByte(iob + 6) == 0x40);
    for (int n = 0; n < 1920; n++) REQUIRE(state.readByte(data + n) == regen[static_cast<std::size_t>(n)]);
    CHECK(state.readByte(data + 0) == 0xD4);
    CHECK(state.readByte(data + 1919) == 0xC5);
    // The image is shorter than the buffer: the rest is left alone.
    CHECK(state.readByte(data + 1920) == 0xEE);
    CHECK(state.readByte(data + 2047) == 0xEE);
}

TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 62 copies no more of the image than the IOB length")
{
    constexpr int data = 0x4000;
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0xD4, 0xC1, 0xC9, 0xD5};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    issueReadScreen(state, devices, 3);
    CHECK(state.readByte(data + 0) == 0xD4);
    CHECK(state.readByte(data + 2) == 0xC9);
    CHECK(state.readByte(data + 3) == 0xEE);
}

TEST_CASE("workstation: command 62 with no terminal attached blank-fills the IOB buffer and completes")
{
    EmptyVolume volume;
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadOnly};
    devices::DeviceSet devices{state, disk, trace};
    host::WorkstationBackend terminal{"127.0.0.1", 0, "test station", &trace, [] {}};
    configuration::StationConfig config;
    config.address = 1;
    devices::VirtualWorkstation station{config, terminal, trace};
    devices.addStation(station);

    constexpr int iob = 0x3000;
    constexpr int data = 0x4000;
    issueReadScreen(state, devices, 100);
    // The screen-image read returned no image: the action fills the whole buffer
    // with blanks and the action still completes normally.
    CHECK_FALSE(devices.isPending(iob));
    CHECK(state.readByte(iob + 6) == 0x40);
    for (int n = 0; n < 100; n++) REQUIRE(state.readByte(data + n) == 0x40);
    CHECK(state.readByte(data + 100) == 0xEE);
}

// The 5250 display's read-input-fields action, command 22 arm.
TEST_CASE("workstation: command 22 turns the cursor and SBA addresses into screen offsets")
{
    // The S/36 -> OS/400 sign-on that wedged: cursor 7,53, Enter, the User
    // field at 6,53 and the Password field at 7,53.
    std::vector<uint8_t> record = {0x07, 0x35, 0xF1, 0x11, 0x06, 0x35, 0xD8, 0xE2, 0x11, 0x07, 0x35, 0xD7};
    // cursor: 6 * 80 + 52 = 532; SBA 6,53: 5 * 80 + 52 - 1 = 451; SBA 7,53: 531.
    const std::vector<uint8_t> expected = {0x02, 0x14, 0x11, 0x01, 0xC3, 0xD8, 0xE2, 0x11, 0x02, 0x13, 0xD7, 0x04};
    CHECK(devices::DeviceSet::readModifiedFieldsResult(record, 100, 80) == expected);
    // Exactly as long as the record: the AID's byte becomes the closing 04.
    CHECK(devices::DeviceSet::readModifiedFieldsResult(record, static_cast<int>(record.size()), 80) == expected);

    // 27x132: the same rows are 132 wide (844, 711, 843).
    const std::vector<uint8_t> wide = {0x03, 0x4C, 0x11, 0x02, 0xC7, 0xD8, 0xE2, 0x11, 0x03, 0x4B, 0xD7, 0x04};
    CHECK(devices::DeviceSet::readModifiedFieldsResult(record, 100, 132) == wide);

    // A short action: min(record, requested) bytes, the 04 last; an SBA in
    // the copied part is still converted.
    CHECK(devices::DeviceSet::readModifiedFieldsResult(record, 7, 80) ==
          std::vector<uint8_t>{0x02, 0x14, 0x11, 0x01, 0xC3, 0xD8, 0x04});

    // No field data, or no room for it: cursor and 04.
    CHECK(devices::DeviceSet::readModifiedFieldsResult({0x01, 0x01, 0xF1}, 100, 80) ==
          std::vector<uint8_t>{0x00, 0x00, 0x04});
    CHECK(devices::DeviceSet::readModifiedFieldsResult(record, 3, 80) == std::vector<uint8_t>{0x02, 0x14, 0x04});

    // An address at the screen's first position wraps at 16 bits, as the
    // halfword store does.
    CHECK(devices::DeviceSet::readModifiedFieldsResult({0x01, 0x02, 0xF1, 0x11, 0x01, 0x01, 0xC1}, 100, 80) ==
          std::vector<uint8_t>{0x00, 0x01, 0x11, 0xFF, 0xFF, 0xC1, 0x04});
}

namespace {

// One SVC 43 request on unit 1 through `iob`, against the unit block at
// 0x1000.
void issueWorkStation(machine::MachineState& state, devices::DeviceSet& devices, int iob, uint8_t classByte, uint8_t command,
                      int data, int length)
{
    constexpr int tub = 0x1000;
    constexpr int requestBlock = 0x3800;
    state.writeByte(iob + devices::WorkStationIob::kOffClass, classByte);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, command);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, static_cast<uint16_t>(length));
    state.writeAddr24(iob + devices::WorkStationIob::kOffUnitBlock, tub);
    processors::controlstorage::RequestBlock::writeXr1(state, requestBlock, iob);
    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = requestBlock;
    REQUIRE(devices.deviceSvc(request));
}

// The sequence SSP's display station pass-through runs toward an IBM i:
// an A7 put with invite, the operator's Enter, then command 22.
void runCommand22(ConsoleStation& s, const std::vector<uint8_t>& panel, const std::vector<uint8_t>& reply, int readLength)
{
    constexpr int tub = 0x1000;
    constexpr int putData = 0x2000;
    constexpr int putIob = 0x3000;
    constexpr int readIob = 0x3100;
    constexpr int readData = 0x4000;
    s.state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
    s.state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
    s.state.writeByte(tub + devices::WorkStationIob::kOffClass, 0xC1);
    for (std::size_t n = 0; n < panel.size(); n++) s.state.writeByte(putData + static_cast<int>(n), panel[n]);
    issueWorkStation(s.state, s.devices, putIob, devices::WorkStationIob::kClassWorkStation,
                     devices::WorkStationIob::kCmdPutWithInvite, putData, static_cast<int>(panel.size()));
    REQUIRE(s.devices.pendingPutWithInviteCount() == 1);

    s.terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None, reply));
    REQUIRE(s.devices.tryDeliverInputStatus(tub));
    int completedIob = 0;
    REQUIRE(s.devices.tryCompletePendingInput(completedIob));
    REQUIRE(completedIob == putIob);
    CHECK(s.state.readByte(tub + 0x14) == reply[2]);

    for (int n = 0; n < 64; n++) s.state.writeByte(readData + n, 0xEE);
    issueWorkStation(s.state, s.devices, readIob, devices::WorkStationIob::kClassWorkStation, 0x22, readData, readLength);
    REQUIRE(s.devices.tryCompletePendingInput(completedIob));
    CHECK(completedIob == readIob);
    CHECK_FALSE(s.devices.isPending(readIob));
    CHECK(s.state.readByte(readIob + 6) == 0x40);
}

std::vector<uint8_t> guestBytes(machine::MachineState& state, int at, int length)
{
    std::vector<uint8_t> bytes;
    for (int n = 0; n < length; n++) bytes.push_back(static_cast<uint8_t>(state.readByte(at + n)));
    return bytes;
}

}  // namespace

TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 22 completes from the Enter's record with offsets and a closing 04")
{
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    const std::vector<uint8_t> reply = {0x07, 0x35, 0xF1, 0x11, 0x06, 0x35, 0xD8, 0xE2, 0x11, 0x07, 0x35, 0xD7};
    runCommand22(*this, panel, reply, 2048);
    CHECK(guestBytes(state, 0x4000, 13) ==
          std::vector<uint8_t>{0x02, 0x14, 0x11, 0x01, 0xC3, 0xD8, 0xE2, 0x11, 0x02, 0x13, 0xD7, 0x04, 0xEE});
    // The read's own status: command complete with modified data, the AID
    // cleared, the record's cursor as the terminal sent it, 24x80.
    CHECK(state.readByte(0x1000 + 0x13) == 0xC0);
    CHECK(state.readByte(0x1000 + 0x14) == 0x00);
    CHECK(state.readByte(0x1000 + 0x15) == 0x07);
    CHECK(state.readByte(0x1000 + 0x16) == 0x35);
    CHECK(state.readByte(0x1000 + 0x1D) == 0x00);
    // The record was consumed: a second command 22 waits for a new one.
    issueWorkStation(state, devices, 0x3200, devices::WorkStationIob::kClassWorkStation, 0x22, 0x4100, 64);
    CHECK(devices.isPending(0x3200));
}

TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 22 after Clear Unit Alternate counts 132 columns")
{
    // 04 20 00: Clear Unit Alternate, 27x132.
    const std::vector<uint8_t> panel = {0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x00};
    const std::vector<uint8_t> reply = {0x07, 0x35, 0xF1, 0x11, 0x06, 0x35, 0xD8};
    runCommand22(*this, panel, reply, 2048);
    CHECK(guestBytes(state, 0x4000, 7) == std::vector<uint8_t>{0x03, 0x4C, 0x11, 0x02, 0xC7, 0xD8, 0x04});
    CHECK(state.readByte(0x1000 + 0x1D) == 0x08);
    CHECK(station.deviceDisplay().wideScreen());

    // A later output that begins with Clear Unit is 24x80 again.
    const std::vector<uint8_t> narrow = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    REQUIRE(station.outputData(narrow.data(), 0, static_cast<int>(narrow.size())));
    CHECK_FALSE(station.deviceDisplay().wideScreen());
}

TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 22 writes no more than the IOB length")
{
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    const std::vector<uint8_t> reply = {0x07, 0x35, 0xF1, 0x11, 0x06, 0x35, 0xD8, 0xE2, 0xC3};
    runCommand22(*this, panel, reply, 6);
    CHECK(guestBytes(state, 0x4000, 7) == std::vector<uint8_t>{0x02, 0x14, 0x11, 0x01, 0xC3, 0x04, 0xEE});
}

// The monitor console answers with every input field in place; command 22
// gets only the typed one, behind its SBA.
TEST_CASE_FIXTURE(ConsoleStation, "workstation: command 22 on the console returns only the modified fields")
{
    const std::vector<uint8_t> panel = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        0x11, 0x06, 0x34, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x03,
        0x11, 0x07, 0x34, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x03,
    };
    const std::vector<uint8_t> reply = {0x07, 0x35, 0xF1, 0x40, 0x40, 0x40, 0xC1, 0xC2, 0x40};
    runCommand22(*this, panel, reply, 2048);
    CHECK(guestBytes(state, 0x4000, 10) ==
          std::vector<uint8_t>{0x02, 0x14, 0x11, 0x02, 0x13, 0xC1, 0xC2, 0x40, 0x04, 0xEE});
}
