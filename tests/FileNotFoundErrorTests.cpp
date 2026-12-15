// Missing host files are reported in plain words.
#include <doctest/doctest.h>

#include <filesystem>
#include <string>

#include "Storage/FileNotFoundError.h"

using sim36::storage::FileNotFoundError;

TEST_CASE("file not found: a missing file in an existing folder names the file")
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path();
    const std::string path = (folder / "sim36-no-such-file-7f3a.img").string();
    FileNotFoundError e = FileNotFoundError::forPath(path);
    const std::string expected = "file \"" + std::filesystem::path(path).lexically_normal().string() + "\" does not exist";
    CHECK(std::string(e.what()) == expected);
    CHECK(std::string(e.what()).find("Could not find") == std::string::npos);
}

TEST_CASE("file not found: a missing folder is named as the missing part")
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "sim36-no-such-folder-7f3a";
    const std::string path = (folder / "a.img").string();
    FileNotFoundError e = FileNotFoundError::forPath(path);
    const std::string full = std::filesystem::path(path).lexically_normal().string();
    const std::string missing = std::filesystem::path(full).parent_path().string();
    CHECK(std::string(e.what()) == "folder \"" + missing + "\" does not exist (for \"" + full + "\")");
    CHECK(e.path() == full);
}
