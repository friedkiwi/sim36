// The one place the host layer touches BSD sockets, with the Winsock shim
// behind the same names.  Everything above this is transport logic that
// does not care which socket library it runs on.
#pragma once

#include <cstdint>
#include <string>

namespace sim36::host {

#ifdef _WIN32
using SocketHandle = unsigned long long;   // SOCKET
constexpr SocketHandle kInvalidSocket = ~static_cast<SocketHandle>(0);
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
#endif

class Sockets {
public:
    // Start the socket library once (WSAStartup on Windows).  False, and a
    // message, when it cannot be started.
    static bool initialize(std::string& error);

    // A bound, listening TCP socket on host:port.  On POSIX SO_REUSEADDR is
    // set so a bind can reclaim a port left in TIME_WAIT by an emulator that
    // exited a moment ago; on Windows SO_EXCLUSIVEADDRUSE is set instead,
    // because Winsock's SO_REUSEADDR would let two listeners share a port.
    // kInvalidSocket and a message on failure.
    static SocketHandle listenOn(const std::string& host, int port, std::string& error);

    // Wait up to `milliseconds` for the socket to become readable (or, for a
    // listener, to have a pending connection).  False on timeout; true when
    // readable or when the socket is in error, so a caller always proceeds
    // to the call that reports the error.
    static bool waitReadable(SocketHandle s, int milliseconds);
    // The same, for room to write.
    static bool waitWritable(SocketHandle s, int milliseconds);

    // Accept one connection; `peer` receives "address:port".  kInvalidSocket
    // when the listener is closed or in error.
    static SocketHandle accept(SocketHandle listener, std::string& peer);

    // Bytes received; 0 when the peer closed; negative on error.
    static int recv(SocketHandle s, uint8_t* buffer, int length);

    // Write the whole buffer, looping over partial sends.  False on error,
    // or when the whole write has not completed within timeoutMilliseconds
    // (zero: no overall limit); *timedOut says which.  A per-call limit
    // needs setSendTimeout on the socket as well.
    static bool sendAll(SocketHandle s, const uint8_t* buffer, int length, int timeoutMilliseconds = 0,
                        bool* timedOut = nullptr);

    static void setNoDelay(SocketHandle s);
    // TCP keepalive, so a client whose host vanished is eventually noticed
    // even when nothing is being written to it.
    static void setKeepAlive(SocketHandle s);
    // SO_SNDTIMEO: a blocking send returns an error instead of waiting
    // forever on a client that has stopped reading.
    static void setSendTimeout(SocketHandle s, int milliseconds);

    // Shut both directions down, which wakes a reader blocked on the socket,
    // then release the handle.
    static void shutdown(SocketHandle s);
    static void close(SocketHandle s);
};

}  // namespace sim36::host
