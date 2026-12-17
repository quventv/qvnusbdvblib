// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The devices attached to the bus, and the ones a hosted driver claims.

#pragma once

#include "exit_status.hpp"
#include "log.hpp"
#include "usb_bus.hpp"
#include "usb_listing.hpp"

#include <optional>
#include <span>
#include <vector>

namespace qvn {

/// Looks at the devices on the bus and tells which of them a hosted driver claims.
class AttachedDevices final {
public:
    /// @param log Where failures are written; it outlives the object.
    explicit AttachedDevices(const Log& log) noexcept : _log(log) {}

    /// Opens the bus and lists its devices, then runs what the command does with them.
    /// @param then Takes the bus, the devices and the ones a hosted driver claims; answers the status.
    /// @return The status of the process.
    template <typename Then>
    [[nodiscard]] int with(Then&& then) const
    {
        const auto bus = UsbBus::open(_log);
        if (!bus) {
            _log.write(LogLevel::error, "libusb did not start: {}", bus.error());
            return exit_status::failed;
        }
        const auto devices = bus->devices();
        if (!devices) {
            _log.write(LogLevel::error, "the USB devices cannot be listed: {}", devices.error());
            return exit_status::failed;
        }
        return then(*bus, std::span<const UsbDevice>(*devices), claimed(*devices));
    }

    /// @param devices The devices on the bus.
    /// @return The ones a hosted driver claims, in their order.
    [[nodiscard]] std::vector<UsbDevice> claimed(std::span<const UsbDevice> devices) const;

    /// @param bus The bus the device is on.
    /// @param device A device.
    /// @return The device with what is told of it beyond its identifiers, or nothing when no hosted driver claims it.
    [[nodiscard]] std::optional<ClaimedDevice> describe(const UsbBus& bus, const UsbDevice& device) const;

private:
    const Log& _log;
};

}  // namespace qvn
