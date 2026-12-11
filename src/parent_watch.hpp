// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Ending a served process with the process that supervises it.

#pragma once

#include "log.hpp"

#include <functional>
#include <thread>
#include <unistd.h>

namespace qvn {

/// Watches the supervisor of this process, so that no driver outlives it holding the device.
/// @param log Where the watch writes why it ends this process; it outlives the watching thread.
/// @param parent The supervisor, or zero for none.
/// @param end Ends this process; called once from the watching thread when the supervisor has ended, or when it cannot be
/// watched, and never after the thread is asked to stop.
/// @return The watching thread, which does nothing without a supervisor.
[[nodiscard]] std::jthread watch_parent(const Log& log, pid_t parent, std::function<void()> end);

}  // namespace qvn
