#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Machine/ModelDetection.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"

using sim36::configuration::EmulatorConfig;
using sim36::configuration::ModelOrigin;
using sim36::machine::detectMachineModel;
using sim36::machine::identifyUnitDefinitionTable;
using sim36::machine::modelForIplDisketteOwner;
using sim36::monitor::ConfigurationRenderer;
using sim36::processors::controlstorage::As36ControlStorageProcessor;
using sim36::processors::controlstorage::GuestLowStorage;

namespace {

// SIM/36's own table with the given identity, and one that differs from it
// past the identity byte, as IBM's power-on or customize table does.
std::vector<uint8_t> emulatorTable(uint8_t identity)
{
    std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(identity);
    t.resize(GuestLowStorage::kUdtPersistedBytes);
    return t;
}

std::vector<uint8_t> ibmTable(uint8_t identity)
{
    std::vector<uint8_t> t = emulatorTable(identity);
    t[200] = static_cast<uint8_t>(t[200] ^ 0x5A);
    return t;
}

// A volume just big enough to hold the table's primary copy and mirror, in
// the test's working directory (the build tree), not a shared temp folder.
struct ScratchVolume {
    std::filesystem::path path;
    explicit ScratchVolume(const char* name)
    {
        path = std::filesystem::current_path() / (std::string("sim36-model-") + name + ".img");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        std::vector<char> zero(256, 0);
        for (int s = 0; s < As36ControlStorageProcessor::kUdtMirrorSector + 8; s++) out.write(zero.data(), 256);
    }
    ScratchVolume(const ScratchVolume&) = delete;
    ScratchVolume& operator=(const ScratchVolume&) = delete;
    ~ScratchVolume()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    void write(int sector, const std::vector<uint8_t>& bytes) const
    {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(sector) * 256);
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
};

}  // namespace

TEST_CASE("model detection: the unit definition table names the model and who wrote it")
{
    auto ours = identifyUnitDefinitionTable(emulatorTable(0x8D));
    CHECK(ours.found);
    CHECK(ours.emulatorWritten);
    CHECK(ours.model == "5364");

    auto ibm = identifyUnitDefinitionTable(ibmTable(0x89));
    CHECK(ibm.found);
    CHECK_FALSE(ibm.emulatorWritten);
    CHECK(ibm.model == "advanced36");
    CHECK(identifyUnitDefinitionTable(ibmTable(0x8E)).model == "5360");
    CHECK(identifyUnitDefinitionTable(ibmTable(0x8C)).model == "5360-s3");
    CHECK(identifyUnitDefinitionTable(ibmTable(0x8F)).model == "5362");
    CHECK(identifyUnitDefinitionTable(ibmTable(0x8B)).model == "5363");

    // No evidence: a blank table, a first record that is not the system
    // entry, and the unassigned 8A.
    CHECK_FALSE(identifyUnitDefinitionTable(std::vector<uint8_t>(1024, 0)).found);
    auto notSystem = ibmTable(0x89);
    notSystem[0] = 0x02;
    CHECK_FALSE(identifyUnitDefinitionTable(notSystem).found);
    CHECK_FALSE(identifyUnitDefinitionTable(ibmTable(0x8A)).found);
    CHECK_FALSE(identifyUnitDefinitionTable(std::vector<uint8_t>(16, 0)).found);
}

TEST_CASE("model detection: the IPL diskette's program product names the model")
{
    CHECK(modelForIplDisketteOwner("5727SS15190V01") == "5360");
    CHECK(modelForIplDisketteOwner("5727SS1R590V01") == "5360");
    CHECK(modelForIplDisketteOwner("5727SS1R3VOL01") == "5360");
    CHECK(modelForIplDisketteOwner("6001SS1R4VOL01") == "5360");
    CHECK(modelForIplDisketteOwner("SS1R1M0VOL1   ") == "5360");
    CHECK(modelForIplDisketteOwner("5727SS65190V01") == "5364");
    CHECK(modelForIplDisketteOwner("IBMROCHESTERMN").empty());
    CHECK(modelForIplDisketteOwner("5727RG1R3VOL01").empty());
    CHECK(modelForIplDisketteOwner("").empty());
}

TEST_CASE("model detection: an explicit model wins, then IBM's table, then SIM/36's, then the default")
{
    ScratchVolume volume("detect");
    EmulatorConfig c;
    c.volumePath = volume.path.string();

    auto d = detectMachineModel(c);
    CHECK(d.model == "advanced36");
    CHECK(d.origin == ModelOrigin::Default);

    // SIM/36's own table records the model chosen when it was written; the
    // mirror is used when the primary copy is blank.
    volume.write(As36ControlStorageProcessor::kUdtMirrorSector, emulatorTable(0x8D));
    d = detectMachineModel(c);
    CHECK(d.model == "5364");
    CHECK(d.origin == ModelOrigin::EmulatorTable);
    CHECK(d.evidence == "system identity 8D in the table at sector 8225");

    volume.write(As36ControlStorageProcessor::kUdtSector, ibmTable(0x89));
    d = detectMachineModel(c);
    CHECK(d.model == "advanced36");
    CHECK(d.origin == ModelOrigin::UnitDefinitionTable);
    CHECK(d.evidence == "system identity 89 in the table at sector 26");

    // The microcode CSP does not run that model, so its own default stands.
    EmulatorConfig microcode = c;
    microcode.selectCspType("microcode");
    d = detectMachineModel(microcode);
    CHECK(d.model == "5362");
    CHECK(d.origin == ModelOrigin::Default);
    CHECK(d.evidence == "the media say advanced36, which csp type microcode does not run");

    c.model = "5362";
    c.modelOrigin = ModelOrigin::Explicit;
    d = detectMachineModel(c);
    CHECK(d.model == "5362");
    CHECK(d.origin == ModelOrigin::Explicit);

    // Media that cannot be read is no evidence, not an error.
    EmulatorConfig missing;
    missing.volumePath = (volume.path.string() + ".absent");
    CHECK(detectMachineModel(missing).origin == ModelOrigin::Default);
}

TEST_CASE("model detection: save config writes only an explicit model, and auto clears it")
{
    sim36::monitor::SimulatorSession s;
    CHECK_FALSE(s.definition().modelExplicit());
    CHECK(ConfigurationRenderer::renderReplay(s.definition()).find("set machine model") == std::string::npos);
    CHECK(ConfigurationRenderer::renderMachine(s.definition()).find(
              "  chosen by              not set; the next IPL detects it from the media\n") !=
          std::string::npos);

    s.execute("set machine model 5364");
    CHECK(s.definition().modelExplicit());
    CHECK(ConfigurationRenderer::renderReplay(s.definition()).find("set machine model 5364\n") != std::string::npos);
    CHECK(ConfigurationRenderer::renderMachine(s.definition()).find("  chosen by              set machine model\n") !=
          std::string::npos);

    s.execute("set machine model auto");
    CHECK_FALSE(s.definition().modelExplicit());
    CHECK(s.definition().model == "advanced36");
    CHECK(ConfigurationRenderer::renderReplay(s.definition()).find("set machine model") == std::string::npos);

    EmulatorConfig detected;
    detected.model = "5360";
    detected.modelOrigin = ModelOrigin::IplDiskette;
    detected.modelEvidence = "volume PPMRI owner 5727SS15190V01";
    CHECK(ConfigurationRenderer::renderMachine(detected).find(
              "  chosen by              IPL diskette (volume PPMRI owner 5727SS15190V01)\n") != std::string::npos);
}
