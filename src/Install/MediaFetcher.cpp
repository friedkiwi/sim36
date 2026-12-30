#include "Install/MediaFetcher.h"

#include <chrono>
#include <utility>

#include <fmt/format.h>

#include "Host/HttpDownload.h"

#ifndef SIM36_VERSION
#define SIM36_VERSION "dev"
#endif

namespace sim36::install {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds kLineInterval{5};
constexpr std::chrono::milliseconds kTaskInterval{100};

}  // namespace

MediaCache::Fetcher networkFetcher(MediaCache::Progress say, const host::CancellationToken& cancel, bool plainHttp)
{
    return [say = std::move(say), &cancel, plainHttp](const std::string& url, const std::string& part) {
        host::DownloadRequest request;
        request.url = url;
        request.path = part;
        request.userAgent = std::string("SIM36/") + SIM36_VERSION;
        request.cancel = &cancel;
        request.plainHttp = plainHttp;
        Clock::time_point lastLine = Clock::now();
        Clock::time_point lastTask = lastLine - kTaskInterval;
        long long first = -1;
        request.progress = [&](long long have, long long total) {
            const Clock::time_point now = Clock::now();
            if (first < 0) first = have;
            // Nothing to report before the server has answered.
            const bool answered = total > 0 || have != first;
            if (answered && now - lastTask >= kTaskInterval) {
                lastTask = now;
                host::TaskProgress progress;
                progress.done = have;
                progress.total = total > 0 ? total : -1;
                host::OperatorIo::current().taskAdvanced(progress);
            }
            if (now - lastLine < kLineInterval) return;
            lastLine = now;
            say(total > 0 ? fmt::format("  {} of {} bytes ({}%)", have, total, have * 100 / total)
                          : fmt::format("  {} bytes", have));
        };
        try {
            host::HttpDownload::fetch(request);
        } catch (const host::DownloadError& e) {
            throw MediaError(e.what(), e.failure());
        }
    };
}

}  // namespace sim36::install
