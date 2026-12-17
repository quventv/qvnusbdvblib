// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The role of an open USB device, with the rules Linux drivers rely on.

#pragma once

#include "../log.hpp"

#include <qvnusbdvb/usb.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace qvn {

/// A transfer that can be submitted again once completed. Owned through std::shared_ptr, so that a
/// completion may release the last reference its caller holds.
class Transfer final : public std::enable_shared_from_this<Transfer> {
public:
    /// Called on the completion thread with how the transfer ended and the bytes transferred.
    using Completion = std::function<void(qvn_usb_status, std::uint32_t)>;

    /// @return What the current submission asks for.
    [[nodiscard]] const qvn_usb_request& request() const noexcept { return _request; }

    /// @return The time the device has, zero for no limit.
    [[nodiscard]] std::chrono::milliseconds timeout() const noexcept { return _timeout; }

private:
    friend class UsbTransport;

    /// Where a transfer is between its submission and its completion.
    enum class State {
        /// Not submitted, or its completion has returned.
        idle,
        /// Accepted by the transport and not yet ended.
        in_flight,
        /// Ended, and waiting for its completion to run.
        queued,
        /// Its completion is running.
        completing,
    };

    /// What the current submission asks for.
    qvn_usb_request _request{};
    /// The time the device has, zero for no limit.
    std::chrono::milliseconds _timeout{0};
    /// Called when the transfer ends.
    Completion _completion;
    /// Where the transfer is.
    State _state = State::idle;
    /// How many calls wait for the transfer to end by killing it.
    int _killers = 0;
};

/// Where a device is plugged in and the serial number it states, each part nothing where the transport does not know it.
struct UsbPlacement {
    /// The number of the bus the device is on.
    std::optional<std::uint8_t> bus = std::nullopt;
    /// The ports from the root hub to the device; empty where the system does not say.
    std::vector<std::uint8_t> ports = {};
    /// The serial number string of the device.
    std::optional<std::string> serial = std::nullopt;
};

/// An open device. Leaves move the bytes; this class decides when completions run and what waits.
///
/// Completions run one at a time on a thread of the transport, never inside the call that submitted,
/// as Linux delivers them. That thread may submit again but may not block: calls that wait are
/// refused there. A leaf calls shut_down() first thing in its destructor.
class UsbTransport {
public:
    UsbTransport(const UsbTransport&) = delete;
    UsbTransport& operator=(const UsbTransport&) = delete;
    /// Reports an error when a leaf was destroyed without shutting the transport down.
    virtual ~UsbTransport();

    /// Starts a transfer.
    /// @param transfer An idle transfer, or one inside its own completion.
    /// @param request What to transfer.
    /// @param timeout The time the device has, zero for no limit.
    /// @param completion Called once when the transfer ends; not called when this does not return QVN_USB_OK.
    /// @return QVN_USB_OK when the transfer was accepted.
    [[nodiscard]] qvn_usb_status submit(const std::shared_ptr<Transfer>& transfer, const qvn_usb_request& request,
                                        std::chrono::milliseconds timeout, Transfer::Completion completion);

    /// Cancels a transfer and waits until its completion has returned. A submission made meanwhile is
    /// refused. On the completion thread it only asks for the cancellation.
    /// @param transfer The transfer, in any state.
    void kill(const std::shared_ptr<Transfer>& transfer);

    /// Makes a control transfer and waits for it.
    /// @param setup The eight bytes of the setup stage.
    /// @param data The data stage.
    /// @param timeout The time the device has, zero for no limit.
    /// @param actual_length Receives the bytes transferred.
    /// @return How the transfer ended; QVN_USB_REFUSED on the completion thread.
    [[nodiscard]] qvn_usb_status control(std::span<const std::uint8_t, 8> setup, std::span<std::uint8_t> data,
                                         std::chrono::milliseconds timeout, std::uint32_t& actual_length);

    /// Selects an alternate setting.
    /// @param interface_number The interface.
    /// @param alternate The alternate setting.
    /// @return How the request ended; QVN_USB_REFUSED on the completion thread.
    [[nodiscard]] qvn_usb_status set_interface(std::uint8_t interface_number, std::uint8_t alternate);

    /// Clears the halt of an endpoint.
    /// @param endpoint The endpoint address.
    /// @return How the request ended; QVN_USB_REFUSED on the completion thread.
    [[nodiscard]] qvn_usb_status clear_halt(std::uint8_t endpoint);

    /// @return True on the thread that runs completions.
    [[nodiscard]] bool on_completion_thread() const noexcept;

    /// @return True once a transfer, a request or the system has found the device gone.
    [[nodiscard]] bool removed() const noexcept { return _removed; }

    /// Reads the descriptors of the device.
    /// @param description Receives them, zeroed first.
    /// @return QVN_USB_OK; QVN_USB_FAILED when the device has more than a description holds.
    [[nodiscard]] virtual qvn_usb_status describe(qvn_usb_description& description) = 0;

    /// @return Where the device is plugged in; a transport that is no real bus knows nothing of it.
    [[nodiscard]] virtual UsbPlacement placement() const { return {}; }

protected:
    /// @param log Where refusals and anomalies are written. It must outlive the transport.
    explicit UsbTransport(const Log& log);

    /// Begins a transfer. When it returns QVN_USB_OK, finish() follows exactly once.
    /// @param transfer The transfer, which stays alive until finish().
    /// @return QVN_USB_OK, or why the transfer cannot begin.
    [[nodiscard]] virtual qvn_usb_status start(Transfer& transfer) = 0;

    /// Asks a transfer to end early; finish() still follows. The transfer may already have ended.
    /// @param transfer A transfer start() accepted.
    virtual void abort(Transfer& transfer) = 0;

    /// @param interface_number The interface.
    /// @param alternate The alternate setting.
    /// @return How selecting it ended.
    [[nodiscard]] virtual qvn_usb_status select_alternate(std::uint8_t interface_number, std::uint8_t alternate) = 0;

    /// @param endpoint The endpoint address.
    /// @return How clearing its halt ended.
    [[nodiscard]] virtual qvn_usb_status reset_halt(std::uint8_t endpoint) = 0;

    /// Reports the end of a transfer, from any thread.
    /// @param transfer A transfer start() accepted.
    /// @param status How it ended.
    /// @param actual_length The bytes transferred.
    void finish(Transfer& transfer, qvn_usb_status status, std::uint32_t actual_length);

    /// Cancels what is under way, waits for every completion and stops the completion thread. Later
    /// submissions are answered QVN_USB_DISCONNECTED.
    void shut_down() noexcept;

    /// Records that the device is gone, from any thread, as the system's own notice says it.
    void note_removal() noexcept;

    /// @return The log of the transport.
    [[nodiscard]] const Log& log() const noexcept { return _log; }

private:
    /// A finished transfer waiting for its completion to run.
    struct Finished {
        /// The transfer that ended.
        std::shared_ptr<Transfer> transfer;
        /// How it ended.
        qvn_usb_status status;
        /// The bytes transferred.
        std::uint32_t actual_length;
    };

    /// Runs the completions, one at a time, until asked to stop.
    /// @param stop The request to stop.
    void run_completions(const std::stop_token& stop);
    /// Tells whether a call that waits may be made here, and writes the refusal where it may not.
    /// @param call The name of the call.
    /// @return False on the completion thread.
    [[nodiscard]] bool may_block(const char* call) const;
    /// Notes the removal of the device when a status says it.
    /// @param status How a call ended.
    /// @return The same status.
    [[nodiscard]] qvn_usb_status noted(qvn_usb_status status) noexcept;

    /// Where refusals and anomalies are written.
    const Log& _log;
    /// Serialises start() and abort(): no cancel overtakes its start.
    std::mutex _gate;
    /// Guards the state of the transfers and the queues.
    mutable std::mutex _lock;
    /// Signalled when a transfer changes state.
    std::condition_variable_any _changed;
    /// The transfers accepted and not yet completed.
    std::set<std::shared_ptr<Transfer>> _active;
    /// The transfers that ended and wait for their completion.
    std::deque<Finished> _finished;
    /// The transfer whose completion is running.
    const Transfer* _running = nullptr;
    /// Whether the transport no longer accepts transfers.
    bool _closed = false;
    /// Whether the device is gone.
    std::atomic<bool> _removed = false;
    /// Runs the completions.
    std::jthread _completions;
};

}  // namespace qvn
