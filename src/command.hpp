// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// What a command of the program does once its command line is accepted.

#pragma once

#include "command_line.hpp"
#include "log.hpp"

namespace qvn {

/// A command that runs once its command line is accepted.
class Command {
public:
    virtual ~Command() = default;

    /// Runs the command.
    /// @param log Where failures are written.
    /// @param invocation What the command line asked for.
    /// @return The status of the process, one of `exit_status`.
    [[nodiscard]] virtual int run(const Log& log, const Invocation& invocation) const = 0;
};

/// The options of the program, one of each, which the commands list by address.
class OptionSet final {
public:
    /// @param folders How the firmware folder is checked; it outlives the set.
    explicit OptionSet(const FolderCheck& folders) noexcept : firmware(folders) {}

    /// The `--log` option.
    LogOption log;
    /// The `--firmware` option.
    FirmwareOption firmware;
    /// The `--socket` option.
    SocketOption socket;
    /// The `--device` option.
    DeviceOption device;
    /// The `--child` option.
    ChildOption child;
};

}  // namespace qvn
