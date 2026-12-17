// SPDX-License-Identifier: GPL-2.0-only
#include "libusb_transport.hpp"
#include "wait_limit.hpp"

#include <libusb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <span>
#include <utility>

namespace qvn {
namespace {

/// How long the event thread waits for libusb before it looks at the request to stop.
constexpr std::chrono::milliseconds events_wait{100};

/// @param status How a libusb transfer ended.
/// @return How a libusb transfer ended, in the terms of the transport.
qvn_usb_status status_of_transfer(libusb_transfer_status status) noexcept
{
    switch (status) {
    case LIBUSB_TRANSFER_COMPLETED: return QVN_USB_OK;
    case LIBUSB_TRANSFER_TIMED_OUT: return QVN_USB_TIMED_OUT;
    case LIBUSB_TRANSFER_STALL: return QVN_USB_STALLED;
    case LIBUSB_TRANSFER_NO_DEVICE: return QVN_USB_DISCONNECTED;
    case LIBUSB_TRANSFER_CANCELLED: return QVN_USB_CANCELLED;
    case LIBUSB_TRANSFER_OVERFLOW: return QVN_USB_OVERFLOW;
    case LIBUSB_TRANSFER_ERROR: return QVN_USB_FAILED;
    }
    return QVN_USB_FAILED;
}

/// Claims every interface of the active configuration that the system does not keep for itself.
/// @param log Where the interfaces that stay with the system are told.
/// @param device The open device.
/// @return The claimed interfaces, or the failure of the last claim when there is none.
std::expected<std::vector<int>, int> claim_interfaces(const Log& log, libusb_device_handle* device)
{
    libusb_config_descriptor* config = nullptr;
    if (const int error = libusb_get_active_config_descriptor(libusb_get_device(device), &config); error != LIBUSB_SUCCESS) {
        return std::unexpected(error);
    }
    const std::unique_ptr<libusb_config_descriptor, void (*)(libusb_config_descriptor*)> owned(config, libusb_free_config_descriptor);
    std::vector<int> claimed;
    int refusal = LIBUSB_ERROR_NOT_FOUND;
    for (const libusb_interface& interface_ : std::span(config->interface, config->bNumInterfaces)) {
        if (interface_.num_altsetting == 0) {
            continue;
        }
        const int number = interface_.altsetting[0].bInterfaceNumber;
        if (const int error = libusb_claim_interface(device, number); error != LIBUSB_SUCCESS) {
            // Audio and remote control interfaces may stay with the system.
            refusal = error;
            log.write(LogLevel::info, "interface {} cannot be claimed: {}", number, libusb_strerror(error));
            continue;
        }
        claimed.push_back(number);
    }
    if (claimed.empty()) {
        return std::unexpected(refusal);
    }
    return claimed;
}

/// @param packets The packets of an isochronous request.
/// @return Whether the isochronous packets lie end to end, as libusb lays them.
bool contiguous(std::span<const qvn_usb_iso_packet> packets) noexcept
{
    std::uint32_t expected_offset = 0;
    for (const qvn_usb_iso_packet& packet : packets) {
        if (packet.offset != expected_offset) {
            return false;
        }
        expected_offset += packet.length;
    }
    return true;
}

/// @param speed What libusb answers, a speed or a negative error.
/// @return The speed of the device in the terms of the transport; a speed libusb adds later reads unknown.
qvn_usb_speed speed_of(int speed) noexcept
{
    switch (speed) {
    case LIBUSB_SPEED_LOW: return QVN_USB_SPEED_LOW;
    case LIBUSB_SPEED_FULL: return QVN_USB_SPEED_FULL;
    case LIBUSB_SPEED_HIGH: return QVN_USB_SPEED_HIGH;
    case LIBUSB_SPEED_SUPER:
    case LIBUSB_SPEED_SUPER_PLUS:
    case LIBUSB_SPEED_SUPER_PLUS_X2: return QVN_USB_SPEED_SUPER;
    default: return QVN_USB_SPEED_UNKNOWN;
    }
}

}  // namespace

std::expected<std::unique_ptr<LibusbTransport>, std::string> LibusbTransport::open(
    const Log& log, std::uint8_t bus, std::uint8_t address)
{
    libusb_context* context = nullptr;
    if (const int status = libusb_init_context(&context, nullptr, 0); status != LIBUSB_SUCCESS) {
        return std::unexpected(libusb_strerror(status));
    }
    libusb_device** list = nullptr;
    const ssize_t count = libusb_get_device_list(context, &list);
    libusb_device_handle* device = nullptr;
    int status = count < 0 ? static_cast<int>(count) : LIBUSB_ERROR_NO_DEVICE;
    for (libusb_device* candidate : std::span(list, count < 0 ? 0 : static_cast<std::size_t>(count))) {
        if (libusb_get_bus_number(candidate) == bus && libusb_get_device_address(candidate) == address) {
            status = libusb_open(candidate, &device);
            break;
        }
    }
    if (list != nullptr) {
        libusb_free_device_list(list, 1);
    }
    std::vector<int> claimed;
    if (status == LIBUSB_SUCCESS) {
        if (auto interfaces = claim_interfaces(log, device)) {
            claimed = std::move(*interfaces);
        }
        else {
            status = interfaces.error();
        }
    }
    if (status != LIBUSB_SUCCESS) {
        if (device != nullptr) {
            libusb_close(device);
        }
        libusb_exit(context);
        return std::unexpected(libusb_strerror(status));
    }
    log.write(LogLevel::info, "opened the device on bus {} address {}", bus, address);
    auto transport = std::unique_ptr<LibusbTransport>(new LibusbTransport(log, context, device, std::move(claimed)));
    transport->watch_for_removal();
    return transport;
}

LibusbTransport::LibusbTransport(const Log& log, libusb_context* context, libusb_device_handle* device, std::vector<int> claimed) :
    UsbTransport(log),
    _context(context),
    _device(device),
    _claimed(std::move(claimed)),
    _events([this, context](const std::stop_token& stop) {
        int told = LIBUSB_SUCCESS;
        while (!stop.stop_requested()) {
            timeval wait = WaitLimit(events_wait).as_timeval();
            const int handled = libusb_handle_events_timeout_completed(context, &wait, nullptr);
            // A failure that repeats is told once.
            if (handled != LIBUSB_SUCCESS && handled != LIBUSB_ERROR_INTERRUPTED && handled != told) {
                this->log().write(LogLevel::warn, "libusb events: {}", libusb_strerror(handled));
                told = handled;
            }
        }
    })
{
}

void LibusbTransport::watch_for_removal()
{
    if (libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG) == 0) {
        log().write(LogLevel::debug, "the system gives no notice of removal; the next transfer finds it");
        return;
    }
    const auto departed = [](libusb_context*, libusb_device* gone, libusb_hotplug_event, void* self) {
        auto& transport = *static_cast<LibusbTransport*>(self);
        libusb_device* const mine = libusb_get_device(transport._device);
        if (libusb_get_bus_number(gone) == libusb_get_bus_number(mine)
            && libusb_get_device_address(gone) == libusb_get_device_address(mine)) {
            transport.note_removal();
        }
        return 0;
    };
    libusb_hotplug_callback_handle registration{};
    const int error = libusb_hotplug_register_callback(_context, LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT, 0, LIBUSB_HOTPLUG_MATCH_ANY,
                                                       LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, departed, this, &registration);
    if (error != LIBUSB_SUCCESS) {
        log().write(LogLevel::warn, "libusb_hotplug_register_callback: {}", libusb_strerror(error));
        return;
    }
    _departure = registration;
}

LibusbTransport::~LibusbTransport()
{
    if (_departure) {
        libusb_hotplug_deregister_callback(_context, *_departure);
    }
    // The event thread still runs here, so cancellations are delivered.
    shut_down();
    _events.request_stop();
    libusb_interrupt_event_handler(_context);
    _events.join();
    for (const int number : _claimed) {
        libusb_release_interface(_device, number);
    }
    libusb_close(_device);
    libusb_exit(_context);
}

qvn_usb_status LibusbTransport::status_of_error(int error, const char* call) const
{
    if (error == LIBUSB_SUCCESS) {
        return QVN_USB_OK;
    }
    log().write(LogLevel::warn, "{}: {}", call, libusb_strerror(error));
    switch (error) {
    case LIBUSB_ERROR_NO_DEVICE: return QVN_USB_DISCONNECTED;
    case LIBUSB_ERROR_PIPE: return QVN_USB_STALLED;
    case LIBUSB_ERROR_BUSY: return QVN_USB_BUSY;
    case LIBUSB_ERROR_TIMEOUT: return QVN_USB_TIMED_OUT;
    case LIBUSB_ERROR_OVERFLOW: return QVN_USB_OVERFLOW;
    default:
        ++_unmapped_errors;
        return QVN_USB_FAILED;
    }
}

qvn_usb_status LibusbTransport::start(Transfer& transfer)
{
    const qvn_usb_request& request = transfer.request();
    const std::span packets(request.packets, request.packet_count);
    if (!contiguous(packets)) {
        log().write(LogLevel::error, "isochronous packets that are not contiguous cannot be carried");
        return QVN_USB_REFUSED;
    }
    auto pending = std::make_unique<Pending>(Pending{this, &transfer, libusb_alloc_transfer(static_cast<int>(packets.size())), {}});
    if (pending->native == nullptr) {
        log().write(LogLevel::error, "libusb_alloc_transfer: no memory");
        return QVN_USB_FAILED;
    }
    fill(*pending, request, packets, static_cast<unsigned int>(transfer.timeout().count()));
    return submit(transfer, std::move(pending));
}

void LibusbTransport::fill(Pending& pending, const qvn_usb_request& request, std::span<const qvn_usb_iso_packet> packets, unsigned int timeout)
{
    switch (request.type) {
    case QVN_USB_CONTROL:
        // libusb wants the setup and the data in one buffer.
        pending.control.resize(LIBUSB_CONTROL_SETUP_SIZE + request.length);
        std::ranges::copy(request.setup, pending.control.begin());
        if ((request.setup[0] & LIBUSB_ENDPOINT_IN) == 0 && request.length != 0) {
            std::memcpy(pending.control.data() + LIBUSB_CONTROL_SETUP_SIZE, request.buffer, request.length);
        }
        libusb_fill_control_transfer(pending.native, _device, pending.control.data(), completed, &pending, timeout);
        break;
    case QVN_USB_BULK:
        libusb_fill_bulk_transfer(pending.native, _device, request.endpoint, request.buffer,
                                  static_cast<int>(request.length), completed, &pending, timeout);
        break;
    case QVN_USB_ISOCHRONOUS:
        libusb_fill_iso_transfer(pending.native, _device, request.endpoint, request.buffer,
                                 static_cast<int>(request.length), static_cast<int>(packets.size()), completed, &pending, timeout);
        for (std::size_t index = 0; index < packets.size(); ++index) {
            pending.native->iso_packet_desc[index].length = packets[index].length;
        }
        break;
    }
}

qvn_usb_status LibusbTransport::submit(Transfer& transfer, std::unique_ptr<Pending> pending)
{
    const std::lock_guard lock(_pending_lock);
    if (const int error = libusb_submit_transfer(pending->native); error != LIBUSB_SUCCESS) {
        libusb_free_transfer(pending->native);
        return status_of_error(error, "libusb_submit_transfer");
    }
    _pending.emplace(&transfer, std::move(pending));
    return QVN_USB_OK;
}

void LibusbTransport::abort(Transfer& transfer)
{
    const std::lock_guard lock(_pending_lock);
    if (const auto found = _pending.find(&transfer); found != _pending.end()) {
        if (const int error = libusb_cancel_transfer(found->second->native); error != LIBUSB_SUCCESS && error != LIBUSB_ERROR_NOT_FOUND) {
            log().write(LogLevel::warn, "libusb_cancel_transfer: {}", libusb_strerror(error));
        }
    }
}

void LibusbTransport::completed(libusb_transfer* native)
{
    auto& pending = *static_cast<Pending*>(native->user_data);
    pending.owner->complete(pending);
}

void LibusbTransport::complete(Pending& pending)
{
    Transfer& transfer = *pending.transfer;
    libusb_transfer* const native = pending.native;
    const qvn_usb_request& request = transfer.request();
    const qvn_usb_status status = status_of_transfer(native->status);
    std::uint32_t actual = static_cast<std::uint32_t>(native->actual_length);

    if (request.type == QVN_USB_CONTROL && (request.setup[0] & LIBUSB_ENDPOINT_IN) != 0 && actual != 0) {
        std::memcpy(request.buffer, libusb_control_transfer_get_data(native), std::min(actual, request.length));
    }
    if (request.type == QVN_USB_ISOCHRONOUS) {
        actual = 0;
        for (int index = 0; index < native->num_iso_packets; ++index) {
            const libusb_iso_packet_descriptor& packet = native->iso_packet_desc[index];
            request.packets[index].actual_length = packet.actual_length;
            request.packets[index].status = status_of_transfer(packet.status);
            actual += packet.actual_length;
        }
    }
    {
        const std::lock_guard lock(_pending_lock);
        libusb_free_transfer(native);
        _pending.erase(&transfer);
    }
    finish(transfer, status, actual);
}

qvn_usb_status LibusbTransport::describe(qvn_usb_description& description)
{
    description = {};
    libusb_device* const device = libusb_get_device(_device);
    libusb_device_descriptor descriptor{};
    if (const int error = libusb_get_device_descriptor(device, &descriptor); error != LIBUSB_SUCCESS) {
        return status_of_error(error, "libusb_get_device_descriptor");
    }
    libusb_config_descriptor* config = nullptr;
    if (const int error = libusb_get_active_config_descriptor(device, &config); error != LIBUSB_SUCCESS) {
        return status_of_error(error, "libusb_get_active_config_descriptor");
    }
    const std::unique_ptr<libusb_config_descriptor, void (*)(libusb_config_descriptor*)> owned(config, libusb_free_config_descriptor);

    description.vendor = descriptor.idVendor;
    description.product = descriptor.idProduct;
    description.release = descriptor.bcdDevice;
    description.device_class = descriptor.bDeviceClass;
    const int speed = libusb_get_device_speed(device);
    description.speed = speed_of(speed);
    if (description.speed == QVN_USB_SPEED_UNKNOWN && speed != LIBUSB_SPEED_UNKNOWN) {
        ++_unmapped_speeds;
        log().write(LogLevel::debug, "the device speed {} is not one this transport knows", speed);
    }
    read_text(descriptor.iManufacturer, description.manufacturer);
    read_text(descriptor.iProduct, description.product_name);
    return describe_alternates(description, *config);
}

void LibusbTransport::read_text(std::uint8_t index, std::span<char> out) const
{
    // No string, or no answer, leaves it empty.
    if (index != 0 && libusb_get_string_descriptor_ascii(_device, index, reinterpret_cast<unsigned char*>(out.data()),
                                                         static_cast<int>(out.size() - 1)) < 0) {
        log().write(LogLevel::debug, "string descriptor {} cannot be read", index);
        out[0] = '\0';
    }
}

UsbPlacement LibusbTransport::placement() const
{
    libusb_device* const device = libusb_get_device(_device);
    UsbPlacement placed{.bus = libusb_get_bus_number(device)};
    std::array<std::uint8_t, 8> ports{};
    if (const int depth = libusb_get_port_numbers(device, ports.data(), static_cast<int>(ports.size())); depth > 0) {
        placed.ports.assign(ports.begin(), ports.begin() + depth);
    }
    libusb_device_descriptor descriptor{};
    if (libusb_get_device_descriptor(device, &descriptor) == LIBUSB_SUCCESS && descriptor.iSerialNumber != 0) {
        std::array<unsigned char, 255> text{};
        const int length = libusb_get_string_descriptor_ascii(_device, descriptor.iSerialNumber, text.data(), static_cast<int>(text.size()));
        if (length < 0) {
            log().write(LogLevel::warn, "the device states a serial number that cannot be read: {}", libusb_strerror(length));
        }
        else if (length > 0) {
            placed.serial.emplace(reinterpret_cast<const char*>(text.data()), static_cast<std::size_t>(length));
        }
    }
    return placed;
}

qvn_usb_status LibusbTransport::describe_alternates(qvn_usb_description& description, const libusb_config_descriptor& config) const
{
    for (const libusb_interface& interface_ : std::span(config.interface, config.bNumInterfaces)) {
        for (const libusb_interface_descriptor& setting : std::span(interface_.altsetting, static_cast<std::size_t>(interface_.num_altsetting))) {
            if (description.alternate_count == QVN_USB_MAX_ALTERNATES || setting.bNumEndpoints > QVN_USB_MAX_ENDPOINTS
                || setting.bInterfaceNumber >= QVN_USB_MAX_INTERFACES) {
                log().write(LogLevel::error, "the device has more interfaces, settings or endpoints than can be described");
                return QVN_USB_FAILED;
            }
            qvn_usb_alternate& alternate = description.alternates[description.alternate_count++];
            alternate.interface_number = setting.bInterfaceNumber;
            alternate.alternate = setting.bAlternateSetting;
            alternate.interface_class = setting.bInterfaceClass;
            alternate.interface_subclass = setting.bInterfaceSubClass;
            alternate.interface_protocol = setting.bInterfaceProtocol;
            alternate.endpoint_count = setting.bNumEndpoints;
            for (std::size_t index = 0; index < setting.bNumEndpoints; ++index) {
                const libusb_endpoint_descriptor& endpoint = setting.endpoint[index];
                alternate.endpoints[index] = {endpoint.bEndpointAddress, endpoint.bmAttributes, endpoint.wMaxPacketSize, endpoint.bInterval};
            }
        }
    }
    return QVN_USB_OK;
}

qvn_usb_status LibusbTransport::select_alternate(std::uint8_t interface_number, std::uint8_t alternate)
{
    return status_of_error(libusb_set_interface_alt_setting(_device, interface_number, alternate), "libusb_set_interface_alt_setting");
}

qvn_usb_status LibusbTransport::reset_halt(std::uint8_t endpoint)
{
    return status_of_error(libusb_clear_halt(_device, endpoint), "libusb_clear_halt");
}

}  // namespace qvn
