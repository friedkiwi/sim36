#include "Host/SnusnuLink.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <cstdlib>
#include <fstream>
#include <random>

#include <fmt/format.h>

namespace sim36::host {

using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using devices::CommLinkSend;
using Clock = std::chrono::steady_clock;

namespace {

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::chrono::milliseconds jitter(std::chrono::milliseconds low, std::chrono::milliseconds high)
{
    // Spreads reconnections out; drawn from the host's random source so
    // that routers started together do not retry in step.
    if (high <= low) return low;
    std::random_device random;
    std::uniform_int_distribution<long long> d(low.count(), high.count());
    return std::chrono::milliseconds(d(random));
}

// A dotted-quad IPv4 address in 127.0.0.0/8 (not a name that merely starts
// with "127.").
bool ipv4Loopback(const std::string& host)
{
    int parts = 0;
    std::size_t at = 0;
    while (at <= host.size()) {
        std::size_t end = host.find('.', at);
        if (end == std::string::npos) end = host.size();
        const std::string part = host.substr(at, end - at);
        if (part.empty() || part.size() > 3) return false;
        for (char c : part)
            if (c < '0' || c > '9') return false;
        if (std::stoi(part) > 255) return false;
        if (parts == 0 && part != "127") return false;
        ++parts;
        at = end + 1;
    }
    return parts == 4;
}

bool administrativeClose(int code) { return code == 1008 || (code >= 4000 && code <= 4999); }

}  // namespace

std::string validateSnusnuUrl(const std::string& url)
{
    // The scheme is "wss", or "ws" (unencrypted) to a loopback host only.
    const std::size_t schemeEnd = url.find("://");
    const std::string scheme = schemeEnd == std::string::npos ? std::string() : lower(url.substr(0, schemeEnd));
    if (scheme != "wss" && scheme != "ws")
        return "the URL must start with wss://, or ws:// to a loopback address";
    const bool secure = scheme == "wss";
    const std::string rest = url.substr(schemeEnd + 3);
    const std::size_t slash = rest.find('/');
    const std::string authority = rest.substr(0, slash);
    if (authority.empty()) return "the URL has no host";
    if (authority.find('@') != std::string::npos) return "the URL must not carry a user name or password";
    if (url.find('#') != std::string::npos) return "the URL must not carry a fragment";
    // Credentials go in the Authorization header, never in the URL.
    if (url.find('?') != std::string::npos) return "the URL must not carry a query";
    for (char c : url)
        if (std::isspace(static_cast<unsigned char>(c)) || std::iscntrl(static_cast<unsigned char>(c)))
            return "the URL contains a space or control character";
    if (!secure) {
        std::string host = lower(authority);
        if (!host.empty() && host[0] == '[') host = host.substr(0, host.find(']') + 1);
        else host = host.substr(0, host.find(':'));
        const bool loopback = host == "localhost" || host == "[::1]" || ipv4Loopback(host);
        if (!loopback) return "an unencrypted URL is allowed only to a loopback address; use wss://";
    }
    return {};
}

bool readCredential(const std::string& source, std::string& token, std::string& error)
{
    token.clear();
    if (source.rfind("env:", 0) == 0) {
        const std::string name = source.substr(4);
        const char* v = name.empty() ? nullptr : std::getenv(name.c_str());
        if (v == nullptr || *v == 0) {
            error = "environment variable " + name + " is not set";
            return false;
        }
        token = v;
    } else if (source.rfind("file:", 0) == 0) {
        const std::string path = source.substr(5);
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            error = "cannot read the credential file " + path;
            return false;
        }
        std::getline(in, token);
    } else {
        error = "unknown credential source (use env:NAME or file:PATH)";
        return false;
    }
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
    std::size_t start = 0;
    while (start < token.size() && std::isspace(static_cast<unsigned char>(token[start]))) ++start;
    token.erase(0, start);
    for (char c : token)
        if (std::iscntrl(static_cast<unsigned char>(c)) || c == ' ') {
            token.clear();
            error = "the credential contains a space or control character";
            return false;
        }
    if (token.empty()) {
        error = "the credential is empty";
        return false;
    }
    return true;
}

std::string snusnuEnvelopeName(const std::string& message)
{
    static const char* const kBodies[] = {
        nullptr, "welcome", "publish_routes", "origin_routes", "origin_withdraw", "open_request", "incoming_open",
        "open_decision", "open_result", "open_ready", "circuit_event", "circuit_credit", "circuit_close",
        "circuit_reset", "identity_update", "managed_cp_bindings", "node_probe", "node_probe_result",
        "registered_lus"};
    // The oneof is the envelope's only content: its tag is the first varint.
    uint64_t tag = 0;
    int shift = 0;
    for (std::size_t i = 0; i < message.size() && i < 10; i++) {
        const auto b = static_cast<unsigned char>(message[i]);
        tag |= static_cast<uint64_t>(b & 0x7F) << shift;
        shift += 7;
        if ((b & 0x80) == 0) {
            const uint64_t field = tag >> 3;
            if (field >= 1 && field < std::size(kBodies)) return kBodies[field];
            return fmt::format("field {}", field);
        }
    }
    return "envelope";
}

std::string redactSecret(std::string text, const std::string& secret)
{
    if (secret.empty()) return text;
    for (std::size_t at = text.find(secret); at != std::string::npos; at = text.find(secret, at))
        text.replace(at, secret.size(), "[redacted]");
    return text;
}

SnusnuLinkSettings snusnuSettingsFor(const configuration::CommLineConfig& line, const std::string& softwareVersion)
{
    SnusnuLinkSettings s;
    s.name = line.id() + " snusnu";
    s.url = line.effectiveUrl();
    s.caFile = line.snusnuCaFile;
    s.softwareVersion = softwareVersion;
    s.protocol.partner = line.effectivePartner();
    s.protocol.localCp = line.snusnuLocalCp;
    const std::string source = line.snusnuTokenSource;
    const std::shared_ptr<const configuration::Secret> entered = line.snusnuToken;
    const bool publicConcentrator = s.url == configuration::CommLineConfig::kDefaultSnusnuUrl;
    const std::string id = line.id();
    s.credential = [source, entered, publicConcentrator, id](std::string& token, std::string& error) {
        if (!source.empty()) return readCredential(source, token, error);
        if (entered && !entered->empty()) {
            token = entered->reveal();
            return true;
        }
        // Like snusnu's router: the public concentrator needs a token; an
        // explicitly configured one may be reached without (no
        // Authorization header is sent).
        token.clear();
        if (!publicConcentrator) return true;
        error = "the public concentrator needs a router token (set " + id + " snusnu-token env:NAME|file:PATH)";
        return false;
    };
    s.transport = makeCurlWebSocket;
    return s;
}

// ---------------------------------------------------------------------------

SnusnuLink::SnusnuLink(SnusnuLinkSettings settings) : settings_(std::move(settings))
{
    if (!settings_.transport) settings_.transport = makeCurlWebSocket;
    status_.state = "disabled";
}

SnusnuLink::~SnusnuLink()
{
    try {
        SnusnuLink::terminate();   // this class's own, never an override's
    } catch (...) {
        // Joining the network thread failed; nothing more can be done here.
    }
}

void SnusnuLink::setDoorbell(std::function<void()> doorbell)
{
    std::lock_guard<std::mutex> lock(gate_);
    doorbell_ = std::move(doorbell);
}

void SnusnuLink::setLogSink(std::function<void(const std::string&)> sink)
{
    std::lock_guard<std::mutex> lock(gate_);
    logSink_ = std::move(sink);
}

void SnusnuLink::setFrameSink(std::function<void(const std::string&)> sink)
{
    std::lock_guard<std::mutex> lock(gate_);
    frameSink_ = std::move(sink);
}

void SnusnuLink::frame(bool outbound, const std::string& message)
{
    std::function<void(const std::string&)> sink;
    {
        std::lock_guard<std::mutex> lock(gate_);
        sink = frameSink_;
    }
    if (sink)
        sink(fmt::format("{}: {} {}, {} bytes", settings_.name, outbound ? "->" : "<-", snusnuEnvelopeName(message),
                         message.size()));
}

std::vector<std::string> SnusnuLink::recentLog() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return {recentLog_.begin(), recentLog_.end()};
}

std::string SnusnuLink::identity() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return identity_;
}

void SnusnuLink::ring()
{
    std::function<void()> doorbell;
    {
        std::lock_guard<std::mutex> lock(gate_);
        doorbell = doorbell_;
    }
    if (doorbell) doorbell();
}

// Wakes the network thread: out of a reconnect wait, or out of the
// transport's receive() while connected.
void SnusnuLink::wake()
{
    std::lock_guard<std::mutex> lock(gate_);
    if (active_ != nullptr) active_->interrupt();
    wake_.notify_all();
}

void SnusnuLink::log(const std::string& raw)
{
    std::function<void(const std::string&)> sink;
    std::string line;
    {
        std::lock_guard<std::mutex> lock(gate_);
        line = redactSecret(settings_.name + ": " + raw, secret_);
        recentLog_.push_back(line);
        while (recentLog_.size() > kLogLimit) recentLog_.pop_front();
        sink = logSink_;
    }
    if (sink) sink(line);
}

void SnusnuLink::queueEvent(CommLinkEventKind kind, const std::string& detail)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        CommLinkEvent e;
        e.kind = kind;
        e.detail = redactSecret(detail, secret_);
        events_.push_back(std::move(e));
    }
    ring();
}

void SnusnuLink::enable()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (enabled_) return;
        enabled_ = true;
        status_ = devices::CommLinkStatus{};
        status_.enabled = true;
        status_.state = "connecting";
    }
    if (thread_.joinable()) thread_.join();
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void SnusnuLink::terminate()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        enabled_ = false;
        stop_ = true;
        commands_.clear();
    }
    wake();
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(gate_);
    events_.clear();
    consumedPending_ = 0;
    outstandingSend_ = 0;
    refusedSend_ = false;
    circuitOpen_ = false;
    status_ = devices::CommLinkStatus{};
    status_.state = "disabled";
    identity_.clear();
    std::fill(secret_.begin(), secret_.end(), '\0');
    secret_.clear();
}

bool SnusnuLink::sendXid(const std::vector<uint8_t>& info, bool response, bool pollFinal)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return false;
        commands_.push_back(Command{Command::Xid, info, response, pollFinal});
    }
    wake();
    return true;
}

bool SnusnuLink::sendTest(const std::vector<uint8_t>& info, bool response, bool pollFinal)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return false;
        commands_.push_back(Command{Command::Test, info, response, pollFinal});
    }
    wake();
    return true;
}

bool SnusnuLink::contact()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return false;
        commands_.push_back(Command{Command::Contact, {}, false, false});
    }
    wake();
    return true;
}

CommLinkSend SnusnuLink::sendPiu(const std::vector<uint8_t>& piu)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (piu.empty() || piu.size() > SnusnuProtocol::kMaxInformationBytes) return CommLinkSend::Invalid;
        if (!enabled_ || !circuitOpen_) return CommLinkSend::NoCircuit;
        if (outstandingSend_ + piu.size() > kSendQueueLimit) {
            refusedSend_ = true;
            return CommLinkSend::Busy;
        }
        outstandingSend_ += piu.size();
        commands_.push_back(Command{Command::Piu, piu, false, false});
    }
    wake();
    return CommLinkSend::Accepted;
}

void SnusnuLink::disconnect()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!enabled_) return;
        commands_.push_back(Command{Command::Disconnect, {}, false, false});
    }
    wake();
}

bool SnusnuLink::pollEvent(CommLinkEvent& out, bool canTakePiu)
{
    bool credit = false;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (events_.empty()) return false;
        if (events_.front().kind == CommLinkEventKind::PiuReceived && !canTakePiu) return false;
        out = std::move(events_.front());
        events_.pop_front();
        if (out.kind == CommLinkEventKind::PiuReceived) {
            consumedPending_ += out.data.size();
            credit = true;
        }
    }
    if (credit) wake();
    return true;
}

devices::CommLinkStatus SnusnuLink::status() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return status_;
}

void SnusnuLink::waitOffline(std::chrono::milliseconds delay)
{
    const Clock::time_point until = Clock::now() + delay;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(gate_);
            if (!wake_.wait_until(lock, until, [this] { return stop_.load() || !commands_.empty(); })) return;
            if (stop_.load()) return;
        }
        drainOffline();
    }
}

void SnusnuLink::drainOffline()
{
    std::deque<Command> commands;
    {
        std::lock_guard<std::mutex> lock(gate_);
        commands.swap(commands_);
    }
    std::size_t rejectedBytes = 0;
    bool unanswered = false;
    for (const Command& c : commands) {
        if ((c.kind == Command::Xid || c.kind == Command::Test) && !c.response) unanswered = true;
        if (c.kind == Command::Piu) rejectedBytes += c.data.size();
    }
    {
        std::lock_guard<std::mutex> lock(gate_);
        outstandingSend_ = rejectedBytes >= outstandingSend_ ? 0 : outstandingSend_ - rejectedBytes;
    }
    if (unanswered) queueEvent(CommLinkEventKind::Timeout, "the line is not connected to the concentrator");
}

// ---------------------------------------------------------------------------
// Network thread

void SnusnuLink::run()
{
    std::string token, error;
    const std::string urlError = validateSnusnuUrl(settings_.url);
    if (!urlError.empty()) error = urlError;
    else if (!settings_.credential || !settings_.credential(token, error)) {
        if (error.empty()) error = "no router credential";
    }
    if (!error.empty()) {
        log("cannot start: " + error);
        {
            std::lock_guard<std::mutex> lock(gate_);
            status_.state = "configuration error";
        }
        queueEvent(CommLinkEventKind::PermanentError, error);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(gate_);
        secret_ = token;
    }

    std::chrono::milliseconds retry = settings_.firstRetry;
    bool reportedDown = false;
    while (!stopping()) {
        std::unique_ptr<WebSocketTransport> socket = settings_.transport();
        WebSocketTransport::Request request;
        request.url = settings_.url;
        request.subprotocol = SnusnuProtocol::kSubprotocol;
        request.caFile = settings_.caFile;
        request.headers = {{"X-Snusnu-Software-Name", "sim36"},
                           {"X-Snusnu-Software-Version", settings_.softwareVersion}};
        request.timeout = settings_.welcomeTimeout;
        request.abandon = [this] { return stopping(); };
        {
            std::lock_guard<std::mutex> lock(gate_);
            status_.state = "connecting";
        }
        log("connecting to " + settings_.url);
        WebSocketTransport::Result r = socket->connect(request, token);
        if (stopping()) break;
        std::chrono::milliseconds delay = retry;
        if (r.ok()) {
            log("connected; WebSocket subprotocol " + std::string(SnusnuProtocol::kSubprotocol));
            {
                // From here wake() interrupts the socket's waits; a wake that
                // came earlier is seen by the first pump.
                std::lock_guard<std::mutex> lock(gate_);
                active_ = socket.get();
            }
            struct Inactive {
                SnusnuLink* link;
                explicit Inactive(SnusnuLink* l) : link(l) {}
                Inactive(const Inactive&) = delete;
                Inactive& operator=(const Inactive&) = delete;
                ~Inactive()
                {
                    std::lock_guard<std::mutex> lock(link->gate_);
                    link->active_ = nullptr;
                }
            } inactive(this);
            runConnected(*socket, token);
            reportedDown = true;   // the protocol reported LineUnusable itself
            const int code = socket->closeCode();
            if (stopping()) {
                socket->close(1000, "line terminated");
                break;
            }
            socket->close(1000, "reconnecting");
            if (administrativeClose(code)) {
                const std::string why = fmt::format("the concentrator refused this router (close {} {})", code,
                                                    socket->closeReason());
                log(why);
                queueEvent(CommLinkEventKind::PermanentError, why);
                delay = jitter(settings_.rejectedRetry, settings_.rejectedRetry * 2);
                retry = settings_.firstRetry;
            } else {
                delay = jitter(retry / 2, retry);
                retry = std::min(retry * 2, settings_.maxRetry);
            }
        } else if (r.failure == WebSocketTransport::Failure::Fatal) {
            log("cannot connect: " + r.message);
            {
                std::lock_guard<std::mutex> lock(gate_);
                status_.state = "configuration error";
            }
            queueEvent(CommLinkEventKind::PermanentError, r.message);
            break;
        } else if (r.failure == WebSocketTransport::Failure::Rejected) {
            log("refused: " + r.message);
            queueEvent(CommLinkEventKind::PermanentError, r.message);
            delay = jitter(settings_.rejectedRetry, settings_.rejectedRetry * 2);
        } else {
            log("cannot connect: " + r.message);
            if (!reportedDown) queueEvent(CommLinkEventKind::LineUnusable, r.message);
            reportedDown = true;
            delay = jitter(retry / 2, retry);
            retry = std::min(retry * 2, settings_.maxRetry);
        }
        {
            std::lock_guard<std::mutex> lock(gate_);
            status_.state = "waiting to reconnect";
            status_.lineReady = false;
            status_.circuitOpen = false;
            circuitOpen_ = false;
        }
        log(fmt::format("reconnecting in {} ms", delay.count()));
        waitOffline(delay);
    }
    std::fill(token.begin(), token.end(), '\0');
}

void SnusnuLink::runConnected(WebSocketTransport& socket, const std::string&)
{
    protocol_ = std::make_unique<SnusnuProtocol>(settings_.protocol);
    SnusnuProtocol& protocol = *protocol_;
    const Clock::time_point connectedAt = Clock::now();
    protocol.onConnected(connectedAt);
    Clock::time_point lastPing = connectedAt;
    std::string why;
    while (!stopping()) {
        const Clock::time_point now = Clock::now();
        pump(protocol, &socket, now);
        if (protocol.takeFatal(why)) {
            socket.close(1002, "protocol error");
            break;
        }
        if (!protocol.welcomed() && now - connectedAt > settings_.welcomeTimeout) {
            why = "no RouterWelcome within the handshake deadline";
            break;
        }
        if (now - lastPing >= settings_.pingInterval) {
            if (!socket.sendPing()) {
                why = "ping failed: " + socket.lastError();
                break;
            }
            lastPing = now;
        }
        if (now - socket.lastFrameAt() > settings_.idleTimeout) {
            why = "no frame from the concentrator for 15 seconds";
            break;
        }
        // Sleep until a frame arrives, wake() interrupts, or the earliest
        // timer is due: the next ping, the read deadline, the welcome
        // deadline, or the protocol's deferred open.  The deadlines above
        // are strict (">"), so they are due a millisecond after the limit.
        constexpr auto kPastLimit = std::chrono::milliseconds(1);
        Clock::time_point due = std::min(lastPing + settings_.pingInterval,
                                         socket.lastFrameAt() + settings_.idleTimeout + kPastLimit);
        if (!protocol.welcomed()) due = std::min(due, connectedAt + settings_.welcomeTimeout + kPastLimit);
        due = std::min(due, protocol.nextTimer());
        const Clock::time_point waitFrom = Clock::now();
        const auto wait = due <= waitFrom ? std::chrono::milliseconds(0)
                                          : std::chrono::ceil<std::chrono::milliseconds>(due - waitFrom);
        std::string message;
        const WebSocketTransport::Receive got = socket.receive(message, wait);
        if (got == WebSocketTransport::Receive::Message) {
            frame(false, message);
            protocol.onMessage(message, Clock::now());
        } else if (got == WebSocketTransport::Receive::Closed || got == WebSocketTransport::Receive::Error) {
            why = socket.lastError();
            break;
        }
    }
    if (why.empty()) why = "line terminated";
    log("disconnected: " + why);
    protocol.onDisconnected(why);
    pump(protocol, nullptr, Clock::now());
    {
        std::lock_guard<std::mutex> lock(gate_);
        identity_.clear();
    }
    protocol_.reset();
}

// Move commands into the protocol, and the protocol's output to the socket,
// the event queue and the log.
void SnusnuLink::pump(SnusnuProtocol& protocol, WebSocketTransport* socket, Clock::time_point now)
{
    std::deque<Command> commands;
    std::size_t consumed = 0;
    {
        std::lock_guard<std::mutex> lock(gate_);
        commands.swap(commands_);
        consumed = std::exchange(consumedPending_, 0);
    }
    std::size_t rejectedBytes = 0;
    if (socket != nullptr) {
        if (consumed != 0) protocol.consumed(consumed);
        for (Command& c : commands) {
            switch (c.kind) {
            case Command::Xid:
                if (!protocol.sendXid(c.data, c.response, c.pollFinal, now))
                    queueEvent(CommLinkEventKind::Timeout, "the line is not connected to the concentrator");
                break;
            case Command::Test:
                if (!protocol.sendTest(c.data, c.response, c.pollFinal, now))
                    queueEvent(CommLinkEventKind::Timeout, "the line is not connected to the concentrator");
                break;
            case Command::Contact:
                protocol.contact();
                break;
            case Command::Piu:
                if (protocol.sendPiu(c.data) != CommLinkSend::Accepted) rejectedBytes += c.data.size();
                break;
            case Command::Disconnect:
                protocol.disconnect();
                break;
            }
        }
        protocol.tick(now);
    } else {
        for (const Command& c : commands)
            if (c.kind == Command::Piu) rejectedBytes += c.data.size();
    }
    if (socket != nullptr) {
        for (const std::string& m : protocol.takeOutbound()) {
            frame(true, m);
            if (!socket->sendBinary(m)) {
                log("send failed: " + socket->lastError());
                break;
            }
        }
    } else {
        protocol.takeOutbound();
    }
    for (const std::string& line : protocol.takeLog()) log(line);
    std::vector<CommLinkEvent> events = protocol.takeEvents();
    const std::size_t drained = protocol.takeDrainedBytes() + rejectedBytes;
    bool writable = false;
    {
        std::lock_guard<std::mutex> lock(gate_);
        outstandingSend_ = drained >= outstandingSend_ ? 0 : outstandingSend_ - drained;
        if (refusedSend_ && outstandingSend_ <= kSendQueueLimit / 2) {
            refusedSend_ = false;
            writable = true;
        }
        for (CommLinkEvent& e : events) {
            e.detail = redactSecret(e.detail, secret_);
            events_.push_back(std::move(e));
        }
        if (writable) events_.push_back(CommLinkEvent{CommLinkEventKind::Writable, {}, false, false, {}});
        circuitOpen_ = protocol.circuitOpen();
        devices::CommLinkStatus s = protocol.status();
        s.enabled = enabled_;
        status_ = s;
        if (protocol.welcomed())
            identity_ = "router " + protocol.routerId() + " \"" + protocol.displayName() + "\" NETID " +
                        protocol.allowedNetid() + " epoch " + protocol.epochHex().substr(0, 8) +
                        " revision " + std::to_string(protocol.revision());
    }
    if (!events.empty() || writable) ring();
}

}  // namespace sim36::host
