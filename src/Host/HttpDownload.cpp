#include "Host/HttpDownload.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>

#include <curl/curl.h>
#include <fmt/format.h>

namespace sim36::host {

namespace {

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

// Where Linux distributions keep the PEM bundle of trusted roots.  curl
// remembers the bundle of the machine it was BUILT on; a binary built on one
// distribution and run on another looks here instead.
const char* const kBundleLocations[] = {
    "/etc/ssl/certs/ca-certificates.crt",                  // Debian, Ubuntu, Gentoo, Arch
    "/etc/pki/tls/certs/ca-bundle.crt",                    // Fedora, RHEL, CentOS
    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",   // RHEL 7 and later
    "/etc/ssl/ca-bundle.pem",                              // openSUSE, SLES
    "/etc/pki/tls/cacert.pem",                             // OpenELEC
    "/etc/ssl/cert.pem",                                   // Alpine, Arch, BSDs
};
#endif

void applyTrust(CURL* handle, const std::string& caFile)
{
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 2L);
    // TLS 1.2 or later, with no maximum named: the host library goes as
    // high as it supports.  Passed as a long, as curl_easy_setopt reads it.
    // Sonar cpp:S4423 reports this as a weak protocol whatever the form (the
    // snusnu WebSocket client found the same); curl refuses anything below
    // the floor set here, so the report is a false positive on this line.
    const long tlsVersions = CURL_SSLVERSION_TLSv1_2;
    curl_easy_setopt(handle, CURLOPT_SSLVERSION, tlsVersions);  // NOSONAR(cpp:S4423) TLS 1.2 floor; see above
    if (!caFile.empty()) {
        curl_easy_setopt(handle, CURLOPT_CAINFO, caFile.c_str());
        curl_easy_setopt(handle, CURLOPT_CAPATH, static_cast<const char*>(nullptr));
        return;
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    const curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
    const char* bundle = v != nullptr && isFile(v->cainfo) ? v->cainfo : nullptr;
    for (const char* candidate : kBundleLocations) {
        if (bundle != nullptr) break;
        if (isFile(candidate)) bundle = candidate;
    }
    const char* directory = v != nullptr && isDirectory(v->capath) ? v->capath : nullptr;
    // Neither found: leave curl's defaults, which fall back to OpenSSL's own
    // default paths.
    if (bundle != nullptr || directory != nullptr) {
        curl_easy_setopt(handle, CURLOPT_CAINFO, bundle);
        curl_easy_setopt(handle, CURLOPT_CAPATH, directory);
    }
#endif
}

struct Transfer {
    std::FILE* file = nullptr;
    std::string path;
    CURL* handle = nullptr;
    long long resumeFrom = 0;
    bool checkedStatus = false;
    bool restarted = false;
    bool writeFailed = false;
    const DownloadRequest* request = nullptr;

    static std::size_t write(char* data, std::size_t size, std::size_t count, void* self)
    {
        auto* t = static_cast<Transfer*>(self);
        if (!t->checkedStatus) {
            t->checkedStatus = true;
            long status = 0;
            curl_easy_getinfo(t->handle, CURLINFO_RESPONSE_CODE, &status);
            // A server that ignores the range sends the whole file: start over.
            if (t->resumeFrom > 0 && status == 200) {
                std::FILE* fresh = std::freopen(t->path.c_str(), "wb", t->file);
                if (fresh == nullptr) {
                    t->file = nullptr;
                    t->writeFailed = true;
                    return 0;
                }
                t->file = fresh;
                t->restarted = true;
            }
        }
        const std::size_t n = size * count;
        if (t->file == nullptr || std::fwrite(data, 1, n, t->file) != n) {
            t->writeFailed = true;
            return 0;
        }
        return n;
    }

    static int progress(void* self, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
    {
        auto* t = static_cast<Transfer*>(self);
        if (t->request->progress) {
            const long long base = t->restarted ? 0 : t->resumeFrom;
            t->request->progress(base + static_cast<long long>(now), total > 0 ? base + static_cast<long long>(total) : 0);
        }
        return 0;
    }
};

struct Outcome {
    CURLcode code = CURLE_OK;
    std::string multiError;   // the transfer loop itself failed
    bool cancelled = false;
};

// curl_easy_perform() looks at its caller only once a second while nothing
// arrives; this loop looks every kPollMilliseconds.
constexpr int kPollMilliseconds = 100;

Outcome perform(CURL* handle, const CancellationToken* cancel)
{
    Outcome out;
    std::unique_ptr<CURLM, void (*)(CURLM*)> multi(curl_multi_init(), [](CURLM* m) { curl_multi_cleanup(m); });
    if (!multi) {
        out.multiError = "cannot start a libcurl transfer";
        return out;
    }
    CURLMcode rc = curl_multi_add_handle(multi.get(), handle);
    int running = 1;
    while (rc == CURLM_OK && running != 0) {
        if (cancel != nullptr && cancel->cancelled()) {
            out.cancelled = true;
            // Do not wait for a name lookup that is still under way.
            curl_easy_setopt(handle, CURLOPT_QUICK_EXIT, 1L);
            break;
        }
        rc = curl_multi_perform(multi.get(), &running);
        if (rc == CURLM_OK && running != 0)
            rc = curl_multi_poll(multi.get(), nullptr, 0, kPollMilliseconds, nullptr);
    }
    if (rc != CURLM_OK) out.multiError = curl_multi_strerror(rc);
    int left = 0;
    while (const CURLMsg* m = curl_multi_info_read(multi.get(), &left))
        if (m->msg == CURLMSG_DONE) out.code = m->data.result;
    curl_multi_remove_handle(multi.get(), handle);
    return out;
}

}  // namespace

void HttpDownload::fetch(const DownloadRequest& request)
{
    if (request.cancel != nullptr) request.cancel->check();
    globalInit();
    std::error_code ec;
    long long have = 0;
    if (std::filesystem::exists(std::filesystem::u8path(request.path), ec))
        have = static_cast<long long>(std::filesystem::file_size(std::filesystem::u8path(request.path), ec));
    if (ec) have = 0;

    Transfer t;
    t.path = request.path;
    t.request = &request;
    t.resumeFrom = have;
    t.file = std::fopen(request.path.c_str(), have > 0 ? "ab" : "wb");
    if (t.file == nullptr) throw DownloadError("cannot write " + request.path);
    std::unique_ptr<CURL, void (*)(CURL*)> handle(curl_easy_init(), &curl_easy_cleanup);
    if (!handle) {
        std::fclose(t.file);
        throw DownloadError("cannot start a libcurl transfer");
    }
    t.handle = handle.get();
    char errorBuffer[CURL_ERROR_SIZE] = {0};
    CURL* h = handle.get();
    const char* protocol = request.plainHttp ? "http" : "https";
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errorBuffer);
    curl_easy_setopt(h, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, protocol);
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, protocol);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, request.userAgent.c_str());
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 60L);
    // Give up on a transfer that moves less than 1 KB in two minutes.
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 120L);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &Transfer::write);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, &Transfer::progress);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &t);
    if (have > 0) curl_easy_setopt(h, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(have));
    applyTrust(h, request.caFile);

    const Outcome outcome = perform(h, request.cancel);
    const CURLcode rc = outcome.code;
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    const bool closed = t.file == nullptr || std::fclose(t.file) == 0;
    if (outcome.cancelled) throw Cancelled();
    if (!outcome.multiError.empty())
        throw DownloadError(request.url + ": " + outcome.multiError, outcome.multiError);
    // 416: the partial file is already whole; the caller's hash decides.
    if (rc == CURLE_HTTP_RETURNED_ERROR && status == 416 && have > 0) return;
    if (t.writeFailed || !closed) throw DownloadError("cannot write " + request.path);
    if (rc != CURLE_OK) {
        std::string why = errorBuffer[0] != 0 ? errorBuffer : curl_easy_strerror(rc);
        if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE || rc == CURLE_SSL_CERTPROBLEM)
            why += "; the host's certificate store did not verify the server";
        if (status >= 400) why += fmt::format(" (HTTP {})", status);
        throw DownloadError(request.url + ": " + why, why);
    }
}

}  // namespace sim36::host
