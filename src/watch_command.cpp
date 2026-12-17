// SPDX-License-Identifier: GPL-2.0-only
#include "watch_command.hpp"

#include "exit_status.hpp"
#include "process_run.hpp"

#include <cstdio>
#include <exception>
#include <functional>
#include <print>

namespace qvn {

void WatchCommand::tell(const Log& log, UsbChange change, const ClaimedDevice& claimed) const
{
    const UsbDevice& device = claimed.device;
    log.write(LogLevel::debug, "{:04x}:{:04x} {} at bus {} address {}", device.vendor, device.product, name_of(change), device.bus, device.address);
    std::println("{}", change_line(change, claimed));
    std::fflush(stdout);
}

bool WatchCommand::watch(const Log& log, const UsbBus& bus, const std::stop_token& stop) const
{
    const AttachedDevices attached(log);
    DepartureLedger ledger([&](const UsbDevice& device) { return attached.describe(bus, device); },
                           [&](UsbChange change, const ClaimedDevice& claimed) { tell(log, change, claimed); });
    try {
        const auto result = bus.watch(stop, std::ref(ledger), [] {
            std::println("{}", ready_line());
            std::fflush(stdout);
        });
        if (!result) {
            log.write(LogLevel::error, "{}", result.error());
        }
        return result.has_value();
    }
    catch (const std::exception& error) {
        log.write(LogLevel::error, "a line of the watch could not be written: {}", error.what());
        return false;
    }
}

int WatchCommand::run(const Log& log, const Invocation& invocation) const
{
    const auto bus = UsbBus::open(log);
    if (!bus) {
        log.write(LogLevel::error, "libusb did not start: {}", bus.error());
        return exit_status::failed;
    }
    log.write(LogLevel::info, "watching for devices that arrive or leave");
    return ProcessRun().run(log, invocation.parent, [&](const std::stop_token& stop) { return watch(log, *bus, stop); }, [] {});
}

}  // namespace qvn
