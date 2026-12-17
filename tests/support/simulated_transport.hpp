// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A transport with no device behind it: stalls, silence, time limits and removal on demand.

#pragma once

#include "usb/transport.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>

namespace qvn::testing {

/// What the simulated device answers. Asked on one thread at a time.
class Peripheral {
public:
    /// The end of a transfer.
    struct Answer {
        /// How the transfer ended.
        qvn_usb_status status = QVN_USB_OK;
        /// The bytes transferred.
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

    /// Stops the device thread and shuts the transport down.
    ~SimulatedTransport() override;

    /// @inheritdoc
    [[nodiscard]] qvn_usb_status describe(qvn_usb_description& description) override;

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
        /// The transfer.
        Transfer* transfer;
        /// When the transfer times out, or nothing for no limit.
        std::optional<std::chrono::steady_clock::time_point> deadline;
        /// Whether the transfer was asked to end early.
        bool aborted = false;
    };

    /// @inheritdoc
    [[nodiscard]] qvn_usb_status start(Transfer& transfer) override;
    /// @inheritdoc
    void abort(Transfer& transfer) override;
    /// @inheritdoc
    [[nodiscard]] qvn_usb_status select_alternate(std::uint8_t interface_number, std::uint8_t alternate) override;
    /// @inheritdoc
    [[nodiscard]] qvn_usb_status reset_halt(std::uint8_t endpoint) override;

    /// Asks the peripheral about every transfer under way until asked to stop.
    /// @param stop The request to stop.
    void run(const std::stop_token& stop);

    /// What answers.
    Peripheral& _peripheral;
    /// The descriptors the device shows.
    const qvn_usb_description _description;
    /// Guards the state of the device.
    mutable std::mutex _device_lock;
    /// Signalled when there is new work.
    std::condition_variable_any _work;
    /// Signalled after each pass.
    mutable std::condition_variable_any _passed;
    /// How many passes the device thread has made.
    std::uint64_t _passes = 0;
    /// The transfers the device has not ended.
    std::deque<Pending> _pending;
    /// The endpoints that are halted.
    std::set<std::uint8_t> _stalled;
    /// The alternate setting last selected on each interface.
    std::map<std::uint8_t, std::uint8_t> _alternates;
    /// Whether the device was removed.
    bool _unplugged = false;
    /// Asks the peripheral.
    std::jthread _device;
};

}  // namespace qvn::testing
