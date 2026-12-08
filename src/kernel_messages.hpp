// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// What the hosted drivers print, written to the log of the program.

#pragma once

#include "log.hpp"

namespace qvn {

/// Sets the lowest level of driver message written; warnings and errors until then.
/// @param threshold The level.
void set_kernel_log_threshold(LogLevel threshold);

}  // namespace qvn
