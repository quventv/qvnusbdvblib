// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The C boundary of qvnusbdvb/usb.h over the transport classes.

#include "handle.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <new>
#include <span>

/// The C handle of a transfer: one reference to it.
struct qvn_usb_transfer {
    std::shared_ptr<qvn::Transfer> value;
};

extern "C" {

qvn_usb_transfer* qvn_usb_transfer_create()
{
    try {
        return new qvn_usb_transfer{std::make_shared<qvn::Transfer>()};
    }
    catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void qvn_usb_transfer_destroy(qvn_usb_transfer* transfer)
{
    delete transfer;
}

qvn_usb_status qvn_usb_submit(qvn_usb_transport* transport, qvn_usb_transfer* transfer, const qvn_usb_request* request,
                              std::uint32_t timeout_ms, qvn_usb_done done, void* context)
{
    // No exception may cross into the drivers' C code.
    try {
        return qvn::transport_of(transport).submit(
            transfer->value, *request, std::chrono::milliseconds(timeout_ms),
            [done, context](qvn_usb_status status, std::uint32_t actual_length) { done(context, status, actual_length); });
    }
    catch (const std::bad_alloc&) {
        return QVN_USB_FAILED;
    }
}

void qvn_usb_kill(qvn_usb_transport* transport, qvn_usb_transfer* transfer)
{
    // A copy: the awaited completion may destroy the handle.
    const std::shared_ptr<qvn::Transfer> value = transfer->value;
    qvn::transport_of(transport).kill(value);
}

qvn_usb_status qvn_usb_control(qvn_usb_transport* transport, const std::uint8_t setup[8], std::uint8_t* data,
                               std::uint16_t length, std::uint32_t timeout_ms, std::uint32_t* actual_length)
{
    try {
        return qvn::transport_of(transport).control(std::span<const std::uint8_t, 8>(setup, 8), std::span(data, length),
                                                    std::chrono::milliseconds(timeout_ms), *actual_length);
    }
    catch (const std::bad_alloc&) {
        return QVN_USB_FAILED;
    }
}

qvn_usb_status qvn_usb_set_interface(qvn_usb_transport* transport, std::uint8_t interface_number, std::uint8_t alternate)
{
    return qvn::transport_of(transport).set_interface(interface_number, alternate);
}

qvn_usb_status qvn_usb_clear_halt(qvn_usb_transport* transport, std::uint8_t endpoint)
{
    return qvn::transport_of(transport).clear_halt(endpoint);
}

}
