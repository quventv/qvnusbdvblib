// SPDX-License-Identifier: GPL-2.0-only
#include "supervised_run.hpp"

#include "exit_status.hpp"

#include <atomic>
#include <pthread.h>
#include <unistd.h>

namespace qvn {

sigset_t ProcessSignals::ending() noexcept
{
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    return signals;
}

void ProcessSignals::block() const
{
    const sigset_t signals = ending();
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
}

int ProcessSignals::wait()
{
    const sigset_t signals = ending();
    int received = 0;
    sigwait(&signals, &received);
    return received;
}

void ProcessSignals::end()
{
    ::kill(::getpid(), SIGTERM);
}

int SupervisedRun::run(const std::function<bool(const std::stop_token&)>& work, const std::function<void()>& started) const
{
    std::atomic<bool> ended_well = true;
    std::jthread working([&](const std::stop_token& stop) {
        ended_well = work(stop);
        // Wakes the waiting thread, which would otherwise wait for nothing.
        if (!stop.stop_requested()) {
            _waiter.end();
        }
    });
    const std::jthread supervising = _supervision([this] { _waiter.end(); });
    started();
    const int received = _waiter.wait();
    _log.write(LogLevel::info, "stopping on signal {}", received);
    // The work answers only once it has stopped.
    working.request_stop();
    working.join();
    return ended_well ? exit_status::ok : exit_status::failed;
}

}  // namespace qvn
