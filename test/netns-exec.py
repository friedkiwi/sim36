#!/usr/bin/env python3
"""Run one test command in a private network namespace (Linux).

    netns-exec.py <command> [args...]   run the command isolated
    netns-exec.py --probe               exit 0 when isolation works here

The gates bind fixed loopback ports (2300 for the multiplexer, 2301..2306 for
the stations, and others).  Inside a new user + network namespace the process
has a loopback interface of its own, so any number of gates, and any number of
test suites on one machine, can bind the same ports at the same time.

The namespace is made with unshare(2) directly, the loopback is brought up
with the SIOCSIFFLAGS ioctl, and the command is then exec'd.  That needs only
the kernel and this interpreter: no util-linux unshare(1), no iproute2 ip(8),
and the command keeps the caller's own uid and gid (it is not mapped to a
namespace root), so file-permission behaviour inside a gate is unchanged.

Environment:
  SIM36_TEST_NETNS=0       run on the host network, without a namespace (set
                           by CMake for a test labelled `network`, which needs
                           the real network; also usable by hand)
  SIM36_TEST_PORT_LOCK     on the host network (SIM36_TEST_NETNS=0, or the
                           namespace cannot be made at run time although it
                           could at configure time) the command runs holding
                           an exclusive lock on this file, so the fixed-port
                           tests of every suite of this user still run one at
                           a time; the default is /tmp/sim36-test-ports-<uid>.lock
                           (not TMPDIR, which CTest makes private to each test)

The command gets SIM36_TEST_PORTS_ISOLATED (`netns` or `lock`), so a test
binary that isolates itself (sim36_tests does) knows it already is.
"""
import ctypes
import fcntl
import os
import socket
import struct
import sys

CLONE_NEWUSER = 0x10000000
CLONE_NEWNET = 0x40000000
SIOCGIFFLAGS = 0x8913
SIOCSIFFLAGS = 0x8914
IFF_UP = 0x1


class Unavailable(Exception):
    pass


def _write(path, text):
    with open(path, "w") as f:
        f.write(text)


def enter_private_network():
    """Move this process into a new user + network namespace, loopback up."""
    if not sys.platform.startswith("linux"):
        raise Unavailable("network namespaces are Linux-only")
    uid, gid = os.getuid(), os.getgid()
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0:
        e = ctypes.get_errno()
        raise Unavailable("unshare(CLONE_NEWUSER|CLONE_NEWNET): %s" % os.strerror(e))
    try:
        # Map the caller's ids onto themselves; setgroups must be denied
        # before an unprivileged process may write gid_map.
        _write("/proc/self/setgroups", "deny")
        _write("/proc/self/uid_map", "%d %d 1" % (uid, uid))
        _write("/proc/self/gid_map", "%d %d 1" % (gid, gid))
    except OSError as e:
        raise Unavailable("user namespace id mapping: %s" % e)
    # A new network namespace starts with its loopback down.  This process
    # still holds CAP_NET_ADMIN over the namespace it created (until exec).
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        ifr = fcntl.ioctl(s, SIOCGIFFLAGS, struct.pack("16sH14x", b"lo", 0))
        flags = struct.unpack("16sH", ifr[:18])[1]
        fcntl.ioctl(s, SIOCSIFFLAGS, struct.pack("16sH14x", b"lo", flags | IFF_UP))
    except OSError as e:
        # Restricted user namespaces (AppArmor on newer Ubuntu) get here.
        raise Unavailable("bringing up the loopback: %s" % e)
    finally:
        s.close()


def probe():
    """Isolation works when the private loopback accepts a connection."""
    enter_private_network()
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.bind(("127.0.0.1", 0))
    server.listen(1)
    client = socket.create_connection(server.getsockname(), timeout=5)
    client.close()
    server.close()


def namespace_failure():
    """Try the namespace in a child first: a half-made one cannot be left.

    Returns None when it works, else the reason it does not."""
    read_end, write_end = os.pipe()
    pid = os.fork()
    if pid == 0:
        os.close(read_end)
        try:
            enter_private_network()
            os._exit(0)
        except Exception as e:  # report anything, never return into the caller
            os.write(write_end, str(e).encode(errors="replace"))
            os._exit(1)
    os.close(write_end)
    reason = b""
    while True:
        chunk = os.read(read_end, 4096)
        if not chunk:
            break
        reason += chunk
    os.close(read_end)
    _, status = os.waitpid(pid, 0)
    if os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0:
        return None
    return reason.decode(errors="replace") or "the namespace probe failed"


def run_serialised(argv, reason):
    lock_path = os.environ.get("SIM36_TEST_PORT_LOCK") or "/tmp/sim36-test-ports-%d.lock" % os.getuid()
    print("netns-exec: no private network namespace (%s); running on the host network, "
          "serialised on %s" % (reason, lock_path), file=sys.stderr)
    fd = os.open(lock_path, os.O_RDWR | os.O_CREAT, 0o600)
    fcntl.flock(fd, fcntl.LOCK_EX)
    os.set_inheritable(fd, True)   # the lock lives as long as the command
    os.environ["SIM36_TEST_PORTS_ISOLATED"] = "lock"
    os.execvp(argv[0], argv)


def main(argv):
    if argv[:1] == ["--probe"]:
        try:
            probe()
        except (Unavailable, OSError) as e:
            print("netns-exec: %s" % e, file=sys.stderr)
            return 1
        return 0
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    if os.environ.get("SIM36_TEST_NETNS", "") == "0":
        run_serialised(argv, "SIM36_TEST_NETNS=0")
    reason = namespace_failure()
    if reason is not None:
        run_serialised(argv, reason)
    enter_private_network()
    os.environ["SIM36_TEST_PORTS_ISOLATED"] = "netns"
    os.execvp(argv[0], argv)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
