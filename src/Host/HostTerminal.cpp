#include "Host/HostTerminal.h"

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <io.h>
#define SIM36_ISATTY _isatty
#define SIM36_FILENO _fileno
#else
#include <unistd.h>
#define SIM36_ISATTY isatty
#define SIM36_FILENO fileno
#endif

namespace sim36::host {

namespace {

std::filesystem::path environmentPath(const char* name)
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? std::filesystem::path(value) : std::filesystem::path();
}

}  // namespace

bool HostTerminal::inputIsTerminal()
{
    return SIM36_ISATTY(SIM36_FILENO(stdin)) != 0;
}

std::filesystem::path HostTerminal::userStateDirectory()
{
#ifdef _WIN32
    std::filesystem::path root = environmentPath("LOCALAPPDATA");
    if (root.empty()) {
        root = environmentPath("USERPROFILE");
        if (!root.empty()) root /= "AppData/Local";
    }
#elif defined(__APPLE__)
    std::filesystem::path root = environmentPath("HOME");
    if (!root.empty()) root /= "Library/Application Support";
#else
    std::filesystem::path root = environmentPath("XDG_STATE_HOME");
    if (root.empty()) {
        root = environmentPath("HOME");
        if (!root.empty()) root /= ".local/state";
    }
#endif
    return root;
}

}  // namespace sim36::host
