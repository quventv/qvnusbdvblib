// SPDX-License-Identifier: GPL-2.0-only
#include "devices_command.hpp"

#include "exit_status.hpp"

#include <qvnusbdvb/kernel.h>

#include <cstddef>
#include <print>

namespace qvn {

int DevicesCommand::run(const Log&, const Invocation&) const
{
    std::size_t count = 0;
    qvn_supported_device device{};
    while (qvn_usb_supported(count, &device) != 0) {
        std::println("{:04x}:{:04x} is listed by {}", device.vendor, device.product, device.driver);
        ++count;
    }
    std::println("Devices listed: {}", count);
    return exit_status::ok;
}

}  // namespace qvn
