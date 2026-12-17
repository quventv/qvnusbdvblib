// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `serve`: binds a claimed device and serves its tuner on a local socket.

#pragma once

#include "attached_devices.hpp"
#include "command.hpp"

#include <span>

namespace qvn {

/// Binds the first claimed device, or the one named, following one that loads its firmware and appears again, and serves it.
class ServeCommand final : public DeclaredForm, public Command {
public:
    /// @param options The options of the program.
    explicit ServeCommand(const OptionSet& options)
        : DeclaredForm("serve",
                          "serve --socket <path> [--device <bus>:<address>] [--firmware <existing folder>] [--child <parent pid>] [--log <level>]",
                          JsonUse::never, true, {&options.socket, &options.device, &options.firmware, &options.child, &options.log}, {&options.socket})
    {
    }

    /// @inheritdoc
    [[nodiscard]] int run(const Log& log, const Invocation& invocation) const override;

private:
    /// Binds a claimed device and serves it until the process is told to end.
    /// @param log Where failures are written.
    /// @param invocation What the command line asked for.
    /// @param bus The bus the devices are on.
    /// @param attached Tells which devices a hosted driver claims.
    /// @param claimed The devices to bind, the first being tried first.
    /// @return The status of the process.
    [[nodiscard]] int serve(const Log& log, const Invocation& invocation, const UsbBus& bus, const AttachedDevices& attached,
                            std::span<const UsbDevice> claimed) const;
};

}  // namespace qvn
