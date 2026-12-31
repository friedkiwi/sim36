// The host file-system calls that differ between operating systems: locks,
// durable flushes, 64-bit seeks, owner-only permissions, the temporary
// directory and the rename that replaces a file whole.  Everything above
// this layer works on std::FILE and std::filesystem and never names a
// platform.
#pragma once

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

namespace sim36::host {

// Closes a std::FILE held by a std::unique_ptr.  A named deleter, because a
// program may not take the address of a standard library function such as
// std::fclose.
struct FileCloser {
    void operator()(std::FILE* f) const noexcept { std::fclose(f); }
};
using UniqueFile = std::unique_ptr<std::FILE, FileCloser>;

class HostFile {
public:
    // An advisory lock on an open image file.  The lock lives on the file
    // itself, not on a sidecar file, so it follows the file however its path
    // is spelled and the operating system drops it on every exit - a crash
    // or Ctrl-C included.  POSIX hosts use an open-file-description lock
    // where the host has one (Linux) and flock() elsewhere; both conflict
    // between two opens in one process as well.  Windows uses LockFileEx on
    // one byte far past the end of the file, so the lock is advisory there
    // too and never blocks a plain read of the file.
    enum class LockResult {
        Locked,        // held until unlock() or the file is closed
        Held,          // another open of the file holds a conflicting lock
        Unsupported,   // the file system offers no locks; nothing is held
    };
    static LockResult lock(std::FILE* f, bool exclusive, std::string& why);
    static void unlock(std::FILE* f);

    // Flush the C buffer and ask the host to put the file's data on stable
    // storage (F_FULLFSYNC on macOS, fsync elsewhere on POSIX, _commit on
    // Windows).  False when either step failed.
    static bool sync(std::FILE* f);

    // The file's length in bytes, leaving the position at the start; -1
    // when the host cannot seek it.  Works past 2 GiB on every host.
    static long long length(std::FILE* f);
    // Seek to an absolute 64-bit offset.  False on failure.
    static bool seek(std::FILE* f, long long offset);

    // Create a new file and open it for binary writing.  Null with errno set
    // on failure: EEXIST when something already has that name, which is then
    // left alone.  Use this and not the "x" mode of std::fopen: a MinGW
    // program runs on msvcrt.dll, which fails that mode with EINVAL.
    static UniqueFile createNew(const std::filesystem::path& path);

    // Create a new, empty file that only its owner can read and write.  The
    // file is created with those permissions in one step, so no other user
    // can open it between its creation and its first byte, and an existing
    // file or a symbolic link at `path` is refused rather than followed.
    // Callers that put files in the shared temporary directory use this
    // before writing to them.  0 on success, else the host's errno (EEXIST
    // when something already has that name).  On Windows the file is
    // created exclusively; its temporary directory is already per user.
    static int createPrivate(const std::string& path);

    // Create a new directory that only its owner can enter (mode 0700), for
    // scratch folders in the shared temporary directory.  An existing file,
    // directory or link at `path` is refused rather than reused, so a folder
    // someone else made in advance is never written into.  0 on success,
    // else the host's errno (EEXIST when the name is taken).  On Windows the
    // directory is created exclusively; its temporary directory is already
    // per user.
    static int createPrivateDirectory(const std::string& path);

    // `digits` hexadecimal digits drawn straight from the host's random
    // source (std::random_device), four bits a digit, for the unpredictable
    // part of a temporary file or folder name.
    static std::string randomHex(int digits);

    // The host's directory for temporary files.  Throws
    // std::filesystem::filesystem_error when the host names none.
    static std::filesystem::path temporaryDirectory();

    // The per-user folder for data SIM/36 can fetch again, such as the
    // installation media `autoinstall` downloads: %LOCALAPPDATA%\SIM36\cache
    // on Windows, ~/Library/Caches/SIM36 on macOS, and $XDG_CACHE_HOME/sim36
    // (~/.cache/sim36) elsewhere.  The folder is not created.  Throws
    // std::runtime_error when the host names no home or profile folder.
    static std::filesystem::path userCacheDirectory();

    // The per-user folder for files SIM/36 keeps for the user:
    // %LOCALAPPDATA%\SIM36 on Windows, ~/Library/Application Support/SIM36 on
    // macOS, and $XDG_DATA_HOME/sim36 (~/.local/share/sim36) elsewhere.  Not
    // created; throws as userCacheDirectory() does.
    static std::filesystem::path userDataDirectory();

    // Rename `temporary` over `target` in one step, so a reader sees either
    // the old file or the new one, never a mixture.  The first form reports
    // failure through `ec`; the second throws filesystem_error.
    static void replace(const std::filesystem::path& temporary, const std::filesystem::path& target,
                        std::error_code& ec);
    static void replace(const std::filesystem::path& temporary, const std::filesystem::path& target);

    // Whether replace() may put a file at `target`: there is none, or one
    // that is neither read-only nor a folder, nor held by another program
    // where that matters (Windows).  `openHere`: this process has the file
    // open and will have closed it by then.  `why` says what is in the way.
    static bool mayReplace(const std::filesystem::path& target, bool openHere, std::string& why);

    // Make standard output flush at every newline, so a driver reading this
    // process through a pipe sees each monitor line as it is written.  The
    // Windows runtime treats line buffering as full buffering, so there the
    // stream is made unbuffered instead.
    static void lineBufferStandardOutput();
};

}  // namespace sim36::host
