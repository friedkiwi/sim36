// A client WebSocket, reduced to what the snusnu link needs: an upgrade with
// headers, whole binary messages in and out, Ping, and Close.  CurlWebSocket
// is the real one; the tests use a scripted one.  All calls but interrupt()
// come from one thread (the link's network thread).
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sim36::host {

class WebSocketTransport {
public:
    struct Request {
        std::string url;
        // Sent as Sec-WebSocket-Protocol; the server must select it.
        std::string subprotocol;
        // Extra headers, never including the credential.
        std::vector<std::pair<std::string, std::string>> headers;
        // A PEM bundle replacing the platform trust store, or empty.
        std::string caFile;
        std::chrono::milliseconds timeout{15000};
        // Polled while connecting; true abandons the attempt.
        std::function<bool()> abandon;
    };

    // How a failure should be retried.
    enum class Failure {
        None,
        Transient,   // retry promptly, with backoff
        Rejected,    // the server refused us (401/403/426, a TLS failure): wait long
        Fatal,       // our configuration is wrong: retrying cannot help
    };

    struct Result {
        Failure failure = Failure::None;
        int httpStatus = 0;
        std::string message;   // never contains the credential
        bool ok() const { return failure == Failure::None; }
    };

    enum class Receive { Message, Nothing, Closed, Error };

    virtual ~WebSocketTransport() = default;

    // Open the connection and complete the upgrade.  `bearer` goes in an
    // Authorization header and nowhere else.
    virtual Result connect(const Request& request, const std::string& bearer) = 0;
    // Wait up to `wait` for one whole message, or until interrupt().  A
    // message already received is returned without waiting.  Ping/Pong
    // frames are handled here and only refresh lastFrameAt().  On Closed,
    // closeCode/closeReason hold the peer's Close frame (code 0 when it had
    // none).
    virtual Receive receive(std::string& message, std::chrono::milliseconds wait) = 0;
    // The one call that may come from another thread, at any time between
    // construction and destruction: a receive() waiting now returns Nothing
    // promptly, and with none waiting the next one does not block.  The
    // link calls it when the emulator queues work or the line is stopped.
    virtual void interrupt() = 0;
    virtual bool sendBinary(const std::string& message) = 0;
    virtual bool sendPing() = 0;
    // Best-effort Close frame, then release the connection.
    virtual void close(int code, const std::string& reason) = 0;
    // When any frame (data or control) last arrived.
    virtual std::chrono::steady_clock::time_point lastFrameAt() const = 0;
    virtual int closeCode() const = 0;
    virtual std::string closeReason() const = 0;
    virtual std::string lastError() const = 0;
};

using WebSocketFactory = std::function<std::unique_ptr<WebSocketTransport>()>;

// The libcurl WebSocket client.
std::unique_ptr<WebSocketTransport> makeCurlWebSocket();

// Which trust store a wss connection uses when no CA file is configured,
// for `show line`: "Windows certificate store", "Apple SecTrust", or the
// OpenSSL bundle/directory found on this host.
std::string describePlatformTrust();
// The libcurl version and TLS backend, e.g. "libcurl/8.22.0 OpenSSL/3.6.4".
std::string curlVersionText();

}  // namespace sim36::host
