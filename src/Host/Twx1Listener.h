// The TWX1 listener of one twinax bus: the cable's end that terminals plug
// into.  A client that connects brings every station it has, at whatever
// addresses they answer; one client at a time holds the bus.  A client that
// goes away, or does not answer in time, is a cable unplugged.
//
// The listener belongs to the session, not to a machine, so a terminal can
// be plugged in before an IPL and stays plugged in across one.
//
// Threads: the listener's own thread accepts, greets and notices a client
// that hangs up; `exchange` runs on the controller's thread.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Host/Sockets.h"
#include "Host/TwinaxCable.h"
#include "Host/Twx1Protocol.h"
#include "Monitor/Tracer.h"

namespace sim36::host {

class Twx1Listener final : public TwinaxCable {
public:
    // How long a client has to greet.
    static constexpr int kGreetMilliseconds = 500;
    // How long a client has to answer a message.  Guest time stands still
    // meanwhile on the microcode CSP; on the Advanced/36 CSP only the bus's
    // own controller thread waits.
    static constexpr int kAnswerMilliseconds = 5000;
    // How many connects and hang-ups `history` keeps.
    static constexpr std::size_t kHistoryLines = 64;

    // `answerMilliseconds`: the time to answer, shorter in the tests.
    Twx1Listener(int bus, std::string host, int port, monitor::Tracer* trace,
                 int answerMilliseconds = kAnswerMilliseconds);
    ~Twx1Listener() override;
    Twx1Listener(const Twx1Listener&) = delete;
    Twx1Listener& operator=(const Twx1Listener&) = delete;

    // Throws std::runtime_error when the endpoint cannot be bound.
    void listen();

    bool connected() const override { return connected_.load(); }
    std::vector<TwinaxFrame> exchange(const std::vector<TwinaxFrame>& message) override;

    int bus() const { return bus_; }
    std::string endpoint() const { return host_ + ":" + std::to_string(port_); }
    // The connected client's address and port; empty when there is none.
    std::string peer() const;
    long long messages() const { return messages_.load(); }
    long long answers() const { return answers_.load(); }
    // The longest any answer took, in milliseconds.
    long long slowestAnswer() const { return slowestAnswer_.load(); }
    // The last connects and hang-ups, oldest first, each with its UTC time.
    std::vector<std::string> history() const;

private:
    void run();
    void greet(SocketHandle client, const std::string& peer);
    // With gate_ held.
    void unplug(const std::string& why);
    // A client came or went: printed with no trace class, and kept.
    void changed(const std::string& what);

    const int bus_;
    const std::string host_;
    const int port_;
    monitor::Tracer* trace_;
    const int answerMilliseconds_;

    SocketHandle listener_ = kInvalidSocket;
    std::thread thread_;
    std::atomic<bool> stopping_{false};

    // The client's socket and decoder, held for a whole exchange.
    mutable std::mutex gate_;
    SocketHandle client_ = kInvalidSocket;
    std::string peer_;
    twx1::Decoder decoder_{twx1::kAnswer};
    std::atomic<bool> connected_{false};

    std::atomic<long long> messages_{0};
    std::atomic<long long> answers_{0};
    std::atomic<long long> slowestAnswer_{0};

    mutable std::mutex historyGate_;
    std::deque<std::string> history_;
};

}  // namespace sim36::host
