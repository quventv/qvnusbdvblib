// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A transport over a real device, through the asynchronous interface of libusb.

#pragma once

#include "transport.hpp"

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct libusb_context;
struct libusb_device_handle;
struct libusb_transfer;

namespace qvn {

/// The transport of one attached device, with every interface the system leaves free claimed.
class LibusbTransport final : public UsbTransport {
public:
    /// Opens a device, claims its interfaces and asks to be told when it leaves.
    /// @param log Where refusals and anomalies are written. It must outlive the transport.
    /// @param bus The bus number of the device.
    /// @param address The address of the device on that bus.
    /// @return The open transport, or why the device could not be opened or none of its interfaces claimed.
    [[nodiscard]] static std::expected<std::unique_ptr<LibusbTransport>, std::string> open(
        const Log& log, std::uint8_t bus, std::uint8_t address);

    ~LibusbTransport() override;

    [[nodiscard]] qvn_usb_status describe(qvn_usb_description& description) override;

private:
    /// What libusb needs for one transfer under way.
    struct Pending {
        LibusbTransport* owner;
        Transfer* transfer;
        libusb_transfer* native;
        std::vector<std::uint8_t> control;
    };

    LibusbTransport(const Log& log, libusb_context* context, libusb_device_handle* device, std::vector<int> claimed);

    void watch_for_removal();

    [[nodiscard]] qvn_usb_status start(Transfer& transfer) override;
    void abort(Transfer& transfer) override;
    [[nodiscard]] qvn_usb_status select_alternate(std::uint8_t interface_number, std::uint8_t alternate) override;
    [[nodiscard]] qvn_usb_status reset_halt(std::uint8_t endpoint) override;

    static void completed(libusb_transfer* native);
    void complete(Pending& pending);
    [[nodiscard]] qvn_usb_status status_of_error(int error, const char* call) const;

    libusb_context* _context;
    libusb_device_handle* _device;
    std::vector<int> _claimed;
    /// The registration of the removal notice, where the system offers one.
    std::optional<int> _departure;
    std::mutex _pending_lock;
    std::map<Transfer*, std::unique_ptr<Pending>> _pending;
    std::jthread _events;
};

}  // namespace qvn
