// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Naming a USB device on the command line and writing it for a program: `serve --device`, `probe --json` and `watch --json`.

#pragma once

#include "usb_bus.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qvn {

/// A device a hosted driver claims, with the name of that driver.
struct ClaimedDevice {
    UsbDevice device;
    std::string driver;
    /// The serial number, where the device has one and could be opened.
    std::optional<std::string> serial = std::nullopt;
};

/// The device `serve --device` is told to use: the bus and the address that `probe --json` lists.
class DeviceSelector final {
public:
    /// @param text `<bus>:<address>`, each a decimal number from 0 to 255 and nothing else.
    /// @return The selector, or nothing for any other text.
    [[nodiscard]] static std::optional<DeviceSelector> parse(std::string_view text) noexcept;

    /// @param device A device.
    /// @return Whether it is the one named.
    [[nodiscard]] constexpr bool matches(const UsbDevice& device) const noexcept { return device.bus == _bus && device.address == _address; }

private:
    constexpr DeviceSelector(std::uint8_t bus, std::uint8_t address) noexcept : _bus(bus), _address(address) {}

    std::uint8_t _bus;
    std::uint8_t _address;
};

/// @param claimed The devices a driver claims.
/// @param selector The place `serve --device` was given.
/// @return The claimed device the selector names, or nothing when none is at that bus and address.
[[nodiscard]] std::optional<UsbDevice> select_device(std::span<const UsbDevice> claimed, const DeviceSelector& selector);

/// @return Whether two devices sit on the same bus behind the same ports, which a device that appears again does; where the system
/// names no ports, whether they have the same address.
[[nodiscard]] bool same_place(const UsbDevice& first, const UsbDevice& second) noexcept;

/// @return The devices of a list that sit where a device sits, whatever their address.
[[nodiscard]] std::vector<UsbDevice> at_place(std::span<const UsbDevice> devices, const UsbDevice& place);

/// Remembers the claimed devices that arrived, so that one that leaves is told as it arrived, with the serial number it had,
/// which a device that is gone can no longer be asked for.
class DepartureLedger final {
public:
    /// @param device A device that has arrived.
    /// @return What is told of it, or nothing when no driver claims it.
    using Claim = std::function<std::optional<ClaimedDevice>(const UsbDevice&)>;
    /// Called for each claimed device that arrives or leaves.
    using Tell = std::function<void(UsbChange, const ClaimedDevice&)>;

    DepartureLedger(Claim claim, Tell tell) : _claim(std::move(claim)), _tell(std::move(tell)) {}

    /// Handles one change of the bus: an arrival is claimed and told, a departure of a device that was told is told again, and
    /// a device nobody claimed, or one that was never seen, is left out.
    /// @param change What happened.
    /// @param device The device it happened to.
    void operator()(UsbChange change, const UsbDevice& device);

private:
    Claim _claim;
    Tell _tell;
    std::map<std::pair<std::uint8_t, std::uint8_t>, ClaimedDevice> _known;
};

/// @return The word that tells a change in a line and in the log.
[[nodiscard]] std::string_view name_of(UsbChange change) noexcept;

/// @return The answer of `probe --json`: one line with the number of devices seen and the claimed ones.
[[nodiscard]] std::string listing_line(std::size_t seen, std::span<const ClaimedDevice> claimed);

/// @return One line that tells a claimed device arrived or left, as `watch --json` writes it.
[[nodiscard]] std::string change_line(UsbChange change, const ClaimedDevice& device);

/// @return The line `watch --json` writes once the devices attached have been told.
[[nodiscard]] std::string ready_line();

}  // namespace qvn
