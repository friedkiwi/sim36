// A communications line's host side carried by a snusnu concentrator: the
// CommLinkBackend the line model talks to, backed by one WebSocket per
// enabled line.
//
// One network thread per link owns the WebSocket and the protocol state
// (SnusnuProtocol).  The emulator thread talks to it through a command
// queue, and takes what arrives from the event queue (pollEvent); nothing
// on the network thread touches guest state, it only rings the doorbell.
//
// The network thread is event-driven: it sleeps in the transport's receive()
// until a frame arrives, the next timer (ping, read deadline, welcome
// deadline, a deferred open) is due, or the emulator thread queues a command
// or credit, or stops the line, which interrupts the wait.  It never wakes
// on a fixed tick.
//
// Connection policy, as the bundled Rust router's:
//   - wss:// always, ws:// only to a loopback address;
//   - Ping every 5 s, the connection is dropped after 15 s without a frame;
//   - a transient failure (network, close 1001/1002/1011/1012/1013) is
//     retried after 1, 2, 4 ... 30 s with jitter;
//   - a refusal (HTTP 401/403/426, close 1008 or 4000-4999, TLS failure) is
//     reported as PermanentError and retried after 5 to 10 minutes;
//   - a configuration error (bad URL, no credential) is reported as
//     PermanentError and not retried until the line is enabled again;
//   - every reconnect starts a new epoch: circuits are never resumed;
//   - a lost connection ends a circuit as a dropped line does (CarrierLost),
//     not as a partner's disconnect, and while the link is down the line's
//     XIDs and TESTs go unanswered; the line model's own retries redial.
//
// The router credential is read when the line is enabled and kept only in
// this object; it goes into the upgrade's Authorization header and nowhere
// else, and every log line is scrubbed of it.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/CommLinkBackend.h"
#include "Host/SnusnuProtocol.h"
#include "Host/WebSocketTransport.h"

namespace sim36::host {

struct SnusnuLinkSettings {
    std::string name;            // "line1 snusnu"
    std::string url;
    std::string caFile;
    std::string softwareVersion; // X-Snusnu-Software-Version
    SnusnuOptions protocol;
    // Produces the credential when the line is enabled; false and a message
    // (which must not contain the credential) when it cannot.
    std::function<bool(std::string& token, std::string& error)> credential;
    // A fresh transport per connection attempt.  Defaults to libcurl.
    WebSocketFactory transport;
    // Back-off, overridable by tests.
    std::chrono::milliseconds firstRetry{1000};
    std::chrono::milliseconds maxRetry{30000};
    std::chrono::milliseconds rejectedRetry{5 * 60 * 1000};
    std::chrono::milliseconds pingInterval{5000};
    std::chrono::milliseconds idleTimeout{15000};
    std::chrono::milliseconds welcomeTimeout{15000};
};

// Builds the settings from a line's configuration: URL, CA file, local CP,
// partner and the credential source.
SnusnuLinkSettings snusnuSettingsFor(const configuration::CommLineConfig& line, const std::string& softwareVersion);

// "" when the URL is acceptable, else why not.
std::string validateSnusnuUrl(const std::string& url);
// Reads "env:NAME" or "file:PATH".  False and a message on failure.
bool readCredential(const std::string& source, std::string& token, std::string& error);
// The WsEnvelope body a serialized message carries ("circuit_event"), from
// its first field number; "envelope" when it cannot be read.
std::string snusnuEnvelopeName(const std::string& message);
// Replaces every occurrence of `secret` in `text`.
std::string redactSecret(std::string text, const std::string& secret);

class SnusnuLink : public devices::CommLinkBackend {
public:
    explicit SnusnuLink(SnusnuLinkSettings settings);
    ~SnusnuLink() override;
    SnusnuLink(const SnusnuLink&) = delete;
    SnusnuLink& operator=(const SnusnuLink&) = delete;

    std::string name() const override { return settings_.name; }
    void setDoorbell(std::function<void()> doorbell) override;
    void enable() override;
    void terminate() override;
    bool sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal) override;
    bool sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal) override;
    bool contact() override;
    devices::CommLinkSend sendPiu(const std::vector<uint8_t>& piu) override;
    void disconnect() override;
    bool pollEvent(devices::CommLinkEvent& out, bool canTakePiu = true) override;
    devices::CommLinkStatus status() const override;

    // Called on the network thread for every log line (already scrubbed).
    void setLogSink(std::function<void(const std::string&)> sink);
    // Called on the network thread for every WebSocket message, sent (->) or
    // received (<-), by envelope type and size.  Never the payload.
    void setFrameSink(std::function<void(const std::string&)> sink);
    // The most recent log lines, oldest first.
    std::vector<std::string> recentLog() const;
    // Router UUID, NETID and epoch from the current welcome, for `show`.
    std::string identity() const;

    static constexpr std::size_t kSendQueueLimit = 64 * 1024;
    static constexpr std::size_t kLogLimit = 64;

private:
    struct Command {
        enum Kind { Xid, Test, Contact, Piu, Disconnect } kind = Xid;
        std::vector<uint8_t> data;
        bool response = false;
        bool pollFinal = false;
    };

    void run();
    void runConnected(WebSocketTransport& socket, const std::string& token);
    bool stopping() const { return stop_.load(); }
    // Waits out a reconnect delay.  What the line sends meanwhile has no
    // carrier: an XID or TEST is reported unanswered at once (Timeout), so
    // the line model's retries, not a stale replay after the reconnect,
    // place the next call; contact, disconnect and PIUs are dropped.
    void waitOffline(std::chrono::milliseconds delay);
    void drainOffline();
    void pump(SnusnuProtocol& protocol, WebSocketTransport* socket, std::chrono::steady_clock::time_point now);
    void log(const std::string& line);
    void frame(bool outbound, const std::string& message);
    void queueEvent(devices::CommLinkEventKind kind, const std::string& detail);
    void ring();
    void wake();

    SnusnuLinkSettings settings_;
    std::unique_ptr<SnusnuProtocol> protocol_;   // network thread only, while running

    mutable std::mutex gate_;
    std::condition_variable wake_;
    std::function<void()> doorbell_;
    std::function<void(const std::string&)> logSink_;
    std::function<void(const std::string&)> frameSink_;
    std::deque<Command> commands_;
    std::deque<devices::CommLinkEvent> events_;
    std::deque<std::string> recentLog_;
    std::size_t consumedPending_ = 0;
    std::size_t outstandingSend_ = 0;
    bool refusedSend_ = false;
    bool enabled_ = false;
    bool circuitOpen_ = false;
    devices::CommLinkStatus status_;
    std::string identity_;
    std::string secret_;          // for scrubbing only; the network thread has its own copy
    // The connected transport, for wake() to interrupt its receive(); set
    // and cleared by the network thread, under gate_.
    WebSocketTransport* active_ = nullptr;

    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace sim36::host
