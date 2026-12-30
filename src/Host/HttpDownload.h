// One HTTPS download into a file, through libcurl.
//
// Trust comes from the host, as for every TLS connection SIM/36 makes:
// Schannel and the Windows certificate store on Windows, Apple SecTrust on
// macOS, and the distribution's CA bundle on Linux (found at run time, so a
// binary built on one distribution works on another).  Verification of the
// peer and its host name is always on; no CA bundle is shipped, and there is
// no option to skip verification.
//
// Redirects are followed (https only).  A transfer continues a partial file
// left by an earlier, interrupted one when the server honours the range;
// otherwise it starts over.  A cancelled transfer keeps its partial file.
#pragma once

#include <functional>
#include <string>

#include "Host/OperatorIo.h"

namespace sim36::host {

class DownloadError : public TaskError {
public:
    using TaskError::TaskError;
};

struct DownloadRequest {
    std::string url;
    std::string path;          // the (partial) file to write; appended to when it exists
    std::string userAgent;     // generic: "SIM36/<version>", nothing about the user
    std::string caFile;        // empty: the host's trust store
    // Called now and then with the bytes the file holds and the total
    // expected (0 when unknown).
    std::function<void(long long have, long long total)> progress;
    // Checked several times a second, while connecting and stalled as well.
    const CancellationToken* cancel = nullptr;
    // Plain http, for the unit tests' local server only.
    bool plainHttp = false;
};

class HttpDownload {
public:
    // Throws DownloadError naming the URL and the failure, or Cancelled.
    static void fetch(const DownloadRequest& request);
};

}  // namespace sim36::host
