// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A transport with no device behind it: stalls, silence, time limits and removal on demand.

#pragma once

#include "usb/transport.hpp"

#include <deque>
#include <map>
#include <optional>
#include <set>

namespace qvn::testing {

/// What the simulated device answers. Asked on one thread at a time.
class Peripheral {
public:
    /// The end of a transfer.
    struct Answer {
        qvn_usb_status status = QVN_USB_OK;
        std::uint32_t actual_length = 0;
    };

    Peripheral() = default;
    Peripheral(const Peripheral&) = delete;
    Peripheral& operator=(const Peripheral&) = delete;
    virtual ~Peripheral() = default;

    /// @param request The transfer; a device to host buffer and isochronous packets are filled here.
    /// @return How the transfer ends, or nothing while the device does not answer.
    [[nodiscard]] virtual std::optional<Answer> answer(const qvn_usb_request& request) = 0;
};

/// A transport that asks a peripheral. Removing it is final, as for a real device: a device that
/// comes back is a new transport.
class SimulatedTransport final : public UsbTransport {
public:
    /// @param log Where refusals and anomalies are written.
    /// @param peripheral What answers. It must outlive the transport.
    /// @param description The descriptors the device shows.
    SimulatedTransport(const Log& log, Peripheral& peripheral, const qvn_usb_description& description = {});

    [[nodiscard]] qvn_usb_status describe(qvn_usb_description& description) override;

    ~SimulatedTransport() override;

    /// Removes the device: what is under way ends with QVN_USB_DISCONNECTED, as does everything after.
    void unplug();

    /// Tells the transport that the device is gone, as the system's hotplug notice does.
    void announce_removal() { note_removal(); }

    /// Halts an endpoint until clear_halt().
    /// @param endpoint The endpoint address.
    void stall(std::uint8_t endpoint);

    /// @param interface_number The interface.
    /// @return The alternate setting last selected on it.
    [[nodiscard]] std::uint8_t alternate_of(std::uint8_t interface_number) const;

    /// @return The transfers the device has not ended.
    [[nodiscard]] std::size_t pending() const;

    /// Waits until the device has been asked twice more, so that what it could end has ended.
    /// @param within The longest wait; only a case that is failing spends it.
    /// @return True once it has, false when the time passes first.
    [[nodiscard]] bool asked_again(std::chrono::milliseconds within = std::chrono::seconds(10)) const;

private:
    /// A transfer the device has not answered yet.
    struct Pending {
        Transfer* transfer;
        std::optional<std::chrono::steady_clock::time_point> deadline;
        bool aborted = false;
    };

    [[nodiscard]] qvn_usb_status start(Transfer& transfer) override;
    void abort(Transfer& transfer) override;
    [[nodiscard]] qvn_usb_status select_alternate(std::uint8_t interface_number, std::uint8_t alternate) override;
    [[nodiscard]] qvn_usb_status reset_halt(std::uint8_t endpoint) override;

    void run(const std::stop_token& stop);

    Peripheral& _peripheral;
    const qvn_usb_description _description;
    mutable std::mutex _device_lock;
    std::condition_variable_any _work;
    mutable std::condition_variable_any _passed;
    std::uint64_t _passes = 0;
    std::deque<Pending> _pending;
    std::set<std::uint8_t> _stalled;
    std::map<std::uint8_t, std::uint8_t> _alternates;
    bool _unplugged = false;
    std::jthread _device;
};

}  // namespace qvn::testing
