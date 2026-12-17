// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The USB devices of the machine, read through libusb.

#pragma once

#include "log.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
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
    /// The address of the device on that bus. It changes when the device appears again.
    std::uint8_t address = 0;
    /// The most ports USB lets a device sit behind.
    static constexpr std::size_t deepest = 7;
    /// The ports from the root hub to the device; only the first `depth` hold a number.
    std::array<std::uint8_t, deepest> ports = {};
    /// How many ports lead to the device, which is zero where the system does not say.
    std::uint8_t depth = 0;

    /// @return The ports from the root hub to the device, which stay the same when the device is plugged in again.
    [[nodiscard]] constexpr std::span<const std::uint8_t> port_path() const noexcept { return std::span(ports).first(depth); }
};

/// What happened to a device.
enum class UsbChange {
    /// The device is attached.
    arrived,
    /// The device is gone.
    left,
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

    /// Reads the serial number of a device by opening it for a moment.
    /// @param device The device, as `devices` listed it.
    /// @return The serial number; nothing where the device has none, is gone, or is open in another process.
    [[nodiscard]] std::optional<std::string> serial_of(const UsbDevice& device) const;

    /// Tells every device that is attached and then each that arrives or leaves, until stopped.
    /// @param stop The request to stop, honoured within a fraction of a second.
    /// @param on_change Called from the calling thread, never at the same time with itself: first once for each attached device
    /// as arrived, then for each change.
    /// @param listed Called once from the calling thread after the attached devices have been told.
    /// @return Nothing once stopped, or why the system cannot report devices coming and going.
    [[nodiscard]] std::expected<void, std::string> watch(const std::stop_token& stop,
                                                         const std::function<void(UsbChange, const UsbDevice&)>& on_change,
                                                         const std::function<void()>& listed) const;

private:
    /// Ends a libusb context.
    struct Exit {
        /// @param context The context to end.
        void operator()(libusb_context* context) const noexcept;
    };

    /// @param log Where progress and failures are written.
    /// @param context The started context, which the bus ends.
    UsbBus(const Log& log, libusb_context* context) noexcept;

    /// Where progress and failures are written.
    const Log* _log;
    /// The context of libusb.
    std::unique_ptr<libusb_context, Exit> _context;
};

}  // namespace qvn
