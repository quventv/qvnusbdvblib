// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A transport over a real device, through the asynchronous interface of libusb.

#pragma once

#include "transport.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

struct libusb_context;
struct libusb_device_handle;
struct libusb_transfer;
struct libusb_config_descriptor;
struct libusb_device_descriptor;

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

    /// Stops the event thread, releases the interfaces and closes the device.
    ~LibusbTransport() override;

    /// @inheritdoc
    [[nodiscard]] qvn_usb_status describe(qvn_usb_description& description) override;
    /// @inheritdoc
    [[nodiscard]] UsbPlacement placement() const override;

    /// @return How many libusb errors had no status of their own and were told as a failure.
    [[nodiscard]] std::uint64_t unmapped_errors() const noexcept { return _unmapped_errors.load(); }

    /// @return How many device speeds libusb gave that the transport does not know, an error answer included.
    [[nodiscard]] std::uint64_t unmapped_speeds() const noexcept { return _unmapped_speeds.load(); }

private:
    /// What libusb needs for one transfer under way.
    struct Pending {
        /// The transport the transfer runs on.
        LibusbTransport* owner;
        /// The transfer of the transport.
        Transfer* transfer;
        /// The transfer of libusb.
        libusb_transfer* native;
        /// The setup and the data of a control transfer, which libusb wants in one buffer.
        std::vector<std::uint8_t> control;
    };

    /// @param log Where refusals and anomalies are written.
    /// @param context The context of libusb.
    /// @param device The open device.
    /// @param claimed The numbers of the interfaces that are claimed.
    LibusbTransport(const Log& log, libusb_context* context, libusb_device_handle* device, std::vector<int> claimed);

    /// Asks libusb to tell when the device leaves.
    void watch_for_removal();

    /// @inheritdoc
    [[nodiscard]] qvn_usb_status start(Transfer& transfer) override;
    /// @inheritdoc
    void abort(Transfer& transfer) override;
    /// @inheritdoc
    [[nodiscard]] qvn_usb_status select_alternate(std::uint8_t interface_number, std::uint8_t alternate) override;
    /// @inheritdoc
    [[nodiscard]] qvn_usb_status reset_halt(std::uint8_t endpoint) override;

    /// Fills the transfer by its type, one step of `start`.
    void fill(Pending& pending, const qvn_usb_request& request, std::span<const qvn_usb_iso_packet> packets, unsigned int timeout);
    /// Hands the filled transfer to libusb and keeps it until it completes.
    [[nodiscard]] qvn_usb_status submit(Transfer& transfer, std::unique_ptr<Pending> pending);
    /// Reads a string descriptor into a buffer; no string, or no answer, leaves it empty.
    void read_text(std::uint8_t index, std::span<char> out) const;
    /// Describes every interface setting of a configuration.
    [[nodiscard]] qvn_usb_status describe_alternates(qvn_usb_description& description, const libusb_config_descriptor& config) const;

    /// The callback libusb calls when a transfer ends.
    /// @param native The transfer of libusb.
    static void completed(libusb_transfer* native);
    /// Delivers the end of a transfer.
    /// @param pending What libusb held for it.
    void complete(Pending& pending);
    /// Tells a libusb answer in the terms of the transport, and writes the failures.
    /// @param error The answer of libusb.
    /// @param call The call that was made.
    /// @return The status of the answer.
    [[nodiscard]] qvn_usb_status status_of_error(int error, const char* call) const;

    /// The context of libusb.
    libusb_context* _context;
    /// The open device.
    libusb_device_handle* _device;
    /// The numbers of the interfaces that are claimed.
    std::vector<int> _claimed;
    /// The registration of the removal notice, where the system offers one.
    std::optional<int> _departure;
    /// Guards the transfers under way.
    std::mutex _pending_lock;
    /// The transfers under way.
    std::map<Transfer*, std::unique_ptr<Pending>> _pending;
    /// Handles the events of libusb.
    std::jthread _events;
    /// How many libusb errors had no status of their own.
    mutable std::atomic<std::uint64_t> _unmapped_errors{0};
    /// How many device speeds the transport does not know.
    std::atomic<std::uint64_t> _unmapped_speeds{0};
};

}  // namespace qvn
