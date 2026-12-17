// SPDX-License-Identifier: GPL-2.0-only
#include "usb_bus.hpp"

#include "change_watch.hpp"
#include "wait_limit.hpp"

#include <libusb.h>

#include <chrono>
#include <expected>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

namespace qvn {
namespace {

/// @param device A device of libusb.
/// @param descriptor Its descriptor.
/// @param log Where a device named by its address alone is told, or null.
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
    /// Guards the events.
    std::mutex lock;
    /// The changes seen and not yet told.
    std::vector<UsbEvent> events;
    /// Where a device without a readable descriptor is told, or null.
    const Log* log = nullptr;
};

/// The callback libusb calls when a device arrives or leaves; it keeps the change for the watching loop.
/// @param device The device.
/// @param event What happened to it.
/// @param user The inbox.
/// @return Zero, which keeps the callback registered.
int collect(libusb_context*, libusb_device* device, libusb_hotplug_event event, void* user)
{
    libusb_device_descriptor descriptor{};
    auto& inbox = *static_cast<Inbox*>(user);
    if (const int status = libusb_get_device_descriptor(device, &descriptor); status != LIBUSB_SUCCESS && inbox.log != nullptr) {
        inbox.log->write(LogLevel::warn, "a changed device has no readable descriptor: {}", libusb_strerror(status));
    }
    else if (status == LIBUSB_SUCCESS) {
        auto described = describe(device, descriptor, inbox.log);
        const std::scoped_lock lock(inbox.lock);
        inbox.events.push_back({event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED ? UsbChange::arrived : UsbChange::left, std::move(described)});
    }
    // Zero keeps the callback registered.
    return 0;
}

/// The changes libusb reports for as long as the callback stays registered.
class LibusbChanges final {
public:
    /// @param context The context of libusb.
    /// @param log Where anomalies are written, or null.
    /// @return The source, or the reason the callback could not be registered.
    static std::expected<std::unique_ptr<LibusbChanges>, std::string> start(libusb_context* context, const Log* log)
    {
        auto source = std::unique_ptr<LibusbChanges>(new LibusbChanges(context, log));
        const int status = libusb_hotplug_register_callback(
            context, static_cast<libusb_hotplug_event>(LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT),
            LIBUSB_HOTPLUG_ENUMERATE, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, collect, &source->_inbox,
            &source->_handle);
        if (status != LIBUSB_SUCCESS) {
            return std::unexpected(libusb_strerror(status));
        }
        source->_registered = true;
        return source;
    }

    LibusbChanges(const LibusbChanges&) = delete;
    LibusbChanges& operator=(const LibusbChanges&) = delete;
    /// Deregisters the callback.
    ~LibusbChanges()
    {
        if (_registered) {
            libusb_hotplug_deregister_callback(_context, _handle);
        }
    }

    /// Waits for libusb and takes the changes it reported.
    /// @param wait How long to wait at most; zero does not wait.
    /// @return The changes since the last call, in order, or why libusb failed.
    std::expected<std::vector<UsbEvent>, std::string> poll(std::chrono::milliseconds wait)
    {
        if (wait > std::chrono::milliseconds::zero()) {
            timeval limit = WaitLimit(wait).as_timeval();
            if (const int handled = libusb_handle_events_timeout_completed(_context, &limit, nullptr);
                handled != LIBUSB_SUCCESS && handled != LIBUSB_ERROR_INTERRUPTED) {
                return std::unexpected(libusb_strerror(handled));
            }
        }
        std::vector<UsbEvent> taken;
        const std::scoped_lock lock(_inbox.lock);
        taken.swap(_inbox.events);
        return taken;
    }

private:
    /// @param context The context of libusb.
    /// @param log Where anomalies are written, or null.
    LibusbChanges(libusb_context* context, const Log* log) noexcept : _context(context) { _inbox.log = log; }

    /// The context of libusb.
    libusb_context* _context;
    /// What the callback has seen.
    Inbox _inbox;
    /// The registration of the callback.
    libusb_hotplug_callback_handle _handle{};
    /// Whether the callback is registered.
    bool _registered = false;
};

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
        _log->write(LogLevel::warn, "the devices cannot be listed: {}", libusb_strerror(static_cast<int>(count)));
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
    auto changes = LibusbChanges::start(_context.get(), _log);
    if (!changes) {
        return std::unexpected(std::move(changes.error()));
    }
    return follow_changes(**changes, stop, on_change, listed);
}

}  // namespace qvn
