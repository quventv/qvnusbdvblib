// SPDX-License-Identifier: GPL-2.0-only
#include "transport.hpp"

#include <algorithm>
#include <cstdint>
#include <semaphore>
#include <span>
#include <utility>
#include <vector>

namespace qvn {

namespace {

/// @param request An isochronous request.
/// @return Whether the packets of an isochronous request exist and their lengths together stay inside its buffer.
bool packets_fit(const qvn_usb_request& request) noexcept
{
    if (request.packet_count != 0 && request.packets == nullptr) {
        return false;
    }
    std::uint64_t total = 0;
    for (const qvn_usb_iso_packet& packet : std::span(request.packets, request.packet_count)) {
        total += packet.length;
    }
    return total <= request.length;
}

}  // namespace

UsbTransport::UsbTransport(const Log& log) :
    _log(log),
    _completions([this](const std::stop_token& stop) { run_completions(stop); })
{
}

UsbTransport::~UsbTransport()
{
    // A leaf that forgot shut_down() has lost its members.
    if (_completions.joinable()) {
        _log.write(LogLevel::error, "a transport was destroyed without being shut down");
        _completions.request_stop();
    }
}

bool UsbTransport::on_completion_thread() const noexcept
{
    return std::this_thread::get_id() == _completions.get_id();
}

void UsbTransport::note_removal() noexcept
{
    if (!_removed.exchange(true)) {
        _log.write(LogLevel::info, "the device is gone");
    }
}

qvn_usb_status UsbTransport::noted(qvn_usb_status status) noexcept
{
    if (status == QVN_USB_DISCONNECTED) {
        note_removal();
    }
    return status;
}

bool UsbTransport::may_block(const char* call) const
{
    if (on_completion_thread()) {
        _log.write(LogLevel::error, "{} refused: it would block the completion thread", call);
        return false;
    }
    return true;
}

qvn_usb_status UsbTransport::submit(const std::shared_ptr<Transfer>& transfer, const qvn_usb_request& request,
                                    std::chrono::milliseconds timeout, Transfer::Completion completion)
{
    // A setup that outsizes its buffer would overrun it.
    if (request.type == QVN_USB_CONTROL && static_cast<std::uint32_t>(request.setup[6] | (request.setup[7] << 8)) != request.length) {
        _log.write(LogLevel::error, "a control request whose setup names another length than its buffer is refused");
        return QVN_USB_REFUSED;
    }
    // Packets past the buffer would reach beyond it.
    if (request.type == QVN_USB_ISOCHRONOUS && !packets_fit(request)) {
        _log.write(LogLevel::error, "an isochronous request whose packets outsize its buffer is refused");
        return QVN_USB_REFUSED;
    }
    const std::lock_guard gate(_gate);
    {
        const std::lock_guard lock(_lock);
        if (_closed) {
            return QVN_USB_DISCONNECTED;
        }
        if (transfer->_killers != 0) {
            _log.write(LogLevel::debug, "submission refused: the transfer is being killed");
            return QVN_USB_REFUSED;
        }
        if (transfer->_state == Transfer::State::in_flight || transfer->_state == Transfer::State::queued) {
            _log.write(LogLevel::warn, "submission of a transfer already under way");
            return QVN_USB_BUSY;
        }
        // Held first: a failed allocation changes nothing.
        _active.insert(transfer);
        transfer->_request = request;
        transfer->_timeout = timeout;
        transfer->_completion = std::move(completion);
        transfer->_state = Transfer::State::in_flight;
    }
    const qvn_usb_status status = noted(start(*transfer));
    if (status != QVN_USB_OK) {
        const std::lock_guard lock(_lock);
        transfer->_state = Transfer::State::idle;
        transfer->_completion = nullptr;
        _active.erase(transfer);
        _changed.notify_all();
        _log.write(LogLevel::debug, "submission to endpoint 0x{:02x} failed with status {}", request.endpoint, static_cast<int>(status));
    }
    return status;
}

void UsbTransport::kill(const std::shared_ptr<Transfer>& transfer)
{
    // On the completion thread it only asks: no refusal.
    const bool may_wait = !on_completion_thread();
    {
        const std::lock_guard gate(_gate);
        bool under_way = false;
        {
            const std::lock_guard lock(_lock);
            under_way = transfer->_state == Transfer::State::in_flight;
            if (may_wait) {
                ++transfer->_killers;
            }
        }
        if (under_way) {
            abort(*transfer);
        }
    }
    if (!may_wait) {
        return;
    }
    std::unique_lock lock(_lock);
    _changed.wait(lock, [&] { return transfer->_state == Transfer::State::idle && _running != transfer.get(); });
    --transfer->_killers;
}

void UsbTransport::finish(Transfer& transfer, qvn_usb_status status, std::uint32_t actual_length)
{
    const std::lock_guard lock(_lock);
    if (transfer._state != Transfer::State::in_flight) {
        _log.write(LogLevel::error, "a transfer was finished twice");
        return;
    }
    transfer._state = Transfer::State::queued;
    _finished.push_back({transfer.shared_from_this(), noted(status), actual_length});
    _changed.notify_all();
}

void UsbTransport::run_completions(const std::stop_token& stop)
{
    std::unique_lock lock(_lock);
    while (_changed.wait(lock, stop, [this] { return !_finished.empty(); })) {
        const Finished next = std::move(_finished.front());
        _finished.pop_front();
        Transfer& transfer = *next.transfer;
        transfer._state = Transfer::State::completing;
        const Transfer::Completion completion = std::exchange(transfer._completion, nullptr);
        _active.erase(next.transfer);
        _running = &transfer;
        lock.unlock();
        _log.write(LogLevel::trace, "completion: status {}, {} byte(s)", static_cast<int>(next.status), next.actual_length);
        completion(next.status, next.actual_length);
        lock.lock();
        _running = nullptr;
        // The completion may have submitted the transfer again.
        if (transfer._state == Transfer::State::completing) {
            transfer._state = Transfer::State::idle;
        }
        _changed.notify_all();
    }
}

qvn_usb_status UsbTransport::control(std::span<const std::uint8_t, 8> setup, std::span<std::uint8_t> data,
                                     std::chrono::milliseconds timeout, std::uint32_t& actual_length)
{
    actual_length = 0;
    if (!may_block("control transfer")) {
        return QVN_USB_REFUSED;
    }
    qvn_usb_request request{};
    request.type = QVN_USB_CONTROL;
    std::ranges::copy(setup, request.setup);
    request.buffer = data.data();
    request.length = static_cast<std::uint32_t>(data.size());

    // Shared, so the completion thread may still be in release().
    struct Outcome {
        /// Released when the transfer ends.
        std::binary_semaphore completed{0};
        /// How the transfer ended.
        qvn_usb_status status = QVN_USB_FAILED;
        /// The bytes transferred.
        std::uint32_t actual_length = 0;
    };
    const auto outcome = std::make_shared<Outcome>();
    const auto transfer = std::make_shared<Transfer>();
    const qvn_usb_status accepted = submit(transfer, request, timeout, [outcome](qvn_usb_status status, std::uint32_t length) {
        outcome->status = status;
        outcome->actual_length = length;
        outcome->completed.release();
    });
    if (accepted != QVN_USB_OK) {
        return accepted;
    }
    outcome->completed.acquire();
    actual_length = outcome->actual_length;
    return outcome->status;
}

qvn_usb_status UsbTransport::set_interface(std::uint8_t interface_number, std::uint8_t alternate)
{
    if (!may_block("set_interface")) {
        return QVN_USB_REFUSED;
    }
    const std::lock_guard gate(_gate);
    return noted(select_alternate(interface_number, alternate));
}

qvn_usb_status UsbTransport::clear_halt(std::uint8_t endpoint)
{
    if (!may_block("clear_halt")) {
        return QVN_USB_REFUSED;
    }
    const std::lock_guard gate(_gate);
    return noted(reset_halt(endpoint));
}

void UsbTransport::shut_down() noexcept
{
    if (!_completions.joinable() || !may_block("shut_down")) {
        return;
    }
    {
        const std::lock_guard gate(_gate);
        std::vector<std::shared_ptr<Transfer>> under_way;
        {
            const std::lock_guard lock(_lock);
            _closed = true;
            for (const auto& transfer : _active) {
                if (transfer->_state == Transfer::State::in_flight) {
                    under_way.push_back(transfer);
                }
            }
        }
        for (const auto& transfer : under_way) {
            abort(*transfer);
        }
    }
    {
        std::unique_lock lock(_lock);
        _changed.wait(lock, [this] { return _active.empty() && _finished.empty() && _running == nullptr; });
    }
    _completions.request_stop();
    _completions.join();
}

}  // namespace qvn
