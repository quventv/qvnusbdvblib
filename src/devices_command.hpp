// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `devices`: lists the devices the hosted drivers could claim.

#pragma once

#include "command.hpp"

namespace qvn {

/// Writes one line for each device the hosted drivers list, then how many there are.
class DevicesCommand final : public DeclaredForm, public Command {
public:
    /// @param options The options of the program.
    explicit DevicesCommand(const OptionSet& options) : DeclaredForm("devices", "devices [--log <level>]", JsonUse::never, false, {&options.log}, {}) {}

    /// @inheritdoc
    [[nodiscard]] int run(const Log& log, const Invocation& invocation) const override;
};

}  // namespace qvn
