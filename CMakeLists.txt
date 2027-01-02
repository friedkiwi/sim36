cmake_minimum_required(VERSION 3.21)

# The vcpkg toolchain has to be selected before project() enables a compiler.
# This also bootstraps vcpkg for plain `cmake ..` builds when no installation
# was supplied by the caller.
include(cmake/VcpkgBootstrap.cmake)

# vcpkg.json is the single source of truth for the version: CMake reads it
# here, and `sim36 --version` reports what CMake read.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" _sim36_manifest)
string(JSON SIM36_MANIFEST_VERSION ERROR_VARIABLE _sim36_version_error
       GET "${_sim36_manifest}" version-string)
if(_sim36_version_error)
    message(FATAL_ERROR "Could not read version-string from vcpkg.json: ${_sim36_version_error}")
endif()

project(sim36 VERSION ${SIM36_MANIFEST_VERSION} LANGUAGES CXX)

option(SIM36_WARNINGS_AS_ERRORS
       "Treat compiler warnings as errors (-Werror, /WX); the presets and CI turn it on" OFF)
set(SIM36_SANITIZE "" CACHE STRING
    "Comma-separated -fsanitize= list for GCC/Clang builds, e.g. address,undefined (empty: none)")
option(SIM36_COVERAGE
       "Instrument GCC/Clang builds for gcov line coverage (--coverage); the SonarQube workflow turns it on" OFF)
option(SIM36_LTO
       "Link-time optimisation of everything but Debug builds; CI turns it on for the release binaries" OFF)

# Single-config generators leave CMAKE_BUILD_TYPE empty, which compiles without
# any -O flag and makes vcpkg resolve its imported targets to the debug
# libraries.  Default to Release so a plain `cmake ..` produces an optimised
# build; multi-config generators pick their configuration at build time and are
# left alone.  This must stay ahead of the find_package() calls below, which is
# where the debug/release variant of each dependency is chosen.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING
        "Build configuration (Debug, Release, RelWithDebInfo, MinSizeRel)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
                 Debug Release RelWithDebInfo MinSizeRel)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    # Static CRT on every configuration: the Windows binary must depend on
    # nothing but the operating system.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(SIM36_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(LANGUAGES CXX)   # stops here when the toolchain cannot do it
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DEBUG OFF)
endif()

find_package(replxx CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(unofficial-libharu CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(boost_multiprecision CONFIG REQUIRED)
find_package(cxxopts CONFIG REQUIRED)
find_package(doctest CONFIG REQUIRED)
find_package(minizip-ng CONFIG REQUIRED)
find_package(ZLIB REQUIRED)          # brought in by minizip-ng's zlib feature
find_package(Threads REQUIRED)
# The snusnu communications link: libcurl's WebSocket client (TLS through
# Schannel on Windows, OpenSSL elsewhere) and the protobuf runtime for the
# router <-> concentrator messages.
find_package(CURL CONFIG REQUIRED)
find_package(protobuf CONFIG REQUIRED)
# Python runs the tape-folder tool test and the gates whose vectors or 5250
# clients are written in Python.  The emulator itself does not need it.
find_package(Python3 COMPONENTS Interpreter)

# Keep the runtime layout identical in the build tree and installed package.
file(COPY assets/fonts DESTINATION "${CMAKE_BINARY_DIR}")

# One interface target carries the warning and platform policy so every
# target, including the tests, is built under the same rules.
add_library(sim36_policy INTERFACE)
if(MSVC)
    target_compile_options(sim36_policy INTERFACE /permissive- /Zc:__cplusplus /utf-8 /W4)
    if(SIM36_WARNINGS_AS_ERRORS)
        target_compile_options(sim36_policy INTERFACE /WX)
    endif()
    target_compile_definitions(sim36_policy INTERFACE
        _WIN32_WINNT=0x0601 WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(sim36_policy INTERFACE -Wall -Wextra -Wpedantic)
    if(SIM36_WARNINGS_AS_ERRORS)
        target_compile_options(sim36_policy INTERFACE -Werror)
    endif()
    if(SIM36_SANITIZE)
        target_compile_options(sim36_policy INTERFACE
            -fsanitize=${SIM36_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
        target_link_options(sim36_policy INTERFACE -fsanitize=${SIM36_SANITIZE})
    endif()
    if(SIM36_COVERAGE)
        target_compile_options(sim36_policy INTERFACE --coverage)
        target_link_options(sim36_policy INTERFACE --coverage)
    endif()
endif()

# ---------------------------------------------------------------------------
# The snusnu wire messages, generated from the vendored .proto files.  Built
# without the warning policy: the code is protoc's, not ours, and its headers
# are included as system headers.
# ---------------------------------------------------------------------------
add_library(sim36_snusnu_wire STATIC
    proto/snusnu/snusnu_routes_v1.proto
    proto/snusnu/snusnu_ws_v1.proto)
set(SIM36_SNUSNU_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated/snusnu")
file(MAKE_DIRECTORY "${SIM36_SNUSNU_GENERATED}")
protobuf_generate(TARGET sim36_snusnu_wire LANGUAGE cpp
    IMPORT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/proto/snusnu"
    PROTOC_OUT_DIR "${SIM36_SNUSNU_GENERATED}")
target_include_directories(sim36_snusnu_wire SYSTEM PUBLIC "${SIM36_SNUSNU_GENERATED}")
target_link_libraries(sim36_snusnu_wire PUBLIC protobuf::libprotobuf)

# ---------------------------------------------------------------------------
# The emulator proper: everything except the program around it.  It has no
# terminal and no user interface; it prints and asks through host::OperatorIo.
# ---------------------------------------------------------------------------
add_library(sim36core STATIC
    src/Configuration/ConfigCheck.cpp
    src/Configuration/ConfigChoices.cpp
    src/Configuration/EmulatorConfig.cpp
    src/Configuration/IplSourceTable.cpp
    src/Configuration/SettingRules.cpp
    src/Configuration/ModelTable.cpp
    src/Devices/DeviceCodes.cpp
    src/Devices/CommLines.cpp
    src/Devices/CommLinesMlca.cpp
    src/Devices/SdlcFraming.cpp
    src/Devices/SdlcLine.cpp
    src/Devices/SdlcLineStation.cpp
    src/Devices/SdlcStation.cpp
    src/Devices/DeviceSet.cpp
    src/Devices/DisketteCompression.cpp
    src/Devices/FakeCommLink.cpp
    src/Devices/IWorkStationBackend.cpp
    src/Devices/MediaSet.cpp
    src/Devices/TwinaxController.cpp
    src/Devices/TextKeys.cpp
    src/Devices/TwinaxScreen.cpp
    src/Devices/TwinaxWorkstation.cpp
    src/Devices/VirtualDiskette.cpp
    src/Devices/VirtualPrinter.cpp
    src/Devices/VirtualTape.cpp
    src/Devices/VirtualWorkstation.cpp
    src/Devices/WorkStationActions.cpp
    src/Devices/WorkStationController.cpp
    src/Devices/WorkStationIob.cpp
    src/Devices/UnitBlock.cpp
    src/Devices/VirtualFixedDisk.cpp
    src/Firmware/FirmwareDownload.cpp
    src/Firmware/FirmwareExtract.cpp
    src/Firmware/FirmwareLocator.cpp
    src/Firmware/FirmwareTable.cpp
    src/Host/ConsoleDisplay.cpp
    src/Host/ConsoleTextEditing.cpp
    src/Host/ConsoleTextFunctions.cpp
    src/Host/CurlWebSocket.cpp
    src/Host/HostClock.cpp
    src/Host/HostFile.cpp
    src/Host/HttpDownload.cpp
    src/Host/HostTerminal.cpp
    src/Host/LocalTerminalSession.cpp
    src/Host/LocalTerminals.cpp
    src/Host/OperatorIo.cpp
    src/Host/PrinterPages.cpp
    src/Host/PrinterPdf.cpp
    src/Host/PrintTray.cpp
    src/Host/SnusnuLink.cpp
    src/Host/SnusnuProtocol.cpp
    src/Host/Sockets.cpp
    src/Host/StationBackend.cpp
    src/Host/StationMultiplexer.cpp
    src/Host/Telnet5250Session.cpp
    src/Host/TerminalSession.cpp
    src/Host/TerminalTypes.cpp
    src/Host/Twx1Listener.cpp
    src/Host/Twx1Protocol.cpp
    src/Install/ImageDisk.cpp
    src/Install/InstallEngine.cpp
    src/Install/MediaCache.cpp
    src/Install/MediaFetcher.cpp
    src/Install/Releases.cpp
    src/Install/Sha256.cpp
    src/Install/ZipArchive.cpp
    src/Monitor/AutoInstallCommand.cpp
    src/Monitor/SaveFileCommand.cpp
    src/Monitor/FirmwareCommand.cpp
    src/Monitor/CommandLine.cpp
    src/Monitor/CommandRegistry.cpp
    src/Monitor/CspCommands.cpp
    src/Monitor/MachineCommands.cpp
    src/Monitor/MachineSnapshot.cpp
    src/Monitor/MediaInspection.cpp
    src/Monitor/MediaCommands.cpp
    src/Monitor/PanicDump.cpp
    src/Monitor/CommandFileReview.cpp
    src/Monitor/ConfigurationDraft.cpp
    src/Monitor/ConfigurationRenderer.cpp
    src/Monitor/MonitorCli.cpp
    src/Monitor/DebugCommands.cpp
    src/Monitor/NumberArgument.cpp
    src/Monitor/WorkStationCommands.cpp
    src/Monitor/MonitorCliLive.cpp
    src/Monitor/SelfTest.cpp
    src/Monitor/SessionController.cpp
    src/Monitor/SimulatorSession.cpp
    src/Monitor/SnapshotInspection.cpp
    src/Monitor/CspReport.cpp
    src/Monitor/SrcCode.cpp
    src/Monitor/Tracer.cpp
    src/Machine/Machine.cpp
    src/Machine/ModelDetection.cpp
    src/Machine/GuestClock.cpp
    src/Machine/MachineState.cpp
    src/Machine/MspRegisters.cpp
    src/Machine/Scheduler.cpp
    src/Machine/TwinaxDisplayHost.cpp
    src/Machine/TwinaxPrinterHost.cpp
    src/Processors/InstructionSet.cpp
    src/Processors/IControlProcessor.cpp
    src/Processors/MainStorageProcessor.cpp
    src/Processors/MspHardware.cpp
    src/Processors/Microcode/ControlStore.cpp
    src/Processors/Microcode/CspFamily.cpp
    src/Processors/Microcode/CspRegisterFile.cpp
    src/Processors/Microcode/CspInstructionSet.cpp
    src/Processors/Microcode/CspCore.cpp
    src/Processors/Microcode/CspWaitingLoop.cpp
    src/Processors/Microcode/CspDebug.cpp
    src/Processors/Microcode/MspBridge.cpp
    src/Processors/Microcode/Channel.cpp
    src/Processors/Microcode/ServiceProcessor.cpp
    src/Processors/Microcode/OperatorPanel.cpp
    src/Processors/Microcode/Mcs51Core.cpp
    src/Processors/Microcode/PanelCard.cpp
    src/Processors/Microcode/CspProcessorControl.cpp
    src/Processors/Microcode/Bootstrap.cpp
    src/Processors/Microcode/CspTrace.cpp
    src/Processors/Microcode/TwinaxAdapter.cpp
    src/Processors/Microcode/ControllerProcessor.cpp
    src/Processors/Microcode/BusCoupler.cpp
    src/Processors/Microcode/MicrocodeControlProcessor.cpp
    src/Processors/Microcode/Attachments/DataStorageAttachment.cpp
    src/Processors/Microcode/Attachments/DisketteMedium.cpp
    src/Processors/Microcode/Attachments/FloppyController.cpp
    src/Processors/Microcode/Attachments/Dlc6Diskette.cpp
    src/Processors/Microcode/Attachments/FixedDisk21ed.cpp
    src/Processors/Microcode/Attachments/Qic02Drive.cpp
    src/Processors/Microcode/Attachments/Tape6157.cpp
    src/Processors/Microcode/Attachments/LineCard.cpp
    src/Processors/Microcode/TwinaxDisplayStation.cpp
    src/Processors/Microcode/TwinaxPrinterStation.cpp
    src/Processors/Microcode/CspCheckpoint.cpp
    src/Processors/ControlStorage/SvcTable.cpp
    src/Processors/ControlStorage/ActionControlElement.cpp
    src/Processors/ControlStorage/ActionControlElementQueue.cpp
    src/Processors/ControlStorage/AllocationQueueElement.cpp
    src/Processors/ControlStorage/As36ControlStorageProcessor.cpp
    src/Processors/ControlStorage/As36Checkpoint.cpp
    src/Processors/ControlStorage/As36Dispatch.cpp
    src/Processors/ControlStorage/As36LiveOwner.cpp
    src/Processors/ControlStorage/As36Storage.cpp
    src/Processors/ControlStorage/As36TaskCreate.cpp
    src/Processors/ControlStorage/As36Timer.cpp
    src/Processors/ControlStorage/As36Transfer.cpp
    src/Processors/ControlStorage/As36WorkStation.cpp
    src/Processors/ControlStorage/BasicAssist.cpp
    src/Processors/ControlStorage/BasicNumber.cpp
    src/Processors/ControlStorage/DirectArea.cpp
    src/Processors/ControlStorage/MicrocodeDirectory.cpp
    src/Processors/ControlStorage/ExtendedControlStoreAssist.cpp
    src/Processors/ControlStorage/FortranAssist.cpp
    src/Processors/ControlStorage/GuestHeap.cpp
    src/Processors/ControlStorage/GuestLowStorage.cpp
    src/Processors/ControlStorage/MapParameterList.cpp
    src/Processors/ControlStorage/AtrFile.cpp
    src/Processors/ControlStorage/ProgramBlock.cpp
    src/Processors/ControlStorage/TaskBlock.cpp
    src/Processors/ControlStorage/TransientArea.cpp
    src/Storage/DiskBackend.cpp
    src/Storage/BlankMedia.cpp
    src/Storage/DisketteBackend.cpp
    src/Storage/FolderTapeBackend.cpp
    src/Storage/SimhTapeBackend.cpp
    src/Storage/TapeBackend.cpp
    src/Storage/TapeBackendFactory.cpp
    src/Storage/TapeManifest.cpp
    src/Storage/Ebcdic.cpp
    src/Storage/Library.cpp
    src/Storage/M36Object.cpp
    src/Storage/SaveFile.cpp
    src/Storage/MicrocodeDiskette.cpp
    src/Storage/Vtoc.cpp
    src/Storage/WorkStationConfiguration.cpp
)
target_include_directories(sim36core PUBLIC src)
target_link_libraries(sim36core
    PUBLIC  sim36_policy fmt::fmt nlohmann_json::nlohmann_json unofficial::libharu::hpdf
            MINIZIP::minizip-ng ZLIB::ZLIB Threads::Threads
    PRIVATE Boost::multiprecision CURL::libcurl sim36_snusnu_wire)
# The snusnu link reports this version in X-Snusnu-Software-Version, and
# the autoinstall downloads identify themselves as SIM36/<version>.
target_compile_definitions(sim36core PRIVATE SIM36_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_link_libraries(sim36core PUBLIC ws2_32)
endif()
# gcov's counters are plain memory adds by default.  The host code in
# src/Host runs on several threads at once (each station's accept and reader
# threads, the multiplexer, the snusnu link), and adds made at the same moment
# lose counts.  Over a long run, such as the autoinstall that builds a gate
# volume, a call then outnumbers the loop it sits in, and gcovr refuses the
# negative branch count it derives.  Atomic updates keep the host code's counts
# consistent.  Three files outside src/Host are called from those threads too,
# and get the same:
#   src/Machine/Machine.cpp            the doorbell (signalNativeEvent), rung by
#                                      every host thread and by the monitor
#   src/Monitor/SimulatorSession.cpp   the listeners' doorbell callback
#                                      (signalConstructedMachine)
#   src/Monitor/Tracer.cpp             the tracer (emit, write), used by the
#                                      reader and accept threads and the guest
# The rest of the emulator core runs on the one guest thread and keeps the
# cheaper plain counters: measured on the autoinstall that builds the R5 gate
# volume, atomic counters everywhere made the coverage build about 4x slower
# (past the fixture's timeout), and these files alone cost a few percent.
if(SIM36_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-fprofile-update=atomic SIM36_HAVE_PROFILE_UPDATE_ATOMIC)
    if(SIM36_HAVE_PROFILE_UPDATE_ATOMIC)
        get_target_property(sim36_threaded_sources sim36core SOURCES)
        list(FILTER sim36_threaded_sources INCLUDE REGEX "^src/Host/")
        list(APPEND sim36_threaded_sources
            src/Machine/Machine.cpp
            src/Monitor/SimulatorSession.cpp
            src/Monitor/Tracer.cpp)
        set_property(SOURCE ${sim36_threaded_sources} APPEND PROPERTY COMPILE_OPTIONS -fprofile-update=atomic)
    endif()
endif()

# ---------------------------------------------------------------------------
# The command line: the prompt and its line editor.  A library, so the tests
# link it too.
# ---------------------------------------------------------------------------
add_library(sim36cli STATIC
    src/Cli/Console.cpp
    src/Cli/Prompt.cpp
)
target_link_libraries(sim36cli PUBLIC sim36core PRIVATE replxx::replxx)

add_executable(sim36 src/Cli/main.cpp)
target_link_libraries(sim36 PRIVATE sim36cli cxxopts::cxxopts)
target_compile_definitions(sim36 PRIVATE SIM36_VERSION="${PROJECT_VERSION}")

# ---------------------------------------------------------------------------
# The Windows GUI, over the same core (docs/gui.md).  What does not need
# Windows is built and tested everywhere.
# ---------------------------------------------------------------------------
add_library(sim36gui_model STATIC
    src/Gui/DisplayTerminal.cpp
    src/Gui/Model/ChoiceLabels.cpp
    src/Gui/Model/ConfigDraft.cpp
    src/Gui/Model/FrontPanel.cpp
    src/Gui/Model/ImportReview.cpp
    src/Gui/Model/MachineFile.cpp
    src/Gui/Model/NewMedium.cpp
    src/Gui/Model/TaskFeed.cpp
    src/Gui/Model/PrinterJobs.cpp
    src/Gui/Model/RecentMedia.cpp
    src/Gui/Model/RowSync.cpp
    src/Gui/Model/StationSettings.cpp
    src/Gui/Model/TerminalRows.cpp
)
target_link_libraries(sim36gui_model PUBLIC sim36core)

if(WIN32)
    enable_language(RC)
    add_executable(sim36w WIN32
        src/Gui/AdvancedSettings.cpp
        src/Gui/ConfigForm.cpp
        src/Gui/ConfigPage.cpp
        src/Gui/NewMachineWizard.cpp
        src/Gui/NewMediumDialog.cpp
        src/Gui/TaskWindow.cpp
        src/Gui/GuiIo.cpp
        src/Gui/MainWindow.cpp
        src/Gui/MonitorPage.cpp
        src/Gui/PagePainter.cpp
        src/Gui/PanelPage.cpp
        src/Gui/PanicDialog.cpp
        src/Gui/PrintPreview.cpp
        src/Gui/PrintersPage.cpp
        src/Gui/RowList.cpp
        src/Gui/Segments.cpp
        src/Gui/SrcDisplay.cpp
        src/Gui/StationDialog.cpp
        src/Gui/StationKeys.cpp
        src/Gui/TerminalPage.cpp
        src/Gui/TerminalsWindow.cpp
        src/Gui/Worker.cpp
        src/Gui/Win32.cpp
        src/Gui/main.cpp
        src/Gui/sim36w.rc
    )
    # The manifest is a resource of ours; the linker must not add another.
    if(MSVC)
        target_link_options(sim36w PRIVATE /MANIFEST:NO)
    else()
        target_link_options(sim36w PRIVATE -municode -static)
    endif()
    target_link_libraries(sim36w PRIVATE sim36gui_model advapi32 comctl32 comdlg32 gdi32 ole32 shell32 user32 uuid)
    string(REPLACE "." "," sim36_version_commas "${PROJECT_VERSION}")
    target_compile_definitions(sim36w PRIVATE SIM36_VERSION="${PROJECT_VERSION}")
    # In a header: windres loses the quotes of a definition on its command line.
    file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/gui/sim36w-version.h CONTENT
"#define SIM36_VERSION_COMMAS @sim36_version_commas@,0
#define SIM36_VERSION_TEXT \"@PROJECT_VERSION@\"
" @ONLY)
    file(GLOB SIM36W_ICONS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/Gui/res/*.ico)
    set_source_files_properties(src/Gui/sim36w.rc PROPERTIES
        INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR}/generated/gui
        OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/Gui/sim36w.manifest;${CMAKE_SOURCE_DIR}/src/Gui/resource.h;${SIM36W_ICONS}")
endif()

# ---------------------------------------------------------------------------
# Unit tests (doctest).
# ---------------------------------------------------------------------------
add_executable(sim36_tests
    tests/Advanced36OnlyTests.cpp
    tests/AssistTests.cpp
    tests/AutoInstallCspTests.cpp
    tests/AutoInstallTests.cpp
    tests/InstallEngineTests.cpp
    tests/BasicNumberTests.cpp
    tests/main.cpp
    tests/GuiListTests.cpp
    tests/CommandLineTests.cpp
    tests/CompletionTests.cpp
    tests/ConfigTests.cpp
    tests/SaveConfigTests.cpp
    tests/SettingMessageTests.cpp
    tests/ConfigDraftTests.cpp
    tests/GuiConfigTests.cpp
    tests/FrontPanelTests.cpp
    tests/GuiStationTests.cpp
    tests/SessionControllerTests.cpp
    tests/ConsoleDisplayTests.cpp
    tests/ConsoleTextSupportTests.cpp
    tests/CommLineTests.cpp
    tests/CspTests.cpp
    tests/DecodeTests.cpp
    tests/DisplayTerminalTests.cpp
    tests/DeviceSetTests.cpp
    tests/MediaSetTests.cpp
    tests/DisketteCompressionTests.cpp
    tests/DisketteDeletedLabelTests.cpp
    tests/DisketteFormatTests.cpp
    tests/DisketteTrackFormatTests.cpp
    tests/EbcdicTests.cpp
    tests/BlankMediaTests.cpp
    tests/SaveFileTests.cpp
    tests/CommandSyntaxTests.cpp
    tests/FixedDiskTests.cpp
    tests/FileNotFoundErrorTests.cpp
    tests/FirmwareTests.cpp
    tests/HostEventOrderTests.cpp
    tests/MachineStateTests.cpp
    tests/MicrocodeTests.cpp
    tests/ModelDetectionTests.cpp
    tests/UnitDefinitionTableTests.cpp
    tests/MonitorArgumentTests.cpp
    tests/MspTests.cpp
    tests/MspHardwareTests.cpp
    tests/MspPathTests.cpp
    tests/CspIsaTests.cpp
    tests/MspBridgeTests.cpp
    tests/CspControlTests.cpp
    tests/ChannelDueTimesTests.cpp
    tests/CspWaitingLoopTests.cpp
    tests/MicrocodeDebugTests.cpp
    tests/Mcs51Tests.cpp
    tests/PanelCardTests.cpp
    tests/BusCouplerTests.cpp
    tests/DataStorageAttachmentTests.cpp
    tests/FixedDisk21edTests.cpp
    tests/Tape6157Tests.cpp
    tests/LineCardTests.cpp
    tests/SdlcStationTests.cpp
    tests/LineCardModuleTests.cpp
    tests/TwinaxStationTests.cpp
    tests/TwinaxControllerTests.cpp
    tests/TwinaxPrinterStationTests.cpp
    tests/TwinaxScreenTests.cpp
    tests/Twx1Tests.cpp
    tests/TracerTests.cpp
    tests/CspRosTests.cpp
    tests/PrinterTests.cpp
    tests/ProgressTests.cpp
    tests/PrinterJobTests.cpp
    tests/PrintTrayTests.cpp
    tests/CommLinesTests.cpp
    tests/CommLinesMlcaTests.cpp
    tests/SnusnuTests.cpp
    tests/StationBackendTests.cpp
    tests/StationAccessTests.cpp
    tests/TapeTests.cpp
    tests/LiveOwnerTests.cpp
    tests/SecondIplTests.cpp
    tests/WorkSpaceTests.cpp
    tests/MediaInspectionTests.cpp
    tests/VtocTests.cpp
    tests/WorkStationConfigurationTests.cpp
    tests/VirtualWorkstationTests.cpp
)
target_link_libraries(sim36_tests PRIVATE sim36cli sim36gui_model sim36_snusnu_wire doctest::doctest)

# Test tooling for the snusnu link: drives a link against a live concentrator
# (test/snusnu-qa.sh runs it against a local QA concentrator).
add_executable(sim36_snusnu_probe tests/SnusnuPingProbe.cpp)
target_link_libraries(sim36_snusnu_probe PRIVATE sim36core)
# A scripted secondary partner that hangs up and answers the next call
# (test/snusnu-partner-close.py).
add_executable(sim36_snusnu_partner tests/SnusnuScriptedPartner.cpp)
target_link_libraries(sim36_snusnu_partner PRIVATE sim36core)
# A stand-in terminal on a TWX1 cable (test/twx1-*.py).
if(UNIX)
    add_executable(sim36_twx1_terminal tests/Twx1Terminal.cpp)
    target_link_libraries(sim36_twx1_terminal PRIVATE sim36core)
    set(SIM36_TWX1_TERMINAL_FILE "$<TARGET_FILE:sim36_twx1_terminal>")
endif()

enable_testing()
# Fixed-port tests run in private network namespaces where Linux allows it,
# and every test gets its own TMPDIR: see cmake/TestIsolation.cmake.
include(cmake/TestIsolation.cmake)
# Labels select a tier: `ctest -L unit` runs the doctest suite, `-L gate` the
# self-contained gates (no licensed media), `-L volume` the gates that need
# SIM36_VOLUME (each exits 77 and reports "skipped" without it), `-L media`
# the gates that need IBM media (FUNLIB_DIR, bitsavers files, a volume), and
# `-L autoinstall` the volume gates that run on a volume autoinstall builds
# from SIM36_AUTOINSTALL_MEDIA, with the fixture that builds it.
sim36_add_test(NAME unit BINDS_PORTS COMMAND sim36_tests)
# The whole doctest suite is one test: about two minutes on the slowest runner.
set_tests_properties(unit PROPERTIES LABELS unit TIMEOUT 300)
sim36_add_test(NAME empty_command_file BINDS_PORTS
         COMMAND sim36 -s ${CMAKE_SOURCE_DIR}/test/empty.sim)
add_test(NAME parse_check
         COMMAND sh ${CMAKE_SOURCE_DIR}/test/parse-check.sh $<TARGET_FILE:sim36>)
# Golden transcripts of the configuration surface (test/expected/config).
sim36_add_test(NAME config_transcripts BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/config-transcripts.sh)
set_tests_properties(config_transcripts PROPERTIES ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
# The snusnu link against a local QA concentrator on 127.0.0.1 (needs a built
# one in SNUSNU_QA_CONCENTRATOR, or Go and a snusnu checkout: SNUSNU_DIR names
# it, else a sibling ../snusnu).  Building it with Go needs the host as it is,
# not a private namespace, and a Go module fetch may need the real network
# (NEEDS_NETWORK).  On the host network another suite may hold any fixed
# port, so the gate picks a free one and binds no fixed port.
sim36_add_test(NAME snusnu_qa NEEDS_NETWORK COMMAND sh ${CMAKE_SOURCE_DIR}/test/snusnu-qa.sh)
set_tests_properties(snusnu_qa PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
    ENVIRONMENT "SIM36_SNUSNU_PROBE=$<TARGET_FILE:sim36_snusnu_probe>;PYTHON=${Python3_EXECUTABLE}")
# Two System/36 guests (SIM36_COMMS_VOLUME, each in its own overlay) start an
# APPC session group with each other through a local QA concentrator on
# 127.0.0.1 at a free port.  Skipped without the volume or a QA concentrator
# (SNUSNU_QA_CONCENTRATOR, or Go and a snusnu checkout).
sim36_add_test(NAME snusnu_s36_pair BINDS_PORTS NEEDS_NETWORK COMMAND sh ${CMAKE_SOURCE_DIR}/test/snusnu-s36-pair.sh)
set_tests_properties(snusnu_s36_pair PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS volume
    ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
# The pair's line survives its concentrator: ENABLE with it down, a restart
# under a started session group and a long outage, each recovered through
# SSP's own SYS-8457 retry (test/snusnu-redial.py).  Needs SIM36_COMMS_VOLUME
# and a QA concentrator (SNUSNU_QA_CONCENTRATOR, or Go and SNUSNU_DIR); it
# binds a loopback port, so it runs in its own network namespace.
if(Python3_Interpreter_FOUND)
    sim36_add_test(NAME snusnu_redial BINDS_PORTS
                   COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/snusnu-redial.py)
    set_tests_properties(snusnu_redial PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500 LABELS volume
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # A partner that hangs up on purpose (an RD to the primary guest), as
    # OS/400's switched disconnect does: SSP keeps the line and calls the
    # partner back (test/snusnu-partner-close.py, with sim36_snusnu_partner
    # as the partner).  Same requirements as snusnu_redial.
    sim36_add_test(NAME snusnu_partner_close BINDS_PORTS
                   COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/snusnu-partner-close.py)
    set_tests_properties(snusnu_partner_close PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS volume
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_SNUSNU_PARTNER=$<TARGET_FILE:sim36_snusnu_partner>")
endif()
# The version comes from vcpkg.json through project(); the binary must agree.
add_test(NAME version COMMAND sim36 --version)
set_tests_properties(version PROPERTIES
    PASS_REGULAR_EXPRESSION "^SIM/36 ${PROJECT_VERSION}[\r\n]*$")
# Operating-system specifics (platform #ifdefs, OS headers, OS calls) live in
# src/Host only; the second test proves the gate still catches a violation.
add_test(NAME host_boundary COMMAND sh ${CMAKE_SOURCE_DIR}/test/host-boundary.sh)
add_test(NAME host_boundary_self_test COMMAND sh ${CMAKE_SOURCE_DIR}/test/host-boundary.sh --self-test)
# Registers move between the MSP and a request block only in the owner code
# (As36LiveOwner.cpp); the second test proves the gate still catches a call.
add_test(NAME register_ownership COMMAND sh ${CMAKE_SOURCE_DIR}/test/register-ownership.sh)
add_test(NAME register_ownership_self_test COMMAND sh ${CMAKE_SOURCE_DIR}/test/register-ownership.sh --self-test)
set(SIM36_SELF_CONTAINED_GATES empty_command_file parse_check config_transcripts version host_boundary
    host_boundary_self_test register_ownership register_ownership_self_test)
if(Python3_Interpreter_FOUND)
    add_test(NAME tape_folder_tool
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_tape_folder.py)
    add_test(NAME imd2flat_tool
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_imd2flat.py)
    # The input records the gates' 5250 client (test/tn5250drive.py) sends
    # for each read command, against a synthetic data stream.
    add_test(NAME tn5250drive_replies
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/tn5250drive-replies.py)
    # The create command through the executable: sizes, attach, save config
    # and the confirmation on a command file, a pipe and a terminal.
    sim36_add_test(NAME create_media BINDS_PORTS
                   COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/create-media.py)
    set_tests_properties(create_media PROPERTIES ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    list(APPEND SIM36_SELF_CONTAINED_GATES tape_folder_tool imd2flat_tool tn5250drive_replies create_media)
    # Message style (docs/messages.md), and the check's own test.
    add_test(NAME message_style_tool COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_check_messages.py)
    add_test(NAME message_style COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check-messages.py)
    list(APPEND SIM36_SELF_CONTAINED_GATES message_style message_style_tool)
    # Commands typed while the monitor is busy, on a pseudo-terminal.
    if(UNIX)
        sim36_add_test(NAME monitor_type_ahead BINDS_PORTS
                       COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/monitor-type-ahead.py)
        set_tests_properties(monitor_type_ahead PROPERTIES ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
        list(APPEND SIM36_SELF_CONTAINED_GATES monitor_type_ahead)
    endif()
    # A whole installation from a local copy of the bitsavers media, with
    # downloads off; skipped without SIM36_AUTOINSTALL_MEDIA.
    sim36_add_test(NAME autoinstall_offline BINDS_PORTS
                   COMMAND sh ${CMAKE_SOURCE_DIR}/test/autoinstall-offline.sh)
    set_tests_properties(autoinstall_offline PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 3600 LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The same on the microcode CSP, then a plain IPL of the saved
    # configuration in a new process.  Also needs the 5362 ROS, 8264791.bin, in
    # that folder; the base SSP takes some 12 minutes.
    sim36_add_test(NAME autoinstall_csp_offline BINDS_PORTS
                   COMMAND sh ${CMAKE_SOURCE_DIR}/test/autoinstall-offline.sh)
    set_tests_properties(autoinstall_csp_offline PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_AUTOINSTALL_RELEASE=r5.1-csp")
    # The IPL ROS files extracted from a local copy of the bitsavers files;
    # skipped without SIM36_FIRMWARE_MEDIA.
    add_test(NAME firmware_local COMMAND sh ${CMAKE_SOURCE_DIR}/test/firmware-local.sh)
    set_tests_properties(firmware_local PROPERTIES SKIP_RETURN_CODE 77 LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The 5362 IPL ROS on the microcode CSP against the research emulator's
    # trace; skipped without SIM36_FIRMWARE_5362 and SIM36_CSP_XCHECK_REF.
    # BINDS_PORTS: with the multiplexer off each station listens on its own
    # port (2301 and up); the self-test gate's runs do the same.
    sim36_add_test(NAME csp_ros_5362 BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/csp-ros-5362.py)
    set_tests_properties(csp_ros_5362 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS firmware
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The IPL messages and listeners with bus 0 given to TWX1; skipped without
    # SIM36_FIRMWARE_5362.
    sim36_add_test(NAME twx1_ipl BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/twx1-ipl.sh)
    set_tests_properties(twx1_ipl PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS firmware
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # IBM's 5362 customer setup diskette on the microcode CSP: the problem
    # determination ends at SRC 194F, and the setup reaches its first menu
    # on the console; skipped without SIM36_FIRMWARE_5362 and SIM36_DSKT01.
    sim36_add_test(NAME selftest_5362 BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/selftest-5362.py)
    set_tests_properties(selftest_5362 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS firmware
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The problem determination once more, with the communications line card.
    sim36_add_test(NAME selftest_5362_line BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/selftest-5362.py --line)
    set_tests_properties(selftest_5362_line PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS firmware
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The whole setup with the communications line card: the checkout tests
    # the card.  Same media as selftest_5362_setup; some five minutes.
    sim36_add_test(NAME selftest_5362_line_setup BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/selftest-5362.py --line-setup)
    set_tests_properties(selftest_5362_line_setup PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The same setup answered to the end of its checkout, from the menu
    # snapshot, changing diskettes when asked; skipped without SIM36_DSKT02
    # and SIM36_DSKT03 as well.  A few minutes.
    sim36_add_test(NAME selftest_5362_setup BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/selftest-5362.py --whole-setup)
    set_tests_properties(selftest_5362_setup PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # The 60 MB 5362 with a 6157 tape: the whole setup, then the checkout's
    # tape test with the wrap connector and a scratch cartridge, to the end
    # of the checkout.  Same media as selftest_5362_setup; some six minutes.
    sim36_add_test(NAME selftest_5362_tape BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/selftest-5362.py --tape-setup)
    set_tests_properties(selftest_5362_tape PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # SSP 5.1 (8-inch) installed by a Reload on the microcode CSP, IPLed from disk
    # and signed on to its main menu (docs/hardware-csp.md section 21);
    # skipped without the setup diskettes and SIM36_SSP_MEDIA.  About
    # twelve minutes.
    sim36_add_test(NAME ssp_install_5362 BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/ssp-install-5362.py)
    set_tests_properties(ssp_install_5362 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 7200 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_TWX1_TERMINAL=${SIM36_TWX1_TERMINAL_FILE}")
    # SSP on the microcode 5362 over its communications line card and a local
    # QA concentrator, as primary and as secondary.  Needs the ROS, a disk
    # image prepared for it (SIM36_SLCA_DISK) and SNUSNU_QA_CONCENTRATOR; some
    # seven minutes, partly in real time.
    sim36_add_test(NAME slca_link_5362 BINDS_PORTS COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/slca-link-5362.py)
    set_tests_properties(slca_link_5362 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS "firmware;slow"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_SNUSNU_PROBE=$<TARGET_FILE:sim36_snusnu_probe>")
    add_test(NAME startrek_media COMMAND sh ${CMAKE_SOURCE_DIR}/test/startrek-media.sh)
    set_tests_properties(startrek_media PROPERTIES SKIP_RETURN_CODE 77 LABELS media
        ENVIRONMENT "PYTHON=${Python3_EXECUTABLE}")
    sim36_add_test(NAME startrek_acceptance BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/startrek-acceptance.sh)
    # The longest test by far (about 2.7 minutes on r5, 4.6 on the licensed
    # volume, two to three times that under gcov): under ctest -j the whole
    # run takes about as long as it does, so a high COST starts it first even
    # before CTest has timings of its own.  The script's own limit (24 min)
    # stops it first and prints the screens.
    set_tests_properties(startrek_acceptance PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 1500
        COST 1000
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
    # docs/installing-ssp-5.1.md end to end, from a blank disk to the
    # licensed programs and an RPG II program: needs SIM36_SSP51_MEDIA, the
    # directory the bitsavers S36-5.25.zip was extracted into.
    sim36_add_test(NAME ssp51_install BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/ssp51-install.sh)
    set_tests_properties(ssp51_install PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 1800
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
    # ENABLE on a 5360 (the MLCA form of SVC 44): needs SIM36_MLCA_VOLUME, an
    # R5 or R5.1 volume with communications and an APPC subsystem configured.
    sim36_add_test(NAME mlca_enable BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/mlca-enable.sh)
    set_tests_properties(mlca_enable PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 600
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_SNUSNU_PROBE=$<TARGET_FILE:sim36_snusnu_probe>")
    # The same on a 5364: SSP 5.1 (5727-SS6) drives its lines with the same
    # SVC 44 requests.  Needs SIM36_MLCA_5364_VOLUME, a 5.1 volume configured
    # the same way.
    sim36_add_test(NAME mlca_enable_5364 BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/mlca-enable.sh)
    set_tests_properties(mlca_enable_5364 PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 600
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;SIM36_SNUSNU_PROBE=$<TARGET_FILE:sim36_snusnu_probe>;SIM36_MLCA_MODEL=5364")
    # The 5360 as the SDLC primary over snusnu: SSP 5.1 (autoinstall r5.1) to
    # the QA concentrator's SNUSNU.PING.  Needs SIM36_MLCA_PRIMARY_VOLUME or
    # SIM36_AUTOINSTALL_MEDIA, and a QA concentrator (SNUSNU_QA_CONCENTRATOR or
    # SNUSNU_DIR with Go).
    sim36_add_test(NAME mlca_primary BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/mlca-primary.sh)
    set_tests_properties(mlca_primary PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 1800
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>")
    # docs/microcode.md end to end: R3, R4 and SSP 5.1 generated with the
    # functional microcode.  Needs SIM36_RELEASE_MEDIA, the directory holding
    # the bitsavers release files.
    sim36_add_test(NAME microcode_load BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/microcode-load.sh)
    set_tests_properties(microcode_load PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 900
        LABELS media
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
endif()
set_tests_properties(${SIM36_SELF_CONTAINED_GATES} PROPERTIES LABELS gate)
if(TEST message_style)
    set_tests_properties(message_style message_style_tool PROPERTIES LABELS "gate;quick")
endif()

# The volume gates: each needs SIM36_VOLUME (a System/36 volume image) and
# exits 77 without it.  The first list runs on the shell alone; the second
# also needs Python for its vector builders or 5250 clients, and is not
# registered when no interpreter was found.
set(SIM36_VOLUME_GATES config_volume volume_inspection udt_walk disk_write_wrap command_files ipl_command
    workstation_actions wsc_config workstation_seam live_monitor snapshot panic_command tape tape_svc
    tape_operator ipl_source task_termination_probes comm_line comm_enable alter_display_recovery)
set(SIM36_PYTHON_VOLUME_GATES storage_svcs timer_op20 timer_op38 timer_transient timer_expiry csp_query_transient
    program_block_svcs work_area_svcs task_creation task_dispatcher action_controller resource_svcs
    relocating_loader print_buffer system_queue_space system_queue_ownership printer_seam station_multiplex
    station_power_cycle machine_lifecycle multi_session_signon ipl_main_session ipl_unattended_main_session
    ipl_printer_rebuild atr_ownership list_all_regression no_return_transfer call_transfer_registers history_regression
    catalog_regression cnfigssp_print_regression cnfigssp_tn5250_printer_regression compress_condense_regression
    diskette_round_trip diskette_write_protect create_media_volume stop_system_message_waiting)
# The Print key at MAIN: SVC 43 command 62 (Read Screen) to the printer.
list(APPEND SIM36_PYTHON_VOLUME_GATES print_key_screen)

# A 27x132 listing on a 3180 Model 2 station (test/wide-listing-regression.py).
list(APPEND SIM36_PYTHON_VOLUME_GATES wide_listing_regression)

# Twinax terminals on the Advanced/36 CSP: sign-on, unplugging, a 27x132
# listing and a printer (test/twx1-as36-*.py), with sim36_twx1_terminal.
if(UNIX)
    list(APPEND SIM36_PYTHON_VOLUME_GATES twx1_as36_signon twx1_as36_devices)
endif()
if(Python3_Interpreter_FOUND)
    list(APPEND SIM36_VOLUME_GATES ${SIM36_PYTHON_VOLUME_GATES})
else()
    message(STATUS "Python 3 not found: the Python-driven gates are not registered")
endif()
# These volume gates bind fixed ports: the default 2300 multiplexer, the
# 2301..2306 station endpoints, or a fixed base of their own.  They run in
# private network namespaces where available, else one at a time on the
# resource lock sim36_station_ports (cmake/TestIsolation.cmake).
set(SIM36_STATION_PORT_GATES config_volume command_files workstation_actions wsc_config workstation_seam
    live_monitor panic_command tape tape_svc tape_operator comm_enable alter_display_recovery)
if(Python3_Interpreter_FOUND)
    list(APPEND SIM36_STATION_PORT_GATES task_dispatcher action_controller resource_svcs printer_seam
        station_multiplex station_power_cycle machine_lifecycle multi_session_signon ipl_main_session
        ipl_unattended_main_session ipl_printer_rebuild list_all_regression history_regression
        catalog_regression cnfigssp_print_regression cnfigssp_tn5250_printer_regression
        compress_condense_regression diskette_round_trip diskette_write_protect create_media_volume
        stop_system_message_waiting)
    list(APPEND SIM36_STATION_PORT_GATES print_key_screen)

    list(APPEND SIM36_STATION_PORT_GATES wide_listing_regression twx1_as36_signon twx1_as36_devices)
endif()
foreach(gate IN LISTS SIM36_VOLUME_GATES)
    string(REPLACE "_" "-" script ${gate})
    if(gate IN_LIST SIM36_STATION_PORT_GATES)
        sim36_add_test(NAME ${gate} BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/${script}.sh)
    else()
        sim36_add_test(NAME ${gate} COMMAND sh ${CMAKE_SOURCE_DIR}/test/${script}.sh)
    endif()
endforeach()
set_tests_properties(${SIM36_VOLUME_GATES} PROPERTIES
    SKIP_RETURN_CODE 77
    LABELS volume
    ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
if(Python3_Interpreter_FOUND)
    # This gate performs six complete multiplexer lifecycles, including three
    # real guest IPLs.  It takes about one minute on Linux and just over two
    # minutes on the Windows (MSVC) runner, so it needs a larger limit than CI's
    # default watchdog.
    set_tests_properties(station_multiplex PROPERTIES TIMEOUT 300)
endif()

# Volume gates on volumes built by autoinstall from the bitsavers media, so
# they run without the licensed SSP 7.5 volume (docs/autoinstall.md, "Volume
# gates").  The fixture autoinstall_volume_<release> builds
# SIM36_AUTOINSTALL_VOLUMES/<release>.img once (kept between runs) from
# SIM36_AUTOINSTALL_MEDIA, or skips without it.  A gate listed below names the
# releases it runs on, best first; test/gate-volume.sh picks the first whose
# volume exists, else falls back to SIM36_VOLUME.  The others need SSP 7.5
# itself.  `ctest -L autoinstall` runs the fixtures and these gates.
set(SIM36_GATE_VOLUME_RELEASES "r5" CACHE STRING
    "autoinstall releases the volume-gate fixtures build (autoinstall_volume_<release>)")
set(SIM36_AUTOINSTALL_VOLUMES "${CMAKE_BINARY_DIR}/autoinstall-volumes" CACHE PATH
    "where the autoinstall_volume_<release> fixtures keep the volumes they build")
foreach(release IN LISTS SIM36_GATE_VOLUME_RELEASES)
    string(MAKE_C_IDENTIFIER "${release}" id)
    # BINDS_PORTS: the r5 setup step signs on through the multiplexer.
    sim36_add_test(NAME autoinstall_volume_${id} BINDS_PORTS
                   COMMAND sh ${CMAKE_SOURCE_DIR}/test/autoinstall-volume.sh ${release})
    set_tests_properties(autoinstall_volume_${id} PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 2400
        FIXTURES_SETUP autoinstall_volume_${id}
        LABELS "media;autoinstall"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE};SIM36_AUTOINSTALL_VOLUMES=${SIM36_AUTOINSTALL_VOLUMES}")
endforeach()
function(sim36_autoinstall_gates)
    cmake_parse_arguments(PARSE_ARGV 0 G "" "" "RELEASES;GATES")
    string(JOIN " " releases ${G_RELEASES})
    foreach(gate IN LISTS G_GATES)
        if(NOT TEST ${gate})
            continue()
        endif()
        set_property(TEST ${gate} APPEND PROPERTY ENVIRONMENT
            "SIM36_GATE_RELEASES=${releases}" "SIM36_AUTOINSTALL_VOLUMES=${SIM36_AUTOINSTALL_VOLUMES}")
        set_property(TEST ${gate} APPEND PROPERTY LABELS autoinstall)
        foreach(release IN LISTS G_RELEASES)
            string(MAKE_C_IDENTIFIER "${release}" id)
            # A release the fixtures build, or a variant derived from one.
            if(release IN_LIST SIM36_GATE_VOLUME_RELEASES OR TEST autoinstall_volume_${id})
                set_property(TEST ${gate} APPEND PROPERTY FIXTURES_REQUIRED autoinstall_volume_${id})
            endif()
        endforeach()
    endforeach()
endfunction()
# Probes that stop the IPL early (`ipl pause`, a few steps) and drive SSP's
# nucleus with synthetic requests, plus the monitor's volume surface: any
# release's #SYSWORK, VTOC and nucleus serve.  Checked on r3, r4 and r5
# volumes and on SSP 5.1 for both the 5360 and the 5364 (today's r5.1).
sim36_autoinstall_gates(RELEASES r5 r5.1 r4 r3 GATES
    action_controller call_transfer_registers command_files config_volume disk_write_wrap
    ipl_command no_return_transfer task_termination_probes panic_command print_buffer printer_seam
    program_block_svcs relocating_loader resource_svcs system_queue_ownership system_queue_space
    tape tape_operator tape_svc task_creation task_dispatcher timer_expiry timer_op20 timer_op38
    timer_transient work_area_svcs workstation_actions workstation_seam)

# Sign-on gates: W1..W3 to MAIN and SSP's INIT on a created diskette.  They
# need display stations at 0.1 and 0.2, which only the r5 fixture configures
# (test/autoinstall-volume-setup.py), and answer the IPL sign-on's date and
# time the way a fresh volume asks for them.
sim36_autoinstall_gates(RELEASES r5 GATES multi_session_signon create_media_volume)

# STOP SYSTEM from the console's MAIN menu: the console (0.0) signs on, so any
# volume fresh from autoinstall serves; checked on r5.
sim36_autoinstall_gates(RELEASES r5 GATES stop_system_message_waiting)

# Monitor gates: live_monitor and snapshot read the console's SIGN ON fields
# off the panel and compare runs with each other, never with counts pinned
# to one volume; wsc_config finds the WSC table through the volume's system
# configuration record, and every release builds W1's record.
sim36_autoinstall_gates(RELEASES r5 r5.1 r4 r3 GATES live_monitor snapshot wsc_config)

# docs/hardware-csp.md section 20: the monitor displays and alters main storage
# and disk storage on a running system, on any release's volume (attached as an
# overlay, so the image is never changed).
sim36_autoinstall_gates(RELEASES r5 r5.1 r4 r3 GATES alter_display_recovery)

# STARTREK from tape: BLDLIBR, FORMAT, RPGC, play, FROMLIBR to a new tape and
# BLDLIBR back.  R5 has RPG II, SDA and tape support (TAPESUP); the r5
# fixture's display at 0.1 and printer at 1.0 are what the gate configures.
# Needs FUNLIB_DIR.  startrek_media builds the tape alone and needs no volume.
sim36_autoinstall_gates(RELEASES r5 GATES startrek_acceptance)

# Volume probes that take what differs between releases from the volume
# itself (a #RPGLIB member, the #LIBRARY extent, sector 26, the UDT walk's
# own record count) instead of SSP 7.5's values.  The UDT records only an
# Advanced/36's own table has are unit tests (tests/Advanced36OnlyTests.cpp).
# atr_ownership and ipl_source follow the IPL into phase 1 and 2 on the
# advanced36 machine, where SSP 5.1 ends at once (MIC 0239: it does not run
# on an Advanced/36), so they leave r5.1 out.
sim36_autoinstall_gates(RELEASES r5 r5.1 r4 r3 GATES
    csp_query_transient storage_svcs udt_walk volume_inspection)
sim36_autoinstall_gates(RELEASES r5 r4 r3 GATES atr_ownership ipl_source)
# CNFIGSSP's print, to a console and to a TN5250 printer: the system printer
# is at 0.1 on r3, r4 and r5.1 and at 1.0 on r5, whose setup moved it, and
# each gate gives its machine the printer where the volume has it.  CATALOG
# signs on W1 and W2 (displays at 0.1) and on r5 also prints to 1.0.
sim36_autoinstall_gates(RELEASES r5 r4 r3 r5.1 GATES
    cnfigssp_print_regression cnfigssp_tn5250_printer_regression)
sim36_autoinstall_gates(RELEASES r5 GATES catalog_regression)

# The Print key at MAIN prints the screen (SVC 43 command 62, Read Screen):
# display 0.1 signs on and the system printer is at 1.0, which is the r5
# fixture's layout (test/autoinstall-volume-setup.py).
sim36_autoinstall_gates(RELEASES r5 GATES print_key_screen)
if(UNIX)
    sim36_autoinstall_gates(RELEASES r5 GATES twx1_as36_signon twx1_as36_devices)
endif()

# The IPL and sign-on gates: attended and unattended IPLs, the system
# console's IPL sign-on (a fresh volume asks for the date and time even on an
# unattended IPL), R5's IPL OVERRIDES MENU and display stations signing on,
# all through test/s36signon.py.  They need displays at 0.1.., which the r5
# fixture configures.
sim36_autoinstall_gates(RELEASES r5 GATES
    machine_lifecycle station_power_cycle station_multiplex ipl_main_session ipl_unattended_main_session)

# The shipped printer topology (printer 0.1, displays 0.2..0.6) needs SSP
# configured the same way: the r5p fixture reconfigures a copy of r5 with
# CNFIGSSP (test/autoinstall-volume-variant.sh) instead of installing again.
if("r5" IN_LIST SIM36_GATE_VOLUME_RELEASES AND Python3_Interpreter_FOUND)
    sim36_add_test(NAME autoinstall_volume_r5p BINDS_PORTS
                   COMMAND sh ${CMAKE_SOURCE_DIR}/test/autoinstall-volume-variant.sh r5p)
    set_tests_properties(autoinstall_volume_r5p PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 600
        FIXTURES_SETUP autoinstall_volume_r5p
        FIXTURES_REQUIRED autoinstall_volume_r5
        LABELS "media;autoinstall"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE};SIM36_AUTOINSTALL_VOLUMES=${SIM36_AUTOINSTALL_VOLUMES}")
endif()
if(Python3_Interpreter_FOUND)
    sim36_add_test(NAME printer_topology BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/printer-topology.sh)
    set_tests_properties(printer_topology PROPERTIES
        SKIP_RETURN_CODE 77
        LABELS volume
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
endif()
sim36_autoinstall_gates(RELEASES r5p GATES ipl_printer_rebuild history_regression printer_topology)

# The licensed programs on the licensed SSP 7.5 volume, driven as an operator
# drives them with our own programs and text (test/ssp75-lpp-regression.py):
# SEU, RPG II, COBOL, POP, BASIC, Query/36, IDDU, SDA, DFU, WSU and
# DisplayWrite/36.  Needs
# SIM36_VOLUME; no autoinstall volume has these programs, so it never takes
# one.  `ctest -L lpp75` selects it.
if(Python3_Interpreter_FOUND)
    sim36_add_test(NAME ssp75_lpp_regression BINDS_PORTS COMMAND sh ${CMAKE_SOURCE_DIR}/test/ssp75-lpp-regression.sh)
    set_tests_properties(ssp75_lpp_regression PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 900
        LABELS "volume;lpp75"
        ENVIRONMENT "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE}")
endif()

# End-to-end gates (test/e2e-*): the guest driven as an operator drives it,
# on autoinstall volumes only (never the licensed SSP 7.5 one).  Each carries
# the label e2e and one tier, which the workflows select by:
#   e2e-pr       every run, pull requests included (r5, the PR fixture)
#   e2e-main     pushes to main and the nightly run, not pull requests
#   e2e-nightly  .github/workflows/nightly.yml: the r3, r4 and r5.1 fixtures
#                (SIM36_GATE_VOLUME_RELEASES) and the long gates
# Without their volume they skip, like every autoinstall gate.
if(Python3_Interpreter_FOUND)
    set(SIM36_E2E_ENV "SIM36=$<TARGET_FILE:sim36>;PYTHON=${Python3_EXECUTABLE};SIM36_VOLUME_SOURCE=autoinstall")
    function(sim36_e2e_gate name tier timeout release)
        sim36_add_test(NAME ${name} BINDS_PORTS COMMAND ${ARGN})
        set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT ${timeout} ENVIRONMENT "${SIM36_E2E_ENV}")
        sim36_autoinstall_gates(RELEASES ${release} GATES ${name})
        set_property(TEST ${name} APPEND PROPERTY LABELS e2e e2e-${tier})
    endfunction()
    # SEU, RPGC, OCL and the RPG II report read back from the printer at 1.0;
    # BASIC's PRINT #255 on 5.1, the release that has BASIC.
    sim36_e2e_gate(e2e_compile_run_print pr 600 r5
        ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/e2e-compile-run-print.py rpg)
    sim36_e2e_gate(e2e_compile_run_print_basic nightly 600 r5.1
        ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/e2e-compile-run-print.py basic)
    # `panic` during an RPGC compile: the dump is complete, SIM/36 leaves.
    sim36_e2e_gate(e2e_panic_under_load pr 600 r5
        ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/e2e-panic-under-load.py)
    # `autoinstall check`: the licensed-program checks of `autoinstall
    # --check`, on the installed volume.
    sim36_e2e_gate(e2e_lpp_smoke main 900 r5 sh ${CMAKE_SOURCE_DIR}/test/e2e-lpp-smoke.sh)
    sim36_e2e_gate(e2e_lpp_smoke_r5_1 nightly 1200 r5.1 sh ${CMAKE_SOURCE_DIR}/test/e2e-lpp-smoke.sh)
    # Sign on, STATUS USERS and STOP SYSTEM on each release.
    foreach(release r3 r4 r5 r5.1)
        string(MAKE_C_IDENTIFIER "${release}" id)
        sim36_e2e_gate(e2e_release_matrix_${id} nightly 600 ${release}
            ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/e2e-release-matrix.py)
    endforeach()
    # mlca_primary (ENABLE, XID, SNRM/UA, BIND, session group) on the r5.1
    # fixture's volume; needs a QA concentrator, else skipped.  The
    # concentrator's port is loopback inside the gate's namespace.
    sim36_e2e_gate(e2e_mlca_link_r51 nightly 1800 r5.1 sh ${CMAKE_SOURCE_DIR}/test/e2e-mlca-link-r51.sh)
endif()

# Gates that make their own user content on the guest (test/gate_content.py):
# a library, a source and a procedure member entered with SEU, and a disk
# file, then LISTLIBR, the diskette round trip and write protection; and
# COMPRESS/CONDENSE after STOP SYSTEM typed autoinstall's way.  r5 has the
# display at 0.1 the two-station gates sign on.
sim36_autoinstall_gates(RELEASES r5 GATES
    list_all_regression diskette_round_trip diskette_write_protect compress_condense_regression)

# A 27x132 listing: SSP switches a station to 27x132 only when its own
# configuration names a 27x132 display, and the r5 setup configures 0.1..0.6
# as 3180 Model 2s.  W2 negotiates IBM-3477-FC and shows the listing; W3
# negotiates IBM-3179-2 (24x80) and the operator is told.
sim36_autoinstall_gates(RELEASES r5 GATES wide_listing_regression)

# ---------------------------------------------------------------------------
# THIRD_PARTY_NOTICES, generated from the vcpkg copyright files of the
# dependency closure at build time.
# ---------------------------------------------------------------------------
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(SIM36_VCPKG_SHARE "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share")
    set(SIM36_NOTICES "${CMAKE_BINARY_DIR}/THIRD_PARTY_NOTICES")
    add_custom_command(
        OUTPUT "${SIM36_NOTICES}"
        COMMAND ${CMAKE_COMMAND}
                -DVCPKG_SHARE_DIR=${SIM36_VCPKG_SHARE}
                -DOUTPUT=${SIM36_NOTICES}
                -P ${CMAKE_SOURCE_DIR}/cmake/ThirdPartyNotices.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/cmake/ThirdPartyNotices.cmake
        COMMENT "Generating THIRD_PARTY_NOTICES from vcpkg copyright files"
        VERBATIM)
    add_custom_target(third_party_notices ALL DEPENDS "${SIM36_NOTICES}")
    install(FILES "${SIM36_NOTICES}" DESTINATION .)
else()
    message(WARNING "not building through vcpkg: THIRD_PARTY_NOTICES will not be generated")
endif()

install(TARGETS sim36 RUNTIME DESTINATION .)
if(TARGET sim36w)
    install(TARGETS sim36w RUNTIME DESTINATION .)
endif()
install(FILES LICENSE README.md RUNNING.md DESTINATION .)
install(DIRECTORY assets/fonts DESTINATION .)
install(DIRECTORY etc DESTINATION . FILES_MATCHING PATTERN "*.sim")
