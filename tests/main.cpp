// sim36_tests: doctest's runner, with the fixed-port tests kept apart from
// every other process on the machine.
//
// Some test cases start sessions whose listeners bind fixed loopback ports
// (the multiplexer's 2300, the stations' 2301..2306, printer ports).  CTest
// runs this binary through test/netns-exec.py, but it is also run by hand,
// often several copies at once from different worktrees, next to running
// sim36 instances; on the shared loopback those copies then fail with
// "Address already in use" now and then.  So the runner does what
// netns-exec.py does before any test starts:
//
//   - on Linux it moves itself into a new user + network namespace (its own
//     uid and gid mapped onto themselves) and brings that namespace's
//     loopback up, then gives up the capabilities the new namespace granted,
//     so file-permission behaviour is the same as on the host;
//   - where that cannot be done (other systems, user namespaces disabled or
//     restricted), or with SIM36_TEST_NETNS=0, it stays on the host network
//     and holds the same exclusive lock netns-exec.py takes
//     (SIM36_TEST_PORT_LOCK, default /tmp/sim36-test-ports-<uid>.lock), so
//     port-binding suites of one user run one at a time.
//
// Under netns-exec.py (SIM36_TEST_PORTS_ISOLATED set) the runner leaves
// things as they are: the process is already isolated or holds the lock.
//
// The namespace must be made while the process has a single thread, which
// is why this happens here, before doctest runs anything.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include <linux/capability.h>
#include <net/if.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#endif

namespace {

#ifdef __linux__
bool writeProcFile(const char* path, const std::string& text)
{
    int fd = ::open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    return ok;
}

// Returns an empty string on success, else why the namespace was not made.
std::string enterPrivateNetwork()
{
    const uid_t uid = ::getuid();
    const gid_t gid = ::getgid();
    if (::unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0)
        return std::string("unshare(CLONE_NEWUSER|CLONE_NEWNET): ") + std::strerror(errno);
    // setgroups must be denied before an unprivileged process may write gid_map.
    if (!writeProcFile("/proc/self/setgroups", "deny") ||
        !writeProcFile("/proc/self/uid_map", std::to_string(uid) + " " + std::to_string(uid) + " 1") ||
        !writeProcFile("/proc/self/gid_map", std::to_string(gid) + " " + std::to_string(gid) + " 1"))
        return std::string("user namespace id mapping: ") + std::strerror(errno);
    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return std::string("socket: ") + std::strerror(errno);
    ifreq ifr{};
    std::strncpy(ifr.ifr_name, "lo", IFNAMSIZ - 1);
    std::string failure;
    if (::ioctl(s, SIOCGIFFLAGS, &ifr) != 0) {
        failure = std::string("reading the loopback's flags: ") + std::strerror(errno);
    } else {
        ifr.ifr_flags = static_cast<short>(ifr.ifr_flags | IFF_UP);
        if (::ioctl(s, SIOCSIFFLAGS, &ifr) != 0)
            failure = std::string("bringing up the loopback: ") + std::strerror(errno);
    }
    ::close(s);
    if (!failure.empty())
        return failure;
    // Without an exec the capabilities the new namespace granted stay; drop
    // them all, as netns-exec.py's exec does, so CAP_DAC_OVERRIDE and the
    // like cannot change what the tests see.
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct data[2] = {};
    if (::syscall(SYS_capset, &header, data) != 0)
        return std::string("dropping capabilities: ") + std::strerror(errno);
    return {};
}

// A failure after unshare() would leave this process in a namespace it
// cannot use (no loopback), so the attempt is made in a child first.
// Returns an empty string when it works there, else the reason.
std::string namespaceFailure()
{
    int pipefd[2];
    if (::pipe(pipefd) != 0)
        return std::string("pipe: ") + std::strerror(errno);
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return std::string("fork: ") + std::strerror(errno);
    }
    if (pid == 0) {
        ::close(pipefd[0]);
        const std::string why = enterPrivateNetwork();
        if (!why.empty()) {
            [[maybe_unused]] auto n = ::write(pipefd[1], why.data(), why.size());
        }
        ::_exit(why.empty() ? 0 : 1);
    }
    ::close(pipefd[1]);
    std::string reason;
    char buffer[256];
    for (ssize_t n; (n = ::read(pipefd[0], buffer, sizeof buffer)) > 0;)
        reason.append(buffer, static_cast<size_t>(n));
    ::close(pipefd[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return {};
    return reason.empty() ? std::string("the namespace probe failed") : reason;
}
#endif

#ifndef _WIN32
void holdPortLock(const std::string& reason)
{
    const char* configured = std::getenv("SIM36_TEST_PORT_LOCK");
    const std::string path =
        configured && *configured
            ? std::string(configured)
            : "/tmp/sim36-test-ports-" + std::to_string(static_cast<long>(::getuid())) + ".lock";
    std::fprintf(stderr,
                 "sim36_tests: no private network namespace (%s); running on the host network, "
                 "serialised on %s\n",
                 reason.c_str(), path.c_str());
    // Kept open for the life of the process: the lock goes at exit.
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0)
        while (::flock(fd, LOCK_EX) != 0 && errno == EINTR) {
        }
}
#endif

void isolatePorts()
{
#ifndef _WIN32
    const char* isolated = std::getenv("SIM36_TEST_PORTS_ISOLATED");
    if (isolated && *isolated)
        return;
    const char* setting = std::getenv("SIM36_TEST_NETNS");
    if (setting && std::strcmp(setting, "0") == 0) {
        holdPortLock("SIM36_TEST_NETNS=0");
        return;
    }
#ifdef __linux__
    std::string reason = namespaceFailure();
    if (reason.empty())
        reason = enterPrivateNetwork();
    if (reason.empty())
        return;
#else
    const std::string reason = "network namespaces are Linux-only";
#endif
    holdPortLock(reason);
#endif
}

} // namespace

int main(int argc, char** argv)
{
    isolatePorts();
    doctest::Context context(argc, argv);
    return context.run();
}
