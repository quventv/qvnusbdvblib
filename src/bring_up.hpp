// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Starting a device that may leave and come back: some load their firmware first and then appear again.

#pragma once

#include "usb_bus.hpp"

#include <algorithm>
#include <concepts>
#include <functional>
#include <ranges>
#include <span>
#include <type_traits>
#include <vector>

namespace qvn {

/// How many pauses a device that has loaded its firmware is given to appear again.
inline constexpr int comeback_pauses = 20;

/// Starts the first of the attached devices. When that fails, waits for a device that was not attached
/// before, which is how one that has just loaded its firmware shows itself, and starts it instead.
/// @param attached The claimed devices as first listed; not empty.
/// @param open Starts a device and answers an expected value.
/// @param claimed Lists the claimed devices again.
/// @param pause Waits between two listings.
/// @return What starting answered: of the device that came back, or else of the first.
template <std::invocable<const UsbDevice&> Open, std::invocable Claimed, std::invocable Pause>
    requires std::ranges::input_range<std::invoke_result_t<Claimed&>>
std::invoke_result_t<Open&, const UsbDevice&> open_or_follow(std::span<const UsbDevice> attached, Open open, Claimed claimed, Pause pause)
{
    auto first = std::invoke(open, attached.front());
    for (int turn = 0; !first && turn < comeback_pauses; ++turn) {
        std::invoke(pause);
        for (const UsbDevice& device : std::invoke(claimed)) {
            const auto same_place = [&](const UsbDevice& before) { return before.bus == device.bus && before.address == device.address; };
            if (std::ranges::none_of(attached, same_place)) {
                return std::invoke(open, device);
            }
        }
    }
    return first;
}

}  // namespace qvn
