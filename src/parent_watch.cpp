// SPDX-License-Identifier: GPL-2.0-only
#include "parent_watch.hpp"

#include <cerrno>
#include <ctime>
#include <system_error>
#include <utility>

#include <sys/event.h>

std::jthread qvn::watch_parent(const Log& log, pid_t parent, std::function<void()> end)
{
    if (parent == 0) {
        return {};
    }
    return std::jthread([&log, parent, end = std::move(end)](const std::stop_token& stop) {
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
        const timespec patience{.tv_sec = 0, .tv_nsec = 200'000'000};
        while (!ended && !stop.stop_requested()) {
            struct kevent event{};
            ended = ::kevent(queue, nullptr, 0, &event, 1, &patience) > 0;
        }
        if (queue >= 0) {
            ::close(queue);
        }
        if (ended && !stop.stop_requested()) {
            end();
        }
    });
}
