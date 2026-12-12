// SPDX-License-Identifier: GPL-2.0-only
#include "kernel_messages.hpp"

#include <qvnusbdvb/kernel.h>

#include <mutex>
#include <string_view>

namespace {

// Never destroyed: driver threads may write during exit.
std::mutex& kernel_lock = *new std::mutex;
qvn::Log& kernel_log = *new qvn::Log(qvn::LogLevel::warn);

/// @return The level of a message from the word it opens with; a message naming none informs.
qvn::LogLevel level_of(std::string_view line)
{
    // A driver error is often transient, so it warns.
    if (line.starts_with("ERR:") || line.starts_with("WARN:")) {
        return qvn::LogLevel::warn;
    }
    return line.starts_with("DBG:") ? qvn::LogLevel::debug : qvn::LogLevel::info;
}

}  // namespace

void qvn::set_kernel_log_threshold(LogLevel threshold)
{
    const std::lock_guard lock(kernel_lock);
    kernel_log = Log(threshold);
}

extern "C" void qvn_kernel_message(const char* line)
{
    std::string_view message(line);
    while (message.ends_with('\n')) {
        message.remove_suffix(1);
    }
    if (message.empty()) {
        return;
    }
    const std::lock_guard lock(kernel_lock);
    kernel_log.write(level_of(message), "driver: {}", message);
}
