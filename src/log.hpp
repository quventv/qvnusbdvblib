// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Levelled messages on standard error.

#pragma once

#include <cstdio>
#include <format>
#include <optional>
#include <print>
#include <string_view>
#include <utility>

namespace qvn {

/// How much a message matters.
enum class LogLevel { trace, debug, info, warn, error };

/// Writes the messages at or above a threshold to standard error.
class Log final {
public:
    /// @param threshold The lowest level written.
    explicit Log(LogLevel threshold) noexcept : _threshold(threshold) {}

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

    /// Writes one message when its level reaches the threshold.
    /// @param level The level of the message.
    /// @param format The format of the message.
    /// @param arguments The values the format reads.
    template <class... Arguments>
    void write(LogLevel level, std::format_string<Arguments...> format, Arguments&&... arguments) const
    {
        if (level >= _threshold) {
            std::println(stderr, "{}: {}", label(level), std::format(format, std::forward<Arguments>(arguments)...));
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

    LogLevel _threshold;
};

}  // namespace qvn
