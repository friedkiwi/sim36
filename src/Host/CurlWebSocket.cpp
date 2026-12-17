// The libcurl WebSocket client (curl_ws_* in CONNECT_ONLY mode).
//
// Waiting.  receive() blocks in curl_multi_poll on the connection's socket,
// for as long as the caller asks, on a multi handle that carries no
// transfer: its only job is the wakeup curl_multi_wakeup gives another
// thread (a socket pair, and a WSA event on Windows).  interrupt() uses it,
// so the network thread sleeps until the socket is readable, the caller's
// next timer is due, or the emulator has queued something to send.
// curl_multi_poll and curl_multi_wakeup date from curl 7.66 and 7.68; the
// WebSocket calls from 7.86 (stable in 8.11).
//
// Trust.  Peer and host name verification are always on; there is no option
// to turn them off and no CA bundle is shipped.  A configured CA file
// replaces the platform's trust store.  Otherwise:
//   - Windows: Schannel and the Windows certificate store (curl's default);
//   - macOS: OpenSSL with Apple SecTrust (the vcpkg port builds curl with
//     USE_APPLE_SECTRUST); no CA path is set, so SecTrust decides;
//   - Linux and other OpenSSL hosts: curl carries the CA bundle and
//     directory found on the BUILD machine.  When that bundle is missing
//     here (a Fedora host running a binary built on Ubuntu), the standard
//     locations of the other distributions are tried, and failing all of
//     them OpenSSL's own default paths (openssldir /etc/ssl).
#include "Host/WebSocketTransport.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <mutex>

#include <curl/curl.h>
#include <fmt/format.h>

#include "Host/Sockets.h"

namespace sim36::host {

namespace {

constexpr std::size_t kMaxMessage = 64 * 1024;
constexpr auto kWriteTimeout = std::chrono::seconds(10);

void globalInit()
{
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

#if !defined(_WIN32) && !defined(__APPLE__)
bool isFile(const char* path)
{
    std::error_code ec;
    return path != nullptr && *path != 0 && std::filesystem::is_regular_file(path, ec);
}

bool isDirectory(const char* path)
{
    std::error_code ec;
    return path != nullptr && *path != 0 && std::filesystem::is_directory(path, ec);
}

// Where Linux distributions keep the PEM bundle of trusted roots.
const char* const kBundleLocations[] = {
    "/etc/ssl/certs/ca-certificates.crt",                  // Debian, Ubuntu, Gentoo, Arch
    "/etc/pki/tls/certs/ca-bundle.crt",                    // Fedora, RHEL, CentOS
    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",   // RHEL 7 and later
    "/etc/ssl/ca-bundle.pem",                              // openSUSE, SLES
    "/etc/pki/tls/cacert.pem",                             // OpenELEC
    "/etc/ssl/cert.pem",                                   // Alpine, Arch, BSDs
};

struct OpenSslTrust {
    const char* bundle = nullptr;   // nullptr: none set
    const char* directory = nullptr;
    bool fallback = false;          // neither: OpenSSL's own default paths
};

OpenSslTrust findOpenSslTrust()
{
    OpenSslTrust t;
    const curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
    if (v != nullptr && isFile(v->cainfo)) t.bundle = v->cainfo;
    for (const char* candidate : kBundleLocations) {
        if (t.bundle != nullptr) break;
        if (isFile(candidate)) t.bundle = candidate;
    }
    if (v != nullptr && isDirectory(v->capath)) t.directory = v->capath;
    t.fallback = t.bundle == nullptr && t.directory == nullptr;
    return t;
}
#endif

class CurlWebSocket : public WebSocketTransport {
    // Records the Sec-WebSocket-Protocol the server selected; a new status
    // line (an earlier interim response) starts over.
    static std::size_t onHeader(char* buffer, std::size_t size, std::size_t count, void* self)
    {
        auto* ws = static_cast<CurlWebSocket*>(self);
        const std::size_t n = size * count;
        std::string line(buffer, n);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.compare(0, 5, "HTTP/") == 0) {
            ws->selectedProtocol_.clear();
            return n;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) return n;
        std::string name = line.substr(0, colon);
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name != "sec-websocket-protocol") return n;
        std::size_t start = colon + 1;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
        std::size_t end = line.size();
        while (end > start && (line[end - 1] == ' ' || line[end - 1] == '\t')) --end;
        ws->selectedProtocol_ = line.substr(start, end - start);
        return n;
    }

public:
    CurlWebSocket()
    {
        globalInit();
        multi_ = curl_multi_init();
    }
    ~CurlWebSocket() override
    {
        release();
        if (multi_ != nullptr) curl_multi_cleanup(multi_);
    }
    // Owns the curl handles and the header list: a copy would free them twice.
    CurlWebSocket(const CurlWebSocket&) = delete;
    CurlWebSocket& operator=(const CurlWebSocket&) = delete;

    Result connect(const Request& request, const std::string& bearer) override
    {
        release();
        Result r;
        handle_ = curl_easy_init();
        if (handle_ == nullptr) {
            r.failure = Failure::Transient;
            r.message = "curl_easy_init failed";
            return r;
        }
        // TLS 1.2 or later.  No maximum is named (CURL_SSLVERSION_MAX_NONE),
        // which OpenSSL and Schannel treat as the highest they support: TLS
        // 1.3 with OpenSSL 3 and with Schannel on Windows 11 / Server 2022.
        // Naming MAX_TLSv1_3 would make Schannel refuse every connection on
        // Windows 10.  Passed as a long, as curl_easy_setopt reads it.
        //
        // Static analysis (Sonar cpp:S4423) reports this line as a weak
        // protocol whatever the form: this one, TLSv1_2 | MAX_DEFAULT, and
        // an explicit TLSv1_2 | MAX_TLSv1_3 range were all flagged.  curl
        // rejects anything below the floor set here (lib/setopt.c,
        // vtls/openssl.c, vtls/schannel.c in curl 8.22), so the report is
        // a false positive and is suppressed on this line only.
        const long tlsVersions = CURL_SSLVERSION_TLSv1_2;
        curl_easy_setopt(handle_, CURLOPT_SSLVERSION, tlsVersions);  // NOSONAR(cpp:S4423) TLS 1.2 floor; see above
        errorBuffer_[0] = 0;
        curl_easy_setopt(handle_, CURLOPT_ERRORBUFFER, errorBuffer_);
        curl_easy_setopt(handle_, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(handle_, CURLOPT_CONNECT_ONLY, 2L);   // upgrade, then curl_ws_*
        curl_easy_setopt(handle_, CURLOPT_PROTOCOLS_STR, "ws,wss");
        curl_easy_setopt(handle_, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(handle_, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle_, CURLOPT_NOPROXY, "");
        curl_easy_setopt(handle_, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(request.timeout.count()));
        curl_easy_setopt(handle_, CURLOPT_TIMEOUT_MS, static_cast<long>(request.timeout.count()));
        curl_easy_setopt(handle_, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(handle_, CURLOPT_TCP_KEEPIDLE, 30L);
        curl_easy_setopt(handle_, CURLOPT_TCP_KEEPINTVL, 10L);
        curl_easy_setopt(handle_, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(handle_, CURLOPT_SSL_VERIFYHOST, 2L);
        if (!request.caFile.empty()) {
            curl_easy_setopt(handle_, CURLOPT_CAINFO, request.caFile.c_str());
            curl_easy_setopt(handle_, CURLOPT_CAPATH, static_cast<const char*>(nullptr));
        } else {
#if !defined(_WIN32) && !defined(__APPLE__)
            const OpenSslTrust t = findOpenSslTrust();
            curl_easy_setopt(handle_, CURLOPT_CAINFO, t.bundle);
            curl_easy_setopt(handle_, CURLOPT_CAPATH, t.directory);
#endif
        }

        if (!bearer.empty()) {
            std::string authorization = "Authorization: Bearer " + bearer;
            headers_ = curl_slist_append(headers_, authorization.c_str());
            std::fill(authorization.begin(), authorization.end(), '\0');
        }
        headers_ = curl_slist_append(headers_, ("Sec-WebSocket-Protocol: " + request.subprotocol).c_str());
        for (const auto& h : request.headers)
            headers_ = curl_slist_append(headers_, (h.first + ": " + h.second).c_str());
        curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, headers_);
        // The upgrade response's headers, to see the subprotocol selected.
        selectedProtocol_.clear();
        curl_easy_setopt(handle_, CURLOPT_HEADERDATA, this);
        curl_easy_setopt(handle_, CURLOPT_HEADERFUNCTION, &CurlWebSocket::onHeader);
        abandon_ = request.abandon;
        if (abandon_) {
            curl_easy_setopt(handle_, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(handle_, CURLOPT_XFERINFODATA, this);
            curl_easy_setopt(handle_, CURLOPT_XFERINFOFUNCTION, &CurlWebSocket::progress);
        }

        const CURLcode rc = curl_easy_perform(handle_);
        long status = 0;
        curl_easy_getinfo(handle_, CURLINFO_RESPONSE_CODE, &status);
        r.httpStatus = static_cast<int>(status);
        // The credential header is no longer needed: drop it now.
        curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, static_cast<curl_slist*>(nullptr));
        freeHeaders();
        if (rc != CURLE_OK) {
            r.message = describe(rc);
            if (status == 400 || status == 401 || status == 403 || status == 426) {
                r.failure = Failure::Rejected;
                r.message = fmt::format("HTTP {} refused the upgrade", status);
            } else if (rc == CURLE_URL_MALFORMAT || rc == CURLE_UNSUPPORTED_PROTOCOL) {
                r.failure = Failure::Fatal;
            } else if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE ||
                       rc == CURLE_SSL_CERTPROBLEM || rc == CURLE_SSL_CONNECT_ERROR ||
                       rc == CURLE_SSL_ISSUER_ERROR || rc == CURLE_SSL_CRL_BADFILE) {
                r.failure = Failure::Rejected;
            } else {
                r.failure = Failure::Transient;
            }
            release();
            return r;
        }
        if (selectedProtocol_ != request.subprotocol) {
            r.failure = Failure::Rejected;
            r.message = "the server did not select " + request.subprotocol;
            release();
            return r;
        }
        curl_socket_t s = CURL_SOCKET_BAD;
        curl_easy_getinfo(handle_, CURLINFO_ACTIVESOCKET, &s);
        socket_ = s == CURL_SOCKET_BAD ? kInvalidSocket : static_cast<SocketHandle>(s);
        lastFrame_ = std::chrono::steady_clock::now();
        closeCode_ = 0;
        closeReason_.clear();
        partial_.clear();
        return r;
    }

    Receive receive(std::string& message, std::chrono::milliseconds wait) override
    {
        if (handle_ == nullptr) return Receive::Error;
        const auto deadline = std::chrono::steady_clock::now() + wait;
        for (;;) {
            char buffer[16384];
            std::size_t got = 0;
            const struct curl_ws_frame* meta = nullptr;
            const CURLcode rc = curl_ws_recv(handle_, buffer, sizeof buffer, &got, &meta);
            if (rc == CURLE_AGAIN) {
                // Nothing buffered in curl or TLS: wait on the socket.
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) return Receive::Nothing;
                const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
                const int ms = static_cast<int>(std::min<long long>(left.count(), 1LL << 30));
                if (multi_ == nullptr) {
                    // No wakeup channel: wait in short steps so that queued
                    // work is still picked up.
                    if (!Sockets::waitReadable(socket_, std::min(ms, 20))) return Receive::Nothing;
                    continue;
                }
                curl_waitfd fd{};
                fd.fd = socket_ == kInvalidSocket ? CURL_SOCKET_BAD : static_cast<curl_socket_t>(socket_);
                fd.events = CURL_WAIT_POLLIN;
                int ready = 0;
                if (curl_multi_poll(multi_, &fd, 1, ms, &ready) != CURLM_OK) {
                    error_ = "curl_multi_poll failed";
                    return Receive::Error;
                }
                if (interrupted_.exchange(false)) return Receive::Nothing;
                continue;   // readable, or the time is up: curl_ws_recv says which
            }
            if (rc == CURLE_GOT_NOTHING) {
                error_ = "connection closed by the server";
                return Receive::Closed;
            }
            if (rc != CURLE_OK || meta == nullptr) {
                error_ = describe(rc);
                return Receive::Error;
            }
            lastFrame_ = std::chrono::steady_clock::now();
            if (meta->flags & CURLWS_CLOSE) {
                if (got >= 2) {
                    closeCode_ = (static_cast<unsigned char>(buffer[0]) << 8) | static_cast<unsigned char>(buffer[1]);
                    closeReason_.assign(buffer + 2, got - 2);
                }
                error_ = fmt::format("server closed the connection ({} {})", closeCode_, closeReason_);
                return Receive::Closed;
            }
            if (meta->flags & (CURLWS_PING | CURLWS_PONG)) continue;   // curl answers Pings itself
            if (meta->flags & CURLWS_TEXT) {
                error_ = "text message on a binary protocol";
                return Receive::Error;
            }
            if (!(meta->flags & CURLWS_BINARY)) continue;
            if (partial_.size() + got > kMaxMessage) {
                error_ = "message larger than 64 KiB";
                return Receive::Error;
            }
            partial_.append(buffer, got);
            if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
                message.swap(partial_);
                partial_.clear();
                return Receive::Message;
            }
        }
    }

    void interrupt() override
    {
        interrupted_.store(true);
        // Sticky: with no curl_multi_poll running, the next one returns at once.
        if (multi_ != nullptr) curl_multi_wakeup(multi_);
    }

    bool sendBinary(const std::string& message) override { return send(message.data(), message.size(), CURLWS_BINARY); }
    bool sendPing() override { return send("", 0, CURLWS_PING); }

    void close(int code, const std::string& reason) override
    {
        if (handle_ != nullptr) {
            std::string payload;
            payload.push_back(static_cast<char>((code >> 8) & 0xFF));
            payload.push_back(static_cast<char>(code & 0xFF));
            payload += reason.substr(0, 120);
            send(payload.data(), payload.size(), CURLWS_CLOSE);
        }
        release();
    }

    std::chrono::steady_clock::time_point lastFrameAt() const override { return lastFrame_; }
    int closeCode() const override { return closeCode_; }
    std::string closeReason() const override { return closeReason_; }
    std::string lastError() const override { return error_; }

private:
    static int progress(void* self, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
    {
        auto* ws = static_cast<CurlWebSocket*>(self);
        return ws->abandon_ && ws->abandon_() ? 1 : 0;
    }

    bool send(const char* data, std::size_t length, unsigned int flags)
    {
        if (handle_ == nullptr) return false;
        const auto deadline = std::chrono::steady_clock::now() + kWriteTimeout;
        std::size_t offset = 0;
        do {
            std::size_t sent = 0;
            const CURLcode rc = curl_ws_send(handle_, data + offset, length - offset, &sent, 0, flags);
            offset += sent;
            if (rc == CURLE_AGAIN) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    error_ = "write timed out";
                    return false;
                }
                Sockets::waitWritable(socket_, 100);
                continue;
            }
            if (rc != CURLE_OK) {
                error_ = describe(rc);
                return false;
            }
        } while (offset < length);
        return true;
    }

    std::string describe(CURLcode rc) const
    {
        std::string text = errorBuffer_[0] != 0 ? std::string(errorBuffer_) : std::string(curl_easy_strerror(rc));
        return fmt::format("{} (curl {})", text, static_cast<int>(rc));
    }

    void freeHeaders()
    {
        if (headers_ != nullptr) {
            // The list holds the Authorization line: scrub before freeing.
            for (curl_slist* h = headers_; h != nullptr; h = h->next)
                if (h->data != nullptr) std::memset(h->data, 0, std::strlen(h->data));
            curl_slist_free_all(headers_);
            headers_ = nullptr;
        }
    }

    void release()
    {
        if (handle_ != nullptr) {
            curl_easy_cleanup(handle_);
            handle_ = nullptr;
        }
        freeHeaders();
        socket_ = kInvalidSocket;
    }

    CURL* handle_ = nullptr;
    CURLM* multi_ = nullptr;   // only for curl_multi_poll and its wakeup
    std::atomic<bool> interrupted_{false};
    std::function<bool()> abandon_;
    curl_slist* headers_ = nullptr;
    std::string selectedProtocol_;
    char errorBuffer_[CURL_ERROR_SIZE] = {};
    SocketHandle socket_ = kInvalidSocket;
    std::string partial_;
    std::string error_;
    int closeCode_ = 0;
    std::string closeReason_;
    std::chrono::steady_clock::time_point lastFrame_{};
};

}  // namespace

std::unique_ptr<WebSocketTransport> makeCurlWebSocket() { return std::make_unique<CurlWebSocket>(); }

std::string describePlatformTrust()
{
    globalInit();
#if defined(_WIN32)
    return "Windows certificate store (Schannel)";
#elif defined(__APPLE__)
    return "Apple SecTrust";
#else
    const OpenSslTrust t = findOpenSslTrust();
    if (t.fallback) return "OpenSSL default paths (no CA bundle found on this host)";
    std::string s;
    if (t.bundle != nullptr) s = std::string("bundle ") + t.bundle;
    if (t.directory != nullptr) s += std::string(s.empty() ? "" : ", ") + "directory " + t.directory;
    return s;
#endif
}

std::string curlVersionText()
{
    globalInit();
    return curl_version();
}

}  // namespace sim36::host
