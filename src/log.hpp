// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Levelled messages on standard error.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>

namespace qvn {

/// How much a message matters.
enum class LogLevel {
    /// What the program does step by step.
    trace,
    /// Detail for whoever looks into a fault.
    debug,
    /// What the program does, once.
    info,
    /// A fault the program goes on after.
    warn,
    /// A fault the program cannot go on after.
    error,
};

/// Lets one line through a few times in a window and counts the rest, so that a fault that repeats fills no log.
class RepeatLimit final {
public:
    /// The most times one line is let through in a window.
    static constexpr int repeats = 5;
    /// How many distinct lines are kept before the ended windows are forgotten.
    static constexpr std::size_t kept_lines = 256;
    /// How many windows a held count outlives its own, so that a fault that comes back is still counted.
    static constexpr int held_windows = 10;
    /// The most lines a window lets in for the first time; the ones past it are counted apart and not kept.
    static constexpr std::size_t new_lines = 1024;

    /// Tells the time; the clock of the system unless a case sets its own.
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    /// @param window How long a line is counted before it may be written again.
    /// @param clock Tells the time.
    explicit RepeatLimit(std::chrono::steady_clock::duration window, Clock clock = [] { return std::chrono::steady_clock::now(); }) :
        _window(window), _clock(std::move(clock))
    {
    }

    /// Counts one line.
    /// @param line The whole line, its level included.
    /// @return Nothing when the line is held back; otherwise how many times it was held back in its previous window.
    [[nodiscard]] std::optional<std::size_t> admit(const std::string& line)
    {
        const std::lock_guard lock(_lock);
        const auto now = _clock();
        if (now - _opened >= _window) {
            _opened = now;
            _fresh = 0;
        }
        // Ended windows go; a held count outlives them.
        if (_seen.size() > kept_lines) {
            std::erase_if(_seen, [&](const auto& entry) {
                const auto age = now - entry.second.start;
                return age >= _window * held_windows || (age >= _window && entry.second.held == 0);
            });
        }
        auto found = _seen.find(line);
        const bool added = found == _seen.end();
        if (added) {
            if (_fresh >= new_lines) {
                ++_refused;
                return std::nullopt;
            }
            ++_fresh;
            found = _seen.emplace(line, Count{now, 0, 0}).first;
        }
        Count& count = found->second;
        std::size_t held_before = 0;
        if (!added && now - count.start >= _window) {
            held_before = std::exchange(count.held, 0);
            count.start = now;
            count.written = 0;
        }
        if (count.written >= repeats) {
            ++count.held;
            return std::nullopt;
        }
        ++count.written;
        return held_before;
    }

    /// @return How many lines past the limit of a window were held back since the last call.
    [[nodiscard]] std::size_t take_refused()
    {
        const std::lock_guard lock(_lock);
        return std::exchange(_refused, 0);
    }

private:
    /// What one line has done in its window.
    struct Count {
        /// When the window of the line began.
        std::chrono::steady_clock::time_point start;
        /// How many times the line was let through in its window.
        int written;
        /// How many times the line was held back in its window.
        std::size_t held;
    };

    /// How long a line is counted before it may be written again.
    std::chrono::steady_clock::duration _window;
    /// Tells the time.
    Clock _clock;
    /// Guards the counts.
    std::mutex _lock;
    /// What each line has done in its window.
    std::map<std::string, Count> _seen;
    /// When the current window of new lines began.
    std::chrono::steady_clock::time_point _opened{};
    /// How many lines were let in for the first time in the current window.
    std::size_t _fresh = 0;
    /// How many lines past the limit were held back since the last call.
    std::size_t _refused = 0;
};

/// Writes the messages at or above a threshold to standard error; a warning or an error at most five times a window.
class Log final {
public:
    /// @param threshold The lowest level written.
    /// @param window How long one warning or error is written at most five times; a copy of the log shares the count.
    explicit Log(LogLevel threshold, std::chrono::steady_clock::duration window = std::chrono::minutes(1)) :
        _threshold(threshold), _limit(std::make_shared<RepeatLimit>(window))
    {
    }

    /// @param threshold The lowest level written.
    /// @param limit Counts the warnings and errors; a case gives one with its own clock.
    Log(LogLevel threshold, std::shared_ptr<RepeatLimit> limit) noexcept : _threshold(threshold), _limit(std::move(limit)) {}

    /// @param name One of trace, debug, info, warn and error.
    /// @return The level of that name, or nothing when there is none.
    [[nodiscard]] static std::optional<LogLevel> parse(std::string_view name) noexcept
    {
        for (const LogLevel level : {LogLevel::trace, LogLevel::debug, LogLevel::info, LogLevel::warn, LogLevel::error}) {
            if (name == label(level)) {
                return level;
            }
        }
        return std::nullopt;
    }

    /// Writes one message when its level reaches the threshold. A warning or an error written five times in a window is
    /// held back until the window ends; the next time it is written, the count of what was held back follows it.
    /// @param level The level of the message.
    /// @param format The format of the message.
    /// @param arguments The values the format reads.
    template <class... Arguments>
    void write(LogLevel level, std::format_string<Arguments...> format, Arguments&&... arguments) const
    {
        if (level < _threshold) {
            return;
        }
        const std::string line = std::format("{}: {}", label(level), std::format(format, std::forward<Arguments>(arguments)...));
        if (level < LogLevel::warn) {
            std::println(stderr, "{}", line);
            return;
        }
        const std::optional<std::size_t> held = _limit->admit(line);
        if (!held) {
            return;
        }
        if (const std::size_t refused = _limit->take_refused(); refused != 0) {
            std::println(stderr, "warn: {} other lines were held back past the limit of a window", refused);
        }
        if (*held == 0) {
            std::println(stderr, "{}", line);
        }
        else {
            std::println(stderr, "{} ({} more held back in the last window)", line, *held);
        }
    }

private:
    /// @return The name of a level, as written and as parsed.
    [[nodiscard]] static constexpr std::string_view label(LogLevel level) noexcept
    {
        switch (level) {
        case LogLevel::trace: return "trace";
        case LogLevel::debug: return "debug";
        case LogLevel::info: return "info";
        case LogLevel::warn: return "warn";
        case LogLevel::error: return "error";
        }
        std::unreachable();
    }

    /// The lowest level written.
    LogLevel _threshold;
    /// Counts the warnings and errors.
    std::shared_ptr<RepeatLimit> _limit;
};

}  // namespace qvn
