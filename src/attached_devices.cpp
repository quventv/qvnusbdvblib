// SPDX-License-Identifier: GPL-2.0-only
#include "attached_devices.hpp"

#include <qvnusbdvb/kernel.h>

namespace qvn {

std::vector<UsbDevice> AttachedDevices::claimed(std::span<const UsbDevice> devices) const
{
    std::vector<UsbDevice> claimed;
    for (const UsbDevice& device : devices) {
        if (const char* driver = qvn_usb_driver_for(device.vendor, device.product)) {
            claimed.push_back(device);
            _log.write(LogLevel::debug, "{:04x}:{:04x} is claimed by {}", device.vendor, device.product, driver);
        }
    }
    return claimed;
}

std::optional<ClaimedDevice> AttachedDevices::describe(const UsbBus& bus, const UsbDevice& device) const
{
    const char* driver = qvn_usb_driver_for(device.vendor, device.product);
    if (driver == nullptr) {
        return std::nullopt;
    }
    return ClaimedDevice{.device = device, .driver = driver, .serial = bus.serial_of(device)};
}

}  // namespace qvn
