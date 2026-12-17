// SPDX-License-Identifier: GPL-2.0-only
#include "command_line.hpp"

#include <algorithm>
#include <charconv>
#include <system_error>
#include <utility>

namespace qvn {

std::string_view code_of(RefusalKind kind) noexcept
{
    switch (kind) {
    case RefusalKind::missing_command: return "command.missing";
    case RefusalKind::unknown_command: return "command.unknown";
    case RefusalKind::unknown_option: return "option.unknown";
    case RefusalKind::option_not_accepted: return "option.not_accepted";
    case RefusalKind::missing_value: return "option.missing_value";
    case RefusalKind::invalid_value: return "option.invalid_value";
    case RefusalKind::missing_required: return "option.missing_required";
    }
    std::unreachable();
}

bool SystemFolderCheck::holds(std::string_view path) const
{
    std::error_code unreadable;
    return std::filesystem::is_directory(std::filesystem::path(path), unreadable);
}

CommandLineRefusal Option::invalid(std::string_view value) const
{
    return {RefusalKind::invalid_value, std::string(name()), std::string(value)};
}

std::expected<void, CommandLineRefusal> LogOption::take(Invocation& invocation, std::string_view value) const
{
    const auto level = Log::parse(value);
    if (!level) { return std::unexpected(invalid(value)); }
    invocation.threshold = *level;
    return {};
}

std::expected<void, CommandLineRefusal> FirmwareOption::take(Invocation& invocation, std::string_view value) const
{
    if (!_folders.holds(value)) { return std::unexpected(invalid(value)); }
    invocation.firmware = std::string(value);
    return {};
}

std::expected<void, CommandLineRefusal> SocketOption::take(Invocation& invocation, std::string_view value) const
{
    if (value.empty()) { return std::unexpected(invalid(value)); }
    invocation.socket = std::filesystem::path(value);
    return {};
}

std::expected<void, CommandLineRefusal> DeviceOption::take(Invocation& invocation, std::string_view value) const
{
    const auto selector = DeviceSelector::parse(value);
    if (!selector) { return std::unexpected(invalid(value)); }
    invocation.device = selector;
    return {};
}

std::expected<void, CommandLineRefusal> ChildOption::take(Invocation& invocation, std::string_view value) const
{
    pid_t parent = 0;
    const auto read = std::from_chars(value.data(), value.data() + value.size(), parent);
    if (read.ec != std::errc{} || read.ptr != value.data() + value.size() || parent <= 0) { return std::unexpected(invalid(value)); }
    invocation.parent = parent;
    return {};
}

bool CommandLine::known(std::string_view option) const noexcept
{
    return option == "--json" ||
        std::ranges::any_of(_commands, [option](const CommandForm* command) {
            return std::ranges::any_of(command->options(), [option](const Option* each) { return each->name() == option; });
        });
}

std::expected<Invocation, CommandLineRefusal> CommandLine::parse(std::span<char* const> arguments) const
{
    if (arguments.size() < 2) { return std::unexpected(CommandLineRefusal{RefusalKind::missing_command, {}, {}}); }
    const std::string_view named = arguments[1];
    const auto chosen = std::ranges::find_if(_commands, [named](const CommandForm* command) { return command->name() == named; });
    if (chosen == _commands.end()) { return std::unexpected(CommandLineRefusal{RefusalKind::unknown_command, {}, std::string(named)}); }
    const CommandForm& command = **chosen;
    Invocation invocation;
    invocation.command = &command;
    std::vector<std::string_view> given;
    for (std::size_t index = 2; index < arguments.size(); ++index) {
        const std::string_view written = arguments[index];
        if (written == "--json" && command.json() != JsonUse::never) {
            invocation.json = true;
            given.push_back(written);
            continue;
        }
        if (index + 1 >= arguments.size()) {
            return std::unexpected(CommandLineRefusal{known(written) ? RefusalKind::missing_value : RefusalKind::unknown_option, std::string(written), {}});
        }
        const std::string_view value = arguments[++index];
        const auto taken = std::ranges::find_if(command.options(), [written](const Option* each) { return each->name() == written; });
        if (taken == command.options().end()) {
            return std::unexpected(CommandLineRefusal{known(written) ? RefusalKind::option_not_accepted : RefusalKind::unknown_option, std::string(written),
                                                      std::string(value)});
        }
        if (const auto result = (*taken)->take(invocation, value); !result) { return std::unexpected(result.error()); }
        given.push_back(written);
    }
    for (const Option* needed : command.required()) {
        if (std::ranges::find(given, needed->name()) == given.end()) {
            return std::unexpected(CommandLineRefusal{RefusalKind::missing_required, std::string(needed->name()), {}});
        }
    }
    if (command.json() == JsonUse::required && !invocation.json) {
        return std::unexpected(CommandLineRefusal{RefusalKind::missing_required, "--json", {}});
    }
    return invocation;
}

std::vector<std::string> CommandLine::usage_lines() const
{
    std::vector<std::string> lines;
    std::string_view lead = "usage:";
    for (const CommandForm* command : _commands) {
        lines.push_back(std::string(lead) + " qvnusbdvb " + std::string(command->usage()));
        lead = "      ";
    }
    lines.push_back(std::string(lead) + " qvnusbdvb --version");
    return lines;
}

}  // namespace qvn
