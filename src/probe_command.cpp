// SPDX-License-Identifier: GPL-2.0-only
#include "probe_command.hpp"

#include "attached_devices.hpp"
#include "exit_status.hpp"

#include <qvnusbdvb/kernel.h>

#include <print>
#include <span>
#include <utility>
#include <vector>

namespace qvn {

int ProbeCommand::run(const Log& log, const Invocation& invocation) const
{
    const AttachedDevices attached(log);
    return attached.with([&](const UsbBus& bus, std::span<const UsbDevice> devices, const std::vector<UsbDevice>& claimed) {
        if (invocation.json) {
            std::vector<ClaimedDevice> listed;
            for (const UsbDevice& device : claimed) {
                if (auto described = attached.describe(bus, device)) {
                    listed.push_back(std::move(*described));
                }
            }
            std::println("{}", listing_line(devices.size(), listed));
            return claimed.empty() ? exit_status::no_device : exit_status::ok;
        }
        for (const UsbDevice& device : claimed) {
            std::println("{:04x}:{:04x} is claimed by {}", device.vendor, device.product, qvn_usb_driver_for(device.vendor, device.product));
        }
        std::println("USB devices seen: {}, claimed: {}", devices.size(), claimed.size());
        return claimed.empty() ? exit_status::no_device : exit_status::ok;
    });
}

}  // namespace qvn
