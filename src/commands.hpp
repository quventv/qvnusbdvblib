// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The commands of the program, built once.

#pragma once

#include "command.hpp"
#include "devices_command.hpp"
#include "probe_command.hpp"
#include "serve_command.hpp"
#include "watch_command.hpp"

#include <array>
#include <span>

namespace qvn {

/// The four commands of the program with the options they list, in the order the usage gives them.
class Commands final {
public:
    /// Builds the commands and the options they list.
    Commands() = default;
    Commands(const Commands&) = delete;
    Commands& operator=(const Commands&) = delete;

    /// @return The commands as the command line reads them; they outlive no longer than this object.
    [[nodiscard]] std::span<const CommandForm* const> forms() const noexcept { return _forms; }

    /// Runs the command an invocation names.
    /// @param log Where failures are written.
    /// @param invocation What the command line asked for.
    /// @return The status of the process.
    [[nodiscard]] int run(const Log& log, const Invocation& invocation) const;

private:
    /// How a folder is told from anything else.
    SystemFolderCheck _folders;
    /// The options of the program.
    OptionSet _options{_folders};
    /// The `probe` command.
    ProbeCommand _probe{_options};
    /// The `devices` command.
    DevicesCommand _devices{_options};
    /// The `serve` command.
    ServeCommand _serve{_options};
    /// The `watch` command.
    WatchCommand _watch{_options};
    /// The commands as the command line reads them.
    std::array<const CommandForm*, 4> _forms{&_probe, &_devices, &_serve, &_watch};
    /// The commands as they run, in the order of the forms.
    std::array<const Command*, 4> _commands{&_probe, &_devices, &_serve, &_watch};
};

}  // namespace qvn
