// The checkpoint file: a gzip-compressed record of the machine definition,
// the mounted media and, when a machine is constructed, its complete
// volatile state.  The format is fixed by a magic and a version and is
// read back exactly as it was written; a checkpoint never migrates.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Host/ConsoleDisplay.h"
#include "Host/StationBackend.h"
#include "Machine/GuestClock.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Storage/TapeBackend.h"

namespace sim36::machine { class Machine; }

namespace sim36::monitor {

class MachineSnapshot {
public:
    // 24: overlay volumes saved with their guest writes and the overlay
    // mode; the terminal multiplex setting; the idle-wait latch, the transient program block, the native
    // timers and the guest clock.
    // 25: the images of system transients displaced from the transient area.
    // 26: the register owner and a dispatch pending at a host boundary, in
    //     place of the idle-wait latch.
    // 27: an ACE/ECM provenance record's third value is a bit set, adding
    //     "the mask is a device request's issue-time copy" (2).
    // 28: the configured communications lines.
    // 29: each printer's host output state (console carriage, unfinished
    //     txtout/pdfout job).
    // 30: each station's display state, and the console's screen and
    //     outstanding read command.
    // 31: the native system trace state (transient 0E, SVC 1A).
    // 32: the native timer records go: a timer is its guest queue-54 entry.
    // 33: where the machine model came from (explicit or detected) and the
    //     evidence, so a restore keeps the model the machine ran as.
    // 34: a communications line is its number and protocol only; its host
    //     side (the snusnu link) is session configuration, not machine state.
    // 35: the main storage size chosen with `set machine storage` (0 = the
    //     model's largest).
    // 36: the communications lines' state (open, enabled, read blocks,
    //     retained requests, queued inbound traffic).
    // 37: an unfinished SVC 45 (diskette data compression) request's state.
    // 38: the MLCA form's line state (the adapter's queued IOBs, the
    //     protocol and the primary's idle detect).
    // 39: a communications line's #CARW line descriptor, and the release
    //     #CARW runs for it after a detach.
    // 40: a display's text (WP) mode: the text format, home position and
    //     text line descriptions.
    // 41: a display's 27x132 mode, as the controller tracks it for work
    //     station command 22's address conversion.
    // 42: PMR bit 0 on means dispatching disabled, and rb+19 bit 0x80 keeps it.
    // 43: the panel's IPL option and the microcode CSP's attachments
    //     setting (csp-attachments).
    // 44: named sections behind an index (docs/hardware-csp.md section 10),
    //     and a constructed microcode CSP machine's record.
    // 45: the twinax display station's line watch, held key and Reset
    //     state in its microcode CSP checkpoint part.
    // 46: the diskette's recording density in its checkpoint.
    // 47: the twinax display station's alternating status bit.
    // 48: the 5362 panel card's processor and latches, when its program runs.
    // 49: the data storage attachment's buffer fill positions.
    // 50: the data storage attachment's per-buffer mode, device and
    //     serializer (the diagnostic strobe and whole transfers).
    // 51: a single-file tape image in its own section (tape0.file), and
    //     the 6157's wrap connector, cartridge position and motion counts
    //     in the microcode CSP record.
    // 52: the data storage attachment's block counter state per buffer:
    //     blocks moved since IOL 0, and the counter past zero.
    // 53: the twinax display station's message line (positions 1920-1999
    //     of its presentation space) and Write Control Data's second byte.
    // 54: the station's 27 x 132 positions past 2000, and the data storage
    //     attachment's bytes moved in for a repeated write.
    // 55: the diskette's layout, data marks and held tracks, as its medium
    //     keeps them (storage::DisketteBackend::Memory).
    // 56: the communications line card's record, on a machine that has one.
    // 57: the block of a text screen's copy, move or delete.
    // 58: the diskette card's stopped latch.
    // 59: the twinax display station's busy polls after a Write Activate.
    static constexpr int kVersion = 59;
    static constexpr int kFirstIndexedVersion = 44;

    // The sections, in the order a save writes them.  `runtime.native` or
    // `runtime.microcode` follows only for a constructed machine.
    static constexpr const char* kSectionDefinition = "definition";
    static constexpr const char* kSectionMachine = "machine";
    static constexpr const char* kSectionDisk = "disk0";
    static constexpr const char* kSectionDiskette = "diskette0";
    static constexpr const char* kSectionTape = "tape0";
    // A tape that is one image file (SIMH .tap, AWSTAPE .aws) rather than a
    // folder: its name's extension, then the file.  Written only for such a
    // tape; the tape0 section then says "no folder".
    static constexpr const char* kSectionTapeFile = "tape0.file";
    static constexpr const char* kSectionNative = "runtime.native";
    static constexpr const char* kSectionMicrocode = "runtime.microcode";
    // After the microcode CSP's record; a checkpoint without it has printers
    // that were printing nothing.
    static constexpr const char* kSectionPrinters = "runtime.printers";

    // One section of a checkpoint: its name, where its bytes start in the
    // decompressed stream, and how many there are.
    struct Section {
        std::string name;
        long long offset = 0;
        long long length = 0;
    };
    struct Index {
        int version = 0;
        std::vector<Section> sections;
    };
    // The index of a checkpoint, read from its head without constructing a
    // machine or extracting media.  Throws std::runtime_error on a file that
    // is not a checkpoint of this version.
    static Index readIndex(const std::string& path);
    // One section's bytes, as they are in the stream; refused when larger
    // than maxBytes.  Throws std::runtime_error when there is no such
    // section.
    static std::vector<uint8_t> readSection(const std::string& path, const std::string& name,
                                            long long maxBytes = 256LL * 1024 * 1024);

    // Whether `name` is a media section `extractMedium` writes out: disk0,
    // diskette0, tape0 (a folder tape) or tape0.file (a one-file tape).
    static bool isMediaSection(const std::string& name);
    // What `extractMedium` wrote.
    struct Extracted {
        long long bytes = 0;
        int files = 1;               // a folder tape's members
        bool folder = false;
        std::string extension;       // tape0.file: the image's extension
    };
    // Write one media section of a checkpoint to `out` without restoring
    // it: an image file, or for tape0 a folder.  The bytes are streamed
    // from the file, never held whole; the section is bounded as a load
    // bounds it.  The result is written beside `out` and renamed into
    // place, so a failure leaves nothing behind.  An existing `out` is
    // replaced only when `replace` is set.  Throws std::runtime_error when
    // the section is unknown or holds no medium.
    static Extracted extractMedium(const std::string& path, const std::string& name, const std::string& out,
                                   bool replace);

    // The definition a checkpoint holds, and a native machine's volatile
    // state, read from the file without constructing a machine or
    // extracting media (`show snapshot`, `dump snapshot`).  Throw
    // std::runtime_error when the checkpoint has no such section.
    static configuration::EmulatorConfig readDefinition(const std::string& path);

    struct StationState {
        std::string id;
        int tubAddress = 0;
        int outputMode = 0, inviteReadMode = 0;
        bool inviteOutstanding = false;
        uint8_t activeReadMode = 0;
        long long outputStreams = 0, outputBytes = 0, inputRecords = 0;
        bool hasLastOutput = false;
        std::vector<uint8_t> lastOutput;
        host::ConsoleDisplay::RetainedState deviceDisplay;
        bool hasConsole = false;
        host::WorkstationBackend::ConsoleCheckpoint console;
    };

    struct PrinterState {
        std::string id;
        int pubAddress = 0;
        long long outputStreams = 0, outputBytes = 0;
        bool hasLastOutput = false;
        std::vector<uint8_t> lastOutput;
        std::vector<std::string> carriageCells;
        int carriageColumn = 0, carriageLine = 1;
        bool carriageIdeographic = false;
        std::vector<uint8_t> carriagePending;
        std::vector<uint8_t> job;
        bool printed = true;   // the native record does not say
    };

    struct RuntimeState {
        std::vector<uint8_t> main;
        std::vector<uint16_t> atr;
        long long cycles = 0;
        int m36Src = 0;
        uint16_t iar = 0, arr = 0, xr1 = 0, xr2 = 0;
        uint16_t wr[8] = {};
        uint8_t psr = 0, pactDir = 0, pactXr1 = 0, pactXr2 = 0, pactIar = 0, pactReg = 0, pactAtr = 0, pactCsp = 0, pmr = 0,
                cmr = 0;
        bool stopped = false, atPreemptionPoint = false;
        std::string stopReason;
        long long instructions = 0;
        long long schedulerNow = 0;
        machine::GuestClock::Checkpoint clock;
        int currentTaskBlock = 0, currentRequestBlock = 0;
        processors::controlstorage::As36ControlStorageProcessor::CheckpointState csp;
        devices::DeviceSet::PendingCheckpoint devices;
        storage::TapePosition tapePosition;
        bool hasTapePosition = false;
        std::vector<StationState> stations;
        std::vector<PrinterState> printers;
        // A microcode CSP machine's record instead of all of the above
        // (MicrocodeControlProcessor::saveCheckpoint).
        bool microcode = false;
        std::vector<uint8_t> microcodeRecord;
    };

    static RuntimeState readNativeRuntime(const std::string& path);

    struct Loaded {
        configuration::EmulatorConfig config;
        bool powered = false;
        uint32_t trace = 0;
        std::unique_ptr<RuntimeState> runtime;
        std::string mediaDirectory;
    };

    // Write the checkpoint.  Throws std::runtime_error with the reason when
    // the machine is not at a checkpointable boundary or the media are
    // absent; the file is written whole or not at all.
    static void save(const std::string& path, const configuration::EmulatorConfig& definition,
                     machine::Machine* machine, uint32_t pendingTrace);
    // Read a checkpoint into a fresh media directory beside it.  Throws
    // std::runtime_error on a malformed file; the media directory is then
    // removed.
    static Loaded load(const std::string& path);
    // The host side of a definition - whether the terminal multiplexer is
    // on, where it listens, where each station listens, and the folders
    // and files the host keeps (the IPL ROS files, the autoinstall cache) -
    // belongs to the operator's session, not to the machine.  A checkpoint records it with
    // the definition, and a restore ignores the record: `restored` takes
    // these settings from `live`, station by station (by id), so a load never
    // rebinds to the address the saving session used.
    static void keepHostBindings(configuration::EmulatorConfig& restored, const configuration::EmulatorConfig& live);
    // The same complete volatile-state record a checkpoint carries, without
    // the media, for the panic dump: one encoder, so the emergency path
    // cannot quietly omit a latch.  The record carries the native model's
    // state, so it needs that model; the panic dump leaves it out for any
    // other control processor.
    static std::vector<uint8_t> writeDiagnosticRuntime(machine::Machine& machine);

private:
    class Writer;
    class Reader;
    static void writeVolume(Writer& w, const configuration::EmulatorConfig& definition, machine::Machine* machine);
    static void writeConfig(Writer& w, const configuration::EmulatorConfig& c);
    static configuration::EmulatorConfig readConfig(Reader& r);
    static void writeRuntime(Writer& w, machine::Machine& m);
    static void writePrinters(Writer& w, machine::Machine& m);
    static RuntimeState readRuntime(Reader& r);
    static void readPrinters(Reader& r, RuntimeState& s);
    static Index readIndex(Reader& r);
    static void writeDisplay(Writer& w, const host::ConsoleDisplay::RetainedState& d);
    static host::ConsoleDisplay::RetainedState readDisplay(Reader& r);
};

}  // namespace sim36::monitor
