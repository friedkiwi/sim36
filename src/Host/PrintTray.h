// The output tray: printed jobs kept in a folder for as long as the user
// wants them (`set station <id> output tray <folder>`).
//
// Each job is a folder of its own:
//
//   job-000001/data.scs   the guest's data stream, byte for byte
//   job-000001/job.json   what it is: station, state, times, title, pages,
//                         paper, and whether it has been read
//
// The printer writes the data as the guest prints it and holds a lock on it
// until the job ends.  A job still marked as printing whose data nobody
// locks was cut short by a crash: it is listed as incomplete.
//
// PrintTrayWriter is the printer's side.  PrintTray is the reader's: any
// thread may use one while the guest prints, and several printers and
// programs may share a folder.  What is read back is not trusted, and
// nothing in the folder but the tray's own files is ever deleted.
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "Host/HostFile.h"
#include "Host/PrinterPages.h"

namespace sim36::host {

struct PrintTrayJob {
    enum class State {
        Printing,
        Finished,
        Incomplete,   // the emulator stopped before the job ended
    };

    std::string id;             // the job's folder name; names it in every call below
    unsigned int sequence = 0;  // the number in the id; rises as jobs are printed
    std::string station;        // port.address; empty when the description is damaged
    State state = State::Incomplete;
    std::time_t started = 0;    // 0: not known
    std::time_t ended = 0;      // 0 unless finished
    // The first printed line of page 1 that has a letter in it.  The data
    // stream carries no title, so there is nothing better; empty when no
    // line qualifies or the job is not finished.
    std::string title;
    int pages = 0;              // 0 unless finished
    std::string paper = "green";
    bool read = false;
};

class PrintTray {
public:
    enum class Format { Text, Pdf, Raw };

    explicit PrintTray(std::filesystem::path folder) : folder_(std::move(folder)) {}
    const std::filesystem::path& folder() const { return folder_; }

    // The jobs, oldest first.  A folder that does not exist yet has none;
    // `error` says why one could not be read.
    std::vector<PrintTrayJob> list(std::string& error) const;
    std::optional<PrintTrayJob> find(const std::string& id) const;

    // A number that changes whenever this process adds, ends, marks or
    // deletes a job in any tray.  Cheap enough for a timer.  It does not see
    // another program's changes.
    static std::uint64_t changes();

    // These return false with the reason in `error`.  A job that is printing
    // can be opened and exported as far as it has come, but not marked or
    // deleted.
    bool setRead(const std::string& id, bool read, std::string& error);
    bool remove(const std::string& id, std::string& error);
    // Delete every finished job; incomplete ones stay.  `removed` counts
    // them.  Goes on past a job that cannot be deleted.
    bool removeFinished(int& removed, std::string& error);

    // The data stream, the text `txtout` would write, and the pages `pdfout`
    // would draw, on the job's own paper.
    bool data(const std::string& id, std::vector<std::uint8_t>& bytes, std::string& error) const;
    bool text(const std::string& id, std::string& text, std::string& error) const;
    bool document(const std::string& id, PrinterDocument& document, std::string& error) const;
    // Write a job to a file.  An existing file is replaced only with
    // `overwrite`; it is never left half written.
    bool exportJob(const std::string& id, Format format, const std::filesystem::path& target, bool overwrite,
                   std::string& error) const;

private:
    std::filesystem::path folder_;
};

// One printer's open job.
class PrintTrayWriter {
public:
    PrintTrayWriter() = default;
    // Leaves an open job as it is, to be listed as incomplete.
    ~PrintTrayWriter() = default;
    PrintTrayWriter(const PrintTrayWriter&) = delete;
    PrintTrayWriter& operator=(const PrintTrayWriter&) = delete;

    bool open() const { return data_ != nullptr; }
    // The open job's folder, or the last one's.
    const std::filesystem::path& path() const { return path_; }

    // Start a job in `folder`, creating the folder when it is missing.
    bool begin(const std::string& folder, const std::string& station, const std::string& paper, std::string& error);
    bool append(const std::uint8_t* data, std::size_t length, std::string& error);
    // End the job.  `text` is the whole job as decoded.
    bool finish(const std::string& text, std::string& error);
    // Let go of an open job without ending it.
    void abandon();
    // Delete the last job's folder, once abandoned.
    void discard();

private:
    std::filesystem::path path_;
    PrintTrayJob job_;
    UniqueFile data_;
};

}  // namespace sim36::host
