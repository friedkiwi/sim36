// The autoinstall media cache: downloads, verification, extraction and
// conversion.
//
//   <cache>/downloads/<file>        each MediaFile, verified by size and SHA-256
//   <cache>/downloads/<file>.part   an interrupted download, continued next time
//   <cache>/media/<release>/<key>.img   the flat diskette image of each volume
//
// A download is written to the .part file and renamed into place only after
// its size and hash match, so the cache never holds an unverified file under
// its final name.  A verified file is reused by every later installation,
// so bitsavers is asked for each file once.  Files are fetched one at a
// time.
#pragma once

#include <functional>
#include <map>
#include <stdexcept>
#include <string>

#include "Install/ReleaseDefinition.h"

namespace sim36::install {

class MediaError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class MediaCache {
public:
    // Fetch `url` into `partPath`, continuing it when it exists.
    using Fetcher = std::function<void(const std::string& url, const std::string& partPath)>;
    using Progress = std::function<void(const std::string& line)>;

    // `fetcher` may be empty: then a missing file is an error (offline).
    MediaCache(std::string folder, Fetcher fetcher, Progress progress);

    // Make sure every file of the release is downloaded and verified, and
    // convert each volume.  Returns volume key -> flat image path.  Throws
    // MediaError naming the file and the problem.
    std::map<std::string, std::string> prepare(const ReleaseDefinition& d);

    // The verified path of one file, downloading it when needed.
    std::string file(const MediaFile& f);

    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
    Fetcher fetcher_;
    Progress progress_;
};

}  // namespace sim36::install
