// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// Reading the command line of the program: each command with the options it takes and the ones it refuses. One case per argument.

#include "command_line.hpp"
#include "support/check.hpp"

#include <sys/types.h>

#include <array>
#include <expected>
#include <initializer_list>
#include <limits>
#include <set>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using qvn::CommandForm;
using qvn::CommandLine;
using qvn::CommandLineRefusal;
using qvn::DeclaredForm;
using qvn::Invocation;
using qvn::JsonUse;
using qvn::RefusalKind;
using qvn::testing::check;
using qvn::testing::require;

namespace {

/// Says that a path is a folder when the case says so, and never asks the disk.
class ScriptedFolders final : public qvn::FolderCheck {
public:
    /// @param folders What every path is said to be.
    explicit ScriptedFolders(bool folders) noexcept : _folders(folders) {}
    /// @inheritdoc
    [[nodiscard]] bool holds(std::string_view) const override { return _folders; }

private:
    /// Whether every path is a folder.
    bool _folders;
};

/// The arguments of a program as `main` receives them: the program name, then the words.
class Arguments final {
public:
    /// @param words The words after the program name.
    Arguments(std::initializer_list<std::string_view> words)
    {
        _texts.emplace_back("qvnusbdvb");
        for (const std::string_view word : words) { _texts.emplace_back(word); }
        for (std::string& text : _texts) { _pointers.push_back(text.data()); }
    }
    /// @return The arguments as the program receives them.
    [[nodiscard]] std::span<char* const> span() noexcept { return _pointers; }

private:
    /// The text of each argument.
    std::vector<std::string> _texts;
    /// A pointer to each text.
    std::vector<char*> _pointers;
};

/// The four commands with the options the program gives them, over a folder check the case scripts.
class Program final {
public:
    /// @param folders Whether every path is a folder.
    explicit Program(bool folders = true)
        : _folders(folders),
          _firmware(_folders),
          _probe("probe", "probe [--json] [--firmware <existing folder>] [--log trace|debug|info|warn|error]", JsonUse::optional, false,
                 {&_firmware, &_log}, {}),
          _devices("devices", "devices [--log <level>]", JsonUse::never, false, {&_log}, {}),
          _serve("serve", "serve --socket <path> [--device <bus>:<address>] [--firmware <existing folder>] [--child <parent pid>] [--log <level>]",
                 JsonUse::never, true, {&_socket, &_device, &_firmware, &_child, &_log}, {&_socket}),
          _watch("watch", "watch --json [--child <parent pid>] [--log <level>]", JsonUse::required, true, {&_child, &_log}, {}),
          _commands{&_probe, &_devices, &_serve, &_watch},
          _line(_commands)
    {
    }
    /// @param arguments The words of the command line.
    /// @return What the command line asks for, or why it is refused.
    [[nodiscard]] std::expected<Invocation, CommandLineRefusal> read(Arguments&& arguments) const { return _line.parse(arguments.span()); }
    /// @return The command line.
    [[nodiscard]] const CommandLine& line() const noexcept { return _line; }
    /// @return The form of `serve`.
    [[nodiscard]] const CommandForm& serve() const noexcept { return _serve; }
    /// @return The form of `probe`.
    [[nodiscard]] const CommandForm& probe() const noexcept { return _probe; }

private:
    /// How a path is told from a folder.
    ScriptedFolders _folders;
    /// The `--log` option.
    qvn::LogOption _log;
    /// The `--firmware` option.
    qvn::FirmwareOption _firmware;
    /// The `--socket` option.
    qvn::SocketOption _socket;
    /// The `--device` option.
    qvn::DeviceOption _device;
    /// The `--child` option.
    qvn::ChildOption _child;
    /// The form of `probe`.
    DeclaredForm _probe;
    /// The form of `devices`.
    DeclaredForm _devices;
    /// The form of `serve`.
    DeclaredForm _serve;
    /// The form of `watch`.
    DeclaredForm _watch;
    /// The forms as the command line reads them.
    std::array<const CommandForm*, 4> _commands;
    /// The command line under test.
    CommandLine _line;
};

/// Checks that a command line is refused for a reason, naming the option and the text.
/// @param program The commands.
/// @param arguments The words of the command line.
/// @param kind The reason.
/// @param option The option it names.
/// @param text The text it names.
/// @param what What the check shows.
/// @param where Where the case stands.
void refused(const Program& program, Arguments&& arguments, RefusalKind kind, std::string_view option, std::string_view text,
             std::string_view what, std::source_location where = std::source_location::current())
{
    const auto read = program.read(std::move(arguments));
    check(!read, what, where);
    if (read) { return; }
    check(read.error().kind == kind, what, where);
    check(read.error().option == option, what, where);
    check(read.error().text == text, what, where);
}

void a_command_line_without_a_command_is_refused()
{
    const Program program;
    refused(program, {}, RefusalKind::missing_command, "", "", "no command is refused");
}

void an_unknown_command_is_refused_with_its_name()
{
    const Program program;
    refused(program, {"scan"}, RefusalKind::unknown_command, "", "scan", "a command that does not exist is refused");
    refused(program, {"PROBE"}, RefusalKind::unknown_command, "", "PROBE", "a command is written as it is");
    refused(program, {"--log", "info"}, RefusalKind::unknown_command, "", "--log", "an option is no command");
    refused(program, {""}, RefusalKind::unknown_command, "", "", "an empty word is no command");
}

void every_command_is_chosen_by_its_name()
{
    const Program program;
    const auto probe = program.read({"probe"});
    const auto devices = program.read({"devices"});
    const auto serve = program.read({"serve", "--socket", "here"});
    const auto watch = program.read({"watch", "--json"});
    require(probe && devices && serve && watch, "the four commands are read");
    check(probe->command->name() == "probe" && devices->command->name() == "devices", "probe and devices are named");
    check(serve->command->name() == "serve" && watch->command->name() == "watch", "serve and watch are named");
    check(probe->command == &program.probe(), "the command is the one declared");
    check(probe->threshold == qvn::LogLevel::warn, "the default level is warn");
    check(!probe->firmware && !probe->device && probe->parent == 0 && !probe->json, "nothing else is set");
}

void options_are_taken_in_any_order()
{
    const Program program;
    const auto read = program.read({"serve", "--log", "debug", "--child", "77", "--firmware", "here", "--device", "2:9", "--socket", "a.sock"});
    require(read.has_value(), "every option of serve is taken");
    check(read->threshold == qvn::LogLevel::debug, "the level is read");
    check(read->parent == 77, "the supervisor is read");
    check(read->firmware == "here", "the folder is read");
    check(read->device.has_value(), "the device is read");
    check(read->socket == "a.sock", "the socket is read");
    check(read->command->supervised(), "serve is supervised");
}

void a_log_level_is_one_of_the_five_and_nothing_else()
{
    const Program program;
    for (const std::string_view level : {"trace", "debug", "info", "warn", "error"}) {
        check(program.read({"devices", "--log", level}).has_value(), "each level is taken");
    }
    for (const std::string_view level : {"", "TRACE", "verbose", "info ", " info", "warning", "0", "info,debug"}) {
        refused(program, {"devices", "--log", level}, RefusalKind::invalid_value, "--log", level, "a word that is no level is refused");
    }
}

void a_firmware_value_must_be_a_folder()
{
    const Program folders(true);
    const Program none(false);
    const auto taken = folders.read({"probe", "--firmware", "anywhere"});
    require(taken.has_value(), "a folder is taken");
    check(taken->firmware == "anywhere", "the folder is kept");
    refused(none, {"probe", "--firmware", "anywhere"}, RefusalKind::invalid_value, "--firmware", "anywhere", "what is no folder is refused");
    refused(none, {"serve", "--socket", "s", "--firmware", ""}, RefusalKind::invalid_value, "--firmware", "", "an empty path is no folder");
}

void a_socket_is_not_empty()
{
    const Program program;
    refused(program, {"serve", "--socket", ""}, RefusalKind::invalid_value, "--socket", "", "an empty socket is refused");
    check(program.read({"serve", "--socket", "a b"}).has_value(), "a name with a space is a name");
}

void a_device_is_a_bus_and_an_address()
{
    const Program program;
    for (const std::string_view device : {"0:0", "1:2", "255:255"}) {
        check(program.read({"serve", "--socket", "s", "--device", device}).has_value(), "a bus and an address are taken");
    }
    for (const std::string_view device : {"", "1", "256:1", "1:256", "-1:2", "a:b", "1:2:3", ":", "1:", ":1", " 1:2", "1:2 ", "+1:2", "0x1:2"}) {
        refused(program, {"serve", "--socket", "s", "--device", device}, RefusalKind::invalid_value, "--device", device, "a text that names no place is refused");
    }
}

void a_child_is_a_positive_whole_number()
{
    const Program program;
    const auto taken = program.read({"watch", "--json", "--child", "4194304"});
    require(taken.has_value(), "a large process number is taken");
    check(taken->parent == 4194304, "it is kept");
    check(program.read({"watch", "--json", "--child", "1"}).has_value(), "one is taken");
    const std::string past = std::to_string(static_cast<long long>(std::numeric_limits<pid_t>::max()) + 1);
    for (const std::string_view child : std::initializer_list<std::string_view>{"0", "-1", "7x", " 7", "7 ", "", "+5", "1.5", "abc", past}) {
        refused(program, {"watch", "--json", "--child", child}, RefusalKind::invalid_value, "--child", child, "what is no positive whole number is refused");
    }
}

void an_option_with_nothing_after_it_is_refused()
{
    const Program program;
    refused(program, {"serve", "--socket"}, RefusalKind::missing_value, "--socket", "", "an option of the command with no value is refused");
    refused(program, {"devices", "--log"}, RefusalKind::missing_value, "--log", "", "the level of devices needs a value");
    refused(program, {"devices", "--bogus"}, RefusalKind::unknown_option, "--bogus", "", "an unknown option at the end is unknown");
    refused(program, {"devices", "--json"}, RefusalKind::missing_value, "--json", "", "devices has no flag and the word has no value");
}

void an_option_of_another_command_is_not_accepted()
{
    const Program program;
    refused(program, {"devices", "--firmware", "here"}, RefusalKind::option_not_accepted, "--firmware", "here", "devices loads no firmware");
    refused(program, {"watch", "--json", "--firmware", "here"}, RefusalKind::option_not_accepted, "--firmware", "here", "watch loads no firmware");
    refused(program, {"probe", "--socket", "s"}, RefusalKind::option_not_accepted, "--socket", "s", "probe serves no socket");
    refused(program, {"watch", "--json", "--device", "1:2"}, RefusalKind::option_not_accepted, "--device", "1:2", "watch binds no device");
    refused(program, {"probe", "--child", "5"}, RefusalKind::option_not_accepted, "--child", "5", "probe is not supervised");
}

void an_unknown_option_takes_its_value_and_is_refused()
{
    const Program program;
    refused(program, {"devices", "--bogus", "x"}, RefusalKind::unknown_option, "--bogus", "x", "an unknown option is named with its value");
    refused(program, {"devices", "-l", "info"}, RefusalKind::unknown_option, "-l", "info", "a short form is unknown");
    refused(program, {"devices", "--", "x"}, RefusalKind::unknown_option, "--", "x", "the end of options is unknown");
    refused(program, {"devices", "info"}, RefusalKind::unknown_option, "info", "", "a word with no option before it is an option that is unknown");
}

void json_is_a_flag_for_the_commands_that_write_it()
{
    const Program program;
    const auto probe = program.read({"probe", "--json"});
    require(probe.has_value(), "probe takes the flag");
    check(probe->json, "the flag is set");
    check(!program.read({"probe"})->json, "the flag is not set without it");
    check(program.read({"probe", "--json", "--json"}).has_value(), "the flag given twice is taken");
    refused(program, {"devices", "--json", "--log", "info"}, RefusalKind::option_not_accepted, "--json", "--log", "devices is refused the flag and takes the next word");
    refused(program, {"serve", "--json", "--socket", "s"}, RefusalKind::option_not_accepted, "--json", "--socket", "serve writes no JSON");
    refused(program, {"serve", "--socket", "s", "--json"}, RefusalKind::missing_value, "--json", "", "serve has no flag at the end either");
}

void what_a_command_cannot_do_without_is_required()
{
    const Program program;
    refused(program, {"serve"}, RefusalKind::missing_required, "--socket", "", "serve names its socket");
    refused(program, {"serve", "--log", "info"}, RefusalKind::missing_required, "--socket", "", "other options do not stand for it");
    refused(program, {"watch"}, RefusalKind::missing_required, "--json", "", "watch writes JSON");
    refused(program, {"watch", "--child", "5"}, RefusalKind::missing_required, "--json", "", "the supervisor does not stand for the flag");
}

void a_value_that_looks_like_an_option_is_a_value()
{
    const Program program;
    const auto read = program.read({"serve", "--socket", "--child"});
    require(read.has_value(), "a value is whatever follows its option");
    check(read->socket == "--child" && read->parent == 0, "the word is the socket and no supervisor is read");
    refused(program, {"serve", "--socket", "--child", "5"}, RefusalKind::unknown_option, "5", "", "what follows is judged as an option");
}

void an_option_given_again_takes_the_last_value()
{
    const Program program;
    const auto read = program.read({"serve", "--socket", "a", "--socket", "b", "--log", "trace", "--log", "error"});
    require(read.has_value(), "a repeated option is taken");
    check(read->socket == "b", "the last socket stands");
    check(read->threshold == qvn::LogLevel::error, "the last level stands");
    refused(program, {"serve", "--socket", "a", "--socket", ""}, RefusalKind::invalid_value, "--socket", "", "a refused value ends the reading");
}

void the_first_refusal_ends_the_reading()
{
    const Program program;
    refused(program, {"serve", "--log", "loud", "--device", "x", "--socket", "s"}, RefusalKind::invalid_value, "--log", "loud", "the first word refused is named");
}

void the_lines_of_use_are_made_of_the_commands()
{
    const Program program;
    const auto lines = program.line().usage_lines();
    require(lines.size() == 5, "a line for each command and one for the version");
    check(lines[0] == "usage: qvnusbdvb probe [--json] [--firmware <existing folder>] [--log trace|debug|info|warn|error]", "the first line has the lead");
    check(lines[1] == "       qvnusbdvb devices [--log <level>]", "the others are aligned under it");
    check(lines[2].starts_with("       qvnusbdvb serve --socket <path>"), "serve is third");
    check(lines[3] == "       qvnusbdvb watch --json [--child <parent pid>] [--log <level>]", "watch is fourth");
    check(lines[4] == "       qvnusbdvb --version", "the version is last");
}

void every_refusal_has_a_name_of_its_own()
{
    std::set<std::string_view> codes;
    for (const RefusalKind kind : {RefusalKind::missing_command, RefusalKind::unknown_command, RefusalKind::unknown_option,
                                   RefusalKind::option_not_accepted, RefusalKind::missing_value, RefusalKind::invalid_value,
                                   RefusalKind::missing_required}) {
        check(codes.insert(qvn::code_of(kind)).second, "no two refusals share a name");
    }
    check(codes.size() == 7, "seven refusals are named");
}

void the_system_check_tells_a_folder_from_the_rest()
{
    const qvn::SystemFolderCheck folders;
    check(folders.holds("."), "the current folder is a folder");
    check(!folders.holds("this-folder-does-not-exist-anywhere"), "an absent path is none");
    check(!folders.holds(""), "an empty path is none");
    check(!folders.holds("/etc/hostname"), "a file is none");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"a_command_line_without_a_command_is_refused", a_command_line_without_a_command_is_refused},
        {"an_unknown_command_is_refused_with_its_name", an_unknown_command_is_refused_with_its_name},
        {"every_command_is_chosen_by_its_name", every_command_is_chosen_by_its_name},
        {"options_are_taken_in_any_order", options_are_taken_in_any_order},
        {"a_log_level_is_one_of_the_five_and_nothing_else", a_log_level_is_one_of_the_five_and_nothing_else},
        {"a_firmware_value_must_be_a_folder", a_firmware_value_must_be_a_folder},
        {"a_socket_is_not_empty", a_socket_is_not_empty},
        {"a_device_is_a_bus_and_an_address", a_device_is_a_bus_and_an_address},
        {"a_child_is_a_positive_whole_number", a_child_is_a_positive_whole_number},
        {"an_option_with_nothing_after_it_is_refused", an_option_with_nothing_after_it_is_refused},
        {"an_option_of_another_command_is_not_accepted", an_option_of_another_command_is_not_accepted},
        {"an_unknown_option_takes_its_value_and_is_refused", an_unknown_option_takes_its_value_and_is_refused},
        {"json_is_a_flag_for_the_commands_that_write_it", json_is_a_flag_for_the_commands_that_write_it},
        {"what_a_command_cannot_do_without_is_required", what_a_command_cannot_do_without_is_required},
        {"a_value_that_looks_like_an_option_is_a_value", a_value_that_looks_like_an_option_is_a_value},
        {"an_option_given_again_takes_the_last_value", an_option_given_again_takes_the_last_value},
        {"the_first_refusal_ends_the_reading", the_first_refusal_ends_the_reading},
        {"the_lines_of_use_are_made_of_the_commands", the_lines_of_use_are_made_of_the_commands},
        {"every_refusal_has_a_name_of_its_own", every_refusal_has_a_name_of_its_own},
        {"the_system_check_tells_a_folder_from_the_rest", the_system_check_tells_a_folder_from_the_rest},
    });
}
