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
// time, each a download task of host::OperatorIo; a cancelled one keeps its
// .part file.
#pragma once

#include <functional>
#include <map>
#include <string>

#include "Host/OperatorIo.h"
#include "Install/ReleaseDefinition.h"

namespace sim36::install {

class MediaError : public host::TaskError {
public:
    using host::TaskError::TaskError;
};

class MediaCache {
public:
    // Fetch `url` into `partPath`, continuing it when it exists.
    using Fetcher = std::function<void(const std::string& url, const std::string& partPath)>;
    using Progress = std::function<void(const std::string& line)>;

    // `fetcher` may be empty: then a missing file is an error (offline).
    // `cancel` is checked before each file and each volume; the fetcher
    // checks it during a transfer.
    MediaCache(std::string folder, Fetcher fetcher, Progress progress,
               const host::CancellationToken* cancel = nullptr);

    // Make sure every file of the release is downloaded and verified, and
    // convert each volume.  Returns volume key -> flat image path.  Throws
    // MediaError naming the file and the problem, or host::Cancelled.
    std::map<std::string, std::string> prepare(const ReleaseDefinition& d);
    // The two halves of prepare(): file name -> verified path, then volume
    // key -> flat image path.
    std::map<std::string, std::string> download(const ReleaseDefinition& d);
    std::map<std::string, std::string> convert(const ReleaseDefinition& d,
                                               const std::map<std::string, std::string>& paths);

    // The verified path of one file, downloading it when needed.  `label`
    // names the download task; empty: the file's name.
    std::string file(const MediaFile& f, const std::string& label = {});

    // Whether the cache folder holds the file, by its name and size; file()
    // checks the hash when it is used.
    static bool holds(const std::string& folder, const MediaFile& f);

    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
    Fetcher fetcher_;
    Progress progress_;
    const host::CancellationToken* cancel_;
};

}  // namespace sim36::install
