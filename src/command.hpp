// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A command of the program: what it declares for its command line, and what it does.

#pragma once

#include "command_line.hpp"
#include "log.hpp"

#include <string_view>
#include <utility>
#include <vector>

namespace qvn {

/// A command that runs once its command line is accepted.
class Command : public CommandForm {
public:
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

    LogOption log;
    FirmwareOption firmware;
    SocketOption socket;
    DeviceOption device;
    ChildOption child;
};

/// A command that holds its declarations as given.
class DeclaredCommand : public Command {
public:
    /// @param name The name the command is given by.
    /// @param usage The line that describes the command, after the program name.
    /// @param json Whether the command takes `--json`.
    /// @param supervised Whether the command runs until told to end.
    /// @param options The options it takes; each outlives the command.
    /// @param required The options among them that must be given.
    DeclaredCommand(std::string_view name, std::string_view usage, JsonUse json, bool supervised, std::vector<const Option*> options,
                    std::vector<const Option*> required)
        : _name(name), _usage(usage), _json(json), _supervised(supervised), _options(std::move(options)), _required(std::move(required))
    {
    }
    DeclaredCommand(const DeclaredCommand&) = delete;
    DeclaredCommand& operator=(const DeclaredCommand&) = delete;

    [[nodiscard]] std::string_view name() const noexcept override { return _name; }
    [[nodiscard]] std::string_view usage() const noexcept override { return _usage; }
    [[nodiscard]] JsonUse json() const noexcept override { return _json; }
    [[nodiscard]] bool supervised() const noexcept override { return _supervised; }
    [[nodiscard]] std::span<const Option* const> options() const noexcept override { return _options; }
    [[nodiscard]] std::span<const Option* const> required() const noexcept override { return _required; }

private:
    std::string_view _name;
    std::string_view _usage;
    JsonUse _json;
    bool _supervised;
    std::vector<const Option*> _options;
    std::vector<const Option*> _required;
};

}  // namespace qvn
