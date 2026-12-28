// What the monitor's media inspection prints: the diskette's labels, data
// sets, sector map and microcode modules, the fixed disk's control storage
// library, a tape's labels and files, and a microcode module disassembled
// straight from the medium.
//
// Every function reads a backend and returns the text; none of them changes
// the medium.  The monitor calls them with the mounted medium on a
// constructed machine and, before IPL, with the attached image opened
// read-only (SimulatorSession), so the same command gives the same answer
// either way.  docs/microcode.md, "Inspecting the media".
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/CspFamily.h"

namespace sim36::storage {
class DisketteBackend;
class DiskBackend;
class ITapeBackend;
}

namespace sim36::configuration { class EmulatorConfig; }

namespace sim36::monitor::media {

// Before IPL: run a media inspection command against the images the
// configuration attaches, each opened read-only for the one command and
// closed again.  Nothing is constructed and nothing is written (a module
// extracted to a host file excepted).  False when `a` is not an inspection
// command, so the caller goes on to its other answers.
bool inspectAttached(const configuration::EmulatorConfig& config, const std::vector<std::string>& a);

// `vtoc diskette0`: VOL1 and every HDR1 slot of the label track.
std::string disketteVtoc(storage::DisketteBackend& d);
// `show diskette0 files`: the data sets the HDR1 labels name, with their sizes.
std::string disketteFiles(storage::DisketteBackend& d);
// `show diskette0 map`: the layout track by track, the deleted-data marks and,
// for an ImageDisk capture, the sectors that were unreadable in the capture
// and the records the guest has changed in memory since it was mounted.
std::string disketteMap(storage::DisketteBackend& d);
// `show diskette0 modules [name|id]`: the microcode module directory, or one
// module's directory record and external symbols.
std::string disketteModules(storage::DisketteBackend& d, const std::string& key);
// `extract diskette0 <name|id> <file> [text]`: the module's records (or its
// text alone) written to a host file.  Returns the report line.
std::string disketteExtract(storage::DisketteBackend& d, const std::string& key, const std::string& path, bool textOnly);

// `export diskette0 <file.imd> [--yes]`: the diskette as it is now, tracks
// held in memory and deleted-data marks included, as an ImageDisk file.  An
// existing file is replaced only with `replace`; the mounted image never is.
std::string disketteExport(storage::DisketteBackend& d, const std::string& path, bool replace);
// What the image file does not have ("3 formatted tracks", "changes to
// the ImageDisk capture"); empty when ejecting the diskette loses nothing.
std::string unsavedOn(const storage::DisketteBackend& d);
// The warning for a diskette that leaves the drive, or nothing.
void warnUnsaved(const storage::DisketteBackend* d);

// `show lib cs [id]`: the fixed disk's load-module directory, named from the
// diskette's module directory when `names` holds one.
std::string controlStorageLibrary(const storage::DiskBackend& disk, storage::DisketteBackend* names,
                                  const std::string& key);
// `extract lib cs <id> <file>`.
std::string controlStorageExtract(const storage::DiskBackend& disk, const std::string& key, const std::string& path);

// The words of a module, as a medium holds them, for `dis cs module`.
struct MediaModule {
    std::string label;          // "DSKT01 A2001 (C10B)" for the heading
    uint16_t origin = 0;        // the word address its first word is linked for
    std::vector<uint16_t> words;
};
// Find a module by name or ID: on the diskette first, then in the disk's
// load-module directory.  Either backend may be null.  Throws MonitorError
// naming where it looked.
MediaModule findModule(storage::DisketteBackend* diskette, const storage::DiskBackend* disk, const std::string& key);
// `dis cs module <name|id> [address] [count]`: the listing `dis cs` gives,
// with the module's words at their linked addresses.
std::string disassembleModule(const MediaModule& m, long long address, int count,
                              processors::microcode::CspConvention convention);

// The command forms, shared by the live monitor and the pre-IPL session.
// `a` is the whole command line, verb first.
// show diskette0 files|map|modules [name|id]
std::string disketteShowCommand(storage::DisketteBackend& d, const std::vector<std::string>& a);
// extract diskette0 <name|id> <file> [text]
std::string disketteExtractCommand(storage::DisketteBackend& d, const std::vector<std::string>& a);
// export diskette0 <file.imd> [--yes]
std::string exportCommand(storage::DisketteBackend& d, const std::vector<std::string>& a);
// vtoc [disk0] [system|user]
std::string vtocCommand(const storage::DiskBackend& disk, const std::vector<std::string>& a);
// The 21ED drives' writes since power-on, by card and device (the microcode
// CSP's FixedDiskStores).
using FixedDiskStores = std::map<std::pair<uint8_t, int>, processors::microcode::FixedDiskStore>;
// Each drive's written sectors as cylinder/head/sector runs, which region
// they are in, where on the volume, and which only the store holds.
std::string fixedDiskWrites(const FixedDiskStores& stores);
// show disk0 sector <n> [count] | show disk0 map.  With `stores` (a microcode
// CSP), a sector a 21ED drive holds outside the volume is shown from the
// drive's store, and `map` lists the drives' writes.
std::string sectorCommand(const storage::DiskBackend& disk, const std::vector<std::string>& a,
                          const FixedDiskStores* stores = nullptr);
// show lib <name> [count] | show lib cs [id]
std::string libraryCommand(const storage::DiskBackend& disk, storage::DisketteBackend* names,
                           const std::vector<std::string>& a);
// extract lib cs <id> <file>
std::string libraryExtractCommand(const storage::DiskBackend& disk, const std::vector<std::string>& a);
// dis cs module <name|id> [address] [count]
std::string disassembleCommand(storage::DisketteBackend* diskette, const storage::DiskBackend* disk,
                               const std::vector<std::string>& a, processors::microcode::CspConvention convention);
// The instruction set convention of a model's CSP: the 5360 Stage 3's, or
// the other System/36 models'.
processors::microcode::CspConvention conventionForModel(const std::string& model);
// True for the `show lib cs`, `extract lib cs` and `dis cs module` forms.
bool isLibraryCsForm(const std::vector<std::string>& a);
bool isModuleDisassembly(const std::vector<std::string>& a);

// `vtoc tape0` and `show tape0 files`.
std::string tapeVtoc(storage::ITapeBackend& tape);
std::string tapeFiles(storage::ITapeBackend& tape);

}  // namespace sim36::monitor::media
