#include "Machine/TwinaxPrinterHost.h"

#include "Devices/DeviceCodes.h"

namespace sim36::machine {

TwinaxPrinterHost::TwinaxPrinterHost(devices::VirtualPrinter& printer, uint8_t deviceId)
    : printer_(printer), station_(static_cast<uint8_t>(printer.address()), deviceId, *this)
{
}

uint8_t TwinaxPrinterHost::deviceIdFor(const std::string& deviceCode)
{
    constexpr uint8_t k5256 = 0x20;
    devices::DeviceCodes::Entry entry;
    return devices::DeviceCodes::tryLookup(deviceCode, entry) && entry.isPrinter() ? entry.family : k5256;
}

bool TwinaxPrinterHost::print(const std::vector<uint8_t>& block)
{
    return printer_.outputData(block.data(), 0, static_cast<int>(block.size()));
}

void TwinaxPrinterHost::cleared()
{
    printer_.backend().forgetRefusedStream();
    printer_.endJob("the controller's Clear");
}

}  // namespace sim36::machine
