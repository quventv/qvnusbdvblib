// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Following a device that leaves and comes back while it is started. One case per argument.

#include "bring_up.hpp"
#include "support/check.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

using qvn::UsbDevice;
using qvn::testing::check;

namespace {

constexpr UsbDevice cold{.vendor = 0x05d8, .product = 0x8109, .bus = 1, .address = 4};
constexpr UsbDevice other{.vendor = 0x2040, .product = 0x8268, .bus = 1, .address = 5};
constexpr UsbDevice warm{.vendor = 0x05d8, .product = 0x810a, .bus = 1, .address = 9};

/// A bus that lists what the case scripts, one list for each pause that has passed.
struct ScriptedBus {
    /// What each look at the bus lists, in order.
    std::vector<std::vector<UsbDevice>> listings = {};
    /// The addresses that were opened, in order.
    std::vector<std::uint8_t> opened = {};
    /// How many pauses have passed.
    int pauses = 0;

    /// Starts the devices as the program does.
    /// @param attached The devices attached at first.
    /// @param usable The address of the only device that starts.
    /// @return The address that started, or why none did.
    std::expected<std::uint8_t, std::string> start(std::span<const UsbDevice> attached, std::uint8_t usable)
    {
        return qvn::open_or_follow(
            attached,
            [&](const UsbDevice& device) -> std::expected<std::uint8_t, std::string> {
                opened.push_back(device.address);
                if (device.address != usable) {
                    return std::unexpected("address " + std::to_string(device.address) + " cannot be used");
                }
                return device.address;
            },
            [&] { return pauses <= static_cast<int>(listings.size()) ? listings[pauses - 1] : std::vector<UsbDevice>{}; },
            [&] { ++pauses; });
    }
};

void a_device_that_starts_is_not_waited_for()
{
    ScriptedBus bus;
    const std::vector attached{cold};
    check(bus.start(attached, cold.address).value_or(0) == cold.address && bus.pauses == 0, "no listing after a start");
}

void a_device_that_comes_back_is_started()
{
    ScriptedBus bus{.listings = {{cold}, {}, {warm}}};
    const std::vector attached{cold};
    check(bus.start(attached, warm.address).value_or(0) == warm.address, "the device under its new address");
    check(bus.pauses == 3 && bus.opened == std::vector<std::uint8_t>{cold.address, warm.address}, "each device tried once");
}

void a_second_tuner_already_attached_is_not_taken_for_a_comeback()
{
    ScriptedBus bus{.listings = std::vector<std::vector<UsbDevice>>(qvn::comeback_pauses, {cold, other})};
    const std::vector attached{cold, other};
    const auto started = bus.start(attached, other.address);
    check(!started && started.error() == "address 4 cannot be used", "the failure of the first device");
    check(bus.pauses == qvn::comeback_pauses && bus.opened.size() == 1, "the wait to be bounded");
}

void a_device_that_comes_back_unusable_ends_the_wait()
{
    ScriptedBus bus{.listings = {{warm}}};
    const std::vector attached{cold};
    const auto started = bus.start(attached, 0);
    check(!started && started.error() == "address 9 cannot be used" && bus.pauses == 1, "one second try, with its own reason");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"a_device_that_starts_is_not_waited_for", a_device_that_starts_is_not_waited_for},
        {"a_device_that_comes_back_is_started", a_device_that_comes_back_is_started},
        {"a_second_tuner_already_attached_is_not_taken_for_a_comeback", a_second_tuner_already_attached_is_not_taken_for_a_comeback},
        {"a_device_that_comes_back_unusable_ends_the_wait", a_device_that_comes_back_unusable_ends_the_wait},
    });
}
