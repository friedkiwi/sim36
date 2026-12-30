// The media cache's way to the network: one https download, reported as the
// command line's line every five seconds and as progress of the running
// download task.
#pragma once

#include "Host/OperatorIo.h"
#include "Install/MediaCache.h"

namespace sim36::install {

// `say` prints a line; `cancel` ends the transfer.  Both must outlive the
// fetcher.  `plainHttp` is for the unit tests' local server only.
MediaCache::Fetcher networkFetcher(MediaCache::Progress say, const host::CancellationToken& cancel,
                                   bool plainHttp = false);

}  // namespace sim36::install
