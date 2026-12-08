// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The USB devices of the machine, read through libusb.

#pragma once

#include "log.hpp"

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

struct libusb_context;

namespace qvn {

/// One attached USB device.
struct UsbDevice {
    /// The vendor identifier.
    std::uint16_t vendor = 0;
    /// The product identifier.
    std::uint16_t product = 0;
    /// The number of the bus the device is on.
    std::uint8_t bus = 0;
    /// The address of the device on that bus.
    std::uint8_t address = 0;
};

/// A libusb context that lists the attached devices.
class UsbBus final {
public:
    /// Starts libusb.
    /// @param log Where progress and failures are written. It must outlive the bus.
    /// @return The bus, or the reason libusb did not start.
    [[nodiscard]] static std::expected<UsbBus, std::string> open(const Log& log);

    /// @return The attached devices, or the reason they could not be listed.
    [[nodiscard]] std::expected<std::vector<UsbDevice>, std::string> devices() const;

private:
    /// Ends a libusb context.
    struct Exit {
        void operator()(libusb_context* context) const noexcept;
    };

    UsbBus(const Log& log, libusb_context* context) noexcept;

    const Log* _log;
    std::unique_ptr<libusb_context, Exit> _context;
};

}  // namespace qvn
