// SPDX-License-Identifier: GPL-2.0-only
#include "serve_command.hpp"

#include "bridge/server.hpp"
#include "bring_up.hpp"
#include "exit_status.hpp"
#include "kernel_tuner.hpp"
#include "process_run.hpp"
#include "usb/libusb_transport.hpp"

#include <chrono>
#include <cstdio>
#include <expected>
#include <memory>
#include <print>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace qvn {

namespace {

/// How long a device that is starting again is given between two looks at the bus.
inline constexpr std::chrono::milliseconds comeback_pause{250};

/// A device in use: the tuner is released before the transport it speaks through.
struct Opened {
    /// The device, which outlives its tuner.
    std::unique_ptr<LibusbTransport> transport;
    /// The tuner the drivers bound to the device.
    std::unique_ptr<KernelTuner> tuner;
};

/// Opens a device and binds its tuner.
class DeviceOpening final {
public:
    /// @param log Where failures are written; it outlives the object.
    explicit DeviceOpening(const Log& log) noexcept : _log(log) {}

    /// @param device The device to open.
    /// @return The device opened and its tuner bound, or why it cannot be used.
    [[nodiscard]] std::expected<Opened, std::string> open(const UsbDevice& device) const
    {
        auto transport = LibusbTransport::open(_log, device.bus, device.address);
        if (!transport) {
            return std::unexpected("the device cannot be opened: " + transport.error());
        }
        auto tuner = KernelTuner::open(_log, **transport);
        if (!tuner) {
            return std::unexpected(tuner.error());
        }
        return Opened{std::move(*transport), std::move(*tuner)};
    }

private:
    /// Where failures are written.
    const Log& _log;
};

}  // namespace

int ServeCommand::serve(const Log& log, const Invocation& invocation, const UsbBus& bus, const AttachedDevices& attached,
                        std::span<const UsbDevice> claimed) const
{
    const auto opened = open_or_follow(
        claimed,
        [&](const UsbDevice& device) {
            auto started = DeviceOpening(log).open(device);
            if (!started) {
                log.write(LogLevel::info, "the device on bus {} address {} did not start: {}", device.bus, device.address, started.error());
            }
            return started;
        },
        [&] {
            const auto devices = bus.devices();
            if (!devices) {
                log.write(LogLevel::warn, "the USB devices cannot be listed: {}", devices.error());
                return std::vector<UsbDevice>{};
            }
            auto listed = attached.claimed(*devices);
            // A chosen device is followed where it sat.
            return invocation.device ? at_place(listed, claimed.front()) : listed;
        },
        [] { std::this_thread::sleep_for(comeback_pause); });
    if (!opened) {
        log.write(LogLevel::error, "{}", opened.error());
        return exit_status::unusable_device;
    }
    log.write(LogLevel::info, "qvnusbdvb {} is serving {}", QVN_VERSION, opened->tuner->name());
    auto server = bridge::Server::listen(log, *opened->tuner, {.socket = invocation.socket, .ends_with_device = invocation.parent != 0});
    if (!server) {
        log.write(LogLevel::error, "{}", server.error());
        return exit_status::failed;
    }
    return ProcessRun().run(
        log, invocation.parent, [&](const std::stop_token& stop) { return (*server)->run(stop); },
        [&] {
            std::println("serving {} on {}", opened->tuner->name(), invocation.socket.string());
            // The starter waits for this line; flush it.
            std::fflush(stdout);
        });
}

int ServeCommand::run(const Log& log, const Invocation& invocation) const
{
    const AttachedDevices attached(log);
    return attached.with([&](const UsbBus& bus, std::span<const UsbDevice>, const std::vector<UsbDevice>& claimed) {
        if (claimed.empty()) {
            log.write(LogLevel::warn, "no supported tuner is attached");
            return exit_status::no_device;
        }
        if (!invocation.device) {
            return serve(log, invocation, bus, attached, claimed);
        }
        const auto chosen = select_device(claimed, *invocation.device);
        if (!chosen) {
            log.write(LogLevel::warn, "no supported tuner is attached at that bus and address");
            return exit_status::no_device;
        }
        return serve(log, invocation, bus, attached, std::span<const UsbDevice>(&*chosen, 1));
    });
}

}  // namespace qvn
