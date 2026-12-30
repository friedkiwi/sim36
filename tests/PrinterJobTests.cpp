// Printer job boundaries: where a job a txtout/pdfout/TN5250 printer
// publishes begins and ends.  The streams below follow the shape SSP's
// spool writer sends (traced with `trace ws` on the r5 autoinstall volume
// and on SSP 7.5; RUNNING.md has the trace, under the printer outputs):
//
//   writer starts       34 C4 01                      AVPP to line 1
//   each spool file     Clear Printer (command 40)
//                       2B C8 03 40 01, 34 C4 01, 2B C2 02 42   set-up
//                       data blocks ...
//                       0C                             form feed, alone
//   queue empty         34 C4 01                       AVPP to line 1, alone
//
// The text in them is the tests' own.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/VirtualPrinter.h"
#include "Host/StationBackend.h"
#include "TempPath.h"

using namespace sim36;
using host::PrinterBackend;

namespace {

namespace fs = std::filesystem;

const std::vector<uint8_t> kAvppLine1 = {0x34, 0xC4, 0x01};
const std::vector<uint8_t> kSetup = {0x2B, 0xC8, 0x03, 0x40, 0x01, 0x34, 0xC4, 0x01, 0x2B, 0xC2, 0x02, 0x42};
const std::vector<uint8_t> kFormFeed = {0x0C};

// EBCDIC for upper-case letters, digits and blank; NL ends each line.
std::vector<uint8_t> line(const std::string& s)
{
    std::vector<uint8_t> out;
    for (char c : s) {
        if (c >= 'A' && c <= 'I') out.push_back(static_cast<uint8_t>(0xC1 + (c - 'A')));
        else if (c >= 'J' && c <= 'R') out.push_back(static_cast<uint8_t>(0xD1 + (c - 'J')));
        else if (c >= 'S' && c <= 'Z') out.push_back(static_cast<uint8_t>(0xE2 + (c - 'S')));
        else if (c >= '0' && c <= '9') out.push_back(static_cast<uint8_t>(0xF0 + (c - '0')));
        else out.push_back(0x40);
    }
    out.push_back(0x15);
    return out;
}

std::string slurp(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::vector<std::string> files(const fs::path& directory)
{
    std::vector<std::string> names;
    if (!fs::exists(directory)) return names;
    for (const auto& entry : fs::directory_iterator(directory)) names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    return names;
}

// One printer at 1.0 writing to `output` in a fresh scratch directory.
struct LocalPrinter {
    monitor::Tracer trace;
    fs::path directory;
    PrinterBackend* backend = nullptr;
    // Declared before the printer, which borrows it.
    std::unique_ptr<PrinterBackend> owned;
    std::unique_ptr<devices::VirtualPrinter> printer;

    explicit LocalPrinter(const std::string& output)
    {
        directory = fs::temp_directory_path() /
                    ("sim36-printer-jobs-" + output + "-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::remove_all(directory);
        owned = std::make_unique<PrinterBackend>("127.0.0.1", 0, "1.0", &trace, [] {}, output, directory.string());
        backend = owned.get();
        configuration::StationConfig config;
        config.port = 1;
        config.address = 0;
        config.role = "printer";
        config.deviceCode = "PB";
        printer = std::make_unique<devices::VirtualPrinter>(config, *owned, trace);
    }
    ~LocalPrinter()
    {
        printer.reset();
        owned.reset();
        fs::remove_all(directory);
    }
    LocalPrinter(const LocalPrinter&) = delete;
    LocalPrinter& operator=(const LocalPrinter&) = delete;

    bool put(const std::vector<uint8_t>& stream)
    {
        return printer->outputData(stream.data(), 0, static_cast<int>(stream.size()));
    }
    bool clear() { return printer->endJob("the guest's Clear Printer"); }
    // One spool file as the writer prints it, from its Clear Printer to its
    // closing form feed.
    void spoolFile(const std::vector<std::vector<uint8_t>>& lines)
    {
        REQUIRE(clear());
        REQUIRE(put(kSetup));
        for (const auto& l : lines) REQUIRE(put(l));
        REQUIRE(put(kFormFeed));
    }
};

}  // namespace

TEST_CASE("printer job: the writer's end of queue is AVPP to line 1, alone, after a form feed")
{
    using devices::VirtualPrinter;
    const uint8_t avpp[] = {0x34, 0xC4, 0x01};
    const uint8_t avpp2[] = {0x34, 0xC4, 0x02};
    const uint8_t longer[] = {0x34, 0xC4, 0x01, 0xC1};
    CHECK(VirtualPrinter::writerQueueEmpty(kFormFeed, true, avpp, 3));
    CHECK(VirtualPrinter::writerQueueEmpty({0xC1, 0x15, 0x0C}, true, avpp, 3));
    // Not after anything but a form feed: the writer's start, and a data
    // block that happens to end the line.
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty({}, false, avpp, 3));
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty(kAvppLine1, true, avpp, 3));
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty({0xC1, 0x0D}, true, avpp, 3));
    // Not any other stream after the form feed.
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty(kFormFeed, true, avpp2, 3));
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty(kFormFeed, true, longer, 4));
    CHECK_FALSE(VirtualPrinter::writerQueueEmpty(kFormFeed, true, avpp, 2));
}

TEST_CASE("printer job: txtout publishes the last spool file when the writer's queue empties, and no empty file")
{
    LocalPrinter p("txtout");
    // The writer starts: AVPP to line 1, then the first file's Clear
    // Printer.  The AVPP prints nothing, so the Clear ends no job.
    REQUIRE(p.put(kAvppLine1));
    p.spoolFile({line("FIRST REPORT"), line("ANSWER IS 42")});
    CHECK(files(p.directory).empty());
    // Queue empty: the job is published now, not when the next one starts.
    REQUIRE(p.put(kAvppLine1));
    REQUIRE(files(p.directory) == std::vector<std::string>{"job-000001.txt"});
    const std::string first = slurp(p.directory / "job-000001.txt");
    CHECK(first == "FIRST REPORT\nANSWER IS 42\n\f\n");
    CHECK(p.backend->jobsEnded() == 1);

    // `end` now has nothing to end.
    CHECK_FALSE(p.backend->jobHasOutput());
    CHECK(p.printer->endJob());
    CHECK(files(p.directory).size() == 1);

    // The writer starts again with two files queued: Clear Printer between
    // them, AVPP to line 1 only after the last.
    REQUIRE(p.put(kAvppLine1));
    p.spoolFile({line("SECOND")});
    p.spoolFile({line("THIRD")});
    CHECK(files(p.directory) == std::vector<std::string>{"job-000001.txt", "job-000002.txt"});
    REQUIRE(p.put(kAvppLine1));
    CHECK(files(p.directory) == std::vector<std::string>{"job-000001.txt", "job-000002.txt", "job-000003.txt"});
    CHECK(slurp(p.directory / "job-000002.txt") == "SECOND\n\f\n");
    CHECK(slurp(p.directory / "job-000003.txt") == "THIRD\n\f\n");
    CHECK(p.backend->jobsEnded() == 3);
}

TEST_CASE("printer job: a page break inside a spool file does not end the job")
{
    LocalPrinter p("txtout");
    REQUIRE(p.clear());
    REQUIRE(p.put(kSetup));
    REQUIRE(p.put(line("PAGE ONE")));
    // A data block that ends in a form feed, then one that starts at line 1
    // and goes on printing: not the writer's three bytes alone.
    REQUIRE(p.put({0xC1, 0x15, 0x0C}));
    REQUIRE(p.put({0x34, 0xC4, 0x01, 0xC2, 0x15}));
    REQUIRE(p.put(kFormFeed));
    CHECK(files(p.directory).empty());
    // Output that does not come from the spool writer ends by hand.
    CHECK(p.printer->endJob());
    REQUIRE(files(p.directory) == std::vector<std::string>{"job-000001.txt"});
    CHECK(slurp(p.directory / "job-000001.txt") == "PAGE ONE\nA\n\f\nB\n\f\n");
}

TEST_CASE("printer job: pdfout publishes on the writer's end of queue and writes no empty PDF")
{
    LocalPrinter p("pdfout");
    REQUIRE(p.put(kAvppLine1));
    REQUIRE(p.clear());
    CHECK(files(p.directory).empty());
    p.spoolFile({line("PDF REPORT")});
    REQUIRE(p.put(kAvppLine1));
    REQUIRE(files(p.directory) == std::vector<std::string>{"job-000001.pdf"});
    CHECK(slurp(p.directory / "job-000001.pdf").rfind("%PDF-", 0) == 0);
}

TEST_CASE("printer job: a TN5250 printer sends no null print record for a job that printed nothing")
{
    monitor::Tracer trace;
    // No client: any record the backend tried to send would fail.
    PrinterBackend printer("127.0.0.1", 0, "1.0", &trace, [] {});
    CHECK_FALSE(printer.jobHasOutput());
    CHECK(printer.endJob());
    // Positioning alone prints nothing either.
    printer.sendDataStream(kAvppLine1.data(), 0, static_cast<int>(kAvppLine1.size()));
    CHECK_FALSE(printer.jobHasOutput());
    CHECK(printer.endJob());
    CHECK(printer.jobsEnded() == 0);
    // Text does: now there is a job, and ending it needs the client.
    const std::vector<uint8_t> text = line("HELLO");
    printer.sendDataStream(text.data(), 0, static_cast<int>(text.size()));
    CHECK(printer.jobHasOutput());
    CHECK_FALSE(printer.endJob());
}

TEST_CASE("printer job: a refused end-of-queue stream still ends the job when it is sent again, and counts once")
{
    LocalPrinter p("file");
    REQUIRE(p.put({0xC1, 0x15, 0x0C}));
    REQUIRE(p.backend->endJob());   // the file is closed
    const fs::path aside = p.directory.string() + ".aside";
    // A folder in the place of the output file: it cannot be opened.
    fs::rename(p.directory, aside);
    fs::create_directories(p.directory);
    const long long ended = p.backend->jobsEnded();
    CHECK_FALSE(p.put(kAvppLine1));
    CHECK_FALSE(p.put(kAvppLine1));
    CHECK(p.backend->outputFailed());
    CHECK(p.backend->jobsEnded() == ended);
    CHECK(p.printer->outputDataStreams() == 1);
    fs::remove(p.directory);
    fs::rename(aside, p.directory);
    CHECK(p.put(kAvppLine1));
    CHECK_FALSE(p.backend->outputFailed());
    CHECK(p.backend->jobsEnded() == ended + 1);
    CHECK(p.printer->outputDataStreams() == 2);
    CHECK(p.printer->outputDataBytes() == 6);
    CHECK(slurp(p.directory) == std::string("\xC1\x15\x0C\x34\xC4\x01"));
}
