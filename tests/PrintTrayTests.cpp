// The printer output tray: jobs as a printer leaves them, the reader a GUI
// uses, and a tray folder with things in it that are not the tray's.
#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "Configuration/EmulatorConfig.h"
#include "Devices/VirtualPrinter.h"
#include "Host/PrinterPdf.h"
#include "Host/PrintTray.h"
#include "Host/StationBackend.h"
#include "Storage/Ebcdic.h"
#include "TempPath.h"

using namespace sim36;
using host::PrinterBackend;
using host::PrintTray;
using host::PrintTrayJob;
using State = host::PrintTrayJob::State;

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

const Bytes kAvppLine1 = {0x34, 0xC4, 0x01};
const Bytes kFormFeed = {0x0C};

Bytes line(const std::string& s)
{
    Bytes out = storage::Ebcdic::fromAscii(s);
    out.push_back(0x15);
    return out;
}

struct Folder {
    fs::path path;
    explicit Folder(const std::string& name)
        : path(fs::temp_directory_path() / ("sim36-tray-" + name + "-" + test::processTag()))
    {
        fs::remove_all(path);
    }
    ~Folder()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct TrayPrinter {
    monitor::Tracer trace;
    std::unique_ptr<PrinterBackend> backend;
    std::unique_ptr<devices::VirtualPrinter> printer;

    explicit TrayPrinter(const fs::path& folder, int address = 4, const std::string& paper = "blue")
    {
        backend = std::make_unique<PrinterBackend>("127.0.0.1", 0, "printer", &trace, [] {}, "tray", folder.string(),
                                                   paper);
        configuration::StationConfig config;
        config.address = address;
        config.role = "printer";
        config.deviceCode = "PB";
        printer = std::make_unique<devices::VirtualPrinter>(config, *backend, trace);
    }
    bool put(const Bytes& data) { return printer->outputData(data.data(), 0, static_cast<int>(data.size())); }
    void job(const std::string& text)
    {
        REQUIRE(put(line(text)));
        REQUIRE(put(kFormFeed));
        REQUIRE(printer->endJob());
    }
};

std::string slurp(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write(const fs::path& path, const std::string& text)
{
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::vector<PrintTrayJob> jobsIn(const PrintTray& tray)
{
    std::string error;
    std::vector<PrintTrayJob> jobs = tray.list(error);
    CHECK(error.empty());
    return jobs;
}

}  // namespace

TEST_CASE("print tray: a job is listed while it prints and finished where txtout ends it")
{
    Folder folder("life");
    PrintTray tray(folder.path);
    CHECK(jobsIn(tray).empty());
    TrayPrinter p(folder.path);

    // Positioning alone is no job.
    REQUIRE(p.put(kAvppLine1));
    REQUIRE(p.printer->endJob());
    CHECK(jobsIn(tray).empty());

    const std::uint64_t before = PrintTray::changes();
    Bytes sent = {0x2B, 0xC8, 0x03, 0x40, 0x01};
    REQUIRE(p.put(sent));
    CHECK(jobsIn(tray).empty());
    for (const Bytes& block : {line("  2026   ***"), line("STOCK   LIST  A"), line("ITEM 1")}) {
        REQUIRE(p.put(block));
        sent.insert(sent.end(), block.begin(), block.end());
    }
    std::vector<PrintTrayJob> jobs = jobsIn(tray);
    REQUIRE(jobs.size() == 1);
    CHECK(PrintTray::changes() != before);
    CHECK(jobs[0].id == "job-000001");
    CHECK(jobs[0].state == State::Printing);
    CHECK(jobs[0].station == "0.4");
    CHECK(jobs[0].started > 0);
    CHECK(jobs[0].ended == 0);
    std::string error;
    Bytes data;
    REQUIRE(tray.data("job-000001", data, error));
    CHECK(data == sent);
    CHECK_FALSE(tray.setRead("job-000001", true, error));
    CHECK_FALSE(tray.remove("job-000001", error));
    CHECK(error == "job-000001 is still printing");

    // The writer's end of queue ends it.
    const std::uint64_t printing = PrintTray::changes();
    REQUIRE(p.put(kFormFeed));
    REQUIRE(p.put(kAvppLine1));
    sent.push_back(0x0C);
    sent.insert(sent.end(), kAvppLine1.begin(), kAvppLine1.end());
    CHECK(PrintTray::changes() != printing);
    jobs = jobsIn(tray);
    REQUIRE(jobs.size() == 1);
    CHECK(jobs[0].state == State::Finished);
    CHECK(jobs[0].ended >= jobs[0].started);
    CHECK(jobs[0].title == "STOCK LIST A");
    CHECK(jobs[0].pages == 1);
    CHECK(jobs[0].paper == "blue");
    CHECK_FALSE(jobs[0].read);
    REQUIRE(tray.data("job-000001", data, error));
    CHECK(data == sent);
    CHECK(p.backend->jobsEnded() == 1);
}

TEST_CASE("print tray: mark, delete and delete finished")
{
    Folder folder("actions");
    PrintTray tray(folder.path);
    TrayPrinter first(folder.path, 4);
    TrayPrinter second(folder.path, 5);
    first.job("ONE");
    second.job("TWO");
    first.job("12345");
    REQUIRE(second.put(line("FOUR")));
    std::vector<PrintTrayJob> jobs = jobsIn(tray);
    REQUIRE(jobs.size() == 4);
    CHECK(jobs[1].station == "0.5");
    CHECK(jobs[2].title.empty());   // no letter in it
    CHECK(jobs[3].state == State::Printing);

    std::string error;
    REQUIRE(tray.setRead("job-000002", true, error));
    CHECK(tray.find("job-000002")->read);
    CHECK(tray.find("job-000002")->title == "TWO");
    REQUIRE(tray.setRead("job-000002", false, error));
    CHECK_FALSE(tray.find("job-000002")->read);

    REQUIRE(tray.remove("job-000003", error));
    CHECK_FALSE(tray.find("job-000003"));
    CHECK_FALSE(tray.remove("job-000003", error));
    int removed = 0;
    REQUIRE(tray.removeFinished(removed, error));
    CHECK(removed == 2);
    REQUIRE(jobsIn(tray).size() == 1);
    REQUIRE(second.printer->endJob());
    CHECK(tray.find("job-000004")->state == State::Finished);
    REQUIRE(tray.remove("job-000004", error));
    CHECK(fs::is_empty(folder.path));
    // A deleted job's id is not given to another.
    first.job("FIVE");
    CHECK(tray.find("job-000005"));
}

TEST_CASE("print tray: a job left open is incomplete, not lost")
{
    Folder folder("crash");
    PrintTray tray(folder.path);
    std::string error;
    const Bytes text = line("HALF");
    {
        host::PrintTrayWriter writer;
        REQUIRE(writer.begin(folder.path.string(), "0.4", "green", error));
        REQUIRE(writer.append(text.data(), text.size(), error));
        CHECK(tray.find("job-000001")->state == State::Printing);
    }
    REQUIRE(tray.find("job-000001"));
    CHECK(tray.find("job-000001")->state == State::Incomplete);
    std::string decoded;
    REQUIRE(tray.text("job-000001", decoded, error));
    CHECK(decoded == "HALF\n");
    REQUIRE(tray.setRead("job-000001", true, error));
    CHECK(tray.find("job-000001")->state == State::Incomplete);
    CHECK(tray.find("job-000001")->read);
    int removed = 0;
    REQUIRE(tray.removeFinished(removed, error));
    CHECK(removed == 0);
    // Without its description there is still the data.
    fs::remove(folder.path / "job-000001" / "job.json");
    CHECK(tray.find("job-000001")->state == State::Incomplete);
    REQUIRE(tray.remove("job-000001", error));
    CHECK_FALSE(fs::exists(folder.path / "job-000001"));
}

TEST_CASE("print tray: only the tray's own files are listed and deleted")
{
    Folder folder("foreign");
    fs::create_directories(folder.path / "job-000007");          // no data in it
    write(folder.path / "job-000007" / "notes.txt", "mine");
    fs::create_directories(folder.path / "holiday");
    write(folder.path / "holiday" / "data.scs", "mine");
    write(folder.path / "job-000008", "a file");
    fs::create_directories(folder.path / "job-9");
    write(folder.path / "job-9" / "data.scs", "mine");
    PrintTray tray(folder.path);
    CHECK(jobsIn(tray).empty());

    TrayPrinter p(folder.path);
    p.job("REPORT");
    REQUIRE(jobsIn(tray).size() == 1);
    CHECK(jobsIn(tray)[0].id == "job-000009");
    write(folder.path / "job-000009" / "notes.txt", "mine");

    std::string error;
    for (const char* id : {"", ".", "..", "holiday", "../holiday", "job-000007", "job-000008", "job-9",
                           "job-000009/../holiday", "job-0000000009"}) {
        CAPTURE(id);
        CHECK_FALSE(tray.find(id));
        CHECK_FALSE(tray.remove(id, error));
    }
    int removed = 0;
    REQUIRE(tray.removeFinished(removed, error));
    CHECK(removed == 1);
    CHECK(jobsIn(tray).empty());
    CHECK(slurp(folder.path / "job-000009" / "notes.txt") == "mine");
    CHECK_FALSE(fs::exists(folder.path / "job-000009" / "data.scs"));
    CHECK(slurp(folder.path / "job-000007" / "notes.txt") == "mine");
    CHECK(slurp(folder.path / "holiday" / "data.scs") == "mine");
    CHECK(slurp(folder.path / "job-9" / "data.scs") == "mine");
}

#ifndef _WIN32
TEST_CASE("print tray: links are not followed")
{
    Folder folder("links");
    Folder outside("outside");
    TrayPrinter p(folder.path);
    TrayPrinter other(outside.path);
    p.job("MINE");
    other.job("THEIRS");
    fs::create_directory_symlink(outside.path / "job-000001", folder.path / "job-000002");
    fs::create_directories(folder.path / "job-000003");
    fs::create_symlink(outside.path / "job-000001" / "data.scs", folder.path / "job-000003" / "data.scs");
    PrintTray tray(folder.path);
    CHECK(jobsIn(tray).size() == 1);
    std::string error;
    CHECK_FALSE(tray.remove("job-000002", error));
    CHECK(jobsIn(PrintTray(outside.path)).size() == 1);
}
#endif

TEST_CASE("print tray: descriptions are not trusted")
{
    Folder folder("hostile");
    TrayPrinter p(folder.path);
    p.job("REPORT");
    const fs::path description = folder.path / "job-000001" / "job.json";
    const nlohmann::json good = nlohmann::json::parse(slurp(description));
    CHECK(good["format"] == 1);
    CHECK(good["station"] == "0.4");
    CHECK(good["sequence"] == 1);
    PrintTray tray(folder.path);

    nlohmann::json o = good;
    o["station"] = "../../etc";
    o["sequence"] = 99;
    o["title"] = "a\nb";
    o["pages"] = -4;
    o["paper"] = "/etc/passwd";
    o["read"] = "yes";
    o["started"] = "2026-13-01T00:00:00Z";
    o["ended"] = "2026-02-28T23:59:59Z";
    o["data"] = "/etc/passwd";
    write(description, o.dump());
    PrintTrayJob job = *tray.find("job-000001");
    CHECK(job.state == State::Finished);
    CHECK(job.station.empty());
    CHECK(job.sequence == 1);
    CHECK(job.title.empty());
    CHECK(job.pages == 0);
    CHECK(job.paper == "green");
    CHECK_FALSE(job.read);
    CHECK(job.started == 0);
    CHECK(job.ended == 1772323199);

    for (const std::string& bad : {std::string("{"), std::string("[]"), std::string("{}"), std::string("\xFF\xFE"),
                                   std::string(R"({"format":1,"state":"done"})"), std::string(70000, ' ')}) {
        write(description, bad);
        REQUIRE(tray.find("job-000001"));
        CHECK(tray.find("job-000001")->state == State::Incomplete);
    }
    // A later format is left alone.
    o["format"] = 2;
    write(description, o.dump());
    CHECK_FALSE(tray.find("job-000001"));
}

TEST_CASE("print tray: text, pages and exports agree with txtout and pdfout")
{
    Folder folder("render");
    TrayPrinter p(folder.path, 4, "orange");
    REQUIRE(p.put(line("PAGE ONE")));
    REQUIRE(p.put({0x34, 0xC4, 0x05}));
    REQUIRE(p.put(line("  LINE FIVE")));
    REQUIRE(p.put(kFormFeed));
    REQUIRE(p.put(line(std::string(140, 'W'))));
    REQUIRE(p.put(kFormFeed));
    REQUIRE(p.printer->endJob());

    PrintTray tray(folder.path);
    std::string error;
    std::string text;
    REQUIRE(tray.text("job-000001", text, error));
    CHECK(text.rfind("PAGE ONE\n\n\n\n  LINE FIVE\n\f\n", 0) == 0);
    host::PrinterDocument document;
    REQUIRE(tray.document("job-000001", document, error));
    CHECK(document.paper == "orange");
    CHECK(document.palette.light.r == 255);
    REQUIRE(document.pages.size() == 2);
    CHECK(tray.find("job-000001")->pages == 2);
    REQUIRE(document.pages[0].lines.size() == 2);
    const host::PrinterLine& five = document.pages[0].lines[1];
    CHECK(five.row == 4);
    CHECK(five.text == "  LINE FIVE");
    CHECK(five.x == doctest::Approx(43));
    CHECK(five.baseline == doctest::Approx(60));
    CHECK(document.pages[1].lines[0].text.size() == 132);
    CHECK(document.truncatedLines == 1);

    const fs::path target = folder.path / "report.out";
    REQUIRE(tray.exportJob("job-000001", PrintTray::Format::Text, target, false, error));
    CHECK(slurp(target) == text);
    CHECK_FALSE(tray.exportJob("job-000001", PrintTray::Format::Raw, target, false, error));
    CHECK(error == target.string() + " already exists");
    CHECK(slurp(target) == text);
    REQUIRE(tray.exportJob("job-000001", PrintTray::Format::Raw, target, true, error));
    CHECK(slurp(target) == slurp(folder.path / "job-000001" / "data.scs"));
    CHECK_FALSE(tray.exportJob("job-000001", PrintTray::Format::Raw, folder.path / "none" / "x", false, error));
    CHECK_FALSE(tray.exportJob("job-000002", PrintTray::Format::Raw, folder.path / "x", false, error));
    CHECK_FALSE(fs::exists(folder.path / "x"));
    std::string searched;
    if (!host::findPrinterFont(searched).empty()) {
        REQUIRE(tray.exportJob("job-000001", PrintTray::Format::Pdf, folder.path / "report.pdf", false, error));
        CHECK(slurp(folder.path / "report.pdf").rfind("%PDF-", 0) == 0);
    }
    // The job, the two exports and nothing temporary.
    for (const auto& entry : fs::directory_iterator(folder.path)) CHECK(entry.path().extension() != ".part");
}

TEST_CASE("print tray: an unusable folder is reported as txtout reports it")
{
    Folder root("unusable");
    fs::create_directories(root.path);
    const fs::path output = root.path / "jobs";
    write(output, "not a directory\n");
    TrayPrinter p(output);
    const Bytes data = {0xC1, 0xC2};
    CHECK(p.put(data));
    CHECK_FALSE(p.printer->endJob());
    CHECK(p.backend->recordsDropped() == 1);
    CHECK(slurp(root.path / "jobs.job-failed-0001.failed") == "\xC1\xC2");
    std::string error;
    CHECK(PrintTray(output).list(error).empty());
    CHECK_FALSE(error.empty());

    // The folder becomes usable while a job prints: the job is kept whole.
    CHECK(p.put(data));
    fs::remove(output);
    CHECK(p.put(line("C")));
    CHECK(p.printer->endJob());
    std::string text;
    REQUIRE(PrintTray(output).text("job-000001", text, error));
    CHECK(text == "ABC\n");
    CHECK(jobsIn(PrintTray(output)).size() == 1);
}

#ifndef _WIN32
TEST_CASE("print tray: a job whose folder is taken away is written again")
{
    Folder folder("gone");
    TrayPrinter p(folder.path);
    REQUIRE(p.put(line("ONE")));
    fs::remove_all(folder.path);
    REQUIRE(p.put(line("TWO")));
    CHECK(p.printer->endJob());
    const std::vector<PrintTrayJob> jobs = jobsIn(PrintTray(folder.path));
    REQUIRE(jobs.size() == 1);
    CHECK(jobs[0].state == State::Finished);
    std::string text, error;
    REQUIRE(PrintTray(folder.path).text(jobs[0].id, text, error));
    CHECK(text == "ONE\nTWO\n");
}
#endif

TEST_CASE("print tray: a restored job continues in a folder of its own")
{
    Folder folder("restore");
    TrayPrinter p(folder.path);
    REQUIRE(p.put(line("SAVED")));
    const PrinterBackend::HostState state = p.backend->captureHostState();
    REQUIRE(p.put(line("LATER")));
    p.backend->restoreHostState(state);
    REQUIRE(p.put(line("AGAIN")));
    REQUIRE(p.printer->endJob());
    PrintTray tray(folder.path);
    REQUIRE(jobsIn(tray).size() == 2);
    CHECK(tray.find("job-000001")->state == State::Incomplete);
    std::string text, error;
    REQUIRE(tray.text("job-000002", text, error));
    CHECK(text == "SAVED\nAGAIN\n");
}

TEST_CASE("print tray: a job ends with its machine, and a dropped one leaves nothing")
{
    Folder folder("machine");
    PrintTray tray(folder.path);
    {
        TrayPrinter p(folder.path);
        p.backend->endMachineJob();
        CHECK(jobsIn(tray).empty());
        REQUIRE(p.put(line("FIRST MACHINE")));
        p.backend->endMachineJob();
        REQUIRE(p.put(line("SECOND MACHINE")));
        REQUIRE(jobsIn(tray).size() == 2);
        CHECK(tray.find("job-000001")->state == State::Finished);
        CHECK(tray.find("job-000001")->title == "FIRST MACHINE");
        p.backend->dropJob();
    }
    REQUIRE(jobsIn(tray).size() == 1);
    // One restored for a trial and dropped is not published either.
    {
        TrayPrinter p(folder.path);
        REQUIRE(p.put(line("SAVED")));
        const PrinterBackend::HostState state = p.backend->captureHostState();
        p.backend->dropJob();
        p.backend->restoreHostState(state);
        p.backend->dropJob();
    }
    CHECK(jobsIn(tray).size() == 1);
}

TEST_CASE("print tray: read, mark and delete while two printers print")
{
    Folder folder("threads");
    constexpr int kJobs = 40;
    std::atomic<bool> done{false};
    std::atomic<int> bad{0};
    std::thread reader([&] {
        PrintTray tray(folder.path);
        std::string error;
        while (!done) {
            for (const PrintTrayJob& job : tray.list(error)) {
                if (job.state == State::Incomplete) ++bad;
                if (job.state != State::Finished) continue;
                if (!tray.setRead(job.id, true, error)) ++bad;
                if (job.sequence % 2 == 0 && !tray.remove(job.id, error)) ++bad;
            }
        }
    });
    auto print = [&](int address) {
        TrayPrinter p(folder.path, address);
        for (int n = 0; n < kJobs; ++n) {
            const Bytes text = line("JOB");
            if (!p.put(text) || !p.put(text) || !p.printer->endJob()) ++bad;
        }
    };
    std::thread first(print, 4);
    std::thread second(print, 5);
    first.join();
    second.join();
    done = true;
    reader.join();
    CHECK(bad == 0);
    PrintTray tray(folder.path);
    int odd = 0;
    for (const PrintTrayJob& job : jobsIn(tray)) {
        CHECK(job.state == State::Finished);
        if (job.sequence % 2 != 0) ++odd;
    }
    CHECK(odd == kJobs);
}
