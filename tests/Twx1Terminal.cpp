// A stand-in TWX1 terminal for the gates: display station models, one for
// each address given, at the client's end of a TWX1 cable, on the host's
// clock.  Commands come on standard input, one a line:
//
//   type <text>            keys that type the text, on the current station
//   send <key>             a named key (Enter, PF3, Attn, Tab, ...)
//   station <address>      make another station the current one
//   screen                 print the current station's screen
//   wait <seconds> <text>  until the screen shows the text; exit 1 if not
//   settle <seconds> <n>   until n rows show something and stay for a second
//   unplug / plug          hang up; connect again
//   sleep <seconds>
//   quit
//
//   sim36_twx1_terminal <port> <address>...
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "Host/Sockets.h"
#include "Host/Twx1Protocol.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"

using namespace sim36;
using Clock = std::chrono::steady_clock;
using Station = processors::microcode::TwinaxDisplayStation;

namespace {

class Terminal {
public:
    Terminal(int port, const std::vector<int>& addresses) : port_(port)
    {
        for (const int a : addresses) stations_[a] = std::make_unique<Station>(static_cast<uint8_t>(a));
        current_ = addresses.front();
        thread_ = std::thread([this] { run(); });
    }
    ~Terminal()
    {
        stopping_ = true;
        thread_.join();
    }

    std::atomic<bool> plugged{true};
    std::mutex gate;
    Station& station() { return *stations_.at(current_); }
    bool select(int address)
    {
        if (stations_.count(address) == 0) return false;
        current_ = address;
        return true;
    }

private:
    host::SocketHandle connect() const
    {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_port = htons(static_cast<uint16_t>(port_));
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(s, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0) {
            host::Sockets::close(s);
            return host::kInvalidSocket;
        }
        host::Sockets::setNoDelay(s);
        host::Sockets::sendAll(s, reinterpret_cast<const uint8_t*>(host::twx1::kGreeting),
                               static_cast<int>(host::twx1::kGreetingLength));
        return s;
    }

    // The stations run on the host's clock, in tenths of a nanosecond.
    void tick()
    {
        const auto t = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_).count()) * 10 + 1;
        for (auto& [address, station] : stations_) station->lineTime(t);
    }

    std::vector<uint8_t> answer(const std::vector<host::TwinaxFrame>& message)
    {
        std::vector<host::TwinaxFrame> out;
        const auto it = stations_.find(message.front().address);
        if (it != stations_.end()) {
            std::vector<uint8_t> bytes;
            for (const host::TwinaxFrame& f : message) bytes.push_back(f.data);
            out = it->second->receive(bytes);
        }
        return host::twx1::encode(host::twx1::kAnswer, out);
    }

    void run()
    {
        host::SocketHandle s = host::kInvalidSocket;
        host::twx1::Decoder decoder(host::twx1::kMessage);
        while (!stopping_) {
            {
                std::lock_guard<std::mutex> lock(gate);
                tick();
            }
            if (s != host::kInvalidSocket && !plugged) {
                host::Sockets::close(s);
                s = host::kInvalidSocket;
            }
            if (s == host::kInvalidSocket) {
                if (plugged) s = connect();
                if (s == host::kInvalidSocket) std::this_thread::sleep_for(std::chrono::milliseconds(50));
                else decoder = host::twx1::Decoder(host::twx1::kMessage);
                continue;
            }
            if (!host::Sockets::waitReadable(s, 50)) continue;
            uint8_t b[4096];
            const int n = host::Sockets::recv(s, b, sizeof b);
            if (n > 0) decoder.feed(b, static_cast<std::size_t>(n));
            std::vector<host::TwinaxFrame> message;
            host::twx1::Decoder::Result r = host::twx1::Decoder::Result::Bad;
            while (n > 0 && (r = decoder.next(message)) == host::twx1::Decoder::Result::Record) {
                std::vector<uint8_t> record;
                {
                    std::lock_guard<std::mutex> lock(gate);
                    tick();
                    record = answer(message);
                }
                host::Sockets::sendAll(s, record.data(), static_cast<int>(record.size()));
            }
            if (r == host::twx1::Decoder::Result::Bad) {
                host::Sockets::close(s);
                s = host::kInvalidSocket;
            }
        }
        host::Sockets::close(s);
    }

    int port_;
    std::map<int, std::unique_ptr<Station>> stations_;
    int current_ = 0;
    Clock::time_point start_ = Clock::now();
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

int filledRows(const std::string& screen)
{
    int rows = 0;
    std::istringstream in(screen);
    for (std::string line; std::getline(in, line);)
        if (line.find_first_not_of(' ') != std::string::npos) rows++;
    return rows;
}

bool until(double seconds, const std::function<bool()>& what)
{
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    while (Clock::now() < end) {
        if (what()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

}  // namespace

int main(int argc, char** argv)
{
    std::vector<int> addresses;
    for (int i = 2; i < argc; i++) addresses.push_back(std::atoi(argv[i]));
    if (addresses.empty()) {
        std::fprintf(stderr, "usage: sim36_twx1_terminal <port> <address>...\n");
        return 2;
    }
    Terminal terminal(std::atoi(argv[1]), addresses);
    const auto screen = [&terminal] {
        std::lock_guard<std::mutex> lock(terminal.gate);
        return terminal.station().renderText();
    };
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream in(line);
        std::string verb;
        in >> verb;
        bool ok = true;
        if (verb == "quit") break;
        if (verb == "type" || verb == "send") {
            std::string text;
            std::getline(in >> std::ws, text);
            std::vector<uint8_t> codes;
            ok = verb == "type" ? terminal.station().typeText(text) : Station::keyCodes(text, codes);
            if (ok && verb == "send") terminal.station().pressKeys(codes);
        } else if (verb == "station") {
            int address = -1;
            ok = in >> address && terminal.select(address);
        } else if (verb == "screen") {
            std::string status;
            {
                std::lock_guard<std::mutex> lock(terminal.gate);
                status = terminal.station().statusText();
            }
            std::printf("%s%s\n", screen().c_str(), status.c_str());
        } else if (verb == "wait") {
            double seconds = 0;
            std::string text;
            in >> seconds;
            std::getline(in >> std::ws, text);
            ok = until(seconds, [&] { return screen().find(text) != std::string::npos; });
        } else if (verb == "settle") {
            double seconds = 0;
            int rows = 0;
            in >> seconds >> rows;
            std::string last;
            Clock::time_point since = Clock::now();
            ok = until(seconds, [&] {
                const std::string now = screen();
                if (now != last) {
                    last = now;
                    since = Clock::now();
                }
                return filledRows(now) >= rows && Clock::now() - since > std::chrono::seconds(1);
            });
        } else if (verb == "plug" || verb == "unplug") {
            terminal.plugged = verb == "plug";
        } else if (verb == "sleep") {
            double seconds = 0;
            in >> seconds;
            std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
        } else {
            ok = verb.empty();
        }
        std::printf("%s: %s\n", ok ? "ok" : "FAIL", line.c_str());
        std::fflush(stdout);
        if (!ok) return 1;
    }
    return 0;
}
