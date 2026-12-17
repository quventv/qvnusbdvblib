// SPDX-License-Identifier: GPL-2.0-only
#include "commands.hpp"

#include "exit_status.hpp"

#include <algorithm>

namespace qvn {

int Commands::run(const Log& log, const Invocation& invocation) const
{
    const auto named = std::ranges::find_if(_commands, [&](const Command* command) { return command == invocation.command; });
    if (named == _commands.end()) {
        log.write(LogLevel::error, "the invocation names no command of the program");
        return exit_status::failed;
    }
    return (*named)->run(log, invocation);
}

}  // namespace qvn
