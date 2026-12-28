#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "Monitor/Tracer.h"
#include "TempPath.h"

using namespace sim36;

TEST_CASE("tracer: a write that fails loses the line and throws nothing")
{
    const auto path = std::filesystem::temp_directory_path() / ("sim36-tracer-" + test::processTag() + ".txt");
    std::ofstream(path) << "kept\n";
    // Every write to a stream opened for reading fails.  Unbuffered, as the
    // standard output is on Windows, so fmt::print sees it at once.
    std::FILE* file = std::fopen(path.string().c_str(), "r");
    REQUIRE(file != nullptr);
    std::setvbuf(file, nullptr, _IONBF, 0);

    monitor::Tracer trace;
    trace.to(file);
    CHECK_NOTHROW(trace.line("ws", "twx1 {}: {}", 0, "gone"));
    CHECK(trace.lost() == 1);
    trace.flags = monitor::TraceWs;
    CHECK_NOTHROW(trace.ws("twx1 {}: listening", 0));
    CHECK(trace.lost() == 2);

    std::fclose(file);
    std::filesystem::remove(path);
}
