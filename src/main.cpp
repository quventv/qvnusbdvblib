// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `qvnusbdvb probe` says which attached devices the hosted drivers claim; with `--json` it writes one line of JSON that
/// also gives the bus, the address, the ports and the serial number of each.
/// `qvnusbdvb devices` lists the devices the hosted drivers could claim, from their tables, with nothing attached.
/// `qvnusbdvb serve` binds the first claimed device, following one that loads its firmware and appears again,
/// and serves its tuner on a local socket; with `--child` it
/// ends with the process named and with the device; `--device <bus>:<address>` names the device to bind instead of the first.
/// Once clients can connect it writes one line on standard output that starts with `serving `.
/// `qvnusbdvb watch --json` writes one line of JSON for each claimed device attached, then `{"event":"ready"}`, then one
/// for each claimed device that arrives or leaves, until it is told to end or, with `--child`, until the process named ends.
/// `qvnusbdvb --version` writes the version of the program, from the project, and ends with 0.
/// `--firmware` names the folder the drivers read firmware from; nothing is read from anywhere else.
/// Exit status 0 on success, 2 on a refused command line or a failure of USB or of the socket,
/// 4 when no claimed device is attached, 5 when the claimed device cannot be used. Programs that start this
/// one read the status and the `serving ` line, never the other output.

#include "bridge/server.hpp"
#include "bring_up.hpp"
#include "firmware/directory.hpp"
#include "kernel_messages.hpp"
#include "kernel_tuner.hpp"
#include "log.hpp"
#include "parent_watch.hpp"
#include "usb/libusb_transport.hpp"
#include "usb_bus.hpp"
#include "usb_listing.hpp"

#include <qvnusbdvb/kernel.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <concepts>
#include <csignal>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

/// The statuses the program ends with.
namespace status {
inline constexpr int ok = 0;
inline constexpr int failed = 2;
inline constexpr int no_device = 4;
inline constexpr int unusable_device = 5;
}  // namespace status

/// How long a device that is starting again is given between two looks at the bus.
inline constexpr std::chrono::milliseconds comeback_pause{250};

struct Command;

/// What the command line asks for.
struct Options {
    /// The command to run.
    const Command* command = nullptr;
    qvn::LogLevel threshold = qvn::LogLevel::warn;
    const char* firmware = nullptr;
    std::filesystem::path socket;
    /// The process that supervises this one, or zero for none.
    pid_t parent = 0;
    /// The device `serve` binds, or nothing for the first one claimed.
    std::optional<qvn::DeviceSelector> device = std::nullopt;
    /// Whether the answer is written as JSON.
    bool json = false;
};

/// How a command runs once the command line is accepted.
using Handler = int (*)(const qvn::Log& log, const Options& options);

/// Whether a command writes JSON.
enum class JsonOutput { never, optional, required };

/// One command of the program: the name it is given by, what runs it and the line that describes it.
struct Command {
    std::string_view name;
    Handler handler;
    /// Whether it serves a socket, and so takes `--socket` and `--device`.
    bool serves;
    /// Whether it runs until told to end, and so takes `--child`.
    bool supervised;
    /// Whether it loads firmware, and so takes `--firmware`.
    bool loads_firmware;
    JsonOutput json;
    /// The command and its options, as the usage lists them.
    std::string_view usage;
};

int command_probe(const qvn::Log& log, const Options& options);
int command_devices(const qvn::Log& log, const Options& options);
int command_serve(const qvn::Log& log, const Options& options);
int command_watch(const qvn::Log& log, const Options& options);

/// The commands of the program; the usage and the recognition of a name come from here.
constexpr std::array<Command, 4> commands{{
    {"probe", command_probe, false, false, true, JsonOutput::optional, "probe [--json] [--firmware <existing folder>] [--log trace|debug|info|warn|error]"},
    {"devices", command_devices, false, false, false, JsonOutput::never, "devices [--log <level>]"},
    {"serve", command_serve, true, true, true, JsonOutput::never,
     "serve --socket <path> [--device <bus>:<address>] [--firmware <existing folder>] [--child <parent pid>] [--log <level>]"},
    {"watch", command_watch, false, true, false, JsonOutput::required, "watch --json [--child <parent pid>] [--log <level>]"},
}};

/// Takes an option that has a value.
/// @param options What the command line asks for so far; its command is set.
/// @param option The name of the option.
/// @param value What follows it.
/// @return Whether the command has the option and accepts the value.
bool take_value(Options& options, std::string_view option, const char* value)
{
    const Command& command = *options.command;
    std::error_code unreadable;
    if (option == "--log") {
        const auto level = qvn::Log::parse(value);
        options.threshold = level.value_or(options.threshold);
        return level.has_value();
    }
    if (option == "--firmware" && command.loads_firmware) {
        options.firmware = value;
        return std::filesystem::is_directory(value, unreadable);
    }
    if (option == "--socket" && command.serves) {
        options.socket = value;
        return true;
    }
    if (option == "--device" && command.serves) {
        options.device = qvn::DeviceSelector::parse(value);
        return options.device.has_value();
    }
    if (option == "--child" && command.supervised) {
        const std::string_view text = value;
        const auto read = std::from_chars(text.data(), text.data() + text.size(), options.parent);
        return read.ec == std::errc{} && read.ptr == text.data() + text.size() && options.parent > 0;
    }
    return false;
}

/// @return The options of an accepted command line, or nothing.
std::optional<Options> parse(std::span<char* const> arguments)
{
    if (arguments.size() < 2) {
        return std::nullopt;
    }
    Options options;
    const auto chosen = std::ranges::find(commands, std::string_view(arguments[1]), &Command::name);
    if (chosen == commands.end()) {
        return std::nullopt;
    }
    options.command = &*chosen;
    for (std::size_t index = 2; index < arguments.size(); ++index) {
        const std::string_view option = arguments[index];
        if (option == "--json" && chosen->json != JsonOutput::never) {
            options.json = true;
        }
        else if (index + 1 >= arguments.size() || !take_value(options, option, arguments[++index])) {
            return std::nullopt;
        }
    }
    if ((chosen->serves && options.socket.empty()) || (chosen->json == JsonOutput::required && !options.json)) {
        return std::nullopt;
    }
    return options;
}

/// A device in use: the tuner is released before the transport it speaks through.
struct Opened {
    std::unique_ptr<qvn::LibusbTransport> transport;
    std::unique_ptr<qvn::KernelTuner> tuner;
};

/// @return The device opened and its tuner bound, or why it cannot be used.
std::expected<Opened, std::string> open_device(const qvn::Log& log, const qvn::UsbDevice& device)
{
    auto transport = qvn::LibusbTransport::open(log, device.bus, device.address);
    if (!transport) {
        return std::unexpected("the device cannot be opened: " + transport.error());
    }
    auto tuner = qvn::KernelTuner::open(log, **transport);
    if (!tuner) {
        return std::unexpected(tuner.error());
    }
    return Opened{std::move(*transport), std::move(*tuner)};
}

/// @return The attached devices a hosted driver claims; none where they cannot be listed, which is logged.
std::vector<qvn::UsbDevice> claimed_devices(const qvn::Log& log, std::span<const qvn::UsbDevice> devices)
{
    std::vector<qvn::UsbDevice> claimed;
    for (const qvn::UsbDevice& device : devices) {
        if (const char* driver = qvn_usb_driver_for(device.vendor, device.product)) {
            claimed.push_back(device);
            log.write(qvn::LogLevel::debug, "{:04x}:{:04x} is claimed by {}", device.vendor, device.product, driver);
        }
    }
    return claimed;
}

/// Writes one line for each device the hosted drivers list, then how many there are.
/// @return Zero.
int list_supported()
{
    std::size_t count = 0;
    qvn_supported_device device{};
    while (qvn_usb_supported(count, &device) != 0) {
        std::println("{:04x}:{:04x} is listed by {}", device.vendor, device.product, device.driver);
        ++count;
    }
    std::println("Devices listed: {}", count);
    return status::ok;
}

/// @return The signals that end the program.
sigset_t ending_signals()
{
    sigset_t ending;
    sigemptyset(&ending);
    sigaddset(&ending, SIGINT);
    sigaddset(&ending, SIGTERM);
    return ending;
}

/// Ends the process as a signal would, which wakes the thread that waits for one.
void end_process()
{
    ::kill(::getpid(), SIGTERM);
}

/// Runs work on its own thread and waits until the process is told to end, by a signal, by the supervisor or by the work itself.
/// @param log Where the stop is written.
/// @param parent The supervisor, or zero for none.
/// @param work Takes the request to stop and answers whether it ended well; it ends the process itself when it ends unasked.
/// @param started Called once the work and the supervision are running.
/// @return The status of the process.
template <std::predicate<const std::stop_token&> Work, std::invocable Started>
int run_until_ended(const qvn::Log& log, pid_t parent, Work&& work, Started&& started)
{
    const sigset_t ending = ending_signals();
    std::atomic<bool> ended_well = true;
    std::jthread working([&](const std::stop_token& stop) {
        ended_well = work(stop);
        // Wakes the waiting thread, which would otherwise wait for nothing.
        if (!stop.stop_requested()) {
            end_process();
        }
    });
    const std::jthread supervising = qvn::watch_parent(log, parent, end_process);
    started();
    int received = 0;
    sigwait(&ending, &received);
    log.write(qvn::LogLevel::info, "stopping on signal {}", received);
    // The work answers only once it has stopped.
    working.request_stop();
    working.join();
    return ended_well ? status::ok : status::failed;
}

/// Binds a claimed device and serves it until the process is told to end.
int serve(const qvn::Log& log, const Options& options, const qvn::UsbBus& bus, std::span<const qvn::UsbDevice> claimed)
{
    const auto opened = qvn::open_or_follow(
        claimed,
        [&](const qvn::UsbDevice& device) {
            auto started = open_device(log, device);
            if (!started) {
                log.write(qvn::LogLevel::info, "the device on bus {} address {} did not start: {}", device.bus, device.address, started.error());
            }
            return started;
        },
        [&] {
            const auto devices = bus.devices();
            if (!devices) {
                log.write(qvn::LogLevel::warn, "the USB devices cannot be listed: {}", devices.error());
                return std::vector<qvn::UsbDevice>{};
            }
            auto listed = claimed_devices(log, *devices);
            // A chosen device is followed where it sat.
            return options.device ? qvn::at_place(listed, claimed.front()) : listed;
        },
        [] { std::this_thread::sleep_for(comeback_pause); });
    if (!opened) {
        log.write(qvn::LogLevel::error, "{}", opened.error());
        return status::unusable_device;
    }
    log.write(qvn::LogLevel::info, "qvnusbdvb {} is serving {}", QVN_VERSION, opened->tuner->name());
    auto server = qvn::bridge::Server::listen(log, *opened->tuner, {.socket = options.socket, .ends_with_device = options.parent != 0});
    if (!server) {
        log.write(qvn::LogLevel::error, "{}", server.error());
        return status::failed;
    }
    return run_until_ended(
        log, options.parent, [&](const std::stop_token& stop) { return (*server)->run(stop); },
        [&] {
            std::println("serving {} on {}", opened->tuner->name(), options.socket.string());
            // The starter waits for this line; flush it.
            std::fflush(stdout);
        });
}

/// Opens the bus and lists its devices, then runs what the command does with them.
/// @param log Where failures are written.
/// @param then Takes the bus, the devices and the ones a hosted driver claims.
/// @return The status of the process.
template <typename Then>
int with_attached_devices(const qvn::Log& log, Then&& then)
{
    const auto bus = qvn::UsbBus::open(log);
    if (!bus) {
        log.write(qvn::LogLevel::error, "libusb did not start: {}", bus.error());
        return status::failed;
    }
    const auto devices = bus->devices();
    if (!devices) {
        log.write(qvn::LogLevel::error, "the USB devices cannot be listed: {}", devices.error());
        return status::failed;
    }
    return then(*bus, std::span<const qvn::UsbDevice>(*devices), claimed_devices(log, *devices));
}

int command_devices(const qvn::Log&, const Options&)
{
    return list_supported();
}

/// @return The device with what is told of it beyond its identifiers, or nothing when no hosted driver claims it.
std::optional<qvn::ClaimedDevice> claimed_by(const qvn::UsbBus& bus, const qvn::UsbDevice& device)
{
    const char* driver = qvn_usb_driver_for(device.vendor, device.product);
    if (driver == nullptr) {
        return std::nullopt;
    }
    return qvn::ClaimedDevice{.device = device, .driver = driver, .serial = bus.serial_of(device)};
}

int command_probe(const qvn::Log& log, const Options& options)
{
    return with_attached_devices(log, [&](const qvn::UsbBus& bus, std::span<const qvn::UsbDevice> devices, const std::vector<qvn::UsbDevice>& claimed) {
        if (options.json) {
            std::vector<qvn::ClaimedDevice> listed;
            for (const qvn::UsbDevice& device : claimed) {
                if (auto described = claimed_by(bus, device)) {
                    listed.push_back(std::move(*described));
                }
            }
            std::println("{}", qvn::listing_line(devices.size(), listed));
            return claimed.empty() ? status::no_device : status::ok;
        }
        for (const qvn::UsbDevice& device : claimed) {
            std::println("{:04x}:{:04x} is claimed by {}", device.vendor, device.product,
                         qvn_usb_driver_for(device.vendor, device.product));
        }
        std::println("USB devices seen: {}, claimed: {}", devices.size(), claimed.size());
        return claimed.empty() ? status::no_device : status::ok;
    });
}

int command_serve(const qvn::Log& log, const Options& options)
{
    return with_attached_devices(log, [&](const qvn::UsbBus& bus, std::span<const qvn::UsbDevice>, const std::vector<qvn::UsbDevice>& claimed) {
        if (claimed.empty()) {
            log.write(qvn::LogLevel::warn, "no supported tuner is attached");
            return status::no_device;
        }
        if (!options.device) {
            return serve(log, options, bus, claimed);
        }
        const auto chosen = qvn::select_device(claimed, *options.device);
        if (!chosen) {
            log.write(qvn::LogLevel::warn, "no supported tuner is attached at that bus and address");
            return status::no_device;
        }
        return serve(log, options, bus, std::span<const qvn::UsbDevice>(&*chosen, 1));
    });
}

/// Writes the line of one claimed device that arrived or left, and the log line that names it.
void tell_change(const qvn::Log& log, qvn::UsbChange change, const qvn::ClaimedDevice& claimed)
{
    const qvn::UsbDevice& device = claimed.device;
    log.write(qvn::LogLevel::debug, "{:04x}:{:04x} {} at bus {} address {}", device.vendor, device.product, qvn::name_of(change),
              device.bus, device.address);
    std::println("{}", qvn::change_line(change, claimed));
    std::fflush(stdout);
}

/// Tells the claimed devices that arrive or leave until stopped.
/// @return Whether the watch ended well; a line that cannot be written ends it with a refusal.
bool watch_devices(const qvn::Log& log, const qvn::UsbBus& bus, const std::stop_token& stop)
{
    qvn::DepartureLedger ledger(
        [&](const qvn::UsbDevice& device) { return claimed_by(bus, device); },
        [&](qvn::UsbChange change, const qvn::ClaimedDevice& claimed) { tell_change(log, change, claimed); });
    try {
        const auto result = bus.watch(stop, std::ref(ledger), [] {
            std::println("{}", qvn::ready_line());
            std::fflush(stdout);
        });
        if (!result) {
            log.write(qvn::LogLevel::error, "{}", result.error());
        }
        return result.has_value();
    }
    catch (const std::exception& error) {
        log.write(qvn::LogLevel::error, "a line of the watch could not be written: {}", error.what());
        return false;
    }
}

/// Tells each claimed device that arrives or leaves, one JSON line each, until the process is told to end.
int command_watch(const qvn::Log& log, const Options& options)
{
    const auto bus = qvn::UsbBus::open(log);
    if (!bus) {
        log.write(qvn::LogLevel::error, "libusb did not start: {}", bus.error());
        return status::failed;
    }
    log.write(qvn::LogLevel::info, "watching for devices that arrive or leave");
    return run_until_ended(log, options.parent, [&](const std::stop_token& stop) { return watch_devices(log, *bus, stop); }, [] {});
}

}  // namespace

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::println("qvnusbdvb {}", QVN_VERSION);
        return status::ok;
    }
    const auto options = parse(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
    if (!options) {
        std::string_view lead = "usage:";
        for (const Command& command : commands) {
            std::println(stderr, "{} qvnusbdvb {}", lead, command.usage);
            lead = "      ";
        }
        std::println(stderr, "{} qvnusbdvb --version", lead);
        return status::failed;
    }
    // Blocked before threads start, so the waiting one gets them.
    if (options->command->supervised) {
        const sigset_t ending = ending_signals();
        pthread_sigmask(SIG_BLOCK, &ending, nullptr);
    }

    const qvn::Log log(options->threshold);
    qvn::set_firmware_log_threshold(options->threshold);
    qvn::set_kernel_log_threshold(options->threshold);
    qvn_kernel_start(options->firmware);
    return options->command->handler(log, *options);
}