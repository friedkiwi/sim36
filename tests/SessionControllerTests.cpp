// The session thread a program with a user interface drives.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Monitor/SessionController.h"

using namespace sim36;
using monitor::SessionController;

namespace {

class CapturedIo final : public host::OperatorIo {
public:
    CapturedIo() { use(this); }
    ~CapturedIo() override { use(nullptr); }
    void write(std::string_view text) override
    {
        std::lock_guard<std::mutex> lock(gate_);
        text_ += text;
    }
    bool interactive() const override { return true; }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string&) override { return true; }
    std::optional<host::FaultReport> askFault() override { return fault; }
    std::optional<host::FaultReport> fault;
    std::string printFolder() const override { return folder; }
    std::string folder;
    std::string text()
    {
        std::lock_guard<std::mutex> lock(gate_);
        return text_;
    }

private:
    std::mutex gate_;
    std::string text_;
};

class Events final : public SessionController::Listener {
public:
    void sessionStarted(const std::string&, const std::string& error, const monitor::SessionStatus& status) override
    {
        std::lock_guard<std::mutex> lock(gate_);
        startSettings = status.settings;
        ++started;
        startError = error;
    }
    void finished(long long item, const SessionController::Result& result) override
    {
        std::lock_guard<std::mutex> lock(gate_);
        for (const monitor::SavedConfig& c : result.saved) saved.push_back(c);
        done_[item] = result.cancelled ? "(cancelled)" : result.error;
        changed_.notify_all();
    }
    void sessionEnded() override
    {
        std::lock_guard<std::mutex> lock(gate_);
        ++ended;
        changed_.notify_all();
    }
    // The item's error, or "(timeout)".
    std::string wait(long long item)
    {
        std::unique_lock<std::mutex> lock(gate_);
        if (!changed_.wait_for(lock, std::chrono::seconds(20), [&] { return done_.count(item) != 0; }))
            return "(timeout)";
        return done_[item];
    }
    bool waitEnded()
    {
        std::unique_lock<std::mutex> lock(gate_);
        return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return ended > 0; });
    }
    int started = 0;
    int ended = 0;
    std::string startError, startSettings;
    std::vector<monitor::SavedConfig> saved;

private:
    std::mutex gate_;
    std::condition_variable changed_;
    std::map<long long, std::string> done_;
};

// A command file in a folder of its own, removed afterwards.
class CommandFile {
public:
    explicit CommandFile(const std::string& text)
        : folder_(host::HostFile::temporaryDirectory() / ("sim36-controller-" + host::HostFile::randomHex(12)))
    {
        std::filesystem::create_directory(folder_);
        std::ofstream(path()) << text;
    }
    ~CommandFile()
    {
        std::error_code ec;
        std::filesystem::remove_all(folder_, ec);
    }
    std::string path() const { return (folder_ / "machine.sim").string(); }

private:
    std::filesystem::path folder_;
};

}  // namespace

TEST_CASE("a panic dump goes to the file chosen, and the session stays when none is")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\n");
    SessionController controller(events, false);
    CHECK(events.wait(controller.open(file.path())).empty());
    CHECK(events.wait(controller.submit("panic")).empty());
    CHECK(controller.status().open);
    CHECK(events.ended == 0);

    const std::filesystem::path folder = std::filesystem::path(file.path()).parent_path(), dump = folder / "dump.zip";
    std::ofstream(dump) << "old";
    io.fault = host::FaultReport{"it stopped", "", (folder / "none" / "dump.zip").string()};
    CHECK_FALSE(events.wait(controller.submit("panic")).empty());
    CHECK(events.ended == 0);

    io.fault->file = dump.string();
    CHECK(events.wait(controller.submit("panic")).empty());
    CHECK(events.waitEnded());
    CHECK(io.text().find("panic dump created: " + dump.string()) != std::string::npos);
    std::string start(2, ' ');
    std::ifstream(dump, std::ios::binary).read(start.data(), 2);
    CHECK(start == "PK");
    // Nothing half written stays beside it.
    CHECK(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()) == 2);
}

TEST_CASE("a program with a print folder keeps the jobs of a printer with console output")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\n");
    io.folder = std::filesystem::path(file.path()).parent_path().string();
    SessionController controller(events, false);
    CHECK(events.wait(controller.open(file.path())).empty());
    const std::string settings = controller.status().settings;
    CHECK(events.wait(controller.submit("show stations")).empty());
    CHECK(io.text().find("tray " + io.folder) != std::string::npos);
    CHECK(io.text().find("console output") == std::string::npos);
    // It is the program's choice, not the machine's.
    CHECK(settings.find("tray") == std::string::npos);
    CHECK(events.wait(controller.submit("set station 0.1 output tn5250")).empty());
    CHECK(events.wait(controller.submit("set station 0.1 output console")).empty());
    CHECK(controller.status().settings == settings);
}

TEST_CASE("the controller opens a file and runs commands in order")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\nset machine model 5362\n");
    SessionController controller(events, false);
    CHECK(events.wait(controller.submit("show status")) == "no session is open");
    CHECK(events.wait(controller.open(file.path())).empty());
    CHECK(events.started == 1);
    CHECK(events.startError.empty());
    CHECK(controller.status().model == "5362");
    CHECK_FALSE(controller.status().constructed);
    controller.submit("set machine model 5360");
    CHECK(events.wait(controller.submit("set machine storage 512")).empty());
    CHECK(controller.status().model == "5360");
    const std::string error = events.wait(controller.submit("nonsense"));
    CHECK_FALSE(error.empty());
    CHECK(io.text().find("error: " + error) != std::string::npos);
}

TEST_CASE("a file that stops still gives a session")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\nset machine model 5362\nnonsense\n");
    SessionController controller(events, false);
    CHECK(events.wait(controller.open(file.path())).find("machine.sim:3:") != std::string::npos);
    CHECK(events.startError.find("machine.sim:3:") != std::string::npos);
    CHECK(controller.status().model == "5362");
    CHECK_FALSE(events.wait(controller.open(file.path() + ".missing")).empty());
    CHECK_FALSE(events.startError.empty());
    CHECK(controller.status().model == "advanced36");
}

TEST_CASE("quit ends the session and another can be opened")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\n");
    SessionController controller(events, false);
    controller.open(file.path());
    CHECK(events.wait(controller.submit("quit")).empty());
    CHECK(events.waitEnded());
    CHECK(events.wait(controller.submit("show status")) == "no session is open");
    CHECK(events.wait(controller.open(file.path())).empty());
    CHECK(events.started == 2);
}

TEST_CASE("cancel ends the running item only")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\n");
    SessionController controller(events, false);
    controller.open(file.path());
    // What is queued behind it does not show in the status it started with.
    const long long change = controller.submit("set machine ipl-type attend");
    CHECK(events.wait(change).empty());
    CHECK_FALSE(events.startSettings.empty());
    CHECK(events.startSettings != controller.status().settings);
    // Files saved by a command file that fails afterwards, as they were.
    CommandFile target(""), inner("save config '" + target.path() + "' --force\nset machine ipl-type unattend\nnonsense\n");
    CHECK_FALSE(events.wait(controller.submit("do '" + inner.path() + "'")).empty());
    REQUIRE(events.saved.size() == 1);
    CHECK(std::filesystem::equivalent(events.saved[0].path, target.path()));
    CHECK(events.saved[0].settings.find("ipl-type attend") != std::string::npos);
    CHECK(events.saved[0].settings != controller.status().settings);
    const long long waiting = controller.post([&](monitor::SimulatorSession&) {
        controller.cancel();
        host::OperatorIo::current().cancellation().check();
    });
    CHECK(events.wait(waiting) == "(cancelled)");
    CHECK(events.wait(controller.post([](monitor::SimulatorSession&) { host::OperatorIo::current().cancellation().check(); })).empty());
    CHECK_FALSE(controller.busy());
}

TEST_CASE("cancel reaches a command file and a wait")
{
    CapturedIo io;
    Events events;
    SessionController controller(events, false);
    // `wait` needs a machine, and a machine a disk.
    CommandFile waits("");
    const std::string disk = waits.path() + ".img";
    std::ofstream(disk, std::ios::binary) << std::string(9000 * 256, '\0');
    const std::string machine = "set terminal multiplex off\nset station 0.0 role console\nattach disk0 '" + disk +
                                "' overlay\nipl pause\n";
    CommandFile quiet(machine);
    std::ofstream(waits.path()) << "wait 60\n";
    CommandFile machineWaits(machine + "wait 60\n");
    // Each item starts with the token clear, so cancel until it has ended.
    const auto cancelUntilIdle = [&] {
        while (controller.busy()) {
            controller.cancel();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    CHECK(events.wait(controller.open(quiet.path())).empty());
    const long long item = controller.submit("do '" + waits.path() + "'");
    cancelUntilIdle();
    CHECK(events.wait(item) == "(cancelled)");
    const long long opened = controller.open(machineWaits.path());
    cancelUntilIdle();
    CHECK(events.wait(opened) == "(cancelled)");
    CHECK(events.wait(controller.submit("show status")).empty());
}

TEST_CASE("cancel ends a long step, and a poll without a session says nothing")
{
    CapturedIo io;
    Events events;
    SessionController controller(events, false);
    CHECK(events.wait(controller.post([](monitor::SimulatorSession&) {}, true)) == "no session is open");
    CHECK(io.text().empty());

    CommandFile file("");
    const std::string disk = file.path() + ".img";
    std::ofstream(disk, std::ios::binary) << std::string(9000 * 256, '\0');
    // The MSP goes round one jump instruction.
    std::ofstream(file.path()) << "set terminal multiplex off\nset station 0.0 role console\nattach disk0 '" << disk
                               << "' overlay\nipl pause\npoke 2000 C0872000\nset iar 2000\n";
    REQUIRE(events.wait(controller.open(file.path())).empty());
    const long long step = controller.submit("step 0x7FFFFFFFFFFFFFFF");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(controller.busy());
    controller.cancel();
    CHECK(events.wait(step) == "(cancelled)");
    CHECK(io.text().find("instructions: cancelled\n") != std::string::npos);
}

TEST_CASE("the settings in the status change with what save config writes, not with the drives")
{
    CapturedIo io;
    monitor::SimulatorSession s;
    s.execute("set terminal multiplex off");
    const std::string before = s.status().settings;
    CHECK_FALSE(before.empty());
    CommandFile image("");
    std::ofstream(image.path(), std::ios::binary) << std::string(77 * 26 * 128, '\0');
    s.execute("attach diskette0 '" + image.path() + "' ro");
    CHECK(s.status().settings == before);
    s.execute("set machine ipl-type attend");
    CHECK(s.status().settings != before);
    s.execute("set machine ipl-type unattend");
    CHECK(s.status().settings == before);
}

TEST_CASE("a command file keeps the reason a dialog shows")
{
    const monitor::CommandFileError error("a.sim", 3, "the whole text", host::TaskFailure{"short", "step", "hint"});
    CHECK(std::string(error.what()) == "a.sim:3: the whole text");
    CHECK(error.failure().reason == "short");
}

TEST_CASE("a new session has its status before any command")
{
    CapturedIo io;
    Events events;
    SessionController controller(events, true);
    CHECK(events.wait(controller.open("")).empty());
    CHECK(controller.status().model == "advanced36");
    CHECK_FALSE(controller.status().constructed);
}

TEST_CASE("status is readable while commands change the session")
{
    CapturedIo io;
    Events events;
    CommandFile file("set terminal multiplex off\n");
    SessionController controller(events, false);
    controller.open(file.path());
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop) {
            const std::string model = controller.status().model;
            if (!model.empty() && model != "advanced36" && model != "5360" && model != "5362") stop = true;
        }
    });
    long long last = 0;
    for (int i = 0; i < 50; ++i) {
        controller.submit("set machine model 5360");
        last = controller.submit("set machine model 5362");
        if (i % 10 == 9) controller.open(file.path());
    }
    CHECK(events.wait(last).empty());
    CHECK_FALSE(stop);
    stop = true;
    reader.join();
}

TEST_CASE("a terminal attaches while a command runs")
{
    CapturedIo io;
    Events events;
    SessionController controller(events, true);
    CHECK_FALSE(controller.withTerminals([](host::LocalTerminals&) {}));
    CHECK(events.wait(controller.open("")) == "");
    std::atomic<bool> running{false}, attached{false}, seen{false};
    const long long item = controller.post([&](monitor::SimulatorSession&) {
        running = true;
        for (int i = 0; i < 1000 && !attached; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        seen = attached.load();
    });
    for (int i = 0; i < 1000 && !running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(running);
    CHECK(controller.withTerminals([&](host::LocalTerminals& stations) {
        attached = stations.attach("0.0", {[](const host::WorkstationRecord&) {}, [] {}});
    }));
    CHECK(events.wait(item) == "");
    CHECK(seen);
}
