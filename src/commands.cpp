// SPDX-License-Identifier: GPL-2.0-only
#include "commands.hpp"

#include "exit_status.hpp"

#include <algorithm>
#include <cstddef>

namespace qvn {

int Commands::run(const Log& log, const Invocation& invocation) const
{
    const auto named = std::ranges::find(_forms, invocation.command);
    if (named == _forms.end()) {
        log.write(LogLevel::error, "the invocation names no command of the program");
        return exit_status::failed;
    }
    return _commands[static_cast<std::size_t>(named - _forms.begin())]->run(log, invocation);
}

}  // namespace qvn
