// A host file that should exist does not.  what() reads
// `file "<path>" does not exist`, or, when the file's folder is missing too,
// `folder "<folder>" does not exist (for "<path>")`.  A command file reports
// it as is; the entry point reports `not found: <path>` when the file was the
// startup file or script itself.
#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>

namespace sim36::storage {

class FileNotFoundError : public std::runtime_error {
public:
    // `directoryMissing` selects the wording for a path whose parent folder
    // does not exist either.
    explicit FileNotFoundError(const std::string& path, bool directoryMissing = false)
        : std::runtime_error(message(path, directoryMissing)), path_(path) {}
    const std::string& path() const { return path_; }

    // Builds the error for `path` (made absolute), choosing the wording by
    // whether its parent directory exists.
    static FileNotFoundError forPath(const std::string& path);

private:
    static std::string message(const std::string& path, bool directoryMissing)
    {
        if (!directoryMissing) return "file \"" + path + "\" does not exist";
        const std::string folder = std::filesystem::path(path).parent_path().string();
        return "folder \"" + folder + "\" does not exist (for \"" + path + "\")";
    }

    std::string path_;
};

inline FileNotFoundError FileNotFoundError::forPath(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path full = std::filesystem::absolute(path, ec);
    if (ec) return FileNotFoundError(path);
    full = full.lexically_normal();
    const bool directoryMissing = !std::filesystem::is_directory(full.parent_path(), ec);
    return FileNotFoundError(full.string(), directoryMissing);
}

}  // namespace sim36::storage
