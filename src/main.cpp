// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `qvnusbdvb probe` says which attached devices the hosted drivers claim.
/// `qvnusbdvb devices` lists the devices the hosted drivers could claim, from their tables, with nothing attached.
/// `qvnusbdvb serve` binds the first claimed device, following one that loads its firmware and appears again,
/// and serves its tuner on a local socket; with `--child` it
/// ends with the process named and with the device. Once clients can connect it writes one line on standard
/// output that starts with `serving `.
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
#include "usb/libusb_transport.hpp"
#include "usb_bus.hpp"

#include <qvnusbdvb/kernel.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <print>
#include <system_error>
#include <span>
#include <string_view>
#include <charconv>
#include <sys/event.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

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
};

/// How a command runs once the command line is accepted.
using Handler = int (*)(const qvn::Log& log, const Options& options);

/// One command of the program: the name it is given by, what runs it and the line that describes it.
struct Command {
    std::string_view name;
    Handler handler;
    /// Whether it serves a socket, and so takes `--socket` and `--child`.
    bool serves;
    /// The command and its options, as the usage lists them.
    std::string_view usage;
};

int command_probe(const qvn::Log& log, const Options& options);
int command_devices(const qvn::Log& log, const Options& options);
int command_serve(const qvn::Log& log, const Options& options);

/// The commands of the program; the usage and the recognition of a name come from here.
constexpr std::array<Command, 3> commands{{
    {"probe", command_probe, false, "probe [--firmware <existing folder>] [--log trace|debug|info|warn|error]"},
    {"devices", command_devices, false, "devices [--log <level>]"},
    {"serve", command_serve, true, "serve --socket <path> [--firmware <existing folder>] [--child <parent pid>] [--log <level>]"},
}};

/// @return The options of an accepted command line, or nothing.
std::optional<Options> parse(std::span<char* const> arguments)
{
    if (arguments.size() < 2 || arguments.size() % 2 != 0) {
        return std::nullopt;
    }
    Options options;
    const std::string_view name = arguments[1];
    const auto chosen = std::ranges::find(commands, name, &Command::name);
    if (chosen == commands.end()) {
        return std::nullopt;
    }
    options.command = &*chosen;
    std::error_code unreadable;
    for (std::size_t index = 2; index < arguments.size(); index += 2) {
        const std::string_view option = arguments[index];
        if (option == "--log") {
            const auto level = qvn::Log::parse(arguments[index + 1]);
            if (!level) {
                return std::nullopt;
            }
            options.threshold = *level;
        }
        else if (option == "--firmware" && std::filesystem::is_directory(arguments[index + 1], unreadable)) {
            options.firmware = arguments[index + 1];
        }
        else if (option == "--socket" && chosen->serves) {
            options.socket = arguments[index + 1];
        }
        else if (option == "--child" && chosen->serves) {
            const std::string_view value = arguments[index + 1];
            const auto read = std::from_chars(value.data(), value.data() + value.size(), options.parent);
            if (read.ec != std::errc{} || read.ptr != value.data() + value.size() || options.parent <= 0) {
                return std::nullopt;
            }
        }
        else {
            return std::nullopt;
        }
    }
    if (chosen->serves && options.socket.empty()) {
        return std::nullopt;
    }
    return options;
}
/// Ends this process once its supervisor has ended, so that no driver outlives it holding the device.
/// @param log Where a watch that cannot be set is written.
/// @param parent The supervisor, or zero for none.
/// @return The watching thread, which does nothing without a supervisor.
std::jthread watch_parent(const qvn::Log& log, pid_t parent)
{
    if (parent == 0) {
        return {};
    }
    return std::jthread([&log, parent](const std::stop_token& stop) {
        const int queue = ::kqueue();
        struct kevent watch{};
        EV_SET(&watch, static_cast<uintptr_t>(parent), EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
        bool ended = false;
        if (queue < 0 || ::kevent(queue, &watch, 1, nullptr, 0, nullptr) < 0) {
            // A supervisor already gone cannot be watched.
            ended = true;
            log.write(qvn::LogLevel::info, "the supervising process cannot be watched");
        }
        const timespec patience{.tv_sec = 0, .tv_nsec = 200'000'000};
        while (!ended && !stop.stop_requested()) {
            struct kevent event{};
            ended = ::kevent(queue, nullptr, 0, &event, 1, &patience) > 0;
        }
        if (queue >= 0) {
            ::close(queue);
        }
        if (ended && !stop.stop_requested()) {
            ::kill(::getpid(), SIGTERM);
        }
    });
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
    return 0;
}

/// Binds a claimed device and serves it until the process is told to end.
int serve(const qvn::Log& log, const Options& options, const qvn::UsbBus& bus, std::span<const qvn::UsbDevice> claimed)
{
    const auto opened = qvn::open_or_follow(
        claimed, [&](const qvn::UsbDevice& device) { return open_device(log, device); },
        [&] {
            const auto devices = bus.devices();
            if (!devices) {
                log.write(qvn::LogLevel::warn, "the USB devices cannot be listed: {}", devices.error());
                return std::vector<qvn::UsbDevice>{};
            }
            return claimed_devices(log, *devices);
        },
        [] { std::this_thread::sleep_for(std::chrono::milliseconds(250)); });
    if (!opened) {
        log.write(qvn::LogLevel::error, "{}", opened.error());
        return 5;
    }
    auto server = qvn::bridge::Server::listen(log, *opened->tuner, {.socket = options.socket, .ends_with_device = options.parent != 0});
    if (!server) {
        log.write(qvn::LogLevel::error, "{}", server.error());
        return 2;
    }
    sigset_t ending;
    sigemptyset(&ending);
    sigaddset(&ending, SIGINT);
    sigaddset(&ending, SIGTERM);
    std::atomic<bool> failed = false;
    const std::jthread serving([&](const std::stop_token& stop) {
        failed = !(*server)->run(stop);
        // Wakes the waiting thread, which would otherwise wait for nothing.
        if (!stop.stop_requested()) {
            ::kill(::getpid(), SIGTERM);
        }
    });
    const std::jthread watching = watch_parent(log, options.parent);
    std::println("serving {} on {}", opened->tuner->name(), options.socket.string());
    // The starter waits for this line; flush it.
    std::fflush(stdout);
    int received = 0;
    sigwait(&ending, &received);
    log.write(qvn::LogLevel::info, "stopping on signal {}", received);
    return failed ? 2 : 0;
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
        return 2;
    }
    const auto devices = bus->devices();
    if (!devices) {
        log.write(qvn::LogLevel::error, "the USB devices cannot be listed: {}", devices.error());
        return 2;
    }
    return then(*bus, std::span<const qvn::UsbDevice>(*devices), claimed_devices(log, *devices));
}

int command_devices(const qvn::Log&, const Options&)
{
    return list_supported();
}

int command_probe(const qvn::Log& log, const Options&)
{
    return with_attached_devices(log, [](const qvn::UsbBus&, std::span<const qvn::UsbDevice> devices, const std::vector<qvn::UsbDevice>& claimed) {
        for (const qvn::UsbDevice& device : claimed) {
            std::println("{:04x}:{:04x} is claimed by {}", device.vendor, device.product,
                         qvn_usb_driver_for(device.vendor, device.product));
        }
        std::println("USB devices seen: {}, claimed: {}", devices.size(), claimed.size());
        return claimed.empty() ? 4 : 0;
    });
}

int command_serve(const qvn::Log& log, const Options& options)
{
    return with_attached_devices(log, [&](const qvn::UsbBus& bus, std::span<const qvn::UsbDevice>, const std::vector<qvn::UsbDevice>& claimed) {
        if (claimed.empty()) {
            log.write(qvn::LogLevel::error, "no supported tuner is attached");
            return 4;
        }
        return serve(log, options, bus, claimed);
    });
}

}  // namespace

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::println("qvnusbdvb {}", QVN_VERSION);
        return 0;
    }
    const auto options = parse(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
    if (!options) {
        std::string_view lead = "usage:";
        for (const Command& command : commands) {
            std::println(stderr, "{} qvnusbdvb {}", lead, command.usage);
            lead = "      ";
        }
        std::println(stderr, "{} qvnusbdvb --version", lead);
        return 2;
    }
    // Blocked before threads start, so the waiting one gets them.
    if (options->command->serves) {
        sigset_t ending;
        sigemptyset(&ending);
        sigaddset(&ending, SIGINT);
        sigaddset(&ending, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &ending, nullptr);
    }

    const qvn::Log log(options->threshold);
    qvn::set_firmware_log_threshold(options->threshold);
    qvn::set_kernel_log_threshold(options->threshold);
    qvn_kernel_start(options->firmware);
    return options->command->handler(log, *options);
}