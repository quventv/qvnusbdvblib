// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Running work until the process ends, and the status that follows. One case per argument; no signal reaches the process
/// except in the case that is about them.

#include "exit_status.hpp"
#include "supervised_run.hpp"
#include "support/check.hpp"

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

using qvn::testing::check;
using qvn::testing::eventually;
using qvn::testing::require;

namespace {

/// A wait that ends when the case says so, or when the run ends the process.
class ScriptedWaiter final : public qvn::SignalWaiter {
public:
    /// @inheritdoc
    [[nodiscard]] int wait() override
    {
        std::unique_lock lock(_mutex);
        _woken.wait(lock, [this] { return _signal != 0; });
        return _signal;
    }
    /// @inheritdoc
    void end() override
    {
        ++_ended;
        deliver(SIGTERM);
    }
    /// Ends the wait as a signal would.
    /// @param signal The signal.
    void deliver(int signal)
    {
        {
            const std::scoped_lock lock(_mutex);
            if (_signal == 0) { _signal = signal; }
        }
        _woken.notify_all();
    }
    /// @return How many times the run ended the process.
    [[nodiscard]] int ended() const noexcept { return _ended; }

private:
    /// Guards the signal.
    std::mutex _mutex;
    /// Signalled when the wait may end.
    std::condition_variable _woken;
    /// The signal that ended the wait, or zero.
    int _signal = 0;
    /// How many times the run ended the process.
    std::atomic<int> _ended = 0;
};

/// What the case holds while the run is under way on its own thread.
struct Running {
    /// Whether the work was asked to stop and has.
    std::atomic<bool> stopped = false;
    /// Whether the work has begun.
    std::atomic<bool> started = false;
};

/// @return A supervision that watches nothing.
qvn::SupervisedRun::Supervision nobody()
{
    return [](std::function<void()>) { return std::jthread(); };
}

void work_that_ends_well_by_itself_ends_the_process_with_ok()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    const qvn::SupervisedRun run(log, waiter, nobody());
    const int status = run.run([](const std::stop_token&) { return true; }, [] {});
    check(status == qvn::exit_status::ok, "the status is ok");
    check(waiter.ended() == 1, "the run ended the process once");
}

void work_that_fails_by_itself_ends_the_process_with_failed()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    const qvn::SupervisedRun run(log, waiter, nobody());
    const int status = run.run([](const std::stop_token&) { return false; }, [] {});
    check(status == qvn::exit_status::failed, "the status is failed");
    check(waiter.ended() == 1, "the run ended the process once");
}

void a_signal_stops_the_work_and_the_status_is_what_it_answers()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    Running running;
    const qvn::SupervisedRun run(log, waiter, nobody());
    std::jthread caller([&] {
        const int status = run.run(
            [&](const std::stop_token& stop) {
                running.started = true;
                while (!stop.stop_requested()) { std::this_thread::yield(); }
                running.stopped = true;
                return true;
            },
            [] {});
        check(status == qvn::exit_status::ok, "the status is ok");
    });
    require(eventually([&] { return running.started.load(); }), "the work runs");
    check(!running.stopped, "the work is not stopped before a signal");
    waiter.deliver(SIGINT);
    caller.join();
    check(running.stopped, "the work was asked to stop");
    check(waiter.ended() == 0, "a work that stops when asked does not end the process itself");
}

void a_failure_while_the_work_stops_is_the_status_of_the_process()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    Running running;
    const qvn::SupervisedRun run(log, waiter, nobody());
    std::jthread caller([&] {
        const int status = run.run(
            [&](const std::stop_token& stop) {
                running.started = true;
                while (!stop.stop_requested()) { std::this_thread::yield(); }
                return false;
            },
            [] {});
        check(status == qvn::exit_status::failed, "the failure of the stop is the status");
    });
    require(eventually([&] { return running.started.load(); }), "the work runs");
    waiter.deliver(SIGTERM);
}

void the_start_is_announced_after_the_supervision_runs()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    std::atomic<bool> supervised = false;
    bool supervised_at_start = false;
    const qvn::SupervisedRun run(log, waiter, [&](std::function<void()>) {
        supervised = true;
        return std::jthread();
    });
    const int status = run.run([](const std::stop_token&) { return true; }, [&] { supervised_at_start = supervised; });
    check(status == qvn::exit_status::ok, "the status is ok");
    check(supervised_at_start, "the supervision was running when the start was announced");
}

void a_supervisor_that_ends_ends_the_process_and_the_work_is_stopped()
{
    const qvn::Log log(qvn::LogLevel::error);
    ScriptedWaiter waiter;
    Running running;
    const qvn::SupervisedRun run(log, waiter, [](std::function<void()> end) {
        return std::jthread([end = std::move(end)] { end(); });
    });
    const int status = run.run(
        [&](const std::stop_token& stop) {
            running.started = true;
            while (!stop.stop_requested()) { std::this_thread::yield(); }
            running.stopped = true;
            return true;
        },
        [] {});
    check(status == qvn::exit_status::ok, "the status is ok");
    check(running.stopped, "the work was asked to stop when the supervisor ended");
}

void the_process_signals_wake_on_the_end_the_run_causes()
{
    qvn::ProcessSignals signals;
    signals.block();
    signals.end();
    check(signals.wait() == SIGTERM, "the end is the termination signal");
    ::raise(SIGINT);
    check(signals.wait() == SIGINT, "an interrupt ends the wait too");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"work_that_ends_well_by_itself_ends_the_process_with_ok", work_that_ends_well_by_itself_ends_the_process_with_ok},
        {"work_that_fails_by_itself_ends_the_process_with_failed", work_that_fails_by_itself_ends_the_process_with_failed},
        {"a_signal_stops_the_work_and_the_status_is_what_it_answers", a_signal_stops_the_work_and_the_status_is_what_it_answers},
        {"a_failure_while_the_work_stops_is_the_status_of_the_process", a_failure_while_the_work_stops_is_the_status_of_the_process},
        {"the_start_is_announced_after_the_supervision_runs", the_start_is_announced_after_the_supervision_runs},
        {"a_supervisor_that_ends_ends_the_process_and_the_work_is_stopped", a_supervisor_that_ends_ends_the_process_and_the_work_is_stopped},
        {"the_process_signals_wake_on_the_end_the_run_causes", the_process_signals_wake_on_the_end_the_run_causes},
    });
}
