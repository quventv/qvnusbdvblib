// SPDX-License-Identifier: GPL-2.0-only
#include "usb_bus.hpp"

#include <libusb.h>

#include <mutex>
#include <span>
#include <utility>

namespace qvn {
namespace {

/// @return The device libusb holds, as this program describes it.
UsbDevice describe(libusb_device* device, const libusb_device_descriptor& descriptor, const Log* log)
{
    UsbDevice described{.vendor = descriptor.idVendor, .product = descriptor.idProduct, .bus = libusb_get_bus_number(device),
                        .address = libusb_get_device_address(device)};
    const int depth = libusb_get_port_numbers(device, described.ports.data(), static_cast<int>(described.ports.size()));
    described.depth = depth > 0 ? static_cast<std::uint8_t>(depth) : std::uint8_t{0};
    if (depth < 0 && log != nullptr) {
        log->write(LogLevel::debug, "{:04x}:{:04x} is named by its address alone: {}", descriptor.idVendor, descriptor.idProduct, libusb_strerror(depth));
    }
    return described;
}

/// What the callback of libusb has seen and the watching loop has yet to tell.
struct Inbox {
    std::mutex lock;
    std::vector<std::pair<UsbChange, UsbDevice>> events;
    const Log* log = nullptr;
};

/// Keeps a callback registered with libusb for as long as it lives.
class Registration final {
public:
    Registration(libusb_context* context, libusb_hotplug_callback_handle handle) noexcept : _context(context), _handle(handle) {}
    Registration(const Registration&) = delete;
    Registration& operator=(const Registration&) = delete;
    ~Registration() { libusb_hotplug_deregister_callback(_context, _handle); }

private:
    libusb_context* _context;
    libusb_hotplug_callback_handle _handle;
};

int collect(libusb_context*, libusb_device* device, libusb_hotplug_event event, void* user)
{
    libusb_device_descriptor descriptor{};
    if (libusb_get_device_descriptor(device, &descriptor) == LIBUSB_SUCCESS) {
        auto& inbox = *static_cast<Inbox*>(user);
        auto described = describe(device, descriptor, inbox.log);
        const std::scoped_lock lock(inbox.lock);
        inbox.events.emplace_back(event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED ? UsbChange::arrived : UsbChange::left, std::move(described));
    }
    // Zero keeps the callback registered.
    return 0;
}

}  // namespace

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
        found.push_back(describe(device, descriptor, _log));
        _log->write(LogLevel::trace, "{:04x}:{:04x} on bus {} address {}", descriptor.idVendor, descriptor.idProduct,
                    found.back().bus, found.back().address);
    }
    libusb_free_device_list(list, 1);
    return found;
}

std::optional<std::string> UsbBus::serial_of(const UsbDevice& wanted) const
{
    libusb_device** list = nullptr;
    const ssize_t count = libusb_get_device_list(_context.get(), &list);
    if (count < 0) {
        return std::nullopt;
    }
    std::optional<std::string> serial;
    for (libusb_device* device : std::span(list, static_cast<std::size_t>(count))) {
        libusb_device_descriptor descriptor{};
        if (libusb_get_bus_number(device) != wanted.bus || libusb_get_device_address(device) != wanted.address
            || libusb_get_device_descriptor(device, &descriptor) != LIBUSB_SUCCESS || descriptor.iSerialNumber == 0) {
            continue;
        }
        libusb_device_handle* handle = nullptr;
        if (const int status = libusb_open(device, &handle); status != LIBUSB_SUCCESS) {
            _log->write(LogLevel::debug, "{:04x}:{:04x} is not opened to read its serial number: {}", wanted.vendor, wanted.product,
                        libusb_strerror(status));
            break;
        }
        std::array<unsigned char, 255> text{};
        const int length = libusb_get_string_descriptor_ascii(handle, descriptor.iSerialNumber, text.data(), static_cast<int>(text.size()));
        libusb_close(handle);
        if (length < 0) {
            _log->write(LogLevel::warn, "{:04x}:{:04x} states a serial number that cannot be read: {}", wanted.vendor, wanted.product,
                        libusb_strerror(length));
        }
        else if (length > 0) {
            serial.emplace(reinterpret_cast<const char*>(text.data()), static_cast<std::size_t>(length));
        }
        break;
    }
    libusb_free_device_list(list, 1);
    return serial;
}

std::expected<void, std::string> UsbBus::watch(const std::stop_token& stop, const std::function<void(UsbChange, const UsbDevice&)>& on_change,
                                               const std::function<void()>& listed) const
{
    if (libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG) == 0) {
        return std::unexpected("this system does not report devices coming and going");
    }
    Inbox inbox;
    inbox.log = _log;
    libusb_hotplug_callback_handle handle{};
    const int status = libusb_hotplug_register_callback(
        _context.get(), static_cast<libusb_hotplug_event>(LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT),
        LIBUSB_HOTPLUG_ENUMERATE, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, collect, &inbox, &handle);
    if (status != LIBUSB_SUCCESS) {
        return std::unexpected(libusb_strerror(status));
    }
    const Registration registration(_context.get(), handle);
    const auto tell = [&] {
        std::vector<std::pair<UsbChange, UsbDevice>> taken;
        {
            const std::scoped_lock lock(inbox.lock);
            taken.swap(inbox.events);
        }
        for (const auto& [change, device] : taken) {
            on_change(change, device);
        }
    };
    tell();
    listed();
    while (!stop.stop_requested()) {
        timeval wait{.tv_sec = 0, .tv_usec = 200'000};
        if (const int handled = libusb_handle_events_timeout_completed(_context.get(), &wait, nullptr);
            handled != LIBUSB_SUCCESS && handled != LIBUSB_ERROR_INTERRUPTED) {
            return std::unexpected(libusb_strerror(handled));
        }
        tell();
    }
    return {};
}

}  // namespace qvn
