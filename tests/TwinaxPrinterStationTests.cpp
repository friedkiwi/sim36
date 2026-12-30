// The twinax printer station through its station interface, behind SIM/36's
// own work station controller, and in a microcode CSP machine.
#include <doctest/doctest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/TwinaxController.h"
#include "Devices/VirtualPrinter.h"
#include "Host/StationBackend.h"
#include "Machine/Machine.h"
#include "Machine/TwinaxPrinterHost.h"
#include "Monitor/Tracer.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/TwinaxPrinterStation.h"
#include "Storage/Ebcdic.h"
#include "TempPath.h"

using namespace sim36;
using Bytes = std::vector<uint8_t>;
using Display = processors::microcode::TwinaxDisplayStation;
using Printer = processors::microcode::TwinaxPrinterStation;
using processors::microcode::CspArchive;
using processors::microcode::TwinaxFrame;

namespace {

struct Paper final : Printer::Output {
    bool here = true;
    bool jammed = false;
    int clears = 0;
    Bytes all;
    bool ready() override { return here; }
    bool print(const Bytes& block) override
    {
        if (!jammed) all.insert(all.end(), block.begin(), block.end());
        return !jammed;
    }
    void cleared() override { clears++; }
};

Bytes bytesOf(const std::vector<TwinaxFrame>& answer)
{
    Bytes out;
    for (const TwinaxFrame& f : answer) out.push_back(f.data);
    return out;
}

Bytes activate(const Bytes& block)
{
    Bytes m{Display::kWriteActivate};
    m.insert(m.end(), block.begin(), block.end());
    return m;
}

const Bytes kPoll{Display::kPoll}, kAck{Display::kAcknowledge}, kSetMode{Display::kSetMode, 0x00};
const Bytes kWrite{Printer::kWriteData}, kReset{Display::kReset}, kClear{Display::kClear};
const Bytes kResetException{Display::kWriteControlData, Printer::kResetException};

Bytes text(const std::string& s) { return storage::Ebcdic::fromAscii(s); }

void write(Printer& p, uint8_t b)
{
    p.receive(kWrite);
    p.receive(activate({b}));
    p.receive(kPoll);
}

uint8_t identify(Printer& p, uint8_t command)
{
    p.receive({command});
    const auto answer = p.receive({Display::kReadActivate});
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].address == 7);
    return answer[0].data;
}

}  // namespace

TEST_CASE("twinax printer: poll answers from power-on to print complete")
{
    Paper paper;
    Printer p(3, 0x20, paper);
    // Before Set Mode one frame, power-on status, and nothing but Set Mode helps.
    auto answer = p.receive(kPoll);
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].data == 0x0E);
    CHECK(answer[0].address == 7);
    p.receive(kResetException);
    p.receive(kWrite);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x0E});

    p.receive(kSetMode);
    answer = p.receive(kPoll);
    REQUIRE(answer.size() == 2);
    CHECK(answer[0].address == 3);
    CHECK(answer[1].address == 7);
    CHECK(bytesOf(answer) == Bytes{0x00, 0x10});
    // Only an acknowledging poll changes the response level.
    CHECK(bytesOf(p.receive(kAck)) == Bytes{0x01, 0x10});
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x01, 0x10});

    p.receive(kWrite);
    CHECK(p.receive(activate(text("HELLO"))).empty());
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x81, 0x00});
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x01, 0x10});
    CHECK(paper.all == text("HELLO"));

    p.receive(kReset);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x0E});
    p.setPower(false);
    CHECK_FALSE(p.present());
    CHECK(p.receive(kPoll).empty());
}

TEST_CASE("twinax printer: identification and status reads")
{
    Paper paper;
    Printer p(1, 0x2D, paper);
    p.receive(kSetMode);
    CHECK(identify(p, Display::kReadDeviceId) == 0x2D);
    CHECK(identify(p, Display::kReadKeyboardId) == 0x00);   // a feature device that is not there
    CHECK(identify(p, Printer::kReadStatus) == 0x00);
    // SSP's device table names the identification.
    CHECK(machine::TwinaxPrinterHost::deviceIdFor("PB") == 0x20);
    CHECK(machine::TwinaxPrinterHost::deviceIdFor("PG") == 0x2C);
    CHECK(machine::TwinaxPrinterHost::deviceIdFor("11") == 0x20);
}

TEST_CASE("twinax printer: exceptions stop it until they are reset")
{
    Paper paper;
    Printer p(0, 0x20, paper);
    p.receive(kSetMode);
    const auto exception = [&] { return (p.receive(kPoll)[0].data & Display::kStatusExceptionMask) >> 1; };

    CHECK(p.receive(activate({0xC1})).empty());                 // nothing armed
    CHECK(exception() == Printer::kExceptionInvalidActivate);
    p.receive(kWrite);                                          // not carried out
    p.receive(kResetException);
    CHECK(exception() == 0);
    p.receive(kWrite);
    CHECK(p.receive({Display::kReadActivate}).empty());         // the other activate
    CHECK(exception() == Printer::kExceptionInvalidActivate);
    p.receive(kResetException);
    p.receive({Printer::kWriteData, Display::kClear});          // a command before the activate
    CHECK(exception() == Printer::kExceptionInvalidCommand);
    p.receive(kResetException);
    p.receive({Display::kMoveData});                            // a display's command
    CHECK(exception() == Printer::kExceptionInvalidCommand);
    p.receive(kResetException);
    p.receive({Printer::kWriteData, Display::kEndOfQueue});
    p.receive(activate(Bytes(257, 0xC1)));                      // more than a buffer
    CHECK(exception() == Printer::kExceptionOverrun);
    CHECK(paper.all.size() == 256);
}

TEST_CASE("twinax printer: nothing to print on is a printer switched on and not ready")
{
    Paper paper;
    paper.here = false;
    Printer p(0, 0x20, paper);
    CHECK(p.present());
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x2E});
    p.receive(kSetMode);
    CHECK(identify(p, Display::kReadDeviceId) == 0x20);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{Printer::kStatusNotAvailable, 0x10});
    // It holds two blocks, and prints them once it can.
    write(p, 0xC1);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{Printer::kStatusNotAvailable, 0x00});
    write(p, 0xC2);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{Printer::kStatusNotAvailable, Printer::kBuffersFull});
    write(p, 0xC3);
    CHECK(p.exceptionStatus() == Printer::kExceptionOverrun);
    p.receive(kResetException);
    paper.here = true;
    p.lineTime(1);
    CHECK(paper.all == Bytes{0xC1, 0xC2});
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x00, 0x10});
}

TEST_CASE("twinax printer: a block the output refuses is offered again, and Clear drops it")
{
    Paper paper;
    Printer p(0, 0x20, paper);
    p.receive(kSetMode);
    p.lineTime(1);
    paper.jammed = true;
    write(p, 0xC1);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{Printer::kStatusNotAvailable, 0x00});
    paper.jammed = false;
    p.lineTime(Printer::kRetryPeriod);
    CHECK(paper.all.empty());
    p.lineTime(1 + Printer::kRetryPeriod);
    CHECK(paper.all == Bytes{0xC1});
    paper.jammed = true;
    write(p, 0xC4);
    p.receive(kClear);
    CHECK(paper.clears == 1);
    CHECK(bytesOf(p.receive(kPoll)) == Bytes{0x00, 0x10});
}

TEST_CASE("twinax printer: SIM/36's own controller finds it and prints a job on it")
{
    struct Cable final : host::TwinaxCable {
        Printer* printer = nullptr;
        bool connected() const override { return true; }
        std::vector<host::TwinaxFrame> exchange(const std::vector<host::TwinaxFrame>& message) override
        {
            if (message.front().address != printer->address()) return {};
            Bytes bytes;
            for (const auto& f : message) bytes.push_back(f.data);
            return printer->receive(bytes);
        }
    } cable;
    monitor::Tracer trace;
    const std::filesystem::path out = std::filesystem::temp_directory_path() / ("sim36-twinax-printer-" + test::processTag());
    std::filesystem::remove_all(out);
    configuration::StationConfig cfg;
    cfg.address = 2;
    cfg.role = "printer";
    cfg.deviceCode = "PB";
    {
        host::PrinterBackend backend("127.0.0.1", 0, "printer 0.2", &trace, [] {}, "txtout", out.string());
        devices::VirtualPrinter model(cfg, backend, trace);
        machine::TwinaxPrinterHost host(model, machine::TwinaxPrinterHost::deviceIdFor("PB"));
        cable.printer = &host.station();
        devices::TwinaxPrinter guest("0.2", trace);
        host::WorkstationBackend idle("127.0.0.1", 0, "idle", &trace, [] {});
        std::vector<std::unique_ptr<devices::TwinaxWorkstation>> displays;
        std::array<devices::TwinaxController::Address, devices::TwinaxController::kAddresses> addresses{};
        for (auto& a : addresses) {
            displays.push_back(std::make_unique<devices::TwinaxWorkstation>(configuration::StationConfig{}, true, idle,
                                                                            trace, [] {}));
            a.display = displays.back().get();
        }
        addresses[2].printer = &guest;
        devices::TwinaxController controller(cable, 0, addresses, trace);
        int64_t now = 0;
        const auto run = [&](int milliseconds) {
            for (const int64_t until = now + milliseconds; now < until;) now += controller.round(now);
        };
        run(1500);
        REQUIRE(guest.attached());
        CHECK(guest.deviceCode() == "PB");

        Bytes job;
        std::string expected;
        for (int n = 0; n < 30; n++) {
            const std::string line = "LINE " + std::to_string(100 + n) + " OF A LISTING";
            const Bytes bytes = text(line);
            job.insert(job.end(), bytes.begin(), bytes.end());
            job.push_back(0x15);
            expected += line + "\n";
        }
        REQUIRE(guest.sendDataStream(job.data(), 0, static_cast<int>(job.size())));
        const Bytes formFeed{0x0C}, endOfQueue{0x34, 0xC4, 0x01};
        guest.sendDataStream(formFeed.data(), 0, 1);
        guest.sendDataStream(endOfQueue.data(), 0, 3);
        run(1000);
        CHECK(host.station().bytesPrinted() == static_cast<long long>(job.size()) + 4);
        CHECK(host.station().exceptionStatus() == 0);
        CHECK(backend.jobsEnded() == 1);
        std::ifstream in(out / "job-000001.txt", std::ios::binary);
        const std::string printed{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(printed.substr(0, expected.size()) == expected);
    }
    std::filesystem::remove_all(out);
}

TEST_CASE("twinax printer: a checkpoint carries it with the data it holds")
{
    Paper paper;
    Printer p(4, 0x20, paper);
    p.receive(kSetMode);
    p.receive(kAck);
    paper.jammed = true;
    write(p, 0xC1);
    p.receive(kWrite);
    CspArchive saved;
    p.checkpoint(saved);

    Paper other;
    Printer q(4, 0x20, other);
    CspArchive load(saved.bytes());
    q.checkpoint(load);
    CHECK(load.atEnd());
    CHECK(q.pollStatus() == p.pollStatus());
    CHECK(q.printerStatus() == p.printerStatus());
    q.receive(activate({0xC2}));                 // still armed
    CHECK(q.exceptionStatus() == 0);
    q.lineTime(Printer::kRetryPeriod);
    CHECK(other.all == Bytes{0xC1, 0xC2});
}
