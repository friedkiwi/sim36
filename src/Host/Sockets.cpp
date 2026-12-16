#include "Host/Sockets.h"

#include <chrono>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace sim36::host {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
NativeSocket native(SocketHandle s) { return static_cast<SOCKET>(s); }
#else
using NativeSocket = int;
NativeSocket native(SocketHandle s) { return s; }
#endif

std::string errorText(int code)
{
#ifdef _WIN32
    char* text = nullptr;
    DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                             FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(code),
                             0, reinterpret_cast<char*>(&text), 0, nullptr);
    std::string s = n != 0 && text != nullptr ? std::string(text, n) : "socket error " + std::to_string(code);
    if (text != nullptr) LocalFree(text);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
#else
    return std::strerror(code);
#endif
}

int lastErrorCode()
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

std::string lastError() { return errorText(lastErrorCode()); }

// A bind refused because the port is taken or forbidden.  On Windows the
// usual cause of an "access denied" bind is not another program but a port
// range the system has reserved (Hyper-V, WSL and Docker reserve blocks of
// ports dynamically), which no listener can see without asking.
std::string bindError(int code)
{
    std::string text = errorText(code);
#ifdef _WIN32
    if (code == WSAEACCES || code == WSAEADDRINUSE)
        text += " (the port may be in a range Windows has reserved; list the reserved ranges with "
                "`netsh int ipv4 show excludedportrange protocol=tcp` and choose a port outside them)";
#endif
    return text;
}

int startupResult = 0;

std::string peerText(const sockaddr_in& addr)
{
    char text[INET_ADDRSTRLEN] = {};
    if (inet_ntop(AF_INET, const_cast<in_addr*>(&addr.sin_addr), text, sizeof text) == nullptr) return "?";
    return std::string(text) + ":" + std::to_string(ntohs(addr.sin_port));
}

}  // namespace

bool Sockets::initialize(std::string& error)
{
#ifdef _WIN32
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data;
        startupResult = WSAStartup(MAKEWORD(2, 2), &data);
    });
    if (startupResult != 0) {
        error = "WSAStartup failed: " + errorText(startupResult);
        return false;
    }
#else
    (void)startupResult;
    (void)error;
#endif
    return true;
}

SocketHandle Sockets::listenOn(const std::string& host, int port, std::string& error)
{
    if (!initialize(error)) return kInvalidSocket;
    sockaddr_in addr;
    std::memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        error = "invalid address " + host;
        return kInvalidSocket;
    }
    NativeSocket s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == native(kInvalidSocket)) {
        error = lastError();
        return kInvalidSocket;
    }
    int one = 1;
#ifdef _WIN32
    // Winsock's SO_REUSEADDR lets a second socket bind a port that a live
    // listener already owns, so two emulators would silently share one port.
    // SO_EXCLUSIVEADDRUSE is the Windows way to make that a bind error; a
    // port in TIME_WAIT is reusable there without any option.
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#else
    // SO_REUSEADDR lets a bind reclaim a port in TIME_WAIT left by a
    // previous emulator that exited a moment ago; on POSIX systems it does
    // not permit two live listeners on one port, so a genuine conflict still
    // surfaces.
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        error = bindError(lastErrorCode());
        close(static_cast<SocketHandle>(s));
        return kInvalidSocket;
    }
    if (listen(s, 16) != 0) {
        error = lastError();
        close(static_cast<SocketHandle>(s));
        return kInvalidSocket;
    }
    return static_cast<SocketHandle>(s);
}

bool Sockets::waitReadable(SocketHandle s, int milliseconds)
{
    if (s == kInvalidSocket) return false;
    // poll, not select: select's fd_set is a fixed-size bitmap and FD_SET on
    // a descriptor at or above FD_SETSIZE writes outside it.
#ifdef _WIN32
    WSAPOLLFD p;
    p.fd = native(s);
    p.events = POLLRDNORM;
    p.revents = 0;
    int n = WSAPoll(&p, 1, milliseconds);
#else
    pollfd p;
    p.fd = native(s);
    p.events = POLLIN;
    p.revents = 0;
    int n = ::poll(&p, 1, milliseconds);
    if (n < 0 && errno == EINTR) return false;
#endif
    if (n < 0) return true;   // let the caller's recv/accept report the error
    return n > 0;            // readable, hung up or in error: the caller's call reports which
}

bool Sockets::waitWritable(SocketHandle s, int milliseconds)
{
    if (s == kInvalidSocket) return false;
#ifdef _WIN32
    WSAPOLLFD p;
    p.fd = native(s);
    p.events = POLLWRNORM;
    p.revents = 0;
    int n = WSAPoll(&p, 1, milliseconds);
#else
    pollfd p;
    p.fd = native(s);
    p.events = POLLOUT;
    p.revents = 0;
    int n = ::poll(&p, 1, milliseconds);
    if (n < 0 && errno == EINTR) return false;
#endif
    if (n < 0) return true;
    return n > 0;
}

SocketHandle Sockets::accept(SocketHandle listener, std::string& peer)
{
    sockaddr_in addr;
    std::memset(&addr, 0, sizeof addr);
#ifdef _WIN32
    int len = sizeof addr;
#else
    socklen_t len = sizeof addr;
#endif
    NativeSocket s = ::accept(native(listener), reinterpret_cast<sockaddr*>(&addr), &len);
    if (s == native(kInvalidSocket)) {
        peer.clear();
        return kInvalidSocket;
    }
    peer = peerText(addr);
    return static_cast<SocketHandle>(s);
}

int Sockets::recv(SocketHandle s, uint8_t* buffer, int length)
{
#ifdef _WIN32
    int got = ::recv(native(s), reinterpret_cast<char*>(buffer), length, 0);
    return got == SOCKET_ERROR ? -1 : got;
#else
    for (;;) {
        ssize_t got = ::recv(s, buffer, static_cast<size_t>(length), 0);
        if (got < 0 && errno == EINTR) continue;
        return got < 0 ? -1 : static_cast<int>(got);
    }
#endif
}

bool Sockets::sendAll(SocketHandle s, const uint8_t* buffer, int length, int timeoutMilliseconds, bool* timedOut)
{
    if (timedOut != nullptr) *timedOut = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMilliseconds);
    int sent = 0;
    while (sent < length) {
        // Each send blocks for at most the socket's SO_SNDTIMEO (set by
        // setSendTimeout); the deadline bounds a client that drains a few
        // bytes at a time just often enough to defeat the per-call limit.
        if (timeoutMilliseconds > 0 && std::chrono::steady_clock::now() >= deadline) {
            if (timedOut != nullptr) *timedOut = true;
            return false;
        }
#ifdef _WIN32
        int n = ::send(native(s), reinterpret_cast<const char*>(buffer + sent), length - sent, 0);
        if (n == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAETIMEDOUT && timedOut != nullptr) *timedOut = true;
            return false;
        }
#else
        ssize_t n = ::send(s, buffer + sent, static_cast<size_t>(length - sent), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && timedOut != nullptr) *timedOut = true;
            return false;
        }
#endif
        sent += static_cast<int>(n);
    }
    return true;
}

void Sockets::setNoDelay(SocketHandle s)
{
    int one = 1;
    setsockopt(native(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
}

void Sockets::setKeepAlive(SocketHandle s)
{
    int one = 1;
    setsockopt(native(s), SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&one), sizeof one);
}

void Sockets::setSendTimeout(SocketHandle s, int milliseconds)
{
#ifdef _WIN32
    DWORD ms = static_cast<DWORD>(milliseconds);
    setsockopt(native(s), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
#else
    timeval tv;
    tv.tv_sec = milliseconds / 1000;
    tv.tv_usec = (milliseconds % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}

void Sockets::shutdown(SocketHandle s)
{
    if (s == kInvalidSocket) return;
#ifdef _WIN32
    ::shutdown(native(s), SD_BOTH);
#else
    ::shutdown(s, SHUT_RDWR);
#endif
}

void Sockets::close(SocketHandle s)
{
    if (s == kInvalidSocket) return;
#ifdef _WIN32
    closesocket(native(s));
#else
    ::close(s);
#endif
}

}  // namespace sim36::host
