// SPDX-License-Identifier: GPL-2.0-only
#include "refusal_line.hpp"

#include <string_view>

namespace qvn {

std::string RefusalLine::text(const CommandLineRefusal& refusal) const
{
    std::string line = "the command line was refused: ";
    line += code_of(refusal.kind);
    if (!refusal.option.empty()) {
        line += " ";
        line += refusal.option;
    }
    // A path names its owner, so it is never written.
    const bool quoted = refusal.kind == RefusalKind::unknown_command || (refusal.kind == RefusalKind::invalid_value && refusal.option != "--firmware" && refusal.option != "--socket");
    if (quoted && !refusal.text.empty()) {
        line += ": ";
        line += refusal.text;
    }
    return line;
}

}  // namespace qvn
