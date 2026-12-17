// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Running work in this process until a signal, the supervisor or the work itself ends it.

#pragma once

#include "log.hpp"
#include "parent_watch.hpp"
#include "supervised_run.hpp"

#include <functional>
#include <stop_token>
#include <sys/types.h>
#include <utility>

namespace qvn {

/// Runs work under the signals of the system and the supervisor of the process.
class ProcessRun final {
public:
    /// @param log Where the stop is written.
    /// @param parent The supervisor, or zero for none.
    /// @param work Takes the request to stop and answers whether it ended well.
    /// @param started Called once the work and the supervision are running.
    /// @return The status of the process.
    [[nodiscard]] int run(const Log& log, pid_t parent, const std::function<bool(const std::stop_token&)>& work,
                          const std::function<void()>& started) const
    {
        ProcessSignals signals;
        const SupervisedRun supervised(log, signals, [&](std::function<void()> end) { return watch_parent(log, parent, std::move(end)); });
        return supervised.run(work, started);
    }
};

}  // namespace qvn
