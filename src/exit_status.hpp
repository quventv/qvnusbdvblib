// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The statuses the program ends with.

#pragma once

namespace qvn {

/// The statuses of the program: what the programs that start it read.
namespace exit_status {
/// The command did what it was asked.
inline constexpr int ok = 0;
/// The command line was refused, or USB or the socket failed.
inline constexpr int failed = 2;
/// No claimed device is attached.
inline constexpr int no_device = 4;
/// The claimed device cannot be used.
inline constexpr int unusable_device = 5;
}  // namespace exit_status

}  // namespace qvn
