#include <doctest/doctest.h>

#include <vector>

#include "Devices/VirtualWorkstation.h"
#include "Host/StationBackend.h"
#include "Monitor/Tracer.h"

using namespace sim36;

TEST_CASE("workstation: Controller Text Assist selects and preserves the D932 read family")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // Real DW/36 shape: CLEAR UNIT followed by WSF containing D934. The
    // 13-byte field includes an embedded 04 to prove detection follows LL
    // rather than searching the payload for byte pairs.
    const std::vector<uint8_t> defineText = {
        0x04, 0x40, 0x04, 0xF3,
        0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x40, 0x00, 0x12,
    };
    REQUIRE(station.outputData(defineText.data(), 0, static_cast<int>(defineText.size())));
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);

    // CTA remains terminal-owned: the defining stream is forwarded exactly.
    auto history = terminal.captureDiagnosticHistory();
    REQUIRE(!history.empty());
    CHECK(history.back().data == defineText);

    // A separate System/36 Invite is not an empty RFC Invite in WP mode. It
    // carries the architected READ TEXT SCREEN structured field.
    REQUIRE(station.invite());
    history = terminal.captureDiagnosticHistory();
    REQUIRE(!history.empty());
    CHECK(history.back().opcode == host::WorkstationOpcode::PutGet);
    CHECK(history.back().data == std::vector<uint8_t>{0x04, 0xF3, 0x00, 0x08, 0xD9, 0x32, 0x00, 0x80, 0x00, 0x00});
    CHECK(station.activeReadMode() == 0x21);

    // The original terminal performs CTA editing and returns an architected
    // D932 response. Command 42 is merely the System/36 controller copy at
    // this point: DP field expansion would corrupt this structured payload.
    const std::vector<uint8_t> response = {
        0x03, 0x02, 0xF1,
        0x00, 0x0C, 0xD9, 0x32, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02,
    };
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                  response));
    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(station.tryTakeInputStatus(cursor, aid));
    REQUIRE(station.tryCompleteInviteResponse());
    std::vector<uint8_t> copied;
    REQUIRE(station.tryTakeInputFields(0x42, copied));
    CHECK(copied == response);

    // WRITE TO DISPLAY is DP-only, so returning to an ordinary panel also
    // restores the matching Read Input Fields family.
    const std::vector<uint8_t> ordinary = {0x04, 0x11, 0x00, 0x00};
    REQUIRE(station.outputData(ordinary.data(), 0, static_cast<int>(ordinary.size())));
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::ReadInputFields20);
}

TEST_CASE("workstation: Text Assist family tables do not falsely enter WP mode")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // D930 contains D9 34 in its data. LL keeps it part of the audit table,
    // not a DEFINE TEXT SCREEN FORMAT command.
    const std::vector<uint8_t> audit = {0x04, 0xF3, 0x00, 0x08, 0xD9, 0x30, 0xD9, 0x34, 0x00, 0x00};
    REQUIRE(station.outputData(audit.data(), 0, static_cast<int>(audit.size())));
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::ReadInputFields20);
}

TEST_CASE("workstation: a keystroke that supersedes a reported one is not read until its own status is reported")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);
    REQUIRE(station.invite());

    // Roll Up is reported to the guest; before the invite completes, a
    // second Roll Up replaces it in the one-record park.
    const std::vector<uint8_t> first = {0x01, 0x01, 0xF4};
    const std::vector<uint8_t> second = {0x02, 0x02, 0xF4};
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None, first));
    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(station.tryTakeInputStatus(cursor, aid));
    CHECK(cursor == 0x0101);
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None, second));

    // Its attention must survive and the invite must not claim it yet: doing
    // so would pair the second record with the first record's status.
    CHECK(terminal.attentionPending());
    CHECK(station.inputStatusPending());
    CHECK_FALSE(station.tryCompleteInviteResponse());
    std::vector<uint8_t> copied;
    CHECK_FALSE(station.tryTakeInputFields(0x32, copied));

    REQUIRE(station.tryTakeInputStatus(cursor, aid));
    CHECK(cursor == 0x0202);
    CHECK_FALSE(station.inputStatusPending());
    REQUIRE(station.tryCompleteInviteResponse());
    REQUIRE(station.tryTakeInputFields(0x32, copied));
    CHECK(copied == second);
}

TEST_CASE("workstation: a later reported response supersedes unread input an earlier invite retained")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // Enter leaves a help panel: its response completes the put-with-invite
    // and stays in the display's input state, but SSP reads no fields.
    REQUIRE(station.invite());
    const std::vector<uint8_t> helpExit = {0x01, 0x01, 0xF1};
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                 helpExit));
    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(station.tryTakeInputStatus(cursor, aid));
    REQUIRE(station.tryCompleteInviteResponse());
    REQUIRE(station.retainedDeviceInput());

    // The restored panel is invited again and the operator answers it.  Once
    // that response's status is reported, the next read returns it, not the
    // stale help-exit record.
    REQUIRE(station.invite());
    const std::vector<uint8_t> answer = {0x0D, 0x43, 0xF1, 0x11, 0x0D, 0x43, 0xF2};
    terminal.injectInput(host::WorkstationRecord(host::WorkstationOpcode::PutGet, host::WorkstationRecordFlags::None,
                                                 answer));
    std::vector<uint8_t> copied;
    REQUIRE(station.tryTakeInputStatus(cursor, aid));
    CHECK(cursor == 0x0D43);
    REQUIRE(station.tryTakeInputFields(0x32, copied));
    CHECK(copied == answer);
    CHECK_FALSE(station.retainedDeviceInput());
    CHECK(station.pendingInput() == 0);
}

TEST_CASE("workstation: DP invite establishes Read MDT and control keys bypass field input")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    REQUIRE(station.invite());
    auto history = terminal.captureDiagnosticHistory();
    REQUIRE(!history.empty());
    CHECK(history.back().opcode == host::WorkstationOpcode::PutGet);
    CHECK(history.back().data == std::vector<uint8_t>{0x04, 0x52, 0x00, 0x00});
    CHECK(station.activeReadMode() == 0x20);

    terminal.injectInput(host::WorkstationRecord(
        host::WorkstationOpcode::NoOperation, host::WorkstationRecordFlags::Attention, {}));
    CHECK(terminal.attentionPending());
    CHECK(terminal.pendingInput() == 0);
    host::WorkstationRecordFlags flags;
    REQUIRE(terminal.tryTakeUnsolicitedRequest(flags));
    CHECK(flags == host::WorkstationRecordFlags::Attention);
    CHECK_FALSE(terminal.tryTakeUnsolicitedRequest(flags));

    terminal.injectInput(host::WorkstationRecord(
        host::WorkstationOpcode::NoOperation, host::WorkstationRecordFlags::SystemRequest, {}));
    CHECK(terminal.pendingInput() == 0);
    REQUIRE(terminal.tryTakeUnsolicitedRequest(flags));
    CHECK(flags == host::WorkstationRecordFlags::SystemRequest);
}

TEST_CASE("workstation: read-mode selection reads commands by their lengths")
{
    monitor::Tracer trace;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    auto put = [&](const std::vector<uint8_t>& stream) {
        REQUIRE(station.outputData(stream.data(), 0, static_cast<int>(stream.size())));
    };
    const std::vector<uint8_t> defineText = {0x04, 0x40, 0x04, 0xF3, 0x00, 0x08, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00};
    put(defineText);
    REQUIRE(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);

    // None of these holds a Write To Display, though each holds the bytes
    // 04 11: a Roll's operands (11 04 11), a Write Error Code's IC to row 4
    // column 17 (13 04 11), and a Read MDT's control bytes.
    put({0x04, 0x23, 0x11, 0x04, 0x11});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);
    put({0x04, 0x21, 0x13, 0x04, 0x11, 0xC1});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);
    put({0x04, 0x52, 0x04, 0x11});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);

    // A real WTD whose SBA addresses row 4 column 17 is DP mode, once.
    put({0x04, 0x11, 0x00, 0x00, 0x11, 0x04, 0x11, 0xC1});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::ReadInputFields20);

    // An SBA whose row is 4 and column x'F3' is not a WSF, so the D934 after
    // it is display data.
    put({0x04, 0x11, 0x00, 0x00, 0x11, 0x04, 0xF3, 0x00, 0x08, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::ReadInputFields20);

    // A D934 in the second of several structured fields counts.
    put({0x04, 0xF3, 0x00, 0x05, 0xD9, 0x70, 0x00, 0x00, 0x04, 0xD9, 0x34});
    CHECK(station.inviteReadMode() == devices::PutWithInviteReadMode::StructuredField21);
}
