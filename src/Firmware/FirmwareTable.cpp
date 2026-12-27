// The ROS table.  See FirmwareTable.h and docs/firmware.md.
//
// Every size and SHA-256 below was computed from the file as bitsavers serves
// it (December 2026), and the 5364's S36ROS.CSP by extracting it from that
// download: S36-5.25.zip -> S36-5.25/PCCODE1.IMD (ImageDisk, 40 cylinders x
// 2 heads x 9 sectors of 512 bytes, a 360 KB PC-DOS 3.2 diskette) -> the
// FAT12 root directory entry S36ROS.CSP (10 240 bytes).
//
// The byte ranges and load addresses come from the CSP IPL ROS study: the
// 5364 PC writes S36ROS.CSP to control storage 0000-13FF and starts the CSP
// at 0000; the 5363 ROM's CSP half (bytes 2000-3FFF) holds the same program
// at CS 0000-0FFF (its first 0xB87 words equal S36ROS.CSP's), while its
// low 8 KiB are the control panel processor's program; the 5362's 8 KiB ROM
// is CS 0000-0FFF.
#include "Firmware/FirmwareTable.h"

#include <cctype>

#include <fmt/format.h>

#include "Configuration/ModelTable.h"
#include "Install/ZipArchive.h"

namespace sim36::firmware {

namespace {

const char* const kBits = "https://www.bitsavers.org/";

install::MediaFile bits(const std::string& path, const std::string& sha256, long long bytes)
{
    return install::MediaFile{path.substr(path.rfind('/') + 1), kBits + path, sha256, bytes};
}

bool isHex64(const std::string& s)
{
    if (s.size() != 64) return false;
    for (char c : s)
        if (!std::isdigit(static_cast<unsigned char>(c)) && (c < 'a' || c > 'f')) return false;
    return true;
}

}  // namespace

const std::vector<RosImage>& rosImages()
{
    static const std::vector<RosImage> table = [] {
        std::vector<RosImage> t;

        RosImage r5362;
        r5362.model = "5362";
        r5362.fileName = "8264791.bin";
        r5362.fileBytes = 8192;
        r5362.fileSha256 = "35911a18baabbf1ec90ea3afa4613a29493237ae8ae61756cf3ca4469764d5c3";
        r5362.description = "5362 control panel card ROM 8264791 (the CSP IPL ROS)";
        r5362.download = bits("bits/IBM/System_36/firmware/5362_ctl_panel_slot_F_8264792/8264791.bin",
                              r5362.fileSha256, r5362.fileBytes);
        r5362.rosOffset = 0;
        r5362.rosBytes = 0x2000;
        r5362.loadAddress = 0x0000;
        t.push_back(r5362);

        // The control-panel interface card's own program (the card in slot
        // F2 of the 5362, beside the ROS).  Its microcontroller reads the ROS
        // chip at 2000-3FFF of its program space.
        RosImage p5362;
        p5362.model = "5362";
        p5362.item = "5362-panel";
        p5362.role = FirmwareRole::PanelProgram;
        p5362.fileName = "2462239.bin";
        p5362.fileBytes = 8192;
        p5362.fileSha256 = "3b480f662b4e786dbddceac57e5852aed096fe13cd0e00da0132e2712fb5a654";
        p5362.description = "5362 control panel card EPROM 2462239 (the panel processor's program)";
        p5362.download = bits("bits/IBM/System_36/firmware/5362_ctl_panel_slot_F_8264792/2462239.bin",
                              p5362.fileSha256, p5362.fileBytes);
        p5362.rosOffset = 0;
        p5362.rosBytes = 0x2000;
        p5362.loadAddress = 0x0000;
        t.push_back(p5362);

        RosImage r5363;
        r5363.model = "5363";
        r5363.fileName = "92X7338.bin";
        r5363.fileBytes = 32768;
        r5363.fileSha256 = "1646a26218c1c44a97a1204ed59f5fe14e17745c5fae06964672fc020f573f4a";
        r5363.description = "5363 system ROM 92X7338 (bytes 2000-3FFF are the CSP IPL ROS; 0000-1FFF the "
                            "control panel processor's program)";
        r5363.download = bits("pdf/ibm/system36/5363/firmware/92X7338.bin", r5363.fileSha256, r5363.fileBytes);
        r5363.rosOffset = 0x2000;
        r5363.rosBytes = 0x2000;
        r5363.loadAddress = 0x0000;
        t.push_back(r5363);

        RosImage r5364;
        r5364.model = "5364";
        r5364.fileName = "S36ROS.CSP";
        r5364.fileBytes = 10240;
        r5364.fileSha256 = "37d8b58e008ff56c58148003c3f0894811414cdb8c68745ac626b38d57f0d9f2";
        r5364.description = "5364 CSP IPL ROS, from the PC-DOS diskette PC CODE 01 (PCCODE1)";
        r5364.download = bits("bits/IBM/System_36/5363/S36-5.25.zip",
                              "cd78333bc930c5fb1f8d3b2273a9733d725fd38809d3172adf2d90a52d14c8e5", 10278755);
        r5364.zipMember = "S36-5.25/PCCODE1.IMD";
        r5364.diskette = DisketteFormat::ImageDisk;
        r5364.disketteFile = "S36ROS.CSP";
        r5364.rosOffset = 0;
        r5364.rosBytes = 0x2800;
        r5364.loadAddress = 0x0000;
        t.push_back(r5364);
        for (RosImage& r : t)
            if (r.item.empty()) r.item = r.model;
        return t;
    }();
    return table;
}

const RosImage* findRosImage(const std::string& model)
{
    const configuration::MachineModel* m = configuration::ModelTable::find(model);
    const std::string name = m != nullptr ? m->name : model;
    for (const RosImage& r : rosImages())
        if (r.model == name && r.role == FirmwareRole::CspRos) return &r;
    return nullptr;
}

const RosImage* findPanelImage(const std::string& model)
{
    const configuration::MachineModel* m = configuration::ModelTable::find(model);
    const std::string name = m != nullptr ? m->name : model;
    for (const RosImage& r : rosImages())
        if (r.model == name && r.role == FirmwareRole::PanelProgram) return &r;
    return nullptr;
}

const RosImage* findFirmwareItem(const std::string& name)
{
    for (const RosImage& r : rosImages()) {
        if (r.item.size() != name.size()) continue;
        bool same = true;
        for (std::size_t i = 0; i < name.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(r.item[i])) != std::tolower(static_cast<unsigned char>(name[i])))
                same = false;
        if (same) return &r;
    }
    return findRosImage(name);
}

std::string firmwareNoun(const RosImage& image)
{
    return image.model + (image.role == FirmwareRole::CspRos ? " ROS" : " panel program");
}

std::vector<std::string> checkRosImage(const RosImage& r)
{
    std::vector<std::string> problems;
    auto bad = [&](const std::string& what) { problems.push_back(r.model + ": " + what); };
    if (r.fileName.empty() || r.fileName.find_first_of("/\\:") != std::string::npos)
        bad("the file name must be a plain name");
    if (!isHex64(r.fileSha256)) bad("the file's SHA-256 is not 64 lower-case hex digits");
    if (!isHex64(r.download.sha256)) bad("the download's SHA-256 is not 64 lower-case hex digits");
    if (r.download.url.rfind("https://", 0) != 0) bad("the download URL is not https");
    if (r.download.bytes <= 0 || r.fileBytes <= 0) bad("a size is missing");
    if (r.rosBytes == 0 || r.rosBytes % 2 != 0 || r.rosOffset % 2 != 0)
        bad("the ROS range must be a whole number of words");
    if (static_cast<long long>(r.rosOffset + r.rosBytes) > r.fileBytes) bad("the ROS range runs past the file");
    if (static_cast<std::size_t>(r.loadAddress) + r.rosWords() > 0x10000) bad("the ROS runs past control storage");
    if (r.zipMember.empty()) {
        if (r.diskette != DisketteFormat::None) bad("a diskette format needs a ZIP member");
        if (r.download.name != r.fileName) bad("a plain download must carry the file's own name");
        if (r.download.sha256 != r.fileSha256 || r.download.bytes != r.fileBytes)
            bad("a plain download must pin the file's own hash and size");
    } else {
        try {
            install::ZipArchive::safeRelativePath(r.zipMember);
        } catch (const std::exception& e) {
            bad(e.what());
        }
        if (r.diskette == DisketteFormat::None) bad("a ZIP member needs a diskette format");
        if (r.disketteFile.empty()) bad("a diskette needs the file's name on it");
    }
    if (configuration::ModelTable::find(r.model) == nullptr) bad("unknown machine model");
    return problems;
}

}  // namespace sim36::firmware
