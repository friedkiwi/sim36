// A printer station on the microcode CSP's twinax cable and what it prints
// on: the configured printer (devices::VirtualPrinter) and its host output.
//
// The station is on the cable, switched on, from the machine's power-on, so
// the controller finds it whatever its output.  The host output says whether
// it is ready: the console, a file and the job directories always are, a
// tn5250 output while a client is connected.
//
// A job ends where the native path ends one: when the controller clears the
// printer (the spool writer's Clear Printer before each file), and at the
// writer's end-of-queue stream, which VirtualPrinter recognises.
#pragma once

#include <cstdint>
#include <vector>

#include "Devices/VirtualPrinter.h"
#include "Processors/Microcode/TwinaxPrinterStation.h"

namespace sim36::machine {

class TwinaxPrinterHost final : public processors::microcode::TwinaxPrinterStation::Output {
public:
    using Station = processors::microcode::TwinaxPrinterStation;

    TwinaxPrinterHost(devices::VirtualPrinter& printer, uint8_t deviceId);

    // What the printer with this device code answers to Read Device ID: the
    // family byte SSP's own device table has for the code.
    static uint8_t deviceIdFor(const std::string& deviceCode);

    int port() const { return printer_.port(); }
    Station& station() { return station_; }
    const Station& station() const { return station_; }
    const devices::VirtualPrinter& printer() const { return printer_; }

    // Station::Output.
    // The backend stays ready after its client has left.
    bool ready() override { return printer_.attached() && printer_.ready(); }
    bool print(const std::vector<uint8_t>& block) override;
    void cleared() override;

private:
    devices::VirtualPrinter& printer_;
    Station station_;
};

}  // namespace sim36::machine
