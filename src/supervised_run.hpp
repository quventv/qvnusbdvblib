// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Running work until the process is told to end, and the status the process ends with.

#pragma once

#include "log.hpp"

#include <csignal>
#include <functional>
#include <stop_token>
#include <thread>

namespace qvn {

/// Waits for the end of the process and wakes the wait.
class SignalWaiter {
public:
    virtual ~SignalWaiter() = default;

    /// Blocks until the process is told to end.
    /// @return The number of the signal that ended the wait.
    [[nodiscard]] virtual int wait() = 0;
    /// Ends the process as a signal would, which wakes the thread that waits.
    virtual void end() = 0;
};

/// Waits for the signals of the system that end a program, `SIGINT` and `SIGTERM`.
class ProcessSignals final : public SignalWaiter {
public:
    /// Blocks the signals for the calling thread and for every thread it starts afterwards, so that only the waiting one gets them.
    void block() const;
    /// @inheritdoc
    [[nodiscard]] int wait() override;
    /// @inheritdoc
    void end() override;

private:
    /// @return The signals that end the program.
    [[nodiscard]] static sigset_t ending() noexcept;
};

/// Runs work on its own thread beside a supervisor, and waits until one of three ends the process: a signal, the supervisor
/// or the work itself.
class SupervisedRun final {
public:
    /// Starts the thread that watches the supervisor; it takes the call that ends the process.
    using Supervision = std::function<std::jthread(std::function<void()> end)>;

    /// @param log Where the stop is written; it outlives the run.
    /// @param waiter How the end of the process is waited for and caused; it outlives the run.
    /// @param supervision Watches the supervisor, or does nothing where there is none.
    SupervisedRun(const Log& log, SignalWaiter& waiter, Supervision supervision) noexcept
        : _log(log), _waiter(waiter), _supervision(std::move(supervision))
    {
    }

    /// Runs the work and waits for the end of the process, then asks the work to stop and waits for it, so that a failure while
    /// it stops is the status of the process.
    /// @param work Takes the request to stop and answers whether it ended well; the run ends the process when it ends unasked.
    /// @param started Called once the work and the supervision are running.
    /// @return `exit_status::ok` when the work ended well, `exit_status::failed` when it did not.
    [[nodiscard]] int run(const std::function<bool(const std::stop_token&)>& work, const std::function<void()>& started) const;

private:
    /// Where the stop is written.
    const Log& _log;
    /// How the end of the process is waited for and caused.
    SignalWaiter& _waiter;
    /// Watches the supervisor.
    Supervision _supervision;
};

}  // namespace qvn
