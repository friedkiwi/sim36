// Read access to a ZIP archive (minizip-ng), for the autoinstall media.
//
// Entry names come from the archive, which is downloaded data: a name is
// never used as a host path unless safeRelativePath() accepts it, so an entry
// such as "../../.bashrc", "/etc/passwd" or "C:\x" can never write outside
// the folder it is extracted into.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace sim36::install {

class ZipError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ZipArchive {
public:
    // The largest entry read into memory or extracted (an IMD is about 1.3 MB).
    static constexpr long long kMaxEntryBytes = 64LL * 1024 * 1024;

    explicit ZipArchive(const std::string& path);   // throws ZipError
    ~ZipArchive();
    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;

    // Every file entry's name as the archive spells it (directories omitted).
    std::vector<std::string> entries();
    // The bytes of one entry, located by its exact name.  Throws ZipError
    // when it is missing, larger than kMaxEntryBytes, or fails to inflate.
    std::vector<uint8_t> read(const std::string& name);
    // Write one entry under `folder`, at its own relative name.  Refuses an
    // unsafe name before anything is written.  Returns the path written.
    std::string extract(const std::string& name, const std::string& folder);

    // `name` as a relative path that stays inside the folder it is joined
    // to: '/' separated, no empty, "." or ".." component, no leading '/',
    // no backslash, no drive letter or other ':' and no control character.
    // Throws ZipError naming the rule otherwise.
    static std::string safeRelativePath(const std::string& name);

private:
    void* handle_ = nullptr;
    std::string path_;
};

}  // namespace sim36::install
