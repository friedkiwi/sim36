#!/bin/sh
# Host-boundary gate: operating-system specifics live in src/Host only.
# src/Gui is left out: it is the Windows user interface and holds no emulator
# code.
#
# Outside src/Host and src/Gui this fails on
#   - a preprocessor conditional on a platform macro (_WIN32, __APPLE__,
#     __linux__, _MSC_VER, ...);
#   - an include of an operating-system header (windows.h, winsock2.h,
#     unistd.h, fcntl.h, sys/*, arpa/*, netinet/*, mach-o/*, io.h, ...);
#   - a direct call of an OS file, lock, clock or socket API, or of the
#     std::filesystem rename/temp-directory calls that src/Host/HostFile
#     wraps (lock, sync, replace, temporaryDirectory).
# Everywhere, src/Host and src/Gui included, it fails on the "x" mode of
# fopen, which msvcrt.dll refuses; use HostFile::createNew.
# Add a host call to a src/Host class instead.  A file that truly cannot
# move is listed, with its reason, in test/host-boundary-allowlist.txt.
#
# usage: host-boundary.sh [ROOT]   (ROOT holds src/; default: the checkout)
#        host-boundary.sh --self-test
# The self-test runs the gate over test/host-boundary-fixture, whose src/
# breaks the rule on purpose, and passes only when exactly the lines in its
# expected.txt are reported.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
if [ "${1:-}" = "--self-test" ]; then
    fixture=$here/test/host-boundary-fixture
    got=$(sh "$0" "$fixture" | sed -n 's/^  \([^ ]*\): .*/\1/p')
    want=$(tr -d '\r' < "$fixture/expected.txt")
    if [ "$got" != "$want" ]; then
        echo "host-boundary self-test: reported"
        printf '%s\n' "$got" | sed 's/^/  /'
        echo "expected"
        printf '%s\n' "$want" | sed 's/^/  /'
        exit 1
    fi
    echo "host-boundary self-test: the fixture's violations are reported, and nothing else"
    exit 0
fi
root=${1:-$here}
allowlist=$here/test/host-boundary-allowlist.txt
if [ ! -d "$root/src" ]; then
    echo "host-boundary: no src/ under $root"
    exit 1
fi

# Word edges spelled for every grep -E (GNU, BSD and Git for Windows).
L='(^|[^A-Za-z0-9_])'
R='([^A-Za-z0-9_]|$)'
platform='_WIN32|_WIN64|WIN32|_WINDOWS|__WINDOWS__|__CYGWIN__|__MINGW32__|__MINGW64__|_MSC_VER|__APPLE__|__MACH__|TARGET_OS_[A-Z_]+|__linux__|__linux|__gnu_linux__|__unix__|__unix|__FreeBSD__|__NetBSD__|__OpenBSD__|__DragonFly__|__sun|_AIX|__ANDROID__|__HAIKU__|_POSIX_VERSION'
conditional="^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif|elifdef|elifndef)[^A-Za-z0-9_](.*[^A-Za-z0-9_])?(${platform})${R}"
headers='windows\.h|winsock\.h|winsock2\.h|ws2tcpip\.h|winbase\.h|winnt\.h|wincon\.h|shlobj\.h|io\.h|direct\.h|process\.h|share\.h|conio\.h|unistd\.h|fcntl\.h|poll\.h|netdb\.h|dlfcn\.h|pthread\.h|termios\.h|dirent\.h|execinfo\.h|pwd\.h|grp\.h|spawn\.h|syslog\.h|libproc\.h|sys/[^>]*|arpa/[^>]*|netinet/[^>]*|net/[^>]*|mach/[^>]*|mach-o/[^>]*|CoreFoundation/[^>]*'
include="^[[:space:]]*#[[:space:]]*include[[:space:]]*<(${headers})>"
calls='fsync|fdatasync|fcntl|flock|_commit|_get_osfhandle|_fileno|fileno|fseeko|ftello|_fseeki64|_ftelli64|chmod|_chmod|umask|gmtime_r|gmtime_s|localtime_r|localtime_s|clock_gettime|gettimeofday|QueryPerformanceCounter|GetTickCount|GetTickCount64|LockFileEx|UnlockFileEx|FlushFileBuffers|MoveFileExA?W?|ReplaceFileA?W?|GetLastError|WSAStartup|WSAGetLastError|closesocket|setsockopt|getsockopt|socket|bind|listen|accept|getaddrinfo|ioctlsocket|isatty|_isatty|getpid|_getpid|mkstemp|tmpnam|temp_directory_path|rename'
exclusive='fopen[[:space:]]*\(.*"[wa][b+]*x[b+]*"'
call="${L}(${calls})[[:space:]]*\\("

# Platform conditionals and headers count on every line.  API names count
# outside comments only, so prose may still name what a host call wraps;
# member calls (x.open(, p->rename() and other classes' functions
# (Sockets::accept) are not OS calls, but std::filesystem::, fs:: and the
# C library's std::rename / std::tmpnam are.
hits=$(cd "$root" && {
    grep -rnE -i "$include" src
    grep -rnE "$conditional" src
    grep -rnE "$call" src | tr -d '\r' |
        sed -e 's#//.*##' |
        grep -vE '^[^:]*:[0-9]+:[[:space:]]*(\*|/\*)' |
        sed -E -e 's/std::filesystem::/ /g' -e 's/(^|[^A-Za-z0-9_])fs::/\1 /g' \
               -e 's/std::(rename|tmpnam)/ \1/g' \
               -e "s/(\\.|->|[A-Za-z0-9_]::)(${calls})[[:space:]]*\\(/\\1member_(/g" |
        grep -E "$call"
} | tr -d '\r' | grep -vE '^src/(Host|Gui)/'
    # In every folder: the runtime of a MinGW build does not know this mode.
    cd "$root" && grep -rnE "$exclusive" src | tr -d '\r')
hits=$(printf '%s\n' "$hits" | cut -d: -f1,2 | sort -t: -k1,1 -k2,2n -u)

if [ -f "$allowlist" ]; then
    allowed=$(tr -d '\r' < "$allowlist" | sed -e 's/#.*//' -e 's/[[:space:]]*$//' | grep -v '^$')
    for file in $allowed; do
        hits=$(printf '%s\n' "$hits" | grep -vF "$file:")
    done
fi
hits=$(printf '%s\n' "$hits" | grep -v '^$')

if [ -n "$hits" ]; then
    echo "host-boundary: operating-system specifics outside src/Host:"
    for at in $hits; do
        file=${at%%:*}
        line=${at#*:}
        printf '  %s: %s\n' "$at" "$(sed -n "${line}p" "$root/$file" | tr -d '\r' | sed 's/^[[:space:]]*//')"
    done
    echo "Wrap them in a src/Host class, or justify the file in test/host-boundary-allowlist.txt."
    exit 1
fi
echo "host-boundary: no platform conditionals, OS headers or OS calls outside src/Host"
exit 0
