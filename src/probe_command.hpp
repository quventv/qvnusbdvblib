// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `probe`: says which attached devices the hosted drivers claim.

#pragma once

#include "command.hpp"

namespace qvn {

/// Writes the attached devices a hosted driver claims, as lines or as one line of JSON.
class ProbeCommand final : public DeclaredForm, public Command {
public:
    /// @param options The options of the program.
    explicit ProbeCommand(const OptionSet& options)
        : DeclaredForm("probe", "probe [--json] [--firmware <existing folder>] [--log trace|debug|info|warn|error]", JsonUse::optional, false,
                          {&options.firmware, &options.log}, {})
    {
    }

    /// @inheritdoc
    [[nodiscard]] int run(const Log& log, const Invocation& invocation) const override;
};

}  // namespace qvn
