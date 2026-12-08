// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The opaque C handle of a transport.

#pragma once

#include "transport.hpp"

namespace qvn {

/// @param transport A transport, which must outlive every use of the handle.
/// @return The handle the kernel side holds for it.
[[nodiscard]] inline qvn_usb_transport* handle_of(UsbTransport& transport) noexcept
{
    return reinterpret_cast<qvn_usb_transport*>(&transport);
}

/// @param handle A handle made by handle_of().
/// @return The transport behind it.
[[nodiscard]] inline UsbTransport& transport_of(qvn_usb_transport* handle) noexcept
{
    return *reinterpret_cast<UsbTransport*>(handle);
}

}  // namespace qvn
