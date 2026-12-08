// SPDX-License-Identifier: GPL-2.0-only
#include "usb_bus.hpp"

#include <libusb.h>

#include <span>

namespace qvn {

void UsbBus::Exit::operator()(libusb_context* context) const noexcept
{
    libusb_exit(context);
}

UsbBus::UsbBus(const Log& log, libusb_context* context) noexcept : _log(&log), _context(context) {}

std::expected<UsbBus, std::string> UsbBus::open(const Log& log)
{
    libusb_context* context = nullptr;
    if (const int status = libusb_init_context(&context, nullptr, 0); status != LIBUSB_SUCCESS) {
        return std::unexpected(libusb_strerror(status));
    }
    log.write(LogLevel::debug, "libusb {}.{}.{} started", libusb_get_version()->major, libusb_get_version()->minor, libusb_get_version()->micro);
    return UsbBus(log, context);
}

std::expected<std::vector<UsbDevice>, std::string> UsbBus::devices() const
{
    libusb_device** list = nullptr;
    const ssize_t count = libusb_get_device_list(_context.get(), &list);
    if (count < 0) {
        return std::unexpected(libusb_strerror(static_cast<int>(count)));
    }
    std::vector<UsbDevice> found;
    for (libusb_device* device : std::span(list, static_cast<std::size_t>(count))) {
        libusb_device_descriptor descriptor{};
        if (const int status = libusb_get_device_descriptor(device, &descriptor); status != LIBUSB_SUCCESS) {
            _log->write(LogLevel::warn, "a device has no readable descriptor: {}", libusb_strerror(status));
            continue;
        }
        found.push_back({descriptor.idVendor, descriptor.idProduct, libusb_get_bus_number(device), libusb_get_device_address(device)});
        _log->write(LogLevel::trace, "{:04x}:{:04x} on bus {} address {}", descriptor.idVendor, descriptor.idProduct,
                    found.back().bus, found.back().address);
    }
    libusb_free_device_list(list, 1);
    return found;
}

}  // namespace qvn
