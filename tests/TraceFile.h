// A named temporary file a test hands to a monitor::Tracer, and reads back.
//
// The tracer writes with fmt::print, which on glibc and Apple libc writes
// straight into the FILE's buffer.  Reading back through the same FILE (a
// tmpfile() opened "w+", rewound and read) and then writing again is not
// reliable: Apple libc dropped every line written after the first read.  So
// the tracer gets a write-only stream, and text() flushes it and reads the
// file through a separate std::ifstream.  The file is removed with the
// object.
#pragma once

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "TempPath.h"

namespace sim36::tests {

class TraceFile {
public:
    TraceFile()
    {
        static std::atomic<int> serial{0};
        path_ = std::filesystem::temp_directory_path() /
                ("sim36-trace-" + std::to_string(serial++) + "-" +
                 sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".trace");
        file_ = std::fopen(path_.string().c_str(), "wb");
        REQUIRE(file_ != nullptr);
    }
    TraceFile(const TraceFile&) = delete;
    TraceFile& operator=(const TraceFile&) = delete;
    ~TraceFile()
    {
        if (file_ != nullptr) std::fclose(file_);
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    // The stream to give monitor::Tracer::to().
    std::FILE* file() const { return file_; }

    // Everything written so far.
    std::string text() const
    {
        std::fflush(file_);
        std::ifstream in(path_, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

private:
    std::filesystem::path path_;
    std::FILE* file_ = nullptr;
};

}  // namespace sim36::tests
