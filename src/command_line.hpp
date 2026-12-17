// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// What the command line of the program asks for, and why a command line is refused.

#pragma once

#include "log.hpp"
#include "usb_listing.hpp"

#include <sys/types.h>

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qvn {

class CommandForm;

/// What an accepted command line asks for.
struct Invocation {
    /// The command to run.
    const CommandForm* command = nullptr;
    /// The level below which the program writes nothing.
    LogLevel threshold = LogLevel::warn;
    /// The folder the drivers read firmware from, or nothing for none.
    std::optional<std::string> firmware = std::nullopt;
    /// The socket a command serves.
    std::filesystem::path socket;
    /// The process that supervises this one, or zero for none.
    pid_t parent = 0;
    /// The device `serve` binds, or nothing for the first one claimed.
    std::optional<DeviceSelector> device = std::nullopt;
    /// Whether the answer is written as JSON.
    bool json = false;
};

/// Why a command line is refused.
enum class RefusalKind {
    /// No command is named.
    missing_command,
    /// The command is none of the program.
    unknown_command,
    /// The option is none of any command.
    unknown_option,
    /// The option belongs to other commands, not to this one.
    option_not_accepted,
    /// The option is the last word and has nothing after it.
    missing_value,
    /// The value is not one the option takes.
    invalid_value,
    /// An option the command cannot do without was not given.
    missing_required,
};

/// @param kind A reason.
/// @return Its stable name, as the log writes it.
[[nodiscard]] std::string_view code_of(RefusalKind kind) noexcept;

/// The refusal of a command line: the reason, the option it concerns and what was written for it.
struct CommandLineRefusal {
    /// Why the command line is refused.
    RefusalKind kind;
    /// The option, or the command for the refusals of a command; empty where none applies.
    std::string option;
    /// The text that was refused, empty where none was given.
    std::string text;
};

/// Tells whether a path is a folder, so that the options that name one are tried without a disk.
class FolderCheck {
public:
    virtual ~FolderCheck() = default;

    /// @param path A path.
    /// @return Whether it names a folder that can be examined.
    [[nodiscard]] virtual bool holds(std::string_view path) const = 0;
};

/// Asks the file system.
class SystemFolderCheck final : public FolderCheck {
public:
    /// @inheritdoc
    [[nodiscard]] bool holds(std::string_view path) const override;
};

/// One option of a command line that takes a value, and what taking it does to the invocation.
class Option {
public:
    virtual ~Option() = default;

    /// @return The option as it is written, with its dashes.
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    /// Takes the value of the option.
    /// @param invocation What the command line asks for so far.
    /// @param value What follows the option.
    /// @return Nothing, or why the value is refused.
    [[nodiscard]] virtual std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const = 0;

protected:
    /// @param value The text refused.
    /// @return The refusal of a value of this option.
    [[nodiscard]] CommandLineRefusal invalid(std::string_view value) const;
};

/// `--log`: the level below which nothing is written.
class LogOption final : public Option {
public:
    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return "--log"; }
    /// @inheritdoc
    [[nodiscard]] std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const override;
};

/// `--firmware`: the folder the drivers read firmware from.
class FirmwareOption final : public Option {
public:
    /// @param folders How a folder is told from anything else; it outlives the option.
    explicit FirmwareOption(const FolderCheck& folders) noexcept : _folders(folders) {}
    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return "--firmware"; }
    /// @inheritdoc
    [[nodiscard]] std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const override;

private:
    /// How a folder is told from anything else.
    const FolderCheck& _folders;
};

/// `--socket`: the local socket a command serves.
class SocketOption final : public Option {
public:
    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return "--socket"; }
    /// @inheritdoc
    [[nodiscard]] std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const override;
};

/// `--device`: the bus and the address of the device to bind.
class DeviceOption final : public Option {
public:
    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return "--device"; }
    /// @inheritdoc
    [[nodiscard]] std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const override;
};

/// `--child`: the process that supervises this one, a positive whole number.
class ChildOption final : public Option {
public:
    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return "--child"; }
    /// @inheritdoc
    [[nodiscard]] std::expected<void, CommandLineRefusal> take(Invocation& invocation, std::string_view value) const override;
};

/// Whether a command writes JSON.
enum class JsonUse {
    /// The command does not take `--json`.
    never,
    /// The command may take `--json`.
    optional,
    /// The command cannot do without `--json`.
    required,
};

/// What a command of the program declares for its command line: its name, its line of use and the options it takes.
class CommandForm {
public:
    virtual ~CommandForm() = default;

    /// @return The name the command is given by.
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    /// @return The line that describes the command and its options, after the program name.
    [[nodiscard]] virtual std::string_view usage() const noexcept = 0;
    /// @return Whether the command takes `--json`, and whether it must.
    [[nodiscard]] virtual JsonUse json() const noexcept = 0;
    /// @return Whether the command runs until told to end, and so blocks the signals that end it.
    [[nodiscard]] virtual bool supervised() const noexcept = 0;
    /// @return The options the command takes; each outlives the command.
    [[nodiscard]] virtual std::span<const Option* const> options() const noexcept = 0;
    /// @return The options among them that must be given.
    [[nodiscard]] virtual std::span<const Option* const> required() const noexcept = 0;
};

/// A command form that holds its declarations as given.
class DeclaredForm : public CommandForm {
public:
    /// @param name The name the command is given by.
    /// @param usage The line that describes the command, after the program name.
    /// @param json Whether the command takes `--json`.
    /// @param supervised Whether the command runs until told to end.
    /// @param options The options it takes; each outlives the form.
    /// @param required The options among them that must be given.
    DeclaredForm(std::string_view name, std::string_view usage, JsonUse json, bool supervised, std::vector<const Option*> options,
                 std::vector<const Option*> required)
        : _name(name), _usage(usage), _json(json), _supervised(supervised), _options(std::move(options)), _required(std::move(required))
    {
    }
    DeclaredForm(const DeclaredForm&) = delete;
    DeclaredForm& operator=(const DeclaredForm&) = delete;

    /// @inheritdoc
    [[nodiscard]] std::string_view name() const noexcept override { return _name; }
    /// @inheritdoc
    [[nodiscard]] std::string_view usage() const noexcept override { return _usage; }
    /// @inheritdoc
    [[nodiscard]] JsonUse json() const noexcept override { return _json; }
    /// @inheritdoc
    [[nodiscard]] bool supervised() const noexcept override { return _supervised; }
    /// @inheritdoc
    [[nodiscard]] std::span<const Option* const> options() const noexcept override { return _options; }
    /// @inheritdoc
    [[nodiscard]] std::span<const Option* const> required() const noexcept override { return _required; }

private:
    /// The name the command is given by.
    std::string_view _name;
    /// The line that describes the command.
    std::string_view _usage;
    /// Whether the command takes `--json`.
    JsonUse _json;
    /// Whether the command runs until told to end.
    bool _supervised;
    /// The options the command takes.
    std::vector<const Option*> _options;
    /// The options among them that must be given.
    std::vector<const Option*> _required;
};

/// Reads the command line of the program against the commands it knows.
class CommandLine final {
public:
    /// @param commands The commands of the program; each outlives the command line.
    explicit CommandLine(std::span<const CommandForm* const> commands) noexcept : _commands(commands) {}

    /// Reads the arguments after the program name, in the order the program has always met them: the command, then each option
    /// with its value, then what the command cannot do without. An option given again takes the new value.
    /// @param arguments The arguments of the program, the first being its name.
    /// @return What is asked, or why the command line is refused.
    [[nodiscard]] std::expected<Invocation, CommandLineRefusal> parse(std::span<char* const> arguments) const;

    /// @return The lines of use, the first with its lead and the others aligned under it, the last for `--version`.
    [[nodiscard]] std::vector<std::string> usage_lines() const;

private:
    /// @param option An option as written.
    /// @return Whether any command takes it.
    [[nodiscard]] bool known(std::string_view option) const noexcept;

    /// The commands of the program.
    std::span<const CommandForm* const> _commands;
};

}  // namespace qvn
