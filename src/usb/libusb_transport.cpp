// SPDX-License-Identifier: GPL-2.0-only
#include "libusb_transport.hpp"

#include <libusb.h>

#include <algorithm>
#include <cstring>
#include <span>
#include <utility>

namespace qvn {
namespace {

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

}  // namespace

std::expected<std::unique_ptr<LibusbTransport>, std::string> LibusbTransport::open(
    const Log& log, std::uint8_t bus, std::uint8_t address, int interface_number)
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
    if (status == LIBUSB_SUCCESS) {
        status = libusb_claim_interface(device, interface_number);
    }
    if (status != LIBUSB_SUCCESS) {
        if (device != nullptr) {
            libusb_close(device);
        }
        libusb_exit(context);
        return std::unexpected(libusb_strerror(status));
    }
    log.write(LogLevel::info, "opened the device on bus {} address {}", bus, address);
    return std::unique_ptr<LibusbTransport>(new LibusbTransport(log, context, device, interface_number));
}

LibusbTransport::LibusbTransport(const Log& log, libusb_context* context, libusb_device_handle* device, int interface_number) :
    UsbTransport(log),
    _context(context),
    _device(device),
    _interface(interface_number),
    _events([context](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            timeval wait{.tv_sec = 0, .tv_usec = 100'000};
            libusb_handle_events_timeout_completed(context, &wait, nullptr);
        }
    })
{
}

LibusbTransport::~LibusbTransport()
{
    // The event thread still runs here, so cancellations are delivered.
    shut_down();
    _events.request_stop();
    libusb_interrupt_event_handler(_context);
    _events.join();
    libusb_release_interface(_device, _interface);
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
    default: return QVN_USB_FAILED;
    }
}

qvn_usb_status LibusbTransport::start(Transfer& transfer)
{
    const qvn_usb_request& request = transfer.request();
    const std::span packets(request.packets, request.packet_count);
    std::uint32_t expected_offset = 0;
    for (const qvn_usb_iso_packet& packet : packets) {
        // libusb lays isochronous packets end to end.
        if (packet.offset != expected_offset) {
            log().write(LogLevel::error, "isochronous packets that are not contiguous cannot be carried");
            return QVN_USB_REFUSED;
        }
        expected_offset += packet.length;
    }

    auto pending = std::make_unique<Pending>(Pending{this, &transfer, libusb_alloc_transfer(static_cast<int>(packets.size())), {}});
    if (pending->native == nullptr) {
        return QVN_USB_FAILED;
    }
    const auto timeout = static_cast<unsigned int>(transfer.timeout().count());
    switch (request.type) {
    case QVN_USB_CONTROL:
        // libusb wants the setup stage and the data in one buffer.
        pending->control.resize(LIBUSB_CONTROL_SETUP_SIZE + request.length);
        std::ranges::copy(request.setup, pending->control.begin());
        if ((request.setup[0] & LIBUSB_ENDPOINT_IN) == 0 && request.length != 0) {
            std::memcpy(pending->control.data() + LIBUSB_CONTROL_SETUP_SIZE, request.buffer, request.length);
        }
        libusb_fill_control_transfer(pending->native, _device, pending->control.data(), completed, pending.get(), timeout);
        break;
    case QVN_USB_BULK:
        libusb_fill_bulk_transfer(pending->native, _device, request.endpoint, request.buffer,
                                  static_cast<int>(request.length), completed, pending.get(), timeout);
        break;
    case QVN_USB_ISOCHRONOUS:
        libusb_fill_iso_transfer(pending->native, _device, request.endpoint, request.buffer,
                                 static_cast<int>(request.length), static_cast<int>(packets.size()), completed, pending.get(), timeout);
        for (std::size_t index = 0; index < packets.size(); ++index) {
            pending->native->iso_packet_desc[index].length = packets[index].length;
        }
        break;
    }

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
    switch (libusb_get_device_speed(device)) {
    case LIBUSB_SPEED_LOW: description.speed = QVN_USB_SPEED_LOW; break;
    case LIBUSB_SPEED_FULL: description.speed = QVN_USB_SPEED_FULL; break;
    case LIBUSB_SPEED_HIGH: description.speed = QVN_USB_SPEED_HIGH; break;
    case LIBUSB_SPEED_SUPER:
    case LIBUSB_SPEED_SUPER_PLUS:
    case LIBUSB_SPEED_SUPER_PLUS_X2: description.speed = QVN_USB_SPEED_SUPER; break;
    default: description.speed = QVN_USB_SPEED_UNKNOWN; break;
    }
    const auto text = [this](std::uint8_t index, std::span<char> out) {
        // A device without the string, or one that does not answer, keeps an empty one.
        if (index != 0 && libusb_get_string_descriptor_ascii(_device, index, reinterpret_cast<unsigned char*>(out.data()),
                                                             static_cast<int>(out.size() - 1)) < 0) {
            log().write(LogLevel::debug, "string descriptor {} cannot be read", index);
            out[0] = '\0';
        }
    };
    text(descriptor.iManufacturer, description.manufacturer);
    text(descriptor.iProduct, description.product_name);

    for (const libusb_interface& interface_ : std::span(config->interface, config->bNumInterfaces)) {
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
