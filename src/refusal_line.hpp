// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The words a refused command line is written in, for the log.

#pragma once

#include "command_line.hpp"

#include <string>

namespace qvn {

/// Words a refusal for the log: its code and its option, and what was written for it where that names no path.
class RefusalLine final {
public:
    /// @param refusal Why the command line was refused.
    /// @return The line; a value given to `--firmware` or `--socket`, which is a path, is never in it.
    [[nodiscard]] std::string text(const CommandLineRefusal& refusal) const;
};

}  // namespace qvn
