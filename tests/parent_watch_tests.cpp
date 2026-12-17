// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Tests of the watch that ends a served process with its supervisor.

#include "parent_watch.hpp"
#include "support/captured_error.hpp"
#include "support/check.hpp"

#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <semaphore>
#include <string>
#include <thread>

using namespace std::chrono_literals;
using qvn::testing::captured_error;
using qvn::testing::check;

namespace {

/// Writes from the information level up.
const qvn::Log log_of_info(qvn::LogLevel::info);

/// A child process that lives until it is let go.
class Supervisor final {
public:
    /// Starts the child.
    Supervisor()
    {
        int ends[2] = {-1, -1};
        if (::pipe(ends) != 0) {
            return;
        }
        _pid = ::fork();
        if (_pid == 0) {
            ::close(ends[1]);
            char byte = 0;
            // Returns when the parent closes its end.
            [[maybe_unused]] const auto read = ::read(ends[0], &byte, 1);
            ::_exit(0);
        }
        ::close(ends[0]);
        _release = ends[1];
    }
    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;
    /// Lets the child end.
    ~Supervisor() { end(); }

    /// @return The process identifier, or a value below one when the child could not be made.
    [[nodiscard]] pid_t pid() const noexcept { return _pid; }

    /// Lets the child end and reaps it.
    void end()
    {
        if (_release >= 0) {
            ::close(_release);
            _release = -1;
        }
        if (_pid > 0) {
            int status = 0;
            ::waitpid(_pid, &status, 0);
            _pid = -1;
        }
    }

private:
    /// The process identifier of the child.
    pid_t _pid = -1;
    /// The end of the pipe whose closing lets the child end.
    int _release = -1;
};

void a_supervisor_that_ends_ends_this_process()
{
    Supervisor supervisor;
    check(supervisor.pid() > 0, "a supervisor");
    std::binary_semaphore ended(0);
    const std::jthread watching = qvn::watch_parent(log_of_info, supervisor.pid(), [&] { ended.release(); });
    check(!ended.try_acquire_for(300ms), "a living supervisor to end nothing");
    supervisor.end();
    check(ended.try_acquire_for(5s), "the end of the supervisor to end this process");
}

void a_supervisor_already_ended_is_named_so()
{
    Supervisor supervisor;
    const pid_t gone = supervisor.pid();
    check(gone > 0, "a supervisor");
    supervisor.end();
    std::binary_semaphore ended(0);
    const std::string written = captured_error([&] {
        const std::jthread watching = qvn::watch_parent(log_of_info, gone, [&] { ended.release(); });
        check(ended.try_acquire_for(5s), "a supervisor already gone to end this process");
    });
    check(written.find("info: the supervising process has already ended") != std::string::npos,
        "the supervisor to be said to have ended, got " + written);
}

void a_watch_that_cannot_be_set_is_an_error()
{
    Supervisor supervisor;
    check(supervisor.pid() > 0, "a supervisor");
    rlimit before{};
    check(::getrlimit(RLIMIT_NOFILE, &before) == 0, "the descriptor limit");
    std::binary_semaphore ended(0);
    const std::string written = captured_error([&] {
        // With no descriptor allowed, the watch cannot be made.
        const rlimit none{0, before.rlim_max};
        check(::setrlimit(RLIMIT_NOFILE, &none) == 0, "no descriptor allowed");
        const std::jthread watching = qvn::watch_parent(log_of_info, supervisor.pid(), [&] { ended.release(); });
        const bool ends = ended.try_acquire_for(5s);
        check(::setrlimit(RLIMIT_NOFILE, &before) == 0, "the limit restored");
        check(ends, "a supervisor that cannot be watched to end this process");
    });
    check(written.find("error: the supervising process cannot be watched, so this one ends: ") != std::string::npos,
        "the watch that cannot be set to be written as an error with its cause, got " + written);
}

/// How many times the broken wait was called.
std::atomic<int> broken_waits = 0;

/// A wait that is interrupted once, then broken, as a failing kernel call.
/// @return Minus one, with the error set.
int interrupted_then_broken(int, const struct kevent*, int, struct kevent*, int, const struct timespec*)
{
    errno = broken_waits++ == 0 ? EINTR : EBADF;
    return -1;
}

void a_wait_that_fails_ends_this_process()
{
    Supervisor supervisor;
    check(supervisor.pid() > 0, "a supervisor");
    broken_waits = 0;
    std::binary_semaphore ended(0);
    const std::string written = captured_error([&] {
        const std::jthread watching = qvn::watch_parent(log_of_info, supervisor.pid(), [&] { ended.release(); }, &interrupted_then_broken);
        check(ended.try_acquire_for(5s), "a watch that cannot wait to end this process");
    });
    check(broken_waits == 2, "an interrupted wait to be taken again, and a failed one not");
    check(written.find("error: the wait for the supervising process failed, so this one ends: ") != std::string::npos,
        "the failed wait to be written as an error with its cause, got " + written);
}

void a_stopped_watch_ends_nothing()
{
    Supervisor supervisor;
    check(supervisor.pid() > 0, "a supervisor");
    std::atomic<int> ends = 0;
    {
        const std::jthread watching = qvn::watch_parent(log_of_info, supervisor.pid(), [&] { ++ends; });
    }
    supervisor.end();
    check(ends == 0, "a watch asked to stop to end nothing");
    check(!qvn::watch_parent(log_of_info, 0, [&] { ++ends; }).joinable() && ends == 0, "no supervisor to start no watch");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"a_supervisor_that_ends_ends_this_process", a_supervisor_that_ends_ends_this_process},
        {"a_supervisor_already_ended_is_named_so", a_supervisor_already_ended_is_named_so},
        {"a_watch_that_cannot_be_set_is_an_error", a_watch_that_cannot_be_set_is_an_error},
        {"a_wait_that_fails_ends_this_process", a_wait_that_fails_ends_this_process},
        {"a_stopped_watch_ends_nothing", a_stopped_watch_ends_nothing},
    });
}
