// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The time a system call may wait, as it takes it.

#pragma once

#include <chrono>
#include <sys/time.h>
#include <sys/types.h>

namespace qvn {

/// A wait as the seconds and the microseconds a system call takes apart.
class WaitLimit final {
public:
    /// @param wait The longest wait, not negative.
    constexpr explicit WaitLimit(std::chrono::microseconds wait) noexcept : _wait(wait) {}

    /// @return The wait as whole seconds and the microseconds left, fewer than a million.
    [[nodiscard]] timeval as_timeval() const noexcept
    {
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(_wait);
        return {.tv_sec = static_cast<time_t>(seconds.count()), .tv_usec = static_cast<suseconds_t>((_wait - seconds).count())};
    }

private:
    /// The longest wait.
    std::chrono::microseconds _wait;
};

}  // namespace qvn
