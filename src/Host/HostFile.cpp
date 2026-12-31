#include "Host/HostFile.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <random>

#include <fmt/format.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace sim36::host {

namespace {

#ifdef _WIN32
// The lock byte sits at 2^62, beyond any image a disk or diskette can be.
constexpr DWORD kWindowsLockOffsetHigh = 0x40000000;

// Open a new file for binary writing; 0 or the errno, EEXIST for a name taken.
int createExclusive(const std::filesystem::path& path, int& fd)
{
    return _wsopen_s(&fd, path.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _SH_DENYNO, _S_IREAD | _S_IWRITE);
}
#endif

}  // namespace

HostFile::LockResult HostFile::lock(std::FILE* f, bool exclusive, std::string& why)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) {
        why = "the file has no operating-system handle";
        return LockResult::Unsupported;
    }
    // Windows byte-range locks are mandatory: a lock over the data would
    // stop this process's own snapshot copy from reading the image.  One
    // byte far past any image's end is locked instead, which makes the lock
    // advisory - it conflicts only with another attach taking it.
    OVERLAPPED at{};
    at.OffsetHigh = kWindowsLockOffsetHigh;
    const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    if (LockFileEx(h, flags, 0, 1, 0, &at)) return LockResult::Locked;
    const DWORD error = GetLastError();
    if (error == ERROR_LOCK_VIOLATION || error == ERROR_SHARING_VIOLATION || error == ERROR_IO_PENDING) {
        why = "another open of the file holds a conflicting lock";
        return LockResult::Held;
    }
    why = fmt::format("LockFileEx failed with error {}", error);
    return LockResult::Unsupported;
#else
    const int fd = fileno(f);
#if defined(F_OFD_SETLK)
    // An open-file-description lock: whole file, owned by this open rather
    // than by the process, so a second attach in the same process conflicts
    // as well.  Unlike flock() it also works on NFS.
    struct flock range {};
    range.l_type = static_cast<short>(exclusive ? F_WRLCK : F_RDLCK);
    range.l_whence = SEEK_SET;
    range.l_start = 0;
    range.l_len = 0;
    if (::fcntl(fd, F_OFD_SETLK, &range) == 0) return LockResult::Locked;
#else
    // flock() rather than fcntl(F_SETLK): POSIX record locks belong to the
    // process (and AIX/PASE has nothing else), so two attaches in one
    // process would not see each other.
    if (::flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0) return LockResult::Locked;
#endif
    const int error = errno;
    if (error == EAGAIN || error == EACCES || error == EWOULDBLOCK) {
        why = "another open of the file holds a conflicting lock";
        return LockResult::Held;
    }
    why = std::strerror(error);
    return LockResult::Unsupported;
#endif
}

void HostFile::unlock(std::FILE* f)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) return;
    OVERLAPPED at{};
    at.OffsetHigh = kWindowsLockOffsetHigh;
    UnlockFileEx(h, 0, 1, 0, &at);
#else
    const int fd = fileno(f);
#if defined(F_OFD_SETLK)
    struct flock range {};
    range.l_type = F_UNLCK;
    range.l_whence = SEEK_SET;
    range.l_start = 0;
    range.l_len = 0;
    ::fcntl(fd, F_OFD_SETLK, &range);
#else
    ::flock(fd, LOCK_UN);
#endif
#endif
}

bool HostFile::sync(std::FILE* f)
{
    if (std::fflush(f) != 0) return false;
#ifdef _WIN32
    return _commit(_fileno(f)) == 0;
#else
#if defined(F_FULLFSYNC)
    // macOS: fsync() stops at the drive's cache; F_FULLFSYNC goes through it.
    if (::fcntl(fileno(f), F_FULLFSYNC) == 0) return true;
#endif
    return ::fsync(fileno(f)) == 0;
#endif
}

long long HostFile::length(std::FILE* f)
{
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
    long long n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return -1;
    long long n = static_cast<long long>(ftello(f));
    fseeko(f, 0, SEEK_SET);
#endif
    return n;
}

bool HostFile::seek(std::FILE* f, long long offset)
{
#ifdef _WIN32
    return _fseeki64(f, offset, SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

UniqueFile HostFile::createNew(const std::filesystem::path& path)
{
    int fd = -1;
#ifdef _WIN32
    if (const int error = createExclusive(path, fd); error != 0) {
        errno = error;
        return nullptr;
    }
    std::FILE* f = _fdopen(fd, "wb");
    if (f == nullptr) {
        const int error = errno;
        _close(fd);
        errno = error;
    }
#else
    int flags = O_CREAT | O_EXCL | O_WRONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    // The umask decides, as it does for std::fopen.
    fd = ::open(path.c_str(), flags, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH);
    if (fd < 0) return nullptr;
    std::FILE* f = ::fdopen(fd, "wb");
    if (f == nullptr) {
        const int error = errno;
        ::close(fd);
        errno = error;
    }
#endif
    return UniqueFile(f);
}

int HostFile::createPrivate(const std::string& path)
{
#ifdef _WIN32
    int fd = -1;
    if (const int error = createExclusive(path, fd); error != 0) return error;
    _close(fd);
    return 0;
#else
    int flags = O_CREAT | O_EXCL | O_WRONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags, S_IRUSR | S_IWUSR);
    if (fd < 0) return errno;
    // The umask can only remove bits, but say it outright: owner-only.
    const int error = ::fchmod(fd, S_IRUSR | S_IWUSR) == 0 ? 0 : errno;
    ::close(fd);
    return error;
#endif
}

int HostFile::createPrivateDirectory(const std::string& path)
{
#ifdef _WIN32
    return _wmkdir(std::filesystem::path(path).wstring().c_str()) == 0 ? 0 : errno;
#else
    // mkdir never follows a link at the final name: it fails with EEXIST.
    if (::mkdir(path.c_str(), S_IRWXU) != 0) return errno;
    // The umask can only remove bits, but say it outright: owner-only.
    return ::chmod(path.c_str(), S_IRWXU) == 0 ? 0 : errno;
#endif
}

std::string HostFile::randomHex(int digits)
{
    static const char kDigits[] = "0123456789abcdef";
    std::random_device source;
    std::string text;
    text.reserve(digits > 0 ? static_cast<std::size_t>(digits) : 0);
    std::uint32_t bits = 0;
    for (int i = 0; i < digits; i++) {
        // Each draw supplies 32 bits: eight digits.
        if (i % 8 == 0) bits = static_cast<std::uint32_t>(source());
        text.push_back(kDigits[bits & 15]);
        bits >>= 4;
    }
    return text;
}

std::filesystem::path HostFile::temporaryDirectory()
{
    return std::filesystem::temp_directory_path();
}

namespace {

std::string variable(const char* name)
{
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

// The folder a variable names, or std::runtime_error saying it is not set.
std::filesystem::path required(const char* name, const char* folder)
{
    const std::string value = variable(name);
    if (value.empty()) throw std::runtime_error(fmt::format("{} is not set; no per-user {} folder", name, folder));
    return std::filesystem::u8path(value);
}

#if !defined(_WIN32) && !defined(__APPLE__)
// An XDG base directory, else its default below the home folder.
std::filesystem::path xdg(const char* name, const std::filesystem::path& fallback, const char* folder)
{
    const std::filesystem::path chosen = std::filesystem::u8path(variable(name));
    return (chosen.is_absolute() ? chosen : required("HOME", folder) / fallback) / "sim36";
}
#endif

}  // namespace

std::filesystem::path HostFile::userCacheDirectory()
{
#ifdef _WIN32
    return required("LOCALAPPDATA", "cache") / "SIM36" / "cache";
#elif defined(__APPLE__)
    return required("HOME", "cache") / "Library" / "Caches" / "SIM36";
#else
    return xdg("XDG_CACHE_HOME", ".cache", "cache");
#endif
}

std::filesystem::path HostFile::userDataDirectory()
{
#ifdef _WIN32
    return required("LOCALAPPDATA", "data") / "SIM36";
#elif defined(__APPLE__)
    return required("HOME", "data") / "Library" / "Application Support" / "SIM36";
#else
    return xdg("XDG_DATA_HOME", std::filesystem::path(".local") / "share", "data");
#endif
}

void HostFile::replace(const std::filesystem::path& temporary, const std::filesystem::path& target,
                       std::error_code& ec)
{
    // std::filesystem::rename replaces an existing target in one step on
    // every host: rename(2) on POSIX, MoveFileEx with
    // MOVEFILE_REPLACE_EXISTING on Windows.
    std::filesystem::rename(temporary, target, ec);
}

void HostFile::replace(const std::filesystem::path& temporary, const std::filesystem::path& target)
{
    std::filesystem::rename(temporary, target);
}

bool HostFile::mayReplace(const std::filesystem::path& target, bool openHere, std::string& why)
{
    std::error_code ec;
    const std::filesystem::file_status status = std::filesystem::status(target, ec);
    if (status.type() == std::filesystem::file_type::not_found) return true;
    if (status.type() == std::filesystem::file_type::directory) {
        why = "is a folder";
        return false;
    }
    using std::filesystem::perms;
    if (!ec && (status.permissions() & (perms::owner_write | perms::group_write | perms::others_write)) == perms::none) {
        why = "is read-only";
        return false;
    }
#ifdef _WIN32
    if (openHere) return true;
    // Replacing a file deletes it, which every program that has it open
    // must allow.
    HANDLE h = CreateFileW(target.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        why = GetLastError() == ERROR_SHARING_VIOLATION ? "is open in another program" : "cannot be replaced";
        return false;
    }
    CloseHandle(h);
#else
    (void)openHere;
    if (::access(target.c_str(), W_OK) != 0) {
        why = "cannot be written";
        return false;
    }
#endif
    return true;
}

void HostFile::lineBufferStandardOutput()
{
#ifdef _WIN32
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
#endif
}

}  // namespace sim36::host
