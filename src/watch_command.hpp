// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `watch`: tells the claimed devices that arrive or leave.

#pragma once

#include "attached_devices.hpp"
#include "command.hpp"

#include <stop_token>

namespace qvn {

/// Writes one line of JSON for each claimed device attached, then for each that arrives or leaves, until the process is told to end.
class WatchCommand final : public DeclaredForm, public Command {
public:
    /// @param options The options of the program.
    explicit WatchCommand(const OptionSet& options)
        : DeclaredForm("watch", "watch --json [--child <parent pid>] [--log <level>]", JsonUse::required, true, {&options.child, &options.log}, {})
    {
    }

    /// @inheritdoc
    [[nodiscard]] int run(const Log& log, const Invocation& invocation) const override;

private:
    /// Tells the claimed devices that arrive or leave until stopped.
    /// @param log Where failures are written.
    /// @param bus The bus to watch.
    /// @param stop The request to stop.
    /// @return Whether the watch ended well; a line that cannot be written ends it with a refusal.
    [[nodiscard]] bool watch(const Log& log, const UsbBus& bus, const std::stop_token& stop) const;

    /// Writes the line of one claimed device that arrived or left, and the log line that names it.
    /// @param log Where the log line is written.
    /// @param change What happened.
    /// @param claimed The device it happened to.
    void tell(const Log& log, UsbChange change, const ClaimedDevice& claimed) const;
};

}  // namespace qvn
