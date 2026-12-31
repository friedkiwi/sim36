// Structured progress and cancellation: downloads against a local server,
// the media cache, firmware and the step engine.  Nothing here reaches the
// network or holds IBM media.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "Firmware/FirmwareDownload.h"
#include "Host/HostFile.h"
#include "Host/HttpDownload.h"
#include "Host/OperatorIo.h"
#include "Host/Sockets.h"
#include "Install/InstallEngine.h"
#include "Install/MediaCache.h"
#include "Install/MediaFetcher.h"
#include "Install/Sha256.h"
#include "Monitor/SimulatorSession.h"

using namespace sim36;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

struct Scratch {
    fs::path path;
    Scratch() : path(host::HostFile::temporaryDirectory() / ("sim36-progress-test-" + host::HostFile::randomHex(12)))
    {
        fs::create_directories(path);
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// The program of the test: it records the tasks and keeps the text.
class RecordingIo : public host::OperatorIo {
public:
    RecordingIo() { use(this); }
    ~RecordingIo() override { use(nullptr); }
    void write(std::string_view t) override { text += t; }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string&) override { return false; }
    void taskBegan(host::TaskKind kind, const std::string& label) override
    {
        CHECK(open == 0);   // one task at a time
        ++open;
        events.push_back((kind == host::TaskKind::Download ? "download " : kind == host::TaskKind::Install ? "install " : "import ") + label);
    }
    void taskAdvanced(const host::TaskProgress& p) override
    {
        CHECK(open == 1);
        advances.push_back(p);
        if (cancelAt >= 0 && p.done >= cancelAt) cancellation().cancel();
    }
    void taskEnded(host::TaskEnd end, const host::TaskFailure& f) override
    {
        --open;
        failure = f;
        events.push_back(end == host::TaskEnd::Succeeded ? "succeeded" : end == host::TaskEnd::Failed ? "failed" : "cancelled");
    }

    void installBegan(const std::string& release) override { events.push_back("began " + release); }
    void installEnded(const host::InstallReport& r) override
    {
        report = r;
        events.push_back(r.end == host::TaskEnd::Succeeded ? "ended" : r.end == host::TaskEnd::Failed ? "ended failed" : "ended cancelled");
    }

    host::InstallReport report;
    std::string text;
    std::vector<std::string> events;
    std::vector<host::TaskProgress> advances;
    host::TaskFailure failure;
    long long cancelAt = -1;   // cancel once a download has this many bytes
    int open = 0;
};

std::string content(std::size_t bytes)
{
    std::string s(bytes, '\0');
    for (std::size_t i = 0; i < bytes; ++i) s[i] = static_cast<char>(i * 31 + (i >> 9));
    return s;
}

std::string readFile(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out << bytes;
}

// A one-connection-at-a-time http server on 127.0.0.1.  It honours a range,
// and stops sending at `stallAt` without closing the connection.
class LocalServer {
public:
    explicit LocalServer(std::string body) : body_(std::move(body))
    {
        std::string error;
        REQUIRE(host::Sockets::initialize(error));
        for (int attempt = 0; attempt < 50 && listener_ == host::kInvalidSocket; ++attempt) {
            port_ = 20000 + static_cast<int>(std::stoul(host::HostFile::randomHex(4), nullptr, 16) % 40000);
            listener_ = host::Sockets::listenOn("127.0.0.1", port_, error);
        }
        REQUIRE(listener_ != host::kInvalidSocket);
        thread_ = std::thread([this] { run(); });
    }
    ~LocalServer()
    {
        stop_ = true;
        thread_.join();
        host::Sockets::close(listener_);
    }
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    std::string url(const std::string& scheme = "http") const
    {
        return scheme + "://127.0.0.1:" + std::to_string(port_) + "/file";
    }

    std::atomic<long long> stallAt{-1};    // -1: send everything
    std::atomic<bool> silent{false};       // accept, and never answer
    std::atomic<int> status{0};            // answer with this error
    std::atomic<long long> lastRange{-1};  // the range the last request named
    std::atomic<int> requests{0};

private:
    void run()
    {
        while (!stop_) {
            if (!host::Sockets::waitReadable(listener_, 20)) continue;
            std::string peer;
            const host::SocketHandle s = host::Sockets::accept(listener_, peer);
            if (s == host::kInvalidSocket) continue;
            serve(s);
            host::Sockets::shutdown(s);
            host::Sockets::close(s);
        }
    }
    // Until the client leaves or the test ends.
    void hold(host::SocketHandle s) const
    {
        uint8_t b[256];
        while (!stop_)
            if (host::Sockets::waitReadable(s, 20) && host::Sockets::recv(s, b, sizeof b) <= 0) return;
    }
    void serve(host::SocketHandle s)
    {
        ++requests;
        if (silent) return hold(s);
        std::string head;
        while (head.find("\r\n\r\n") == std::string::npos) {
            uint8_t b[1024];
            if (stop_) return;
            if (!host::Sockets::waitReadable(s, 20)) continue;
            const int n = host::Sockets::recv(s, b, sizeof b);
            if (n <= 0) return;
            head.append(reinterpret_cast<const char*>(b), static_cast<std::size_t>(n));
        }
        std::size_t from = 0;
        const std::size_t range = head.find("Range: bytes=");
        if (range != std::string::npos) from = std::stoul(head.substr(range + 13));
        lastRange = range == std::string::npos ? -1 : static_cast<long long>(from);
        std::string answer;
        if (status != 0) {
            answer = "HTTP/1.1 " + std::to_string(status) + " Error\r\nContent-Length: 0\r\n\r\n";
        } else {
            const std::string rest = body_.substr(from);
            answer = from > 0 ? "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(from) + "-" +
                                    std::to_string(body_.size() - 1) + "/" + std::to_string(body_.size()) + "\r\n"
                              : std::string("HTTP/1.1 200 OK\r\n");
            answer += "Content-Length: " + std::to_string(rest.size()) + "\r\n\r\n";
            answer += stallAt >= 0 ? rest.substr(0, static_cast<std::size_t>(stallAt)) : rest;
        }
        host::Sockets::sendAll(s, reinterpret_cast<const uint8_t*>(answer.data()), static_cast<int>(answer.size()));
        if (status == 0 && stallAt >= 0) hold(s);
    }

    std::string body_;
    int port_ = 0;
    host::SocketHandle listener_ = host::kInvalidSocket;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// Sets the token from another thread after a delay.
class CancelLater {
public:
    CancelLater(host::CancellationToken& token, int milliseconds)
        : thread_([&token, milliseconds] {
              std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
              token.cancel();
          })
    {
    }
    ~CancelLater() { thread_.join(); }

private:
    std::thread thread_;
};

double secondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

install::MediaFile mediaFile(const LocalServer& server, const std::string& body)
{
    return {"T.bin", server.url(), install::Sha256::hex(body), static_cast<long long>(body.size())};
}

firmware::RosImage romEntry(const LocalServer& server, const std::string& body)
{
    firmware::RosImage r;
    r.model = r.item = "5362";
    r.fileName = "T.bin";
    r.fileBytes = static_cast<long long>(body.size());
    r.fileSha256 = install::Sha256::hex(body);
    r.download = mediaFile(server, body);
    r.rosBytes = body.size();
    return r;
}

void quiet(const std::string&) {}

}  // namespace

TEST_CASE("download: cancelled while connecting, before the server answers")
{
    Scratch dir;
    LocalServer server(content(1000));
    server.silent = true;
    // https to a server that accepts and says nothing: the TLS handshake,
    // which counts as connecting, never ends.  Then plain http, waiting for
    // the answer.
    for (const bool http : {false, true}) {
        host::CancellationToken cancel;
        host::DownloadRequest request;
        request.url = server.url(http ? "http" : "https");
        request.path = (dir.path / "x.part").u8string();
        request.userAgent = "test";
        request.cancel = &cancel;
        request.plainHttp = http;
        const Clock::time_point start = Clock::now();
        CancelLater later(cancel, 300);
        CHECK_THROWS_AS(host::HttpDownload::fetch(request), host::Cancelled);
        CHECK(secondsSince(start) >= 0.25);
        CHECK(secondsSince(start) < 5);
    }
    // Set beforehand: nothing is asked.
    host::CancellationToken cancel;
    cancel.cancel();
    host::DownloadRequest request;
    request.url = server.url();
    request.path = (dir.path / "never.part").u8string();
    request.cancel = &cancel;
    CHECK_THROWS_AS(host::HttpDownload::fetch(request), host::Cancelled);
    CHECK_FALSE(fs::exists(dir.path / "never.part"));
}

TEST_CASE("download: plain http is refused unless a test asks for it")
{
    Scratch dir;
    LocalServer server(content(10));
    host::DownloadRequest request;
    request.url = server.url();
    request.path = (dir.path / "x.part").u8string();
    request.userAgent = "test";
    CHECK_THROWS_AS(host::HttpDownload::fetch(request), host::DownloadError);
    CHECK(server.requests == 0);
}

TEST_CASE("media cache: a stalled download is cancelled, keeps its part, and is continued")
{
    Scratch dir;
    const std::string body = content(300000);
    LocalServer server(body);
    server.stallAt = 100000;
    RecordingIo io;
    const install::MediaFile f = mediaFile(server, body);
    install::MediaCache cache(dir.path.u8string(), install::networkFetcher(quiet, io.cancellation(), true), quiet,
                              &io.cancellation());
    const fs::path part = dir.path / "downloads" / "T.bin.part";

    const Clock::time_point start = Clock::now();
    {
        CancelLater later(io.cancellation(), 700);
        CHECK_THROWS_AS(cache.file(f, "5362 IPL ROS"), host::Cancelled);
    }
    CHECK(secondsSince(start) < 5);
    CHECK(io.events == std::vector<std::string>{"download 5362 IPL ROS", "cancelled"});
    CHECK(readFile(part) == body.substr(0, 100000));
    CHECK_FALSE(install::MediaCache::holds(dir.path.u8string(), f));

    // Still cancelled: no new task until the program resets the token.
    CHECK_THROWS_AS(cache.file(f), host::Cancelled);
    CHECK(io.events.size() == 2);

    io.cancellation().reset();
    io.advances.clear();
    server.stallAt = -1;
    CHECK(readFile(fs::u8path(cache.file(f))) == body);
    CHECK(server.lastRange == 100000);
    CHECK_FALSE(fs::exists(part));
    CHECK(install::MediaCache::holds(dir.path.u8string(), f));
    CHECK(io.events.back() == "succeeded");
    CHECK(io.events[2] == "download T.bin");
    REQUIRE(io.advances.size() >= 2);
    CHECK(io.advances.front().done == 100000);
    for (const host::TaskProgress& p : io.advances) CHECK(p.total == 300000);
    CHECK(io.advances.back().done == 300000);
}

TEST_CASE("media cache: a failed download names the reason without hashes or sizes")
{
    Scratch dir;
    const std::string body = content(5000);
    LocalServer server(body);
    RecordingIo io;
    install::MediaFile f = mediaFile(server, body);
    install::MediaCache cache(dir.path.u8string(), install::networkFetcher(quiet, io.cancellation(), true), quiet,
                              &io.cancellation());
    f.sha256 = std::string(64, '0');
    CHECK_THROWS_AS(cache.file(f), install::MediaError);
    CHECK(io.events.back() == "failed");
    CHECK(io.failure.reason == "the downloaded file is damaged and was discarded; try again");

    server.status = 404;
    CHECK_THROWS_WITH_AS(cache.file(f), doctest::Contains("127.0.0.1"), install::MediaError);
    CHECK(io.failure.reason.find("(HTTP 404)") != std::string::npos);
    CHECK(io.failure.reason.find("127.0.0.1") == std::string::npos);
}

TEST_CASE("firmware: download into a folder, its states, and no overwriting")
{
    Scratch dir;
    const std::string body = content(8192);
    LocalServer server(body);
    RecordingIo io;
    const firmware::RosImage r = romEntry(server, body);
    const std::string folder = (dir.path / "firmware").u8string();
    const fs::path file = dir.path / "firmware" / "T.bin";
    install::MediaCache cache((dir.path / "cache").u8string(),
                              install::networkFetcher(quiet, io.cancellation(), true), quiet, &io.cancellation());

    using firmware::FirmwareState;
    firmware::FirmwareStatus s = firmware::firmwareStatus(r, "", folder);
    CHECK(s.state == FirmwareState::Missing);
    CHECK_FALSE(s.optional);
    CHECK(s.downloadable);
    CHECK(firmware::firmwareStatus(r, (dir.path / "gone.bin").u8string(), folder).state == FirmwareState::Missing);

    server.stallAt = 100;
    {
        CancelLater later(io.cancellation(), 300);
        CHECK_THROWS_AS(firmware::downloadFirmware(r, folder, cache), host::Cancelled);
    }
    CHECK_FALSE(fs::exists(file));
    io.cancellation().reset();
    server.stallAt = -1;
    CHECK(firmware::downloadFirmware(r, folder, cache) == file.u8string());
    CHECK(io.events == std::vector<std::string>{"download 5362 IPL ROS", "cancelled", "download 5362 IPL ROS",
                                                "succeeded"});
    CHECK(readFile(file) == body);
    s = firmware::firmwareStatus(r, file.u8string(), "elsewhere");
    CHECK(s.state == FirmwareState::Found);
    CHECK(s.path == file.u8string());

    // Already there: returned with no request.
    const int asked = server.requests;
    CHECK(firmware::downloadFirmware(r, folder, cache) == file.u8string());
    // Another file of that name stays, and nothing is downloaded for it.
    writeFile(file, "mine");
    CHECK(firmware::firmwareStatus(r, "", folder).state == FirmwareState::Invalid);
    CHECK_THROWS_WITH_AS(firmware::downloadFirmware(r, folder, cache), doctest::Contains("move it away"),
                         firmware::FirmwareError);
    CHECK(readFile(file) == "mine");
    CHECK(server.requests == asked);

    const firmware::RosImage* panel = firmware::findFirmwareItem("5362-panel");
    REQUIRE(panel != nullptr);
    s = firmware::firmwareStatus(*panel, "none", folder);
    CHECK(s.state == FirmwareState::NotUsed);
    CHECK(s.optional);
    CHECK(firmware::firmwareLabel(*panel) == "5362 panel program");
}

TEST_CASE("firmware: the per-user folder is not the cache")
{
    const fs::path data = host::HostFile::userDataDirectory();
    CHECK(data.is_absolute());
    CHECK(data != host::HostFile::userCacheDirectory());
    CHECK(fs::u8path(firmware::userFirmwareFolder()) == data / "firmware");
}

TEST_CASE("autoinstall plan: files, disk and problems, without a question or a change")
{
    Scratch dir;
    monitor::SimulatorSession s;
    s.execute("set autoinstall cache \"" + (dir.path / "cache").u8string() + "\"");
    monitor::AutoInstallPlan plan = s.planAutoInstall("r5");
    CHECK(plan.disk.empty());
    CHECK(plan.problem == "no fixed disk is attached");
    CHECK_FALSE(plan.machineReset);

    const install::ReleaseDefinition* d = install::findRelease("r5");
    REQUIRE(d != nullptr);
    REQUIRE(plan.files.size() == d->files.size());
    for (const auto& f : plan.files) CHECK_FALSE(f.cached);
    // A file of the right size counts as cached.
    const install::MediaFile& small = d->files.back();
    fs::create_directories(dir.path / "cache" / "downloads");
    writeFile(dir.path / "cache" / "downloads" / small.name, "");
    fs::resize_file(dir.path / "cache" / "downloads" / small.name, static_cast<std::uintmax_t>(small.bytes));

    const fs::path disk = dir.path / "new disk.img";
    plan = s.planAutoInstall("r5", disk.u8string());
    CHECK(plan.files.back().name == small.name);
    CHECK(plan.files.back().cached);
    CHECK(plan.problem.empty());
    CHECK_FALSE(plan.diskExists);
    CHECK_FALSE(plan.diskErased);
    CHECK_FALSE(fs::exists(disk));

    writeFile(disk, "data");
    CHECK(s.planAutoInstall("r5", disk.u8string()).problem == "the disk is too small for this release; create a new one");
    fs::resize_file(disk, static_cast<std::uintmax_t>(d->minimumDiskBytes));
    plan = s.planAutoInstall("r5", disk.u8string());
    CHECK(plan.problem.empty());
    CHECK(plan.diskExists);
    CHECK(plan.diskErased);
    CHECK_THROWS_AS(s.planAutoInstall("r99"), monitor::MonitorError);

    // Without leave to erase, nothing starts.
    RecordingIo io;
    monitor::AutoInstallRequest request;
    request.release = "r5";
    request.disk = disk.u8string();
    request.offline = true;
    CHECK_THROWS_WITH_AS(s.autoInstall(request), doctest::Contains("was not erased"), monitor::MonitorError);
    // Cancelled before the media: the disk and the definition stay.
    request.eraseDisk = true;
    io.cancellation().cancel();
    CHECK_THROWS_AS(s.autoInstall(request), host::Cancelled);
    CHECK(readFile(disk).substr(0, 4) == "data");
    CHECK(s.definition().volumePath.empty());
    CHECK(io.events == std::vector<std::string>{"began " + d->id, "ended cancelled"});

    // The command and the dialog's request report the same installation.
    io.cancellation().reset();
    io.events.clear();
    CHECK_THROWS_AS(s.autoInstall(request), monitor::MonitorError);
    const std::vector<std::string> asked = io.events;
    const host::InstallReport first = io.report;
    CHECK(asked.front() == "began " + d->id);
    CHECK(asked.back() == "ended failed");
    CHECK_FALSE(first.failure.reason.empty());
    s.execute("attach disk0 \"" + disk.u8string() + "\" rw");
    io.events.clear();
    CHECK_THROWS_AS(s.execute("autoinstall r5 --yes --offline"), monitor::MonitorError);
    CHECK(io.events == asked);
    CHECK(io.report.failure.reason == first.failure.reason);
    CHECK(io.report.release == first.release);
    CHECK(io.report.disk == first.disk);
}
