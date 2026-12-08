// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `qvnusbdvb probe` says which attached devices the hosted drivers claim.
/// `qvnusbdvb serve` binds the first claimed device and serves its tuner on a local socket; with `--child` it
/// ends with the process named and with the device. Once clients can connect it writes one line on standard
/// output that starts with `serving `.
/// `--firmware` names the folder the drivers read firmware from; nothing is read from anywhere else.
/// Exit status 0 on success, 2 on a refused command line or a failure of USB or of the socket,
/// 4 when no claimed device is attached, 5 when the claimed device cannot be used. Programs that start this
/// one read the status and the `serving ` line, never the other output.

#include "bridge/server.hpp"
#include "firmware/directory.hpp"
#include "kernel_messages.hpp"
#include "kernel_tuner.hpp"
#include "log.hpp"
#include "usb/libusb_transport.hpp"
#include "usb_bus.hpp"

#include <qvnusbdvb/kernel.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <charconv>
#include <sys/event.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

/// What the command line asks for.
struct Options {
    bool serve = false;
    qvn::LogLevel threshold = qvn::LogLevel::warn;
    const char* firmware = nullptr;
    std::filesystem::path socket;
    /// The process that supervises this one, or zero for none.
    pid_t parent = 0;
};

/// @return The options of an accepted command line, or nothing.
std::optional<Options> parse(std::span<char* const> arguments)
{
    if (arguments.size() < 2 || arguments.size() % 2 != 0) {
        return std::nullopt;
    }
    Options options;
    const std::string_view command = arguments[1];
    if (command != "probe" && command != "serve") {
        return std::nullopt;
    }
    options.serve = command == "serve";
    for (std::size_t index = 2; index < arguments.size(); index += 2) {
        const std::string_view name = arguments[index];
        if (name == "--log") {
            const auto level = qvn::Log::parse(arguments[index + 1]);
            if (!level) {
                return std::nullopt;
            }
            options.threshold = *level;
        }
        else if (name == "--firmware" && std::filesystem::is_directory(arguments[index + 1])) {
            options.firmware = arguments[index + 1];
        }
        else if (name == "--socket" && options.serve) {
            options.socket = arguments[index + 1];
        }
        else if (name == "--child" && options.serve) {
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
    if (options.serve && options.socket.empty()) {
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

/// Binds the device and serves it until the process is told to end.
int serve(const qvn::Log& log, const Options& options, const qvn::UsbDevice& device)
{
    const auto transport = qvn::LibusbTransport::open(log, device.bus, device.address, 0);
    if (!transport) {
        log.write(qvn::LogLevel::error, "the device cannot be opened: {}", transport.error());
        return 5;
    }
    const auto tuner = qvn::KernelTuner::open(log, **transport);
    if (!tuner) {
        log.write(qvn::LogLevel::error, "{}", tuner.error());
        return 5;
    }
    auto server = qvn::bridge::Server::listen(log, **tuner, {.socket = options.socket, .ends_with_device = options.parent != 0});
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
        // Wakes the waiting thread, which would otherwise keep a process that serves nothing.
        if (!stop.stop_requested()) {
            ::kill(::getpid(), SIGTERM);
        }
    });
    const std::jthread watching = watch_parent(log, options.parent);
    std::println("serving {} on {}", (*tuner)->name(), options.socket.string());
    // Whoever started the process waits for this line, which a pipe would otherwise hold back.
    std::fflush(stdout);
    int received = 0;
    sigwait(&ending, &received);
    log.write(qvn::LogLevel::info, "stopping on signal {}", received);
    return failed ? 2 : 0;
}

}  // namespace

int main(int argc, char* argv[])
{
    const auto options = parse(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
    if (!options) {
        std::println(stderr, "usage: qvnusbdvb probe [--firmware <existing folder>] [--log trace|debug|info|warn|error]");
        std::println(stderr, "       qvnusbdvb serve --socket <path> [--firmware <existing folder>] [--child <parent pid>] [--log <level>]");
        return 2;
    }
    // Blocked before any thread starts, so that the one that waits for them is the one that gets them.
    if (options->serve) {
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

    std::vector<qvn::UsbDevice> claimed;
    for (const qvn::UsbDevice& device : *devices) {
        if (const char* driver = qvn_usb_driver_for(device.vendor, device.product)) {
            claimed.push_back(device);
            std::println("{:04x}:{:04x} is claimed by {}", device.vendor, device.product, driver);
        }
    }
    if (!options->serve) {
        std::println("{} USB device(s) seen, {} claimed", devices->size(), claimed.size());
        return claimed.empty() ? 4 : 0;
    }
    if (claimed.empty()) {
        log.write(qvn::LogLevel::error, "no supported tuner is attached");
        return 4;
    }
    return serve(log, *options, claimed.front());
}
