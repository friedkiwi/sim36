// TWX1: the records, the listener with clients on real sockets, the twinax
// adapter with a cable on a port, and the pacer that keeps guest time to
// the host's clock.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "Host/Sockets.h"
#include "Host/Twx1Listener.h"
#include "Host/Twx1Protocol.h"
#include "Machine/RealTimePacer.h"
#include "Monitor/SimulatorSession.h"
#include "Monitor/Tracer.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/TwinaxAdapter.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"

using namespace sim36;
using host::TwinaxCable;
using host::TwinaxFrame;
using Frames = std::vector<TwinaxFrame>;
using Result = host::twx1::Decoder::Result;

namespace {

void feed(host::twx1::Decoder& d, const std::vector<uint8_t>& bytes) { d.feed(bytes.data(), bytes.size()); }
void greet(host::twx1::Decoder& d) { feed(d, {'T', 'W', 'X', '1', '\n'}); }

}  // namespace

TEST_CASE("twx1: a message carries the station's address first and the end mark last")
{
    CHECK(TwinaxCable::message(3, {0x10}) == Frames{{0x10, 3}});
    CHECK(TwinaxCable::message(3, {0x05, 0x04, 0x62}) == Frames{{0x05, 3}, {0x04, 3}, {0x62, 7}});
    CHECK(TwinaxCable::message(3, {}).empty());
}

TEST_CASE("twx1: records on the wire")
{
    CHECK(host::twx1::encode('M', {{0x05, 2}, {0x62, 7}}) == std::vector<uint8_t>{'M', 0, 2, 2, 0x05, 7, 0x62});
    CHECK(host::twx1::encode('R', {}) == std::vector<uint8_t>{'R', 0, 0});
    const std::vector<uint8_t> big = host::twx1::encode('M', Frames(1025));
    CHECK(big[1] == 0x04);
    CHECK(big[2] == 0x01);
    CHECK(big.size() == 3 + 2 * 1025);
}

TEST_CASE("twx1: the decoder takes the stream in any pieces")
{
    host::twx1::Decoder d('R');
    Frames f;
    for (const uint8_t b : {'T', 'W', 'X', '1'}) {
        d.feed(&b, 1);
        CHECK(d.next(f) == Result::Incomplete);
        CHECK_FALSE(d.greeted());
    }
    feed(d, {'\n', 'R', 0, 2, 1, 0x80});
    CHECK(d.next(f) == Result::Incomplete);
    CHECK(d.greeted());
    feed(d, {7, 0x68, 'R', 0, 0});
    REQUIRE(d.next(f) == Result::Record);
    CHECK(f == Frames{{0x80, 1}, {0x68, 7}});
    REQUIRE(d.next(f) == Result::Record);
    CHECK(f.empty());
    CHECK(d.empty());
}

TEST_CASE("twx1: the decoder refuses what is not TWX1, and stays refused")
{
    Frames f;
    host::twx1::Decoder telnet('R');
    feed(telnet, {0xFF});
    CHECK(telnet.next(f) == Result::Bad);
    CHECK(telnet.error() == "not a TWX1 client");
    greet(telnet);
    CHECK(telnet.next(f) == Result::Bad);

    host::twx1::Decoder type('R');
    greet(type);
    feed(type, {'M'});
    CHECK(type.next(f) == Result::Bad);

    host::twx1::Decoder count('R');
    greet(count);
    feed(count, {'R', 0x20, 0x01});
    CHECK(count.next(f) == Result::Bad);

    // An empty message is no message; an empty answer is one.
    host::twx1::Decoder empty('M');
    greet(empty);
    feed(empty, {'M', 0, 0});
    CHECK(empty.next(f) == Result::Bad);
}

#ifndef _WIN32

namespace {

// A TWX1 client on a real socket: connects, greets, and answers each
// message as `answer` says.
class Client {
public:
    using Answer = std::function<Frames(const Frames&)>;

    explicit Client(int port, const std::string& greeting = "TWX1\n") : socket_(::socket(AF_INET, SOCK_STREAM, 0))
    {
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_port = htons(static_cast<uint16_t>(port));
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        connected_ = ::connect(socket_, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0;
        if (connected_) send({greeting.begin(), greeting.end()});
    }
    ~Client()
    {
        host::Sockets::shutdown(socket_);
        if (thread_.joinable()) thread_.join();
        host::Sockets::close(socket_);
    }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    void serve(Answer answer)
    {
        thread_ = std::thread([this, answer = std::move(answer)] {
            host::twx1::Decoder d('M');
            Frames f;
            uint8_t b[512];
            for (;;) {
                const Result r = d.next(f);
                if (r == Result::Bad) return;
                if (r == Result::Record) {
                    send(host::twx1::encode('R', answer(f)));
                    continue;
                }
                const int n = host::Sockets::recv(socket_, b, sizeof b);
                if (n <= 0) return;
                d.feed(b, static_cast<std::size_t>(n));
            }
        });
    }
    void send(const std::vector<uint8_t>& bytes)
    {
        host::Sockets::sendAll(socket_, bytes.data(), static_cast<int>(bytes.size()));
    }
    // The listener closed the connection, after whatever it sent.
    bool closed()
    {
        uint8_t b[64];
        while (host::Sockets::waitReadable(socket_, 3000))
            if (host::Sockets::recv(socket_, b, sizeof b) <= 0) return true;
        return false;
    }

private:
    int socket_;
    bool connected_ = false;
    std::thread thread_;
};

bool eventually(const std::function<bool()>& what)
{
    for (int i = 0; i < 600; i++) {
        if (what()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// A listener on a port the system says is free.
struct Bus {
    monitor::Tracer trace;
    int port = freePort();
    host::Twx1Listener listener;
    explicit Bus(int answerMilliseconds = host::Twx1Listener::kAnswerMilliseconds)
        : listener(0, "127.0.0.1", port, &trace, answerMilliseconds)
    {
        listener.listen();
    }

    static int freePort()
    {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(s, reinterpret_cast<sockaddr*>(&at), sizeof at);
        socklen_t length = sizeof at;
        ::getsockname(s, reinterpret_cast<sockaddr*>(&at), &length);
        ::close(s);
        return ntohs(at.sin_port);
    }
};

const Frames kPoll{{0x10, 2}};

}  // namespace

TEST_CASE("twx1 listener: a client is the cable, and answers for its stations")
{
    Bus bus;
    // Nothing plugged in: silence, at once.
    CHECK(bus.listener.exchange(kPoll).empty());
    CHECK(bus.listener.messages() == 0);

    Client client(bus.port);
    client.serve([](const Frames& m) { return m[0].address == 2 ? Frames{{0x0E, 7}} : Frames{}; });
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    CHECK_FALSE(bus.listener.peer().empty());
    CHECK(bus.listener.exchange(kPoll) == Frames{{0x0E, 7}});
    CHECK(bus.listener.exchange({{0x10, 5}}).empty());
    CHECK(bus.listener.connected());
    // A whole Write Activate.
    CHECK(bus.listener.exchange(TwinaxCable::message(2, std::vector<uint8_t>(1025, 0x01))) == Frames{{0x0E, 7}});
    CHECK(bus.listener.messages() == 3);
    CHECK(bus.listener.answers() == 2);
}

TEST_CASE("twx1 listener: a client that hangs up is a cable unplugged, and the next one is plugged in")
{
    Bus bus;
    {
        Client first(bus.port);
        first.serve([](const Frames&) { return Frames{{0x01, 7}}; });
        REQUIRE(eventually([&] { return bus.listener.connected(); }));
        CHECK(bus.listener.exchange(kPoll) == Frames{{0x01, 7}});
    }
    // Noticed with no message sent.
    REQUIRE(eventually([&] { return !bus.listener.connected(); }));
    CHECK(bus.listener.exchange(kPoll).empty());
    Client second(bus.port);
    second.serve([](const Frames&) { return Frames{{0x02, 7}}; });
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    CHECK(bus.listener.exchange(kPoll) == Frames{{0x02, 7}});
}

TEST_CASE("twx1 listener: one client holds the bus")
{
    Bus bus;
    Client first(bus.port);
    first.serve([](const Frames&) { return Frames{{0x01, 7}}; });
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    Client second(bus.port);
    CHECK(second.closed());
    CHECK(bus.listener.exchange(kPoll) == Frames{{0x01, 7}});
}

TEST_CASE("twx1 listener: a client that does not answer in time is unplugged")
{
    Bus bus(300);
    Client client(bus.port);
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    const auto start = std::chrono::steady_clock::now();
    CHECK(bus.listener.exchange(kPoll).empty());
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK(took >= std::chrono::milliseconds(250));
    CHECK_FALSE(bus.listener.connected());
    CHECK(client.closed());
    const std::vector<std::string> history = bus.listener.history();
    REQUIRE(history.size() == 2);
    CHECK(history[1].find(" gone, no answer for 300 ms") != std::string::npos);
}

TEST_CASE("twx1 listener: a client that answers late keeps the bus")
{
    Bus bus;
    Client client(bus.port);
    client.serve([](const Frames&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        return Frames{{0x0E, 7}};
    });
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    CHECK(bus.listener.exchange(kPoll) == Frames{{0x0E, 7}});
    CHECK(bus.listener.connected());
    CHECK(bus.listener.slowestAnswer() >= 750);
}

TEST_CASE("twx1 listener: a connect and a hang-up are printed with no trace class, and kept")
{
    std::FILE* out = std::tmpfile();
    REQUIRE(out != nullptr);
    {
        Bus bus;
        bus.trace.to(out);
        {
            Client client(bus.port);
            REQUIRE(eventually([&] { return bus.listener.connected(); }));
        }
        REQUIRE(eventually([&] { return !bus.listener.connected(); }));
        REQUIRE(eventually([&] { return bus.listener.history().size() == 2; }));
        CHECK(bus.listener.history()[0].find(" connected") != std::string::npos);
        CHECK(bus.listener.history()[1].find(" gone, disconnected") != std::string::npos);
    }
    std::rewind(out);
    std::string text(4096, '\0');
    text.resize(std::fread(text.data(), 1, text.size(), out));
    std::fclose(out);
    CHECK(text.find("twx1 0: 127.0.0.1:") != std::string::npos);
    CHECK(text.find(" connected\n") != std::string::npos);
    CHECK(text.find(" gone, disconnected\n") != std::string::npos);
}

TEST_CASE("twx1 listener: a client out of step, or no TWX1 client, is dropped")
{
    Bus bus;
    Client telnet(bus.port, "\xFF\xFB\x18");
    CHECK(telnet.closed());
    CHECK_FALSE(bus.listener.connected());

    // An answer nobody asked for.
    Client eager(bus.port);
    REQUIRE(eventually([&] { return bus.listener.connected(); }));
    eager.send({'R', 0, 0});
    CHECK(eager.closed());
    REQUIRE(eventually([&] { return !bus.listener.connected(); }));

    // The wait for a greeting holds up no exchange.
    Client mute(bus.port, "");
    CHECK(bus.listener.exchange(kPoll).empty());
    CHECK(mute.closed());
}

TEST_CASE("twx1 listener: a taken port is an error that names the bus")
{
    Bus bus;
    monitor::Tracer trace;
    host::Twx1Listener second(1, "127.0.0.1", bus.port, &trace);
    CHECK_THROWS_WITH_AS(second.listen(), doctest::Contains("twx1 1: cannot listen on 127.0.0.1:"), std::runtime_error);
}

TEST_CASE("set terminal twx1: the listener follows the definition")
{
    const std::string endpoint = "127.0.0.1:" + std::to_string(Bus::freePort());
    const int port = std::stoi(endpoint.substr(endpoint.rfind(':') + 1));
    monitor::SimulatorSession s;
    s.execute("set terminal twx1 0 listen " + endpoint);
    CHECK(s.definition().twx1Bus(0));
    CHECK_FALSE(s.definition().twx1Bus(1));
    {
        // The listener is up with no machine, and greets.
        Client client(port);
        // Moving the endpoint to another bus frees it first.
        s.execute("set terminal twx1 0 off");
        s.execute("set terminal twx1 3 listen " + endpoint);
        CHECK(client.closed());
    }
    CHECK_FALSE(s.definition().twx1Bus(0));
    CHECK(s.definition().twx1Bus(3));
    for (const char* bad : {"set terminal twx1", "set terminal twx1 0", "set terminal twx1 8 listen 127.0.0.1:5251",
                            "set terminal twx1 0 listen 5251", "set terminal twx1 0 listen 127.0.0.1:0",
                            "set terminal twx1 0 listen 127.0.0.1:70000", "set terminal twx1 0 on",
                            "set terminal twx1 00 off"}) {
        CAPTURE(bad);
        CHECK_THROWS(s.execute(bad));
    }
}

#endif

// ---- the adapter with a cable on a port --------------------------------------

namespace {

struct FakeCable final : TwinaxCable {
    std::vector<Frames> sent;
    std::vector<uint64_t> times;   // as many as `sent` when a message comes
    void lineTime(uint64_t now) override { times.push_back(now); }
    std::function<Frames(const Frames&)> answer = [](const Frames&) { return Frames{}; };
    bool connected() const override { return true; }
    Frames exchange(const Frames& message) override
    {
        sent.push_back(message);
        return answer(message);
    }
};

struct AdapterRig {
    processors::microcode::CspFamily family = processors::microcode::CspFamily::forModel("5362");
    processors::microcode::CspState s;
    processors::microcode::ControlStore cs{0x10000};
    processors::microcode::TwinaxCabling cabling;
    processors::microcode::TwinaxAdapter adapter{processors::microcode::TwinaxAdapter::Variant::DirectSerdes, &cabling};
    FakeCable cable;
    uint64_t now = 0;

    // Run the command block chain at 0100 to its end.
    void run(const std::vector<uint16_t>& chain)
    {
        cs.load(0x0100, chain);
        const uint8_t wr4 = processors::microcode::CspRegisterFile(s, family)
                                .workRegister(processors::microcode::CspLevel::L4, 4);
        s.lsr[wr4] = 0x0100;
        adapter.advanceTo(now += 10);
        adapter.ioLoad({&s, &cs, &family}, 0x8, 0x00);
        adapter.advanceTo(now += 1000000000);
    }
};

}  // namespace

TEST_CASE("twinax adapter: a bus that is a cable gets every address's messages whole")
{
    AdapterRig r;
    r.cabling.plugCable(2, &r.cable);
    r.cable.answer = [](const Frames& m) { return m[0].address == 3 ? Frames{{0x8E, 3}, {0x68, 7}} : Frames{}; };
    // Receive, count 2, poll: port 2, address 3.
    r.run({0x2380, 0x0110, 0x0000});
    REQUIRE(r.cable.sent.size() == 1);
    CHECK(r.cable.sent[0] == Frames{{0x10, 3}});
    CHECK(r.cs.word(0x0102) == 0x8E68);
    CHECK((r.adapter.status1() & 0x80) == 0);
    // Nothing at address 6: the adapter's own time-out.
    r.run({0x2680, 0x0110, 0x0000});
    CHECK(r.cable.sent.back() == Frames{{0x10, 6}});
    CHECK((r.adapter.status1() & 0x80) != 0);
    // Transmit, two data bytes: the last frame has the end mark.
    r.run({0x2320, 0x0205, 0x0462});
    CHECK(r.cable.sent.back() == Frames{{0x05, 3}, {0x04, 3}, {0x62, 7}});
    // The cable is told the guest's time before each message.
    REQUIRE(r.cable.times.size() == 3);
    CHECK(r.cable.times[1] >= r.cable.times[0] + 1000000000);
    CHECK(r.cable.times[2] >= r.cable.times[1] + 1000000000);
}

TEST_CASE("twinax adapter: another bus keeps its own stations")
{
    AdapterRig r;
    processors::microcode::TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    r.cabling.plugCable(1, &r.cable);
    r.run({0x0080, 0x0010, 0x0000});
    CHECK(console.polls() == 1);
    CHECK(r.cable.sent.empty());
    r.run({0x1080, 0x0010, 0x0000});
    CHECK(console.polls() == 1);
    CHECK(r.cable.sent.size() == 1);
}

// ---- pacing -------------------------------------------------------------------

TEST_CASE("real time pacer: guest time waits for the host's and never races after it")
{
    using namespace std::chrono_literals;
    machine::RealTimePacer pacer;
    const machine::RealTimePacer::Clock::time_point t0{};
    constexpr uint64_t kMillisecond = 10000000;   // guest time, tenths of a nanosecond
    CHECK(pacer.lead(500 * kMillisecond, t0) == 0ns);
    CHECK(pacer.lead(512 * kMillisecond, t0 + 3ms) == 9ms);
    CHECK(pacer.lead(524 * kMillisecond, t0 + 24ms) == 0ns);
    // A little behind: held to the same start.
    CHECK(pacer.lead(536 * kMillisecond, t0 + 46ms) == 0ns);
    CHECK(pacer.lead(548 * kMillisecond, t0 + 47ms) == 1ms);
    // Far behind: a new start, with nothing to catch up.
    CHECK(pacer.lead(560 * kMillisecond, t0 + 560ms) == 0ns);
    CHECK(pacer.lead(572 * kMillisecond, t0 + 561ms) == 11ms);
    // Guest time went back (a checkpoint, an IPL): a new start.
    CHECK(pacer.lead(1 * kMillisecond, t0 + 562ms) == 0ns);
    CHECK(pacer.lead(13 * kMillisecond, t0 + 562ms) == 12ms);
}

TEST_CASE("real time pacer: a silence is waited out up to its limit")
{
    using namespace std::chrono_literals;
    machine::RealTimePacer pacer;
    const machine::RealTimePacer::Clock::time_point t0{};
    constexpr uint64_t kSecond = 10000000000;   // guest time, tenths of a nanosecond
    CHECK(pacer.lead(1 * kSecond, t0) == 0ns);
    // 12 s of the guest's in 1 s of the host's: all of it is waited out.
    CHECK(pacer.lead(13 * kSecond, t0 + 1s) == 11s);
    // 40 s: only up to 15 s after the last message went out.
    CHECK(pacer.lead(53 * kSecond, t0 + 13s) == 14s);
    // Real time again from there.
    CHECK(pacer.lead(54 * kSecond, t0 + 27s) == 1s);
    // The host took longer than the limit by itself: no wait.
    CHECK(pacer.lead(94 * kSecond, t0 + 50s) == 0ns);
    CHECK(pacer.lead(95 * kSecond, t0 + 50s) == 1s);
}
