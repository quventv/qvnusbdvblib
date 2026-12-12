// SPDX-License-Identifier: GPL-2.0-only
#include "parent_watch.hpp"

#include <cerrno>
#include <ctime>
#include <system_error>
#include <utility>

#include <sys/event.h>

namespace {

/// How long the watch waits for the supervisor to end before it looks at the request to stop.
constexpr timespec watch_patience{.tv_sec = 0, .tv_nsec = 200'000'000};

}  // namespace

std::jthread qvn::watch_parent(const Log& log, pid_t parent, std::function<void()> end, KernelWait wait)
{
    if (parent == 0) {
        return {};
    }
    return std::jthread([&log, parent, end = std::move(end), wait](const std::stop_token& stop) {
        const int queue = ::kqueue();
        struct kevent watch{};
        EV_SET(&watch, static_cast<uintptr_t>(parent), EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
        bool ended = false;
        if (queue < 0 || ::kevent(queue, &watch, 1, nullptr, 0, nullptr) < 0) {
            const int error = errno;
            ended = true;
            if (error == ESRCH) {
                log.write(LogLevel::info, "the supervising process has already ended");
            }
            else {
                log.write(LogLevel::error, "the supervising process cannot be watched, so this one ends: {}",
                    std::system_category().message(error));
            }
        }
        while (!ended && !stop.stop_requested()) {
            struct kevent event{};
            const int seen = wait(queue, nullptr, 0, &event, 1, &watch_patience);
            const int error = errno;
            // A wait that fails would only spin.
            const bool failed = seen < 0 && error != EINTR;
            if (failed) {
                log.write(LogLevel::error, "the wait for the supervising process failed, so this one ends: {}",
                    std::system_category().message(error));
            }
            ended = seen > 0 || failed;
        }
        if (queue >= 0) {
            ::close(queue);
        }
        if (ended && !stop.stop_requested()) {
            end();
        }
    });
}
