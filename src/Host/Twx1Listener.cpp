#include "Host/Twx1Listener.h"

#include <array>
#include <chrono>
#include <ctime>
#include <stdexcept>
#include <utility>

#include "Host/HostClock.h"

namespace sim36::host {

namespace {

using Clock = std::chrono::steady_clock;

// How often the listener's thread looks for a new client or a hang-up.
constexpr int kLookMilliseconds = 50;

int millisecondsLeft(Clock::time_point deadline)
{
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return left > 0 ? static_cast<int>(left) : 0;
}

}  // namespace

Twx1Listener::Twx1Listener(int bus, std::string host, int port, monitor::Tracer* trace, int answerMilliseconds)
    : bus_(bus), host_(std::move(host)), port_(port), trace_(trace), answerMilliseconds_(answerMilliseconds)
{
}

Twx1Listener::~Twx1Listener()
{
    stopping_ = true;
    if (thread_.joinable()) thread_.join();
    if (listener_ != kInvalidSocket) Sockets::close(listener_);
    std::lock_guard<std::mutex> lock(gate_);
    if (client_ != kInvalidSocket) unplug("listener closed");
}

void Twx1Listener::listen()
{
    std::string error;
    listener_ = Sockets::listenOn(host_, port_, error);
    if (listener_ == kInvalidSocket) throw std::runtime_error("twx1 " + std::to_string(bus_) + ": cannot listen on " + endpoint() + ": " + error);
    thread_ = std::thread([this] { run(); });
    trace_->ws("twx1 {}: listening on {}", bus_, endpoint());
}

std::string Twx1Listener::peer() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return peer_;
}

void Twx1Listener::run()
{
    while (!stopping_) {
        if (Sockets::waitReadable(listener_, kLookMilliseconds)) {
            std::string from;
            const SocketHandle s = Sockets::accept(listener_, from);
            if (s == kInvalidSocket) return;
            if (connected()) {
                trace_->ws("twx1 {}: {} refused, bus in use", bus_, from);
                Sockets::close(s);
            } else {
                greet(s, from);
            }
        }
        // Outside an exchange a client has nothing to say: a readable socket
        // is a hang-up or a client out of step.
        std::lock_guard<std::mutex> lock(gate_);
        if (client_ == kInvalidSocket || !Sockets::waitReadable(client_, 0)) continue;
        uint8_t byte = 0;
        unplug(Sockets::recv(client_, &byte, 1) > 0 ? "answer without a message" : "disconnected");
    }
}

void Twx1Listener::greet(SocketHandle s, const std::string& from)
{
    Sockets::setNoDelay(s);
    Sockets::setKeepAlive(s);
    Sockets::setSendTimeout(s, answerMilliseconds_);
    twx1::Decoder decoder(twx1::kAnswer);
    std::vector<TwinaxFrame> none;
    std::string why;
    if (!Sockets::sendAll(s, reinterpret_cast<const uint8_t*>(twx1::kGreeting), static_cast<int>(twx1::kGreetingLength),
                          kGreetMilliseconds))
        why = "disconnected";
    const auto deadline = Clock::now() + std::chrono::milliseconds(kGreetMilliseconds);
    while (why.empty() && !decoder.greeted()) {
        // One byte at a time: nothing past the greeting is taken.
        uint8_t byte = 0;
        if (!Sockets::waitReadable(s, millisecondsLeft(deadline))) why = "no greeting";
        else if (Sockets::recv(s, &byte, 1) <= 0) why = "disconnected";
        else {
            decoder.feed(&byte, 1);
            if (decoder.next(none) == twx1::Decoder::Result::Bad) why = decoder.error();
        }
    }
    if (!why.empty()) {
        trace_->ws("twx1 {}: {} refused, {}", bus_, from, why);
        Sockets::close(s);
        return;
    }
    std::lock_guard<std::mutex> lock(gate_);
    client_ = s;
    peer_ = from;
    decoder_ = std::move(decoder);
    connected_ = true;
    changed(from + " connected");
}

void Twx1Listener::unplug(const std::string& why)
{
    changed(peer_ + " gone, " + why);
    connected_ = false;
    Sockets::shutdown(client_);
    Sockets::close(client_);
    client_ = kInvalidSocket;
    peer_.clear();
}

void Twx1Listener::changed(const std::string& what)
{
    trace_->line("ws", "twx1 {}: {}", bus_, what);
    const std::time_t now = std::time(nullptr);
    std::array<char, 24> at{};
    const std::tm utc = HostClock::utc(now);
    std::strftime(at.data(), at.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
    std::lock_guard<std::mutex> lock(historyGate_);
    history_.push_back(std::string(at.data()) + " " + what);
    if (history_.size() > kHistoryLines) history_.pop_front();
}

std::vector<std::string> Twx1Listener::history() const
{
    std::lock_guard<std::mutex> lock(historyGate_);
    return {history_.begin(), history_.end()};
}

std::vector<TwinaxFrame> Twx1Listener::exchange(const std::vector<TwinaxFrame>& message)
{
    if (message.empty() || message.size() > kMaxFrames || !connected()) return {};
    std::lock_guard<std::mutex> lock(gate_);
    if (client_ == kInvalidSocket) return {};
    messages_++;
    const auto sent = Clock::now();
    const auto deadline = sent + std::chrono::milliseconds(answerMilliseconds_);
    const std::vector<uint8_t> record = twx1::encode(twx1::kMessage, message);
    if (!Sockets::sendAll(client_, record.data(), static_cast<int>(record.size()), answerMilliseconds_)) {
        unplug("disconnected");
        return {};
    }
    std::vector<TwinaxFrame> answer;
    for (;;) {
        const twx1::Decoder::Result r = decoder_.next(answer);
        if (r == twx1::Decoder::Result::Record) break;
        if (r == twx1::Decoder::Result::Bad) {
            unplug(decoder_.error());
            return {};
        }
        std::array<uint8_t, 4096> bytes{};
        if (!Sockets::waitReadable(client_, millisecondsLeft(deadline))) {
            unplug("no answer for " + std::to_string(answerMilliseconds_) + " ms");
            return {};
        }
        const int n = Sockets::recv(client_, bytes.data(), static_cast<int>(bytes.size()));
        if (n <= 0) {
            unplug("disconnected");
            return {};
        }
        decoder_.feed(bytes.data(), static_cast<std::size_t>(n));
    }
    if (!decoder_.empty()) {
        unplug("answer without a message");
        return {};
    }
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sent).count();
    if (took > slowestAnswer_) slowestAnswer_ = took;
    if (!answer.empty()) answers_++;
    return answer;
}

}  // namespace sim36::host
