// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Following the devices that arrive and leave, over any source that can report them.

#pragma once

#include "usb_bus.hpp"

#include <chrono>
#include <concepts>
#include <expected>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace qvn {

/// One change of the bus and the device it happened to.
struct UsbEvent {
    /// What happened.
    UsbChange change;
    /// The device it happened to.
    UsbDevice device;
};

/// How long a watch waits for a change before it looks at the request to stop.
inline constexpr std::chrono::milliseconds watch_period{200};

/// A source of bus changes, which the system provides and a case can simulate.
/// `poll` waits up to the given time, never longer, and gives the changes seen since the last call in the order they happened.
template <class Source>
concept ChangeSource = requires(Source& source, std::chrono::milliseconds wait) {
    { source.poll(wait) } -> std::same_as<std::expected<std::vector<UsbEvent>, std::string>>;
};

/// Tells every change a source reports, in order, until stopped or until the source fails.
/// @tparam Source Where the changes come from.
/// @param source The source. The first call asks for what is attached already and does not wait.
/// @param stop The request to stop, looked at once for each period of waiting.
/// @param on_change Called from the calling thread, never at the same time with itself.
/// @param listed Called once, after the changes of the first call have been told and before any later one.
/// @return Nothing once stopped, or the reason the source failed; the changes it gave before are told already.
template <ChangeSource Source, std::invocable<UsbChange, const UsbDevice&> OnChange, std::invocable Listed>
[[nodiscard]] std::expected<void, std::string> follow_changes(Source& source, const std::stop_token& stop, OnChange&& on_change, Listed&& listed)
{
    const auto tell = [&](std::chrono::milliseconds wait) -> std::expected<void, std::string> {
        auto events = source.poll(wait);
        if (!events) {
            return std::unexpected(std::move(events.error()));
        }
        for (const auto& [change, device] : *events) {
            on_change(change, device);
        }
        return {};
    };
    if (auto attached = tell(std::chrono::milliseconds::zero()); !attached) {
        return attached;
    }
    listed();
    while (!stop.stop_requested()) {
        if (auto next = tell(watch_period); !next) {
            return next;
        }
    }
    return {};
}

}  // namespace qvn
